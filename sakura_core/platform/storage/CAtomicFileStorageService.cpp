/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "CAtomicFileStorageService.h"
#include <sakura/storage/StorageAuthorityFactory.h>
#include <sakura/foundation/CallbackBoundary.h>
#include <sakura/security/CurrentUserSecurityAttributes.h>

#include <Windows.h>
#include <Aclapi.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <limits>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <utility>
#include <type_traits>

namespace platform::storage {
namespace {

constexpr std::array<std::uint8_t, 8> kMagic = { 'S', 'A', 'K', 'S', 'T', 'O', 'R', '1' };
constexpr std::uint32_t kFormatVersion = 1;
constexpr std::size_t kSnapshotFixedBytes = 20;
constexpr std::size_t kSnapshotEntryFixedBytes = 26;

std::string Error(std::string_view operation, DWORD value)
{
	return std::string(operation) + " failed (error " + std::to_string(value) + ")";
}

bool IsUtf8(std::string_view value) noexcept
{
	if (value.empty()) return true;
	if (value.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return false;
	return ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0) > 0;
}

bool IsBoundedString(std::string_view value, bool allowEmpty = true) noexcept
{
	return (allowEmpty || !value.empty()) && value.size() <= CAtomicFileStorageService::kMaximumStringBytes &&
		value.find('\0') == std::string_view::npos && IsUtf8(value);
}

bool IsSecretOwner(std::string_view owner) noexcept
{
	return owner == "secret" || owner == "secrets" || owner.starts_with("secret.") || owner.starts_with("secrets.");
}

template<typename T>
void Append(std::vector<std::uint8_t>& output, T value)
{
	static_assert(std::is_unsigned_v<T>);
	for (std::size_t i = 0; i < sizeof(T); ++i) output.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
}

template<typename T>
bool Read(std::span<const std::uint8_t> input, std::size_t& offset, T& value) noexcept
{
	static_assert(std::is_unsigned_v<T>);
	if (offset > input.size() || input.size() - offset < sizeof(T)) return false;
	value = 0;
	for (std::size_t i = 0; i < sizeof(T); ++i) value |= static_cast<T>(input[offset++]) << (i * 8);
	return true;
}

bool AppendString(std::vector<std::uint8_t>& output, std::string_view value)
{
	if (!IsBoundedString(value) || value.size() > std::numeric_limits<std::uint32_t>::max()) return false;
	Append<std::uint32_t>(output, static_cast<std::uint32_t>(value.size()));
	output.insert(output.end(), value.begin(), value.end());
	return output.size() <= CAtomicFileStorageService::kMaximumPersistedBytes;
}

bool ReadString(std::span<const std::uint8_t> input, std::size_t& offset, std::string& value)
{
	std::uint32_t length = 0;
	if (!Read(input, offset, length) || offset > input.size() || length > CAtomicFileStorageService::kMaximumStringBytes || length > input.size() - offset) return false;
	value.assign(reinterpret_cast<const char*>(input.data() + offset), length);
	offset += length;
	return IsBoundedString(value);
}

std::uint64_t Checksum(std::span<const std::uint8_t> input) noexcept
{
	std::uint64_t hash = 14695981039346656037ull;
	for (const auto value : input) {
		hash ^= value;
		hash *= 1099511628211ull;
	}
	return hash;
}

bool IsScope(std::uint8_t value) noexcept { return value <= static_cast<std::uint8_t>(EStorageScope::Workspace); }
bool IsTarget(std::uint8_t value) noexcept { return value <= static_cast<std::uint8_t>(EStorageTarget::Machine); }
bool IsStatus(std::uint8_t value) noexcept { return value <= static_cast<std::uint8_t>(EStorageMutationStatus::NotApplicable); }

bool AppendAddress(std::vector<std::uint8_t>& output, const StorageAddress& address)
{
	if (!address.IsValid() || IsSecretOwner(address.Owner())) return false;
	Append<std::uint8_t>(output, static_cast<std::uint8_t>(address.Scope()));
	return AppendString(output, address.ScopeId()) && AppendString(output, address.Owner()) && AppendString(output, address.Key());
}

bool ReadAddress(std::span<const std::uint8_t> input, std::size_t& offset, StorageAddress& address)
{
	std::uint8_t scope = 0;
	if (!Read(input, offset, scope) || !IsScope(scope)) return false;
	std::string scopeId, owner, key;
	if (!ReadString(input, offset, scopeId) || !ReadString(input, offset, owner) ||
		!ReadString(input, offset, key)) return false;
	StorageAddress decoded{ static_cast<EStorageScope>(scope), std::move(scopeId), std::move(owner), std::move(key) };
	if (!decoded.IsValid() || IsSecretOwner(decoded.Owner())) return false;
	address = std::move(decoded);
	return true;
}

bool AppendEntry(std::vector<std::uint8_t>& output, const StorageEntry& entry)
{
	if (!AppendAddress(output, entry.Address()) || !IsTarget(static_cast<std::uint8_t>(entry.Target()))) return false;
	Append<std::uint8_t>(output, static_cast<std::uint8_t>(entry.Target()));
	if (!AppendString(output, entry.Value())) return false;
	Append<std::uint64_t>(output, entry.Revision());
	return true;
}

bool ReadEntry(std::span<const std::uint8_t> input, std::size_t& offset, StorageEntry& entry)
{
	StorageAddress address;
	std::uint8_t target{};
	std::string value;
	std::uint64_t revision{};
	if (!ReadAddress(input, offset, address) || !Read(input, offset, target) || !IsTarget(target) ||
		!ReadString(input, offset, value) || !Read(input, offset, revision) || revision == 0) return false;
	entry = { std::move(address), static_cast<EStorageTarget>(target), std::move(value), revision };
	return true;
}

bool AppendMutation(std::vector<std::uint8_t>& output, const StorageMutation& mutation)
{
	if (!AppendAddress(output, mutation.Address()) || !IsTarget(static_cast<std::uint8_t>(mutation.Target()))) return false;
	Append<std::uint8_t>(output, static_cast<std::uint8_t>(mutation.Target()));
	Append<std::uint8_t>(output, mutation.Value() ? 1 : 0);
	return !mutation.Value() || AppendString(output, *mutation.Value());
}

bool ReadMutation(std::span<const std::uint8_t> input, std::size_t& offset, StorageMutation& mutation)
{
	std::uint8_t target = 0;
	std::uint8_t hasValue = 0;
	StorageAddress address;
	std::optional<std::string> value;
	if (!ReadAddress(input, offset, address) || !Read(input, offset, target) || !IsTarget(target) ||
		!Read(input, offset, hasValue) || hasValue > 1) return false;
	if (hasValue && !ReadString(input, offset, value.emplace())) return false;
	mutation = { std::move(address), static_cast<EStorageTarget>(target), std::move(value) };
	return true;
}

bool AppendBatch(std::vector<std::uint8_t>& output, const StorageChangeBatch& batch)
{
	if (batch.Generation() == 0 || batch.Revision() == 0 || batch.Changes().size() > CAtomicFileStorageService::kMaximumItems) return false;
	Append<std::uint64_t>(output, batch.Generation());
	Append<std::uint64_t>(output, batch.BaseRevision());
	Append<std::uint64_t>(output, batch.Revision());
	Append<std::uint32_t>(output, static_cast<std::uint32_t>(batch.Changes().size()));
	for (const auto& change : batch.Changes()) {
		if (!AppendAddress(output, change.Address()) || !IsTarget(static_cast<std::uint8_t>(change.Target()))) return false;
		Append<std::uint8_t>(output, static_cast<std::uint8_t>(change.Target()));
		Append<std::uint8_t>(output, change.Entry() ? 1 : 0);
		if (change.Entry() && !AppendEntry(output, *change.Entry())) return false;
	}
	return output.size() <= CAtomicFileStorageService::kMaximumPersistedBytes;
}

bool FitsControlWire(const StorageChangeBatch& batch)
{
	std::vector<std::uint8_t> encoded;
	return AppendBatch(encoded, batch) && encoded.size() <= kMaximumStorageMutationPayloadBytes;
}

bool ReadBatch(std::span<const std::uint8_t> input, std::size_t& offset, StorageChangeBatch& batch)
{
	std::uint64_t generation{}, baseRevision{}, revision{};
	std::uint32_t count = 0;
	if (!Read(input, offset, generation) || generation == 0 || !Read(input, offset, baseRevision) ||
		!Read(input, offset, revision) || revision == 0 || !Read(input, offset, count) ||
		baseRevision >= revision || count > CAtomicFileStorageService::kMaximumItems) return false;
	std::vector<StorageChange> changes;
	changes.reserve(count);
	for (std::uint32_t i = 0; i < count; ++i) {
		StorageAddress address;
		std::uint8_t target{}, hasEntry{};
		if (!ReadAddress(input, offset, address) || !Read(input, offset, target) || !IsTarget(target) ||
			!Read(input, offset, hasEntry) || hasEntry > 1) return false;
		const auto storageTarget = static_cast<EStorageTarget>(target);
		std::optional<StorageEntry> entry;
		if (hasEntry) {
			if (!ReadEntry(input, offset, entry.emplace())) return false;
			if (entry->Address() != address || entry->Target() != storageTarget) return false;
		}
		changes.emplace_back(std::move(address), storageTarget, std::move(entry));
	}
	batch = { generation, baseRevision, revision, std::move(changes) };
	return true;
}

bool InitializeCurrentUserSecurity(platform::security::CurrentUserSecurityAttributes& security, std::string& diagnostic)
{
	std::wstring wideDiagnostic;
	if (security.Initialize(wideDiagnostic)) return true;
	diagnostic = "Initialize current-user storage security failed";
	return false;
}

PACL CurrentUserDacl(platform::security::CurrentUserSecurityAttributes& security) noexcept
{
	SECURITY_ATTRIBUTES* const attributes = security.Attributes();
	BOOL present = FALSE;
	BOOL defaulted = FALSE;
	PACL dacl = nullptr;
	return attributes && attributes->lpSecurityDescriptor
		&& ::GetSecurityDescriptorDacl(attributes->lpSecurityDescriptor, &present, &dacl, &defaulted)
		&& present && dacl ? dacl : nullptr;
}

bool RestrictPathToCurrentUser(const std::filesystem::path& path, platform::security::CurrentUserSecurityAttributes& security,
	std::string& diagnostic)
{
	PACL dacl = CurrentUserDacl(security);
	if (!dacl) { diagnostic = "current-user storage DACL is unavailable"; return false; }
	const DWORD result = ::SetNamedSecurityInfoW(const_cast<wchar_t*>(path.c_str()), SE_FILE_OBJECT,
		DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, dacl, nullptr);
	if (result == ERROR_SUCCESS) return true;
	diagnostic = Error("Protect storage path DACL", result);
	return false;
}

bool RestrictHandleToCurrentUser(HANDLE handle, platform::security::CurrentUserSecurityAttributes& security,
	std::string& diagnostic)
{
	PACL dacl = CurrentUserDacl(security);
	if (!dacl) { diagnostic = "current-user storage DACL is unavailable"; return false; }
	const DWORD result = ::SetSecurityInfo(handle, SE_FILE_OBJECT,
		DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, dacl, nullptr);
	if (result == ERROR_SUCCESS) return true;
	diagnostic = Error("Protect storage handle DACL", result);
	return false;
}

struct CloseFile {
	void operator()(HANDLE handle) const noexcept { (void)::CloseHandle(handle); }
};
using NativeFile = std::unique_ptr<void, CloseFile>;

class Win32WriterLock final : public IAtomicFileStorageWriterLock {
public:
	explicit Win32WriterLock(NativeFile file) noexcept : m_file(std::move(file)) {}
	~Win32WriterLock() override
	{
		OVERLAPPED overlapped{};
		(void)::UnlockFileEx(m_file.get(), 0, MAXDWORD, MAXDWORD, &overlapped);
	}
private:
	NativeFile m_file;
};

// Own the path and handle as one replacement attempt. Even formatting an
// error can allocate, so every unwind must close before deleting the file.
class PendingReplacement final {
public:
	PendingReplacement(const std::filesystem::path& path, HANDLE file) noexcept
		: m_path(path), m_file(file) {}
	~PendingReplacement()
	{
		if (!m_committed) {
			m_file.reset();
			(void)::DeleteFileW(m_path.c_str());
		}
	}

