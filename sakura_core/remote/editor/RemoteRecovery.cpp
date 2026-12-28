/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "cxx/FileHandle.hpp"
#include "remote/editor/RemoteRecovery.h"
#include "remote/editor/RemoteEditor.h"

#include <bcrypt.h>
#include <dpapi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <deque>
#include <exception>
#include <mutex>
#include <span>
#include <stdexcept>
#include <utility>

namespace remote {
namespace {

using Bytes = std::vector<std::uint8_t>;
using Path = std::filesystem::path;
constexpr std::size_t kMaxBytes = RemoteEditor::kMaximumBytes;
constexpr std::size_t kRecordLimit = 4 * kMaxBytes + (256U << 10);
constexpr std::size_t kMaxRecords = 64;
constexpr std::size_t kQueueLimit = 3;
constexpr DWORD kShutdownMilliseconds = 1500;

struct ProtectedBuffer {
	ProtectedBuffer() = default;
	ProtectedBuffer(const ProtectedBuffer&) = delete;
	ProtectedBuffer& operator=(const ProtectedBuffer&) = delete;
	DATA_BLOB data{};
	~ProtectedBuffer()
	{
		if (data.pbData) {
			::SecureZeroMemory(data.pbData, data.cbData);
			::LocalFree(data.pbData);
		}
	}
};

std::wstring Hex(std::span<const std::uint8_t> bytes)
{
	constexpr wchar_t digits[] = L"0123456789abcdef";
	std::wstring value;
	value.reserve(bytes.size() * 2);
	for (const auto b : bytes) {
		value += digits[b >> 4];
		value += digits[b & 15];
	}
	return value;
}

std::wstring NewId()
{
	std::array<std::uint8_t, 16> id{};
	if (!BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, id.data(), static_cast<ULONG>(id.size()),
		BCRYPT_USE_SYSTEM_PREFERRED_RNG))) throw std::runtime_error("random");
	return Hex(id);
}

std::wstring Digest(Bytes& scope)
{
	BCRYPT_ALG_HANDLE algorithm{};
	if (!BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
		throw std::runtime_error("sha256");
	}
	std::array<std::uint8_t, 32> key{};
	const auto status = ::BCryptHash(algorithm, nullptr, 0, scope.data(), static_cast<ULONG>(scope.size()),
		key.data(), static_cast<ULONG>(key.size()));
	::BCryptCloseAlgorithmProvider(algorithm, 0);
	if (!BCRYPT_SUCCESS(status)) throw std::runtime_error("sha256");
	return Hex(key);
}

void PutNumber(Bytes& bytes, std::uint64_t number)
{
	for (int i = 0; i < 8; ++i) {
		bytes.push_back(static_cast<std::uint8_t>(number));
		number >>= 8;
	}
}

void Put(Bytes& bytes, std::span<const std::uint8_t> value)
{
	if (value.size() > kRecordLimit || bytes.size() + 8 > kRecordLimit - value.size()) {
		throw std::length_error("record");
	}
	PutNumber(bytes, value.size());
	bytes.insert(bytes.end(), value.begin(), value.end());
}

void PutText(Bytes& bytes, std::wstring_view text)
{
	static_assert(sizeof(wchar_t) == 2);
	Put(bytes, { reinterpret_cast<const std::uint8_t*>(text.data()), text.size() * sizeof(wchar_t) });
}

Bytes Scope(const Path& profile, const RemoteProjectIdentity& project)
{
	Bytes bytes;
	PutText(bytes, L"sakura.remote.draft.v1");
	PutText(bytes, profile.native());
	PutNumber(bytes, project.options.kind == RemoteKind::Wsl ? 1 : 2);
	PutText(bytes, project.options.target);
	PutText(bytes, project.options.workspace);
	PutText(bytes, project.uri);
	PutText(bytes, project.user);
	PutNumber(bytes, project.uid);
	PutText(bytes, project.machineId);
	PutNumber(bytes, project.device);
	PutNumber(bytes, project.inode);
	return bytes;
}

class Reader {
public:
	explicit Reader(std::span<const std::uint8_t> bytes) : m_bytes(bytes) {}

	std::uint64_t Number(std::uint64_t maximum)
	{
		if (m_bytes.size() < 8) throw std::runtime_error("truncated");
		std::uint64_t value = 0;
		for (int i = 0; i < 8; ++i) value |= std::uint64_t(m_bytes[i]) << (8 * i);
		m_bytes = m_bytes.subspan(8);
		if (value > maximum) throw std::runtime_error("range");
		return value;
	}

