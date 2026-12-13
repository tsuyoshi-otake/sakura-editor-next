/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "remote/editor/RemoteRecovery.h"
#include "remote/editor/RemoteEditor.h"

#include <bcrypt.h>
#include <dpapi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <deque>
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

struct Handle {
	HANDLE value = INVALID_HANDLE_VALUE;
	Handle() = default;
	explicit Handle(HANDLE handle) : value(handle) {}
	Handle(const Handle&) = delete;
	Handle& operator=(const Handle&) = delete;
	~Handle() { if (Valid()) ::CloseHandle(value); }
	bool Valid() const noexcept { return value && value != INVALID_HANDLE_VALUE; }
};

struct ProtectedBuffer {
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
		const Handle file(::CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
			FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr));
		if (!file.Valid()) return false;
		DWORD count = 0;
		complete = ::WriteFile(file.value, source.pbData, source.cbData, &count, nullptr)
			&& count == source.cbData && ::FlushFileBuffers(file.value);
	}
	if (complete && ::MoveFileExW(temporary.c_str(), destination.c_str(),
		MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0))) return true;
	::DeleteFileW(temporary.c_str());
	return false;
}

bool ReadRecord(const Path& path, Bytes& bytes)
{
	const Handle file(::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
		OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
	BY_HANDLE_FILE_INFORMATION info{};
	if (!file.Valid() || !::GetFileInformationByHandle(file.value, &info)
		|| info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)
		|| info.nNumberOfLinks != 1 || info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow > kRecordLimit) return false;
	bytes.resize(info.nFileSizeLow);
	DWORD count{};
	return ::ReadFile(file.value, bytes.data(), info.nFileSizeLow, &count, nullptr) && count == info.nFileSizeLow;
}

} // namespace

struct RemoteRecoverySlot {
	Path file;
	Handle lock;
	bool exists = false;

	bool Acquire(const Path& directory, std::wstring name)
	{
		file = directory / (name + L".bin");
		const auto lease = directory / (name + L".lock");
		lock.value = ::CreateFileW(lease.c_str(), GENERIC_READ | DELETE, 0, nullptr,
			OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		return lock.Valid();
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
		if (::GetFileAttributesW(lease.file.c_str()) == INVALID_FILE_ATTRIBUTES) {
			return ::GetLastError() == ERROR_FILE_NOT_FOUND;
		}
		::CloseHandle(lease.lock.value);
		lease.lock.value = INVALID_HANDLE_VALUE;
	}
	return false;
}

bool FindDraft(const Path& directory, const Bytes& scope, RecoveryResult& result)
{
	std::vector<WIN32_FIND_DATAW> candidates;
	WIN32_FIND_DATAW entry{};
	struct Search {
		HANDLE handle;
		~Search() { if (handle != INVALID_HANDLE_VALUE) ::FindClose(handle); }
	} search{ ::FindFirstFileW((directory / L"*.bin").c_str(), &entry) };
	if (search.handle == INVALID_HANDLE_VALUE) return ::GetLastError() == ERROR_FILE_NOT_FOUND;
	do {
		const std::wstring_view name(entry.cFileName);
		if (name.size() != 36 || !name.ends_with(L".bin") ||
			name.substr(0, 32).find_first_not_of(L"0123456789abcdef") != std::wstring_view::npos) continue;
		if (candidates.size() >= kMaxRecords) return false;
		candidates.push_back(entry);
	} while (::FindNextFileW(search.handle, &entry));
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
		if (!ReadRecord(lease->file, bytes) || !Unprotect(scope, bytes, draft)) return false;
		lease->exists = true;
		result.lease = std::move(lease);
		result.draft = std::move(draft);
		break;
	}
	return true;
}

enum class Action { Write, Remove, Probe };

struct Job {
	Action action = Action::Probe;
	Path profile;
	RemoteProjectIdentity project;
	RemoteDraft draft;
	RecoveryLease lease;
	RecoveryResult result;
	std::atomic_bool done{};