	[[nodiscard]] bool Commit(const std::filesystem::path& destination) noexcept
	{
		m_file.reset();
		m_committed = ::MoveFileExW(m_path.c_str(), destination.c_str(),
			MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
		return m_committed;
	}

private:
	const std::filesystem::path& m_path;
	NativeFile m_file;
	bool m_committed{};
};

class Win32FileOperations final : public IAtomicFileStorageFileOperations {
public:
	bool PrepareDirectory(const std::filesystem::path& directory, std::string& diagnostic) override
	{
		platform::security::CurrentUserSecurityAttributes security;
		if (!InitializeCurrentUserSecurity(security, diagnostic)) return false;
		if (!::CreateDirectoryW(directory.c_str(), security.Attributes())) {
			const DWORD error = ::GetLastError();
			if (error != ERROR_ALREADY_EXISTS) { diagnostic = Error("Create storage directory", error); return false; }
			const DWORD attributes = ::GetFileAttributesW(directory.c_str());
			if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) { diagnostic = "storage root is not a directory"; return false; }
		}
		return RestrictPathToCurrentUser(directory, security, diagnostic);
	}

	AtomicFileStorageWriterLockResult AcquireWriterLock(const std::filesystem::path& path) override
	{
		platform::security::CurrentUserSecurityAttributes security;
		std::string diagnostic;
		if (!InitializeCurrentUserSecurity(security, diagnostic)) return { EAtomicFileStorageWriterLockStatus::IoError, nullptr, std::move(diagnostic) };
		HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | WRITE_DAC, FILE_SHARE_READ, security.Attributes(), OPEN_ALWAYS,
			FILE_ATTRIBUTE_NORMAL, nullptr);
		if (handle == INVALID_HANDLE_VALUE) {
			const DWORD error = ::GetLastError();
			return { error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION ? EAtomicFileStorageWriterLockStatus::Busy : EAtomicFileStorageWriterLockStatus::IoError,
				nullptr, Error("Open storage writer lock", error) };
		}
		NativeFile writer(handle);
		if (!RestrictHandleToCurrentUser(handle, security, diagnostic)) {
			return { EAtomicFileStorageWriterLockStatus::IoError, nullptr, std::move(diagnostic) };
		}
		OVERLAPPED overlapped{};
		if (!::LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &overlapped)) {
			const DWORD error = ::GetLastError();
			return { error == ERROR_LOCK_VIOLATION || error == ERROR_SHARING_VIOLATION ? EAtomicFileStorageWriterLockStatus::Busy : EAtomicFileStorageWriterLockStatus::IoError,
				nullptr, Error("Acquire storage writer lock", error) };
		}
		return { EAtomicFileStorageWriterLockStatus::Acquired, std::make_unique<Win32WriterLock>(std::move(writer)), {} };
	}