	std::span<const std::uint8_t> Field(std::size_t maximum)
	{
		const auto length = static_cast<std::size_t>(Number(maximum));
		if (length > m_bytes.size()) throw std::runtime_error("truncated");
		const auto result = m_bytes.first(length);
		m_bytes = m_bytes.subspan(length);
		return result;
	}

	std::wstring Text(std::size_t maximum)
	{
		const auto bytes = Field(maximum * 2);
		if (bytes.size() % 2 != 0) throw std::runtime_error("utf16");
		std::wstring value(bytes.size() / 2, 0);
		if (!bytes.empty()) std::memcpy(value.data(), bytes.data(), bytes.size());
		return value;
	}

	Bytes Content()
	{
		const auto bytes = Field(kMaxBytes);
		return { bytes.begin(), bytes.end() };
	}

	bool Empty() const noexcept { return m_bytes.empty(); }

private:
	std::span<const std::uint8_t> m_bytes;
};

// Preserve both the v1 scope digest and the original 0/1 presence field for
// ordinary drafts. Older readers reject 2 before interpreting submitted as
// an attempted overwrite of the old file.
enum class Submission : std::uint64_t { None = 0, Original = 1, SaveAs = 2 };

bool ValidPaths(const RemoteDraft& draft)
{
	return RemoteFiles::ValidPath(draft.path) &&
		(!draft.saveAsPath || (draft.submitted && *draft.saveAsPath != draft.path &&
			RemoteFiles::ValidPath(*draft.saveAsPath)));
}

bool Protect(const Bytes& scope, const RemoteDraft& draft, ProtectedBuffer& ciphertext)
{
	if (!ValidPaths(draft) || draft.original.size() > kMaxBytes
		|| (draft.submitted && draft.submitted->size() > kMaxBytes) || draft.edited.size() > kMaxBytes) return false;
	Bytes bytes;
	bytes.reserve(scope.size() + draft.path.size() * 2 + draft.original.size() + draft.edited.size() * 2
		+ (draft.submitted ? draft.submitted->size() : 0) + (draft.saveAsPath ? draft.saveAsPath->size() * 2 : 0) + 80);
	Put(bytes, scope);
	PutText(bytes, draft.path);
	Put(bytes, draft.original);
	const auto mode = draft.saveAsPath ? Submission::SaveAs :
		(draft.submitted ? Submission::Original : Submission::None);
	PutNumber(bytes, static_cast<std::uint64_t>(mode));
	if (draft.submitted) Put(bytes, *draft.submitted);
	if (draft.saveAsPath) PutText(bytes, *draft.saveAsPath);
	PutText(bytes, draft.edited);
	PutNumber(bytes, static_cast<std::uint32_t>(draft.encoding));
	PutNumber(bytes, draft.bom);
	PutNumber(bytes, draft.eol);
	DATA_BLOB input{ static_cast<DWORD>(bytes.size()), bytes.data() };
	const bool ok = ::CryptProtectData(&input, nullptr, nullptr, nullptr, nullptr,
		CRYPTPROTECT_UI_FORBIDDEN, &ciphertext.data) != FALSE;
	::SecureZeroMemory(bytes.data(), bytes.size());
	return ok && ciphertext.data.cbData > 0 && ciphertext.data.cbData <= kRecordLimit;
}

bool Unprotect(const Bytes& scope, Bytes& encrypted, RemoteDraft& draft)
{
	DATA_BLOB input{ static_cast<DWORD>(encrypted.size()), encrypted.data() };
	ProtectedBuffer plaintext;
	if (!::CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
		&plaintext.data) || plaintext.data.cbData > kRecordLimit) return false;
	Reader reader({ plaintext.data.pbData, plaintext.data.cbData });
	if (!std::ranges::equal(reader.Field(scope.size()), scope)) return false;
	draft.path = reader.Text(4095);
	draft.original = reader.Content();
	const auto mode = static_cast<Submission>(reader.Number(static_cast<std::uint64_t>(Submission::SaveAs)));
	if (mode != Submission::None) draft.submitted = reader.Content();
	if (mode == Submission::SaveAs) draft.saveAsPath = reader.Text(4095);
	draft.edited = reader.Text(kMaxBytes);
	draft.encoding = static_cast<int>(reader.Number(UINT32_MAX));
	draft.bom = reader.Number(1) != 0;
	draft.eol = static_cast<unsigned int>(reader.Number(UINT32_MAX));
	return reader.Empty() && ValidPaths(draft);
}