	bool Run()
	{
		const auto root = profile / L"RemoteRecovery";
		if (!Directory(profile, false)) return false;
		if (action == Action::Remove) {
			if (!lease || !lease->exists) return true;
			if (lease->file.parent_path().parent_path() != root || !Directory(root, false)
				|| !lease->lock.Valid() || !Directory(lease->file.parent_path(), false)) return false;
			if (!::DeleteFileW(lease->file.c_str()) && ::GetLastError() != ERROR_FILE_NOT_FOUND) return false;
			lease->exists = false;
			return true;
		}
		auto scope = Scope(profile, project);
		const auto directory = root / Digest(scope);
		const bool write = action == Action::Write;
		if (!Directory(root, write) || !Directory(directory, write)) {
			return !write && (::GetLastError() == ERROR_FILE_NOT_FOUND || ::GetLastError() == ERROR_PATH_NOT_FOUND);
		}
		if (!write) return FindDraft(directory, scope, result);
		if (!lease->lock.Valid() && !ReserveSlot(directory, *lease)) return false;
		if (lease->file.parent_path() != directory) return false;
		ProtectedBuffer encrypted;
		if (!Protect(scope, draft, encrypted) || !AtomicWrite(lease->file, encrypted.data, lease->exists)) return false;
		lease->exists = true;
		return true;
	}
};

// One worker for a bounded queue. The worker holds no UI references. If a
// profile volume stalls during shutdown, Windows owns the remaining callback
// and the previous published file survives an interrupted replacement.
struct Worker {
	std::mutex mutex;
	std::deque<std::shared_ptr<Job>> work;
	Handle idle{ ::CreateEventW(nullptr, TRUE, TRUE, nullptr) };
	bool running{};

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
					::SetEvent(worker.idle.value);
					return;
				}
				job = std::move(worker.work.front());
				worker.work.pop_front();
			}
			try {
				if (job->Run()) job->result.status = { 1 };
			} catch (...) { /* The failure result was prepared before dispatch. */ }
			job->done.store(true, std::memory_order_release);
		}
	}
};

} // namespace

struct RemoteRecovery::Impl {
	Path profile;
	std::shared_ptr<Worker> worker = std::make_shared<Worker>();
	struct Entry { std::shared_ptr<Job> job; Completion callback; };
	std::deque<Entry> pending;

	bool Submit(std::shared_ptr<Job> job, Completion callback)
	{
		if (pending.size() >= kQueueLimit) return false;
		job->profile = profile;
		job->result.status = { 0, L"recovery_failed", L"Encrypted remote document recovery is unavailable." };
		auto owner = std::make_unique<std::shared_ptr<Worker>>(worker);
		const std::lock_guard guard(worker->mutex);
		pending.push_back({ job, std::move(callback) });
		try { worker->work.push_back(job); }
		catch (...) { pending.pop_back(); return false; }
		if (worker->running) return true;
		if (!::TrySubmitThreadpoolCallback(Worker::Run, owner.get(), nullptr)) {
			worker->work.pop_back();
			pending.pop_back();
			return false;
		}
		(void)owner.release();
		worker->running = true;
		::ResetEvent(worker->idle.value);
		return true;
	}
};

RemoteRecovery::RemoteRecovery(Path profileDirectory) : m_impl(std::make_unique<Impl>())
{
	if (!profileDirectory.is_absolute() || profileDirectory.root_name().native().size() != 2
		|| !m_impl->worker->idle.Valid()) throw std::invalid_argument("profile");
	m_impl->profile = Path(LR"(\\?\)" + profileDirectory.lexically_normal().native());
}

RemoteRecovery::~RemoteRecovery()
{
	::WaitForSingleObject(m_impl->worker->idle.value, kShutdownMilliseconds);
}

bool RemoteRecovery::Busy() const noexcept { return !m_impl->pending.empty(); }

void RemoteRecovery::Poll()
{
	if (!Busy() || !m_impl->pending.front().job->done.load(std::memory_order_acquire)) return;
	auto entry = std::move(m_impl->pending.front());
	m_impl->pending.pop_front();
	if (entry.callback) entry.callback(std::move(entry.job->result));
}

bool RemoteRecovery::Write(const RemoteProjectIdentity& project, RecoveryLease& lease,
	RemoteDraft draft, Completion completion)
{
	if (!lease) lease = std::make_shared<RemoteRecoverySlot>();
	auto job = std::make_shared<Job>();
	job->action = Action::Write;
	job->project = project;
	job->draft = std::move(draft);
	job->lease = lease;
	return m_impl->Submit(std::move(job), std::move(completion));
}

bool RemoteRecovery::Remove(RecoveryLease lease, Completion completion)
{
	auto job = std::make_shared<Job>();
	job->action = Action::Remove;
	job->lease = std::move(lease);
	return m_impl->Submit(std::move(job), std::move(completion));
}

bool RemoteRecovery::Probe(const RemoteProjectIdentity& project, Completion completion)
{
	auto job = std::make_shared<Job>();
	job->action = Action::Probe;
	job->project = project;
	return m_impl->Submit(std::move(job), std::move(completion));
}

} // namespace remote