	bool ReadFile(const std::filesystem::path& path, std::vector<std::uint8_t>& bytes, bool& found, std::string& diagnostic) override
	{
		found = false;
		HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
			FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
		if (handle == INVALID_HANDLE_VALUE) {
			const DWORD error = ::GetLastError();
			if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return true;
			diagnostic = Error("Open storage state", error);
			return false;
		}
		NativeFile file(handle);
		LARGE_INTEGER size{};
		if (!::GetFileSizeEx(handle, &size)) { diagnostic = Error("Read storage state size", ::GetLastError()); return false; }
		if (size.QuadPart < 0 || size.QuadPart > static_cast<LONGLONG>(CAtomicFileStorageService::kMaximumPersistedBytes)) { diagnostic = "storage state exceeds maximum size"; return false; }
		bytes.resize(static_cast<std::size_t>(size.QuadPart));
		std::size_t offset = 0;
		while (offset < bytes.size()) {
			const DWORD wanted = static_cast<DWORD>((std::min)(bytes.size() - offset, static_cast<std::size_t>(1024 * 1024)));
			DWORD read = 0;
			if (!::ReadFile(handle, bytes.data() + offset, wanted, &read, nullptr) || read == 0) { diagnostic = Error("Read storage state", ::GetLastError()); return false; }
			offset += read;
		}
		found = true;
		return true;
	}