bool Directory(const Path& path, bool create)
{
	if (create && !::CreateDirectoryW(path.c_str(), nullptr) && ::GetLastError() != ERROR_ALREADY_EXISTS) return false;
	const auto flags = ::GetFileAttributesW(path.c_str());
	if (flags == INVALID_FILE_ATTRIBUTES) return false;
	if ((flags & FILE_ATTRIBUTE_DIRECTORY) && !(flags & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
	::SetLastError(ERROR_ACCESS_DENIED);
	return false;
}

bool AtomicWrite(const Path& destination, const DATA_BLOB& source, bool replace)
{
	const auto temporary = destination.parent_path() / (NewId() + L".tmp");
	bool complete = false;
	{
		const auto file = cxx::AdoptFileHandle(::CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
			FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr));
		if (!file.get()) return false;
		DWORD count = 0;
		complete = ::WriteFile(file.get(), source.pbData, source.cbData, &count, nullptr)
			&& count == source.cbData && ::FlushFileBuffers(file.get());
	}
	if (complete && ::MoveFileExW(temporary.c_str(), destination.c_str(),
		MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0))) return true;
	::DeleteFileW(temporary.c_str());
	return false;
}

bool ReadRecord(const Path& path, Bytes& bytes)
{
	const auto file = cxx::AdoptFileHandle(::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
		OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
	BY_HANDLE_FILE_INFORMATION info{};
	if (!file.get() || !::GetFileInformationByHandle(file.get(), &info)
		|| info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)
		|| info.nNumberOfLinks != 1 || info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow > kRecordLimit) return false;
	bytes.resize(info.nFileSizeLow);
	DWORD count{};
	return ::ReadFile(file.get(), bytes.data(), info.nFileSizeLow, &count, nullptr) && count == info.nFileSizeLow;
}

} // namespace

struct RemoteRecoverySlot {
private:
	Path file;
	cxx::ResourceHolder<&::CloseHandle> lock{ nullptr };
	bool exists{};

public:
	[[nodiscard]] const Path& File() const noexcept { return file; }
	[[nodiscard]] bool Locked() const noexcept { return lock.get() != nullptr; }
	[[nodiscard]] bool Exists() const noexcept { return exists; }
	void RecordPublished() noexcept { exists = true; }
	void RecordRemoved() noexcept { exists = false; }
	void ReleaseReservation() noexcept { lock.reset(nullptr); }