	bool WriteFileAtomically(const std::filesystem::path& path, std::span<const std::uint8_t> bytes, std::string& diagnostic) override
	{
		platform::security::CurrentUserSecurityAttributes security;
		if (!InitializeCurrentUserSecurity(security, diagnostic)) return false;
		std::array<std::uint8_t, 8> random{};
		if (::BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) { diagnostic = "Generate storage temporary filename failed"; return false; }
		static constexpr wchar_t hex[] = L"0123456789abcdef";
		std::wstring suffix;
		for (const auto value : random) { suffix.push_back(hex[value >> 4]); suffix.push_back(hex[value & 15]); }
		const auto temporary = path.parent_path() / (path.filename().wstring() + L"." + suffix + L".tmp");
		HANDLE handle = ::CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, security.Attributes(), CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (handle == INVALID_HANDLE_VALUE) { diagnostic = Error("Create storage temporary file", ::GetLastError()); return false; }
		PendingReplacement replacement(temporary, handle);
		std::size_t offset = 0;
		while (offset < bytes.size()) {
			const DWORD wanted = static_cast<DWORD>((std::min)(bytes.size() - offset, static_cast<std::size_t>(1024 * 1024)));
			DWORD count = 0;
			if (!::WriteFile(handle, bytes.data() + offset, wanted, &count, nullptr) || count == 0) { diagnostic = Error("Write storage temporary file", ::GetLastError()); return false; }
			offset += count;
		}
		if (!::FlushFileBuffers(handle)) { diagnostic = Error("Flush storage temporary file", ::GetLastError()); return false; }
		if (!replacement.Commit(path)) {
			diagnostic = Error("Commit storage state", ::GetLastError());
			return false;
		}
		return true;
	}
};

} // namespace

struct CAtomicFileStorageService::CompletedOperation { StorageMutationRequest request; StorageMutationResult result; };

class CAtomicFileStorageService::State final {
	friend class CAtomicFileStorageService;

	// A transaction serializes Open/Apply/Close through the I/O boundary.
	// Readers only pin the committed view, never the filesystem operations.
	std::mutex writer;
	std::shared_mutex view;
	std::unique_ptr<IAtomicFileStorageWriterLock> writerLock;
	bool persistedStateFound{};
	std::uint64_t revision{};
	std::map<StorageAddress, StorageEntry> entries;
	std::map<std::string, CompletedOperation> completed;
	std::deque<std::string> order;
};

std::shared_ptr<IAtomicFileStorageFileOperations> CreateWin32AtomicFileStorageFileOperations()
{
	return std::make_shared<Win32FileOperations>();
}

CAtomicFileStorageService::CAtomicFileStorageService(std::filesystem::path directory, std::uint64_t generation,
	std::size_t maxCompletedOperations, std::shared_ptr<IAtomicFileStorageFileOperations> fileOperations)
	: m_directory(std::move(directory))
	, m_generation(generation == 0 ? 1 : generation)
	, m_maxCompletedOperations((std::min)(kMaximumCompletedOperations, (std::max)(std::size_t{ 1 }, maxCompletedOperations)))
	, m_fileOperations(fileOperations ? std::move(fileOperations) : CreateWin32AtomicFileStorageFileOperations())
	, m_state(std::make_unique<State>())
{
}

std::shared_ptr<IStorageAuthority> CreateAtomicFileStorageAuthority(
	const std::filesystem::path& directory, std::uint64_t generation, std::size_t maxCompletedOperations)
{
	return std::make_shared<CAtomicFileStorageService>(directory, generation, maxCompletedOperations);
}

CAtomicFileStorageService::~CAtomicFileStorageService()
{
	Close();
	m_changes.Stop();
}

std::filesystem::path CAtomicFileStorageService::StatePath() const { return m_directory / L"storage-v1.bin"; }

AtomicFileStorageOpenResult CAtomicFileStorageService::Open()
{
	// Retain a candidate writer until the entire file validates. On every
	// failure, release it outside the service locks, including when an
	// injected filesystem operation throws after acquiring the writer.
	std::unique_ptr<IAtomicFileStorageWriterLock> candidate;
	std::lock_guard transaction(m_state->writer);
	if (m_state->writerLock) return { EAtomicFileStorageOpenStatus::AlreadyOpen, {}, m_state->persistedStateFound };
	return foundation::CallbackBoundary::Invoke([&]() -> AtomicFileStorageOpenResult {
		if (m_directory.empty() || !m_fileOperations) {
			return { EAtomicFileStorageOpenStatus::InvalidArgument, "storage directory and file operations are required" };
		}
		std::string diagnostic;
		if (!m_fileOperations->PrepareDirectory(m_directory, diagnostic)) {
			return { EAtomicFileStorageOpenStatus::IoError, std::move(diagnostic) };
		}
		auto writer = m_fileOperations->AcquireWriterLock(m_directory / L"storage-v1.lock");
		candidate = std::move(writer).TakeLock();
		if (writer.Status() != EAtomicFileStorageWriterLockStatus::Acquired || !candidate) {
			return { writer.Status() == EAtomicFileStorageWriterLockStatus::Busy
				? EAtomicFileStorageOpenStatus::WriterBusy : EAtomicFileStorageOpenStatus::IoError,
				std::move(writer).TakeDiagnostic() };
		}
		std::vector<std::uint8_t> bytes;
		bool found = false;
		if (!m_fileOperations->ReadFile(StatePath(), bytes, found, diagnostic)) {
			return { diagnostic == "storage state exceeds maximum size"
				? EAtomicFileStorageOpenStatus::CorruptData : EAtomicFileStorageOpenStatus::IoError,
				std::move(diagnostic) };
		}
		if (found) {
			auto decoded = Decode(bytes);
			if (!decoded.Succeeded()) return { decoded.Status(), decoded.Diagnostic(), true };
		}
		std::unique_lock publish(m_state->view);
		m_state->persistedStateFound = found;
		m_state->writerLock = std::move(candidate);
		return { EAtomicFileStorageOpenStatus::Opened, {}, found };
	}, []() noexcept { return AtomicFileStorageOpenResult{ EAtomicFileStorageOpenStatus::IoError, {} }; });
}

void CAtomicFileStorageService::Close() noexcept
{
	std::unique_ptr<IAtomicFileStorageWriterLock> retired;
	std::lock_guard transaction(m_state->writer);
	{
		std::unique_lock publish(m_state->view);
		retired = std::move(m_state->writerLock);
		m_state->persistedStateFound = false;
		m_state->revision = 0;
		m_state->entries.clear();
	}
	m_state->completed.clear();
	m_state->order.clear();
	// The retired writer may reenter IsOpen or Snapshot during destruction.
}

bool CAtomicFileStorageService::IsOpen() const noexcept
{
	std::shared_lock lock(m_state->view);
	return static_cast<bool>(m_state->writerLock);
}

StorageMutationResult CAtomicFileStorageService::ValidateRequest(const StorageMutationRequest& request) const
{
	if (request.OperationId().empty() || request.OperationId().size() > 256 || !IsBoundedString(request.OperationId(), false)) return { EStorageMutationStatus::Failed, m_state->revision, false, "storage operationId is invalid" };
	if (request.Mutations().empty() || request.Mutations().size() > kMaximumItems) return { request.Mutations().empty() ? EStorageMutationStatus::NotApplicable : EStorageMutationStatus::Failed, m_state->revision, false, "storage mutation batch has invalid item count" };
	std::set<StorageAddress> addresses;
	std::size_t requestBytes = sizeof(std::uint32_t) + request.OperationId().size() + sizeof(std::uint8_t)
		+ (request.ExpectedRevision() ? sizeof(std::uint64_t) : 0) + sizeof(std::uint32_t);
	for (const auto& mutation : request.Mutations()) {
		if (!mutation.Address().IsValid() || IsSecretOwner(mutation.Address().Owner()) || !IsBoundedString(mutation.Address().ScopeId()) ||
			!IsBoundedString(mutation.Address().Owner(), false) || !IsBoundedString(mutation.Address().Key(), false) ||
			!IsTarget(static_cast<std::uint8_t>(mutation.Target())) || (mutation.Value() && !IsBoundedString(*mutation.Value()))) return { EStorageMutationStatus::Failed, m_state->revision, false, "storage address, target, or value is invalid" };
		if (!addresses.emplace(mutation.Address()).second) return { EStorageMutationStatus::Failed, m_state->revision, false, "storage batch contains a duplicate address" };
		requestBytes += 15 + mutation.Address().PartBytes()
			+ (mutation.Value() ? sizeof(std::uint32_t) + mutation.Value()->size() : 0);
	}
	if (requestBytes > kMaximumStorageMutationPayloadBytes) return { EStorageMutationStatus::Failed, m_state->revision, false, "storage mutation exceeds control IPC limit" };
	return { EStorageMutationStatus::Succeeded, m_state->revision };
}

bool CAtomicFileStorageService::AppendCompletedOperation(std::vector<std::uint8_t>& output,
	const CompletedOperation& operation)
{
	if (!AppendString(output, operation.request.OperationId())) return false;
	Append<std::uint8_t>(output, operation.request.ExpectedRevision() ? 1 : 0);
	if (operation.request.ExpectedRevision()) Append<std::uint64_t>(output, *operation.request.ExpectedRevision());
	if (operation.request.Mutations().size() > kMaximumItems) return false;
	Append<std::uint32_t>(output, static_cast<std::uint32_t>(operation.request.Mutations().size()));
	// Mutations must reach the wire in request order.
	bool encoded = true;
	std::ranges::for_each(operation.request.Mutations(), [&](const auto& mutation) {
		if (encoded) encoded = AppendMutation(output, mutation);
	});
	if (!encoded) return false;
	const auto& result = operation.result;
	if (!IsStatus(static_cast<std::uint8_t>(result.Status())) || !AppendString(output, result.Diagnostic())) return false;
	Append<std::uint8_t>(output, static_cast<std::uint8_t>(result.Status()));
	Append<std::uint64_t>(output, result.Revision());
	Append<std::uint8_t>(output, result.ChangeBatch() ? 1 : 0);
	return !result.ChangeBatch() || AppendBatch(output, *result.ChangeBatch());
}

bool CAtomicFileStorageService::RememberCompleted(std::map<std::string, CompletedOperation>& completed,
	std::deque<std::string>& order, const StorageMutationRequest& request, const StorageMutationResult& result,
	std::string& diagnostic) const
{
	if (request.OperationId().empty() || completed.contains(request.OperationId())) return true;
	completed.emplace(request.OperationId(), CompletedOperation{ request, result });
	order.emplace_back(request.OperationId());

	std::map<std::string, std::size_t> encodedSizes;
	std::size_t encodedBytes = 0;
	for (const auto& operationId : order) {
		const auto found = completed.find(operationId);
		if (found == completed.end()) {
			diagnostic = "storage completed-operation order is corrupt";
			return false;
		}
		std::vector<std::uint8_t> encoded;
		if (!AppendCompletedOperation(encoded, found->second) || encoded.size() > kMaximumCompletedPayloadBytes
			|| encodedBytes > (std::numeric_limits<std::size_t>::max)() - encoded.size()) {
			diagnostic = "storage completed operation exceeds the durable replay budget";
			return false;
		}
		encodedBytes += encoded.size();
		encodedSizes.emplace(operationId, encoded.size());
	}
	while (order.size() > m_maxCompletedOperations || encodedBytes > kMaximumCompletedPayloadBytes) {
		const auto oldest = order.front();
		const auto size = encodedSizes.find(oldest);
		if (size == encodedSizes.end() || size->second > encodedBytes) {
			diagnostic = "storage completed-operation accounting is corrupt";
			return false;
		}
		encodedBytes -= size->second;
		encodedSizes.erase(size);
		completed.erase(oldest);
		order.pop_front();
	}
	if (!completed.contains(request.OperationId())) {
		diagnostic = "storage operation cannot fit the durable replay budget";
		return false;
	}
	return true;
}