	bool Acquire(const Path& directory, const std::wstring& name)
	{
		file = directory / (name + L".bin");
		const auto lease = directory / (name + L".lock");
		lock = cxx::AdoptFileHandle(::CreateFileW(lease.c_str(), GENERIC_READ | DELETE, 0, nullptr,
			OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
		return Locked();
	}
};

namespace {

// A finite set of opaque slots bounds both disk usage and discovery. The
// sharing lock prevents simultaneous creators from claiming the same slot.
bool ReserveSlot(const Path& directory, RemoteRecoverySlot& lease)
{
	for (std::size_t i = 0; i < kMaxRecords; ++i) {
		std::array<std::uint8_t, 16> id{};
		id.back() = static_cast<std::uint8_t>(i);
		const auto name = Hex(id);
		if (::GetFileAttributesW((directory / (name + L".bin")).c_str()) != INVALID_FILE_ATTRIBUTES) continue;
		if (::GetLastError() != ERROR_FILE_NOT_FOUND) return false;
		if (!lease.Acquire(directory, name)) {
			if (::GetLastError() == ERROR_SHARING_VIOLATION) continue;
			return false;
		}
		if (::GetFileAttributesW(lease.File().c_str()) == INVALID_FILE_ATTRIBUTES) {
			return ::GetLastError() == ERROR_FILE_NOT_FOUND;
		}
		lease.ReleaseReservation();
	}
	return false;
}

bool FindDraft(const Path& directory, const Bytes& scope, RecoveryResult& result)
{
	std::vector<WIN32_FIND_DATAW> candidates;
	WIN32_FIND_DATAW entry{};
	const auto first = ::FindFirstFileW((directory / L"*.bin").c_str(), &entry);
	if (first == INVALID_HANDLE_VALUE) return ::GetLastError() == ERROR_FILE_NOT_FOUND;
	const cxx::ResourceHolder<&::FindClose> search(first);
	do {
		const std::wstring_view name(entry.cFileName);
		if (name.size() != 36 || !name.ends_with(L".bin") ||
			name.substr(0, 32).find_first_not_of(L"0123456789abcdef") != std::wstring_view::npos) continue;
		if (candidates.size() >= kMaxRecords) return false;
		candidates.push_back(entry);
	} while (::FindNextFileW(search.get(), &entry));
	if (::GetLastError() != ERROR_NO_MORE_FILES) return false;
	std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
		return ::CompareFileTime(&a.ftLastWriteTime, &b.ftLastWriteTime) > 0;
	});
	for (const auto& candidate : candidates) {
		auto lease = std::make_shared<RemoteRecoverySlot>();
		if (!lease->Acquire(directory, std::wstring(candidate.cFileName, 32))) {
			if (::GetLastError() == ERROR_SHARING_VIOLATION) continue;
			return false;
		}
		Bytes bytes;
		RemoteDraft draft;
		if (!ReadRecord(lease->File(), bytes) || !Unprotect(scope, bytes, draft)) return false;
		lease->RecordPublished();
		result.lease = std::move(lease);
		result.draft = std::move(draft);
		break;
	}
	return true;
}

enum class Action { Write, Remove, Probe };

struct Worker;

struct Job {
private:
	friend class ::remote::RemoteRecovery;
	friend struct Worker;
	Action action = Action::Probe;
	Path profile;
	RemoteProjectIdentity project;
	RemoteDraft draft;
	RecoveryLease lease;
	RecoveryResult result;
	std::atomic_bool done{};

public:
	explicit Job(const Path& directory) : profile(directory)
	{
		// Prepare the complete failure result before admitting a worker. A
		// failed filesystem or record operation needs no diagnostic allocation.
		result.status = { 0, L"recovery_failed", L"Encrypted remote document recovery is unavailable." };
	}

private:
	void Execute() noexcept
	{
		bool succeeded;
		try {
			succeeded = Run();
		} catch (const std::exception&) {
			// The parser, path operations and containers report standard
			// exceptions. A malformed record must not end the queue's worker.
			succeeded = false;
		}
		if (succeeded) {
			result.status = { 1 };
		} else {
			result.lease.reset();
			result.draft.reset();
		}
		done.store(true, std::memory_order_release);
	}

	bool Run()
	{
		const auto root = profile / L"RemoteRecovery";
		if (!Directory(profile, false)) return false;
		if (action == Action::Remove) {
			if (!lease || !lease->Exists()) return true;
			if (lease->File().parent_path().parent_path() != root || !Directory(root, false)
				|| !lease->Locked() || !Directory(lease->File().parent_path(), false)) return false;
			if (!::DeleteFileW(lease->File().c_str()) && ::GetLastError() != ERROR_FILE_NOT_FOUND) return false;
			lease->RecordRemoved();
			return true;
		}
		auto scope = Scope(profile, project);
		const auto directory = root / Digest(scope);
		const bool write = action == Action::Write;
		if (!Directory(root, write) || !Directory(directory, write)) {
			return !write && (::GetLastError() == ERROR_FILE_NOT_FOUND || ::GetLastError() == ERROR_PATH_NOT_FOUND);
		}
		if (!write) return FindDraft(directory, scope, result);
		if (!lease->Locked() && !ReserveSlot(directory, *lease)) return false;
		if (lease->File().parent_path() != directory) return false;
		ProtectedBuffer encrypted;
		if (!Protect(scope, draft, encrypted) || !AtomicWrite(lease->File(), encrypted.data, lease->Exists())) return false;
		lease->RecordPublished();
		return true;
	}
};

// One worker for a bounded queue. The worker holds no UI references. If a
// profile volume stalls during shutdown, Windows owns the remaining callback
// and the previous published file survives an interrupted replacement.
struct Worker {
private:
	std::mutex mutex;
	std::deque<std::shared_ptr<Job>> work;
	cxx::ResourceHolder<&::CloseHandle> idle{ ::CreateEventW(nullptr, TRUE, TRUE, nullptr) };
	bool running{};

public:
	[[nodiscard]] bool Valid() const noexcept { return idle.get() != nullptr; }
	void WaitUntilIdle() const noexcept { ::WaitForSingleObject(idle.get(), kShutdownMilliseconds); }