bool CAtomicFileStorageService::PersistCandidate(const std::map<StorageAddress, StorageEntry>& entries,
	const std::map<std::string, CompletedOperation>& completed, const std::deque<std::string>& completedOrder,
	std::uint64_t revision, std::string& diagnostic) const
{
	if (entries.size() > kMaximumItems || completed.size() != completedOrder.size()) { diagnostic = "storage candidate exceeds durable limits"; return false; }
	std::vector<std::uint8_t> payload;
	payload.reserve(1024);
	std::size_t snapshotBytes = kSnapshotFixedBytes;
	for (const auto& [address, entry] : entries) {
		(void)address;
		snapshotBytes += kSnapshotEntryFixedBytes + entry.Address().PartBytes() + entry.Value().size();
		if (snapshotBytes > kMaximumStorageSnapshotPayloadBytes || !AppendEntry(payload, entry)) { diagnostic = "storage state exceeds control IPC snapshot limit"; return false; }
	}
	for (const auto& operationId : completedOrder) {
		const auto found = completed.find(operationId);
		if (found == completed.end()) { diagnostic = "storage completed-operation order is corrupt"; return false; }
		if (!AppendCompletedOperation(payload, found->second)) {
			diagnostic = "cannot encode storage completed operation";
			return false;
		}
	}
	if (payload.size() > kMaximumPersistedBytes - 64) { diagnostic = "storage state exceeds durable size limit"; return false; }
	std::vector<std::uint8_t> checksumInput;
	Append<std::uint32_t>(checksumInput, kFormatVersion);
	Append<std::uint64_t>(checksumInput, m_generation);
	Append<std::uint64_t>(checksumInput, revision);
	Append<std::uint32_t>(checksumInput, static_cast<std::uint32_t>(entries.size()));
	Append<std::uint32_t>(checksumInput, static_cast<std::uint32_t>(completedOrder.size()));
	Append<std::uint32_t>(checksumInput, static_cast<std::uint32_t>(payload.size()));
	checksumInput.insert(checksumInput.end(), payload.begin(), payload.end());
	std::vector<std::uint8_t> bytes(kMagic.begin(), kMagic.end());
	bytes.insert(bytes.end(), checksumInput.begin(), checksumInput.begin() + 32);
	Append<std::uint64_t>(bytes, Checksum(checksumInput));
	bytes.insert(bytes.end(), payload.begin(), payload.end());
	return m_fileOperations->WriteFileAtomically(StatePath(), bytes, diagnostic);
}

AtomicFileStorageOpenResult CAtomicFileStorageService::Decode(std::span<const std::uint8_t> bytes)
{
	if (bytes.size() < 48 || bytes.size() > kMaximumPersistedBytes || !std::equal(kMagic.begin(), kMagic.end(), bytes.begin())) return { EAtomicFileStorageOpenStatus::CorruptData, "storage header is invalid" };
	std::size_t offset = kMagic.size();
	std::uint32_t version = 0, entryCount = 0, completedCount = 0, payloadLength = 0;
	std::uint64_t storedGeneration = 0, revision = 0, checksum = 0;
	if (!Read(bytes, offset, version) || !Read(bytes, offset, storedGeneration) || !Read(bytes, offset, revision) ||
		!Read(bytes, offset, entryCount) || !Read(bytes, offset, completedCount) || !Read(bytes, offset, payloadLength) || !Read(bytes, offset, checksum)) return { EAtomicFileStorageOpenStatus::CorruptData, "storage header is truncated" };
	if (version != kFormatVersion) return { EAtomicFileStorageOpenStatus::UnsupportedFormat, "storage format version is unsupported" };
	if (storedGeneration == 0 || entryCount > kMaximumItems
		|| completedCount > m_maxCompletedOperations || payloadLength != bytes.size() - offset) {
		return { EAtomicFileStorageOpenStatus::CorruptData, "storage header has invalid bounds" };
	}
	std::vector<std::uint8_t> checksumInput;
	checksumInput.insert(checksumInput.end(), bytes.begin() + kMagic.size(), bytes.begin() + kMagic.size() + 32);
	checksumInput.insert(checksumInput.end(), bytes.begin() + offset, bytes.end());
	if (Checksum(checksumInput) != checksum) return { EAtomicFileStorageOpenStatus::CorruptData, "storage checksum mismatch" };
	if (storedGeneration > m_generation) {
		return { EAtomicFileStorageOpenStatus::GenerationRollback,
			"profile authority generation is behind durable storage" };
	}
	std::map<StorageAddress, StorageEntry> entries;
	for (std::uint32_t i = 0; i < entryCount; ++i) { StorageEntry entry; if (!ReadEntry(bytes, offset, entry) || entry.Revision() > revision || !entries.emplace(entry.Address(), std::move(entry)).second) return { EAtomicFileStorageOpenStatus::CorruptData, "storage entry is invalid" }; }
	std::map<std::string, CompletedOperation> completed;
	std::deque<std::string> completedOrder;
	for (std::uint32_t i = 0; i < completedCount; ++i) {
		std::string operationId;
		std::uint8_t hasExpected{}, status{}, hasBatch{};
		std::uint32_t mutationCount{};
		if (!ReadString(bytes, offset, operationId) || operationId.empty() ||
			operationId.size() > kMaximumStorageOperationIdBytes || !Read(bytes, offset, hasExpected) || hasExpected > 1) {
			return { EAtomicFileStorageOpenStatus::CorruptData, "storage operation is invalid" };
		}
		std::optional<std::uint64_t> expected;
		if (hasExpected && !Read(bytes, offset, expected.emplace())) {
			return { EAtomicFileStorageOpenStatus::CorruptData, "storage operation is truncated" };
		}
		if (!Read(bytes, offset, mutationCount) || mutationCount > kMaximumItems) {
			return { EAtomicFileStorageOpenStatus::CorruptData, "storage operation mutation count is invalid" };
		}
		std::vector<StorageMutation> mutations;
		mutations.reserve(mutationCount);
		for (std::uint32_t index = 0; index < mutationCount; ++index) {
			if (!ReadMutation(bytes, offset, mutations.emplace_back())) {
				return { EAtomicFileStorageOpenStatus::CorruptData, "storage operation mutation is invalid" };
			}
		}
		StorageMutationRequest request{ std::move(operationId), expected, std::move(mutations) };
		if (ValidateRequest(request).Status() == EStorageMutationStatus::Failed) {
			return { EAtomicFileStorageOpenStatus::CorruptData, "storage completed request violates storage limits" };
		}
		std::string diagnostic;
		std::uint64_t receiptRevision{};
		std::optional<StorageChangeBatch> receiptBatch;
		if (!ReadString(bytes, offset, diagnostic) || !Read(bytes, offset, status) || !IsStatus(status)
			|| !Read(bytes, offset, receiptRevision) || receiptRevision > revision
			|| !Read(bytes, offset, hasBatch) || hasBatch > 1
			|| (hasBatch != (status == static_cast<std::uint8_t>(EStorageMutationStatus::Succeeded)))) {
			return { EAtomicFileStorageOpenStatus::CorruptData, "storage operation result is invalid" };
		}
		if (hasBatch) {
			StorageChangeBatch batch;
			if (!ReadBatch(bytes, offset, batch) || !FitsControlWire(batch) || batch.Generation() != storedGeneration
				|| batch.Revision() != receiptRevision || batch.BaseRevision() == std::numeric_limits<std::uint64_t>::max()
				|| batch.BaseRevision() + 1 != batch.Revision() || batch.Changes().empty()) {
				return { EAtomicFileStorageOpenStatus::CorruptData, "storage operation change batch is invalid" };
			}
			std::set<StorageAddress> changedAddresses;
			if (std::ranges::any_of(batch.Changes(), [&](const auto& change) {
				return !changedAddresses.emplace(change.Address()).second
					|| (change.Entry() && change.Entry()->Revision() != batch.Revision());
			})) {
				return { EAtomicFileStorageOpenStatus::CorruptData, "storage operation change batch is invalid" };
			}
			// Replayed operations must describe the currently authoritative service generation.
			receiptBatch = std::move(batch).ForGeneration(m_generation);
		}
		completedOrder.emplace_back(request.OperationId());
		CompletedOperation operation{ std::move(request), { static_cast<EStorageMutationStatus>(status),
			receiptRevision, false, std::move(diagnostic), std::move(receiptBatch) } };
		if (!completed.emplace(completedOrder.back(), std::move(operation)).second) {
			return { EAtomicFileStorageOpenStatus::CorruptData, "storage operation ID is duplicated" };
		}
	}
	if (offset != bytes.size()) return { EAtomicFileStorageOpenStatus::CorruptData, "storage payload has trailing data" };
	// Readers still see the closed authority until Open publishes its
	// writer lock. All allocations and document validation have completed.
	std::unique_lock publish(m_state->view);
	m_state->revision = revision;
	m_state->entries.swap(entries);
	m_state->completed.swap(completed);
	m_state->order.swap(completedOrder);
	return { EAtomicFileStorageOpenStatus::Opened, {} };
}

StorageMutationResult CAtomicFileStorageService::Apply(const StorageMutationRequest& request)
{
	bool startDrain{};
	std::unique_lock transaction(m_state->writer);
	auto result = foundation::CallbackBoundary::Invoke([&] { return ApplyLocked(request, startDrain); },
		[this]() noexcept { return StorageMutationResult{ EStorageMutationStatus::Failed, m_state->revision }; });
	transaction.unlock();
	if (startDrain) m_changes.Drain();
	return result;
}