	bool Enqueue(const std::shared_ptr<Job>& job, const std::shared_ptr<Worker>& owner)
	{
		const std::lock_guard guard(mutex);
		// Finish all allocations before committing to a new callback. If an
		// allocation throws, the UI still owns this job and its queue entry.
		std::unique_ptr<std::shared_ptr<Worker>> hold;
		if (!running) hold = std::make_unique<std::shared_ptr<Worker>>(owner);
		work.push_back(job);
		if (running) return true;
		if (!::ResetEvent(idle.get()) || !::TrySubmitThreadpoolCallback(Run, hold.get(), nullptr)) {
			work.pop_back();
			::SetEvent(idle.get());
			return false;
		}
		(void)hold.release();
		running = true;
		return true;
	}

	static void CALLBACK Run(PTP_CALLBACK_INSTANCE, void* context) noexcept
	{
		const std::unique_ptr<std::shared_ptr<Worker>> holder(static_cast<std::shared_ptr<Worker>*>(context));
		auto& worker = **holder;
		for (;;) {
			std::shared_ptr<Job> job;
			{
				const std::lock_guard guard(worker.mutex);
				if (worker.work.empty()) {
					worker.running = false;
					::SetEvent(worker.idle.get());
					return;
				}
				job = std::move(worker.work.front());
				worker.work.pop_front();
			}
			job->Execute();
		}
	}
};

} // namespace

struct RemoteRecovery::Impl {
private:
	friend class RemoteRecovery;
	Path profile;
	std::shared_ptr<Worker> worker = std::make_shared<Worker>();
	struct Entry { std::shared_ptr<Job> job; Completion callback; };
	std::deque<Entry> pending;

	template<class Prepare>
	bool Submit(Completion callback, Prepare prepare)
	{
		if (pending.size() >= kQueueLimit) return false;
		const auto previousSize = pending.size();
		try {
			auto job = std::make_shared<Job>(profile);
			prepare(*job);
			pending.push_back({ job, {} });
			if (worker->Enqueue(job, worker)) {
				// Only a successful admission takes the UI callback. Its target
				// may call back into the store from its destructor.
				pending.back().callback = std::move(callback);
				return true;
			}
		} catch (const std::exception&) {
			// The worker never accepted this job. Remove any UI reservation
			// before releasing a callback whose destructor might reenter Poll.
			if (pending.size() > previousSize) pending.pop_back();
			return false;
		}
		pending.pop_back();
		return false;
	}
};

RemoteRecovery::RemoteRecovery(Path profileDirectory) : m_impl(std::make_unique<Impl>())
{
	if (!profileDirectory.is_absolute() || profileDirectory.root_name().native().size() != 2
		|| !m_impl->worker->Valid()) throw std::invalid_argument("profile");
	m_impl->profile = Path(LR"(\\?\)" + profileDirectory.lexically_normal().native());
}

RemoteRecovery::~RemoteRecovery()
{
	m_impl->worker->WaitUntilIdle();
}

bool RemoteRecovery::Busy() const noexcept { return !m_impl->pending.empty(); }

void RemoteRecovery::Poll()
{
	if (!Busy() || !m_impl->pending.front().job->done.load(std::memory_order_acquire)) return;
	// Relinquish the queue entry first. The callback can poll again, submit
	// another operation, throw, or dispose of its store.
	auto entry = std::move(m_impl->pending.front());
	m_impl->pending.pop_front();
	if (entry.callback) entry.callback(std::move(entry.job->result));
}

bool RemoteRecovery::Write(const RemoteProjectIdentity& project, RecoveryLease& lease,
	RemoteDraft draft, Completion completion)
{
	auto acceptedLease = lease;
	if (!m_impl->Submit(std::move(completion), [&](Job& job) {
		if (!acceptedLease) acceptedLease = std::make_shared<RemoteRecoverySlot>();
		job.action = Action::Write;
		job.project = project;
		job.draft = std::move(draft);
		job.lease = acceptedLease;
	})) return false;
	lease = std::move(acceptedLease);
	return true;
}

bool RemoteRecovery::Remove(RecoveryLease lease, Completion completion)
{
	return m_impl->Submit(std::move(completion), [&](Job& job) {
		job.action = Action::Remove;
		job.lease = std::move(lease);
	});
}

bool RemoteRecovery::Probe(const RemoteProjectIdentity& project, Completion completion)
{
	return m_impl->Submit(std::move(completion), [&](Job& job) { job.project = project; });
}

} // namespace remote