StorageMutationResult CAtomicFileStorageService::ApplyLocked(const StorageMutationRequest& request, bool& startDrain)
{
	if (!m_state->writerLock) return { EStorageMutationStatus::Failed, m_state->revision, false, "durable storage is not open" };
	if (const auto completed = m_state->completed.find(request.OperationId()); completed != m_state->completed.end()) {
		if (!(completed->second.request == request)) return { EStorageMutationStatus::Failed, m_state->revision, false, "storage operationId was reused with a different request" };
		return completed->second.result.Replay();
	}
	auto validation = ValidateRequest(request);
	if (validation.Status() != EStorageMutationStatus::Succeeded) {
		if (validation.Status() == EStorageMutationStatus::NotApplicable) {
			auto completed = m_state->completed;
			auto order = m_state->order;
			std::string diagnostic;
			if (!RememberCompleted(completed, order, request, validation, diagnostic)) {
				return { EStorageMutationStatus::Failed, m_state->revision, false, std::move(diagnostic) };
			}
			if (!PersistCandidate(m_state->entries, completed, order, m_state->revision, diagnostic)) return { EStorageMutationStatus::Failed, m_state->revision, false, std::move(diagnostic) };
			m_state->completed.swap(completed);
			m_state->order.swap(order);
		}
		return validation;
	}
	if (request.ExpectedRevision() && *request.ExpectedRevision() != m_state->revision) {
		StorageMutationResult conflict{ EStorageMutationStatus::Conflict, m_state->revision, false, "storage revision conflict" };
		auto completed = m_state->completed; auto order = m_state->order;
		std::string diagnostic;
		if (!RememberCompleted(completed, order, request, conflict, diagnostic)) return { EStorageMutationStatus::Failed, m_state->revision, false, std::move(diagnostic) };
		if (!PersistCandidate(m_state->entries, completed, order, m_state->revision, diagnostic)) return { EStorageMutationStatus::Failed, m_state->revision, false, std::move(diagnostic) };
		m_state->completed.swap(completed); m_state->order.swap(order);
		return conflict;
	}
	// A no-op at the last revision still returns NotApplicable. A genuine
	// change must pass the exhaustion check below before publication.
	const auto nextRevision = m_state->revision == std::numeric_limits<std::uint64_t>::max()
		? m_state->revision : m_state->revision + 1;
	std::vector<StorageChange> changes;
	changes.reserve(request.Mutations().size());
	for (const auto& mutation : request.Mutations()) {
		const auto existing = m_state->entries.find(mutation.Address());
		auto change = mutation.ChangeFrom(existing == m_state->entries.end() ? nullptr : &existing->second, nextRevision);
		if (change) changes.emplace_back(std::move(*change));
	}
	if (changes.empty()) {
		StorageMutationResult noChange{ EStorageMutationStatus::NotApplicable, m_state->revision, false, "storage mutation does not change state" };
		auto completed = m_state->completed; auto order = m_state->order;
		std::string diagnostic;
		if (!RememberCompleted(completed, order, request, noChange, diagnostic)) return { EStorageMutationStatus::Failed, m_state->revision, false, std::move(diagnostic) };
		if (!PersistCandidate(m_state->entries, completed, order, m_state->revision, diagnostic)) return { EStorageMutationStatus::Failed, m_state->revision, false, std::move(diagnostic) };
		m_state->completed.swap(completed); m_state->order.swap(order);
		return noChange;
	}
	if (m_state->revision == std::numeric_limits<std::uint64_t>::max()) {
		StorageMutationResult exhausted{ EStorageMutationStatus::Failed, m_state->revision, false,
			"storage revision cannot advance without losing monotonicity" };
		auto completed = m_state->completed;
		auto order = m_state->order;
		std::string diagnostic;
		if (!RememberCompleted(completed, order, request, exhausted, diagnostic)) return { EStorageMutationStatus::Failed, m_state->revision, false, std::move(diagnostic) };
		if (!PersistCandidate(m_state->entries, completed, order, m_state->revision, diagnostic)) return { EStorageMutationStatus::Failed, m_state->revision, false, std::move(diagnostic) };
		m_state->completed.swap(completed);
		m_state->order.swap(order);
		return exhausted;
	}
	auto entries = m_state->entries;
	for (const auto& change : changes) {
		if (!change.Entry()) entries.erase(change.Address());
		else entries.insert_or_assign(change.Address(), *change.Entry());
	}
	StorageChangeBatch batch{ m_generation, m_state->revision, nextRevision, std::move(changes) };
	if (!FitsControlWire(batch)) return { EStorageMutationStatus::Failed, m_state->revision, false, "storage change batch exceeds control IPC limit" };
	StorageMutationResult success{ EStorageMutationStatus::Succeeded, nextRevision, false, {}, std::move(batch) };
	auto completed = m_state->completed;
	auto order = m_state->order;
	std::string diagnostic;
	if (!RememberCompleted(completed, order, request, success, diagnostic)) {
		return { EStorageMutationStatus::Failed, m_state->revision, false, std::move(diagnostic) };
	}
	ChangePublisher::Pending pending(*success.ChangeBatch());
	if (!PersistCandidate(entries, completed, order, nextRevision, diagnostic)) {
		return { EStorageMutationStatus::Failed, m_state->revision, false, std::move(diagnostic) };
	}
	// The durable replacement has succeeded. Install the view, ledger and
	// notification using only preallocated containers.
	{
		std::unique_lock publish(m_state->view);
		m_state->entries.swap(entries);
		m_state->revision = nextRevision;
	}
	m_state->completed.swap(completed);
	m_state->order.swap(order);
	startDrain = m_changes.Enqueue(std::move(pending));
	return success;
}

StorageSnapshot CAtomicFileStorageService::Snapshot() const
{
	std::shared_lock lock(m_state->view);
	if (!m_state->writerLock) return { m_generation, 0 };
	std::vector<StorageEntry> entries;
	entries.reserve(m_state->entries.size());
	for (const auto& [address, entry] : m_state->entries) {
		(void)address;
		entries.push_back(entry);
	}
	return { m_generation, m_state->revision, std::move(entries) };
}

std::optional<StorageEntry> CAtomicFileStorageService::Find(const StorageAddress& address) const
{
	std::shared_lock lock(m_state->view);
	if (!m_state->writerLock) return std::nullopt;
	const auto found = m_state->entries.find(address);
	return found == m_state->entries.end() ? std::nullopt : std::optional<StorageEntry>{ found->second };
}

StorageChangeWatch CAtomicFileStorageService::WatchChanges(StorageChangeCallback callback)
{
	return m_changes.Watch(std::move(callback));
}

} // namespace platform::storage
