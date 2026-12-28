/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "CWin32FileSystemProvider.h"

#include <Windows.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cwchar>
#include <deque>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

namespace platform::filesystem {
namespace {

constexpr std::size_t kWatchQueueCapacity = 256;
constexpr DWORD kWatchBufferBytes = 16 * 1024;
constexpr unsigned int kTemporaryCreateAttempts = 32;

// Win32 has no compare-version-and-rename primitive for arbitrary cooperating
// and non-cooperating processes.  This mutex closes the race among Sakura
// writers in this process; the path is revalidated immediately before the
// atomic publish for optimistic conflict detection against external writers.
std::mutex g_conditionalReplaceMutex;
std::atomic_uint64_t g_temporarySequence{ 0 };

class CFindHandleGuard final {
public:
	explicit CFindHandleGuard(HANDLE handle) noexcept : m_handle(handle) {}
	~CFindHandleGuard()
	{
		if (m_handle != INVALID_HANDLE_VALUE) (void)::FindClose(m_handle);
	}
	[[nodiscard]] HANDLE Get() const noexcept { return m_handle; }

	CFindHandleGuard(const CFindHandleGuard&) = delete;
	CFindHandleGuard& operator=(const CFindHandleGuard&) = delete;

private:
	HANDLE m_handle = INVALID_HANDLE_VALUE;
};

class CKernelHandleGuard final {
public:
	explicit CKernelHandleGuard(HANDLE handle) noexcept : m_handle(handle) {}
	~CKernelHandleGuard()
	{
		if (m_handle != INVALID_HANDLE_VALUE && m_handle != nullptr) (void)::CloseHandle(m_handle);
	}
	[[nodiscard]] HANDLE Get() const noexcept { return m_handle; }
	void Release() noexcept { m_handle = INVALID_HANDLE_VALUE; }

	CKernelHandleGuard(const CKernelHandleGuard&) = delete;
	CKernelHandleGuard& operator=(const CKernelHandleGuard&) = delete;

private:
	HANDLE m_handle = INVALID_HANDLE_VALUE;
};

[[nodiscard]] bool HasPrefixCaseInsensitive(std::wstring_view value, std::wstring_view prefix) noexcept
{
	return value.size() >= prefix.size() && _wcsnicmp(value.data(), prefix.data(), prefix.size()) == 0;
}

[[nodiscard]] bool IsDevicePath(std::wstring_view path) noexcept
{
	return HasPrefixCaseInsensitive(path, L"\\\\.\\") || HasPrefixCaseInsensitive(path, L"\\\\?\\");
}

[[nodiscard]] bool IsAbsoluteDrivePath(std::wstring_view path) noexcept
{
	const bool driveLetter = path.size() >= 1 && ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'));
	return path.size() >= 3 && driveLetter && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

[[nodiscard]] std::wstring ToExtendedPath(std::wstring path)
{
	// The prefix is added only after URI validation.  It is an implementation
	// detail for long Win32 paths, not a device path accepted from a caller.
	if (path.size() < MAX_PATH || IsDevicePath(path)) return path;
	if (HasPrefixCaseInsensitive(path, L"\\\\")) {
		return L"\\\\?\\UNC\\" + path.substr(2);
	}
	return L"\\\\?\\" + path;
}

[[nodiscard]] FileResult<std::wstring> ToLocalPath(const platform::uri::Uri& resource)
{
	if (resource.Scheme() != L"file" || resource.Query().has_value() || resource.Fragment().has_value()) {
		return FileResult<std::wstring>::Failure(EFileResultStatus::InvalidUri, L"a local provider accepts only plain file: URIs");
	}
	auto path = resource.ToWindowsPath();
	if (!path || IsDevicePath(*path.Value())) {
		return FileResult<std::wstring>::Failure(EFileResultStatus::InvalidUri, L"the URI is not a local Windows file path");
	}
	// Uri::ToWindowsPath deliberately performs no filesystem normalization.  Do
	// not let a syntactically valid file:///C: URI become drive-relative Win32
	// I/O through this provider.
	if (!HasPrefixCaseInsensitive(*path.Value(), L"\\\\") && !IsAbsoluteDrivePath(*path.Value())) {
		return FileResult<std::wstring>::Failure(EFileResultStatus::InvalidUri, L"the file URI does not contain an absolute Windows path");
	}
	return FileResult<std::wstring>::Success(std::move(path).TakeValue());
}

[[nodiscard]] EFileResultStatus MapWin32Error(DWORD error) noexcept
{
	switch (error) {
	case ERROR_FILE_NOT_FOUND:
	case ERROR_PATH_NOT_FOUND:
	case ERROR_INVALID_DRIVE:
	case ERROR_BAD_NETPATH:
	case ERROR_BAD_NET_NAME:
		return EFileResultStatus::NotFound;
	case ERROR_DIRECTORY:
		return EFileResultStatus::NotDirectory;
	case ERROR_ACCESS_DENIED:
	case ERROR_NETWORK_ACCESS_DENIED:
	case ERROR_SHARING_VIOLATION:
		return EFileResultStatus::PermissionDenied;
	case ERROR_OPERATION_ABORTED:
		return EFileResultStatus::Cancelled;
	case ERROR_INVALID_NAME:
	case ERROR_BAD_PATHNAME:
		return EFileResultStatus::InvalidUri;
	case ERROR_FILE_EXISTS:
	case ERROR_ALREADY_EXISTS:
		return EFileResultStatus::AlreadyExists;
	default:
		return EFileResultStatus::Failed;
	}
}

template <class TValue>
[[nodiscard]] FileResult<TValue> FailureFromLastError(std::wstring_view operation)
{
	const DWORD error = ::GetLastError();
	return FileResult<TValue>::Failure(MapWin32Error(error), std::wstring(operation) + L" failed (Win32 error " + std::to_wstring(error) + L")");
}

[[nodiscard]] std::uint64_t FileTimeValue(const FILETIME& value) noexcept
{
	return (static_cast<std::uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}

void AppendLittleEndian(
	std::array<std::uint8_t, FileVersionToken::kMaximumBytes>& bytes,
	std::size_t& offset,
	std::uint64_t value,
	std::size_t width) noexcept
{
	for (std::size_t index = 0; index < width; ++index) {
		bytes[offset++] = static_cast<std::uint8_t>(value & 0xffu);
		value >>= 8;
	}
}

struct Win32HandleSnapshot {
	const FileVersionToken version;
	const std::uint64_t size = 0;
	const DWORD attributes = 0;
};

//! Obtain native identity and metadata from the same open handle.
[[nodiscard]] FileResult<Win32HandleSnapshot> SnapshotHandle(HANDLE handle)
{
	BY_HANDLE_FILE_INFORMATION information{};
	if (!::GetFileInformationByHandle(handle, &information)) {
		return FailureFromLastError<Win32HandleSnapshot>(L"GetFileInformationByHandle");
	}

	FILE_ID_INFO fileId{};
	const bool hasExtendedFileId = ::GetFileInformationByHandleEx(
		handle, FileIdInfo, &fileId, sizeof(fileId)) != FALSE;
	FILE_BASIC_INFO basic{};
	const bool hasBasicInformation = ::GetFileInformationByHandleEx(
		handle, FileBasicInfo, &basic, sizeof(basic)) != FALSE;

	std::array<std::uint8_t, FileVersionToken::kMaximumBytes> opaque{};
	std::size_t offset = 0;
	opaque[offset++] = 1; // Win32 token schema.
	opaque[offset++] = static_cast<std::uint8_t>(
		(hasExtendedFileId ? 1u : 0u) | (hasBasicInformation ? 2u : 0u));

	AppendLittleEndian(
		opaque, offset,
		hasExtendedFileId ? fileId.VolumeSerialNumber : information.dwVolumeSerialNumber,
		sizeof(std::uint64_t));
	if (hasExtendedFileId) {
		for (const auto value : fileId.FileId.Identifier) opaque[offset++] = value;
	} else {
		AppendLittleEndian(
			opaque, offset,
			(static_cast<std::uint64_t>(information.nFileIndexHigh) << 32)
				| information.nFileIndexLow,
			sizeof(std::uint64_t));
		AppendLittleEndian(opaque, offset, 0, sizeof(std::uint64_t));
	}

	const std::uint64_t size =
		(static_cast<std::uint64_t>(information.nFileSizeHigh) << 32)
		| information.nFileSizeLow;
	AppendLittleEndian(opaque, offset, size, sizeof(std::uint64_t));
	AppendLittleEndian(
		opaque, offset,
		hasBasicInformation
			? static_cast<std::uint64_t>(basic.LastWriteTime.QuadPart)
			: FileTimeValue(information.ftLastWriteTime),
		sizeof(std::uint64_t));
	AppendLittleEndian(
		opaque, offset,
		hasBasicInformation
			? static_cast<std::uint64_t>(basic.ChangeTime.QuadPart)
			: 0,
		sizeof(std::uint64_t));
	AppendLittleEndian(opaque, offset, information.dwFileAttributes, sizeof(std::uint32_t));

	auto token = FileVersionToken::FromOpaqueBytes(
		std::span<const std::uint8_t>(opaque.data(), offset));
	if (!token) {
		return FileResult<Win32HandleSnapshot>::Failure(
			EFileResultStatus::Failed, L"native file version exceeded the bounded token representation");
	}
	return FileResult<Win32HandleSnapshot>::Success({
		.version = std::move(*token),
		.size = size,
		.attributes = information.dwFileAttributes,
	});
}

[[nodiscard]] FileResult<Win32HandleSnapshot> SnapshotPath(
	const std::wstring& extendedPath)
{
	HANDLE handle = ::CreateFileW(
		extendedPath.c_str(),
		FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr);
	if (handle == INVALID_HANDLE_VALUE) {
		return FailureFromLastError<Win32HandleSnapshot>(L"CreateFileW for file version");
	}
	CKernelHandleGuard guard(handle);
	return SnapshotHandle(handle);
}

[[nodiscard]] FileConditionalReplaceResult ReplaceFailure(
	std::wstring_view operation,
	DWORD error)
{
	const std::wstring diagnostic =
		std::wstring(operation) + L" failed (Win32 error " + std::to_wstring(error) + L")";
	switch (error) {
	case ERROR_INVALID_FUNCTION:
	case ERROR_NOT_SUPPORTED:
	case ERROR_CALL_NOT_IMPLEMENTED:
		return FileConditionalReplaceResult::Unsupported(diagnostic);
	default:
		return FileConditionalReplaceResult::Failure(diagnostic);
	}
}

[[nodiscard]] FileResult<void> WriteAll(HANDLE handle, const FileBytes& bytes)
{
	std::size_t offset = 0;
	while (offset < bytes.size()) {
		const auto remaining = bytes.size() - offset;
		const DWORD request = static_cast<DWORD>(
			(std::min)(remaining, static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
		DWORD written = 0;
		if (!::WriteFile(handle, bytes.data() + offset, request, &written, nullptr)) {
			return FailureFromLastError<void>(L"WriteFile for conditional replace");
		}
		if (written == 0 || written > request) {
			return FileResult<void>::Failure(
				EFileResultStatus::Failed, L"WriteFile returned a short write");
		}
		offset += written;
	}
	return FileResult<void>::Success();
}

class CTemporaryFileGuard final {
public:
	CTemporaryFileGuard(HANDLE handle, std::wstring path)
		: m_handle(handle)
		, m_path(std::move(path))
	{
	}

	~CTemporaryFileGuard()
	{
		if (m_handle != INVALID_HANDLE_VALUE) (void)::CloseHandle(m_handle);
		if (m_ownsPath) (void)::DeleteFileW(m_path.c_str());
	}

	[[nodiscard]] HANDLE Get() const noexcept { return m_handle; }
	void MarkPublished() noexcept { m_ownsPath = false; }

	//! Release the writable handle and keep only an attribute handle.
	//! ReplaceFileW opens the staged replacement with restrictive sharing, so a
	//! surviving data handle fails publication with ERROR_SHARING_VIOLATION.  An
	//! attribute-only open takes no part in the Win32 share check, yet the handle
	//! still follows the file object through the rename and can therefore report
	//! the committed identity after publication.
	[[nodiscard]] bool ReopenForAttributesOnly() noexcept
	{
		if (m_handle != INVALID_HANDLE_VALUE) {
			(void)::CloseHandle(m_handle);
			m_handle = INVALID_HANDLE_VALUE;
		}
		HANDLE handle = ::CreateFileW(
			m_path.c_str(),
			FILE_READ_ATTRIBUTES,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr,
			OPEN_EXISTING,
			FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
			nullptr);
		if (handle == INVALID_HANDLE_VALUE) return false;
		m_handle = handle;
		return true;
	}

	CTemporaryFileGuard(const CTemporaryFileGuard&) = delete;
	CTemporaryFileGuard& operator=(const CTemporaryFileGuard&) = delete;

private:
	HANDLE m_handle = INVALID_HANDLE_VALUE;
	std::wstring m_path;
	bool m_ownsPath = true;
};

[[nodiscard]] EFileEntryType EntryType(DWORD attributes) noexcept
{
	// A reparse point is intentionally a leaf.  In particular, directory
	// symbolic links are never followed by enumeration or watches in this slice.
	if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return EFileEntryType::SymbolicLink;
	if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return EFileEntryType::Directory;
	if ((attributes & FILE_ATTRIBUTE_NORMAL) != 0 || attributes != INVALID_FILE_ATTRIBUTES) return EFileEntryType::File;
	return EFileEntryType::Other;
}

[[nodiscard]] std::uint64_t FileSize(DWORD high, DWORD low) noexcept
{
	return (static_cast<std::uint64_t>(high) << 32) | low;
}

[[nodiscard]] std::wstring AppendPath(const std::wstring& directory, std::wstring_view child)
{
	std::wstring result = directory;
	if (!result.empty() && result.back() != L'\\' && result.back() != L'/') result.push_back(L'\\');
	result.append(child);
	return result;
}

[[nodiscard]] FileResult<platform::uri::Uri> ChildUri(const std::wstring& directory, std::wstring_view name)
{
	auto child = platform::uri::Uri::FromWindowsPath(AppendPath(directory, name));
	if (!child) {
		return FileResult<platform::uri::Uri>::Failure(EFileResultStatus::Failed, L"Win32 child name could not be represented as a URI");
	}
	return FileResult<platform::uri::Uri>::Success(std::move(child).TakeValue());
}

class CWin32FileWatch final : public IFileWatch {
public:
	CWin32FileWatch(platform::uri::Uri root, std::wstring nativeRoot, HANDLE directory)
		: m_root(std::move(root))
		, m_nativeRoot(std::move(nativeRoot))
		, m_directory(directory)
		, m_stopEvent(::CreateEventW(nullptr, TRUE, FALSE, nullptr))
	{
	}

	~CWin32FileWatch() override
	{
		(void)StopWatch();
	}

	[[nodiscard]] FileResult<void> Start()
	{
		if (m_stopEvent == nullptr) return FileResult<void>::Failure(EFileResultStatus::Failed, L"could not create the directory watch stop event");
		try {
			// The caller has transferred the directory handle before Start. A
			// failed launch leaves no worker and teardown still owns both handles.
			m_worker.emplace([this](std::stop_token stop) { WorkerMain(stop); });
			std::unique_lock lock(m_mutex);
			if (!m_eventsChanged.wait_for(lock, std::chrono::seconds(5), [this] { return m_started; })) {
				return FileResult<void>::Failure(EFileResultStatus::Failed, L"directory watch worker did not arm within five seconds");
			}
			return m_startedSuccessfully ? FileResult<void>::Success() : FileResult<void>::Failure(m_startFailure, L"ReadDirectoryChangesW could not arm the watch");
		} catch (const std::exception&) {
			return FileResult<void>::Failure(EFileResultStatus::Failed, L"could not start the directory watch worker");
		}
	}

	FileResult<void> Cancel() override
	{
		if (!StopWatch()) return FileResult<void>::Failure(EFileResultStatus::Cancelled, L"watch is already cancelled");
		return FileResult<void>::Success();
	}

	FileResult<FileWatchEvent> Next() override
	{
		std::unique_lock lock(m_mutex);
		m_eventsChanged.wait(lock, [this] { return !m_events.empty() || m_terminal || m_disposedDelivered; });
		if (m_terminal) {
			// Reserve the terminal sequence without allocating during worker
			// failure or cancellation. Advance only after copying the root.
			auto result = FileResult<FileWatchEvent>::Success({ *m_terminal, m_root });
			if (*m_terminal == EFileWatchEventType::Overflow) m_terminal = EFileWatchEventType::RescanRequired;
			else if (*m_terminal == EFileWatchEventType::RescanRequired) m_terminal = EFileWatchEventType::Disposed;
			else { m_terminal.reset(); m_disposedDelivered = true; }
			return result;
		}
		if (m_events.empty()) {
			return FileResult<FileWatchEvent>::Failure(EFileResultStatus::Cancelled, L"watch has reached its terminal state");
		}
		auto event = std::move(m_events.front());
		m_events.pop_front();
		return FileResult<FileWatchEvent>::Success(std::move(event));
	}

private:
	bool StopWatch() noexcept
	{
		std::lock_guard joinLock(m_joinMutex);
		{
			std::lock_guard lock(m_mutex);
			if (m_cancelled) return false;
			m_cancelled = true;
			m_events.clear();
			if (!m_disposedDelivered) m_terminal = EFileWatchEventType::Disposed;
		}
		m_eventsChanged.notify_all();
		// The jthread requests stop and joins outside m_mutex. The I/O owner
		// drains its own OVERLAPPED before either of these handles can close.
		m_worker.reset();
		if (m_directory != INVALID_HANDLE_VALUE) {
			::CloseHandle(m_directory);
			m_directory = INVALID_HANDLE_VALUE;
		}
		if (m_stopEvent != nullptr) {
			::CloseHandle(m_stopEvent);
			m_stopEvent = nullptr;
		}
		return true;
	}

	[[nodiscard]] bool IsCancelled()
	{
		std::lock_guard lock(m_mutex);
		return m_cancelled;
	}

	void Push(FileWatchEvent event)
	{
		std::lock_guard lock(m_mutex);
		if (m_cancelled) return;
		if (m_events.size() >= kWatchQueueCapacity) {
			m_events.clear();
			m_events.push_back({ EFileWatchEventType::Overflow, m_root });
			m_events.push_back({ EFileWatchEventType::RescanRequired, m_root });
			m_eventsChanged.notify_all();
			return;
		}
		m_events.push_back(std::move(event));
		m_eventsChanged.notify_one();
	}

	void PushOverflowAndRescan()
	{
		std::lock_guard lock(m_mutex);
		if (m_cancelled) return;
		m_events.clear();
		m_events.push_back({ EFileWatchEventType::Overflow, m_root });
		m_events.push_back({ EFileWatchEventType::RescanRequired, m_root });
		m_eventsChanged.notify_all();
	}

	void PushTerminalRescan()
	{
		std::lock_guard lock(m_mutex);
		if (m_cancelled || m_terminal || m_disposedDelivered) return;
		if (!m_started) {
			m_started = true;
			m_startedSuccessfully = false;
		}
		m_events.clear();
		m_terminal = EFileWatchEventType::Overflow;
		m_eventsChanged.notify_all();
	}

	void WorkerMain(std::stop_token stop) noexcept
	{
		std::stop_callback wake(stop, [this]() noexcept { (void)::SetEvent(m_stopEvent); });
		try {
			ReadChanges();
		} catch (const std::exception&) {
			// Allocation and conversion failures must wake both Start and Next.
			PushTerminalRescan();
		}
	}

	void ReadChanges()
	{
		CKernelHandleGuard completion(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
		const auto completionEvent = completion.Get();
		if (completionEvent == nullptr) {
			PushTerminalRescan();
			return;
		}

		std::vector<std::byte> buffer(kWatchBufferBytes);
		std::optional<platform::uri::Uri> oldRename;
		bool firstRead = true;
		for (;;) {
			if (IsCancelled()) break;
			OVERLAPPED overlapped{};
			overlapped.hEvent = completionEvent;
			DWORD ignored{};
			::ResetEvent(completionEvent);
			// Acquire the initial notification lock before handing the stack
			// OVERLAPPED to Windows. No throwing work until completion.
			std::unique_lock startup(m_mutex, std::defer_lock);
			if (firstRead) startup.lock();
			const bool readQueued = ::ReadDirectoryChangesW(m_directory, buffer.data(), static_cast<DWORD>(buffer.size()), FALSE,
				FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE,
				&ignored, &overlapped, nullptr) != FALSE;
			const DWORD readError = readQueued ? ERROR_SUCCESS : ::GetLastError();
			if (firstRead) {
				m_started = true;
				m_startedSuccessfully = readQueued;
				m_startFailure = MapWin32Error(readError);
				firstRead = false;
				startup.unlock();
				m_eventsChanged.notify_all();
			}
			if (!readQueued) {
				PushTerminalRescan();
				break;
			}

			HANDLE waitHandles[] = { m_stopEvent, completionEvent };
			const auto wait = ::WaitForMultipleObjects(static_cast<DWORD>(std::size(waitHandles)), waitHandles, FALSE, INFINITE);
			if (wait != WAIT_OBJECT_0 + 1) (void)::CancelIoEx(m_directory, &overlapped);
			// Cancellation can lose to normal completion. In either case only
			// the final result releases the buffer, event and OVERLAPPED.
			DWORD bytes{};
			const bool complete = ::GetOverlappedResult(m_directory, &overlapped, &bytes, TRUE) != FALSE;
			if (IsCancelled()) break;
			if (wait != WAIT_OBJECT_0 + 1 || !complete) {
				PushTerminalRescan();
				break;
			}
			if (bytes == 0) {
				PushOverflowAndRescan();
				continue;
			}

			for (DWORD offset = 0; offset < bytes;) {
				constexpr auto headerBytes = static_cast<DWORD>(offsetof(FILE_NOTIFY_INFORMATION, FileName));
				const DWORD remaining = bytes - offset;
				if (remaining < headerBytes) {
					PushOverflowAndRescan();
					break;
				}
				const auto* notification = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer.data() + offset);
				if ((notification->FileNameLength % sizeof(wchar_t)) != 0 ||
					notification->FileNameLength > remaining - headerBytes) {
					PushOverflowAndRescan();
					break;
				}
				const std::wstring_view name(notification->FileName, notification->FileNameLength / sizeof(wchar_t));
				auto child = ChildUri(m_nativeRoot, name);
				if (!child) {
					PushOverflowAndRescan();
				} else {
					if (notification->Action != FILE_ACTION_RENAMED_NEW_NAME && oldRename) {
						Push({ EFileWatchEventType::Deleted, std::move(*oldRename) });
						oldRename.reset();
					}
					switch (notification->Action) {
					case FILE_ACTION_ADDED:
						Push({ EFileWatchEventType::Created, std::move(child).TakeValue() });
						break;
					case FILE_ACTION_REMOVED:
						Push({ EFileWatchEventType::Deleted, std::move(child).TakeValue() });
						break;
					case FILE_ACTION_MODIFIED:
						Push({ EFileWatchEventType::Changed, std::move(child).TakeValue() });
						break;
					case FILE_ACTION_RENAMED_OLD_NAME:
						oldRename = std::move(child).TakeValue();
						break;
					case FILE_ACTION_RENAMED_NEW_NAME:
						if (oldRename) {
							Push({ EFileWatchEventType::Renamed, std::move(child).TakeValue(), std::move(*oldRename) });
							oldRename.reset();
						} else {
							Push({ EFileWatchEventType::Created, std::move(child).TakeValue() });
						}
						break;
					default:
						PushOverflowAndRescan();
						break;
					}
				}
				if (notification->NextEntryOffset == 0) break;
				if (notification->NextEntryOffset < headerBytes + notification->FileNameLength ||
					notification->NextEntryOffset > remaining ||
					(notification->NextEntryOffset % alignof(DWORD)) != 0) {
					PushOverflowAndRescan();
					break;
				}
				offset += notification->NextEntryOffset;
			}
		}
	}

	platform::uri::Uri m_root;
	std::wstring m_nativeRoot;
	HANDLE m_directory = INVALID_HANDLE_VALUE;
	std::mutex m_mutex;
	std::mutex m_joinMutex;
	std::condition_variable m_eventsChanged;
	std::deque<FileWatchEvent> m_events;
	bool m_cancelled = false;
	bool m_disposedDelivered = false;
	bool m_started = false;
	bool m_startedSuccessfully = false;
	std::optional<EFileWatchEventType> m_terminal;
	EFileResultStatus m_startFailure = EFileResultStatus::Failed;
	HANDLE m_stopEvent = nullptr;
	std::optional<std::jthread> m_worker;
};

//! ディレクトリが "." と ".." 以外の項目を持たないことを確かめる。
[[nodiscard]] FileResult<bool> IsDirectoryEmpty(const std::wstring& extendedPath)
{
	WIN32_FIND_DATAW data{};
	const std::wstring search = AppendPath(extendedPath, L"*");
	HANDLE find = ::FindFirstFileExW(search.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
	if (find == INVALID_HANDLE_VALUE) return FailureFromLastError<bool>(L"FindFirstFileExW for empty-directory check");
	CFindHandleGuard guard(find);
	do {
		if (std::wcscmp(data.cFileName, L".") != 0 && std::wcscmp(data.cFileName, L"..") != 0) {
			return FileResult<bool>::Success(false);
		}
	} while (::FindNextFileW(guard.Get(), &data));
	const DWORD lastError = ::GetLastError();
	if (lastError != ERROR_NO_MORE_FILES) {
		return FileResult<bool>::Failure(MapWin32Error(lastError), L"FindNextFileW failed (Win32 error " + std::to_wstring(lastError) + L")");
	}
	return FileResult<bool>::Success(true);
}

//! 恒久削除は VS Code の force 削除同様、読み取り専用属性を外してから消す。
void ClearReadOnlyAttribute(const std::wstring& extendedPath, DWORD attributes) noexcept
{
	if ((attributes & FILE_ATTRIBUTE_READONLY) != 0) {
		(void)::SetFileAttributesW(extendedPath.c_str(), attributes & ~FILE_ATTRIBUTE_READONLY);
	}
}

[[nodiscard]] FileResult<void> DeleteTreePermanently(const std::wstring& extendedPath, DWORD attributes)
{
	if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
		ClearReadOnlyAttribute(extendedPath, attributes);
		if (!::DeleteFileW(extendedPath.c_str())) return FailureFromLastError<void>(L"DeleteFileW");
		return FileResult<void>::Success();
	}
	// Reparse point は enumerate/watch と同じく葉として扱い、リンク自体を消す。
	// リンク先の中身へは決して降りない。
	if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
		WIN32_FIND_DATAW data{};
		const std::wstring search = AppendPath(extendedPath, L"*");
		HANDLE find = ::FindFirstFileExW(search.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
		if (find == INVALID_HANDLE_VALUE) return FailureFromLastError<void>(L"FindFirstFileExW for recursive delete");
		std::vector<std::pair<std::wstring, DWORD>> children;
		{
			CFindHandleGuard guard(find);
			do {
				if (std::wcscmp(data.cFileName, L".") == 0 || std::wcscmp(data.cFileName, L"..") == 0) continue;
				children.emplace_back(AppendPath(extendedPath, data.cFileName), data.dwFileAttributes);
			} while (::FindNextFileW(guard.Get(), &data));
			const DWORD lastError = ::GetLastError();
			if (lastError != ERROR_NO_MORE_FILES) {
				return FileResult<void>::Failure(MapWin32Error(lastError), L"FindNextFileW failed (Win32 error " + std::to_wstring(lastError) + L")");
			}
		}
		for (auto& [childPath, childAttributes] : children) {
			// 親が MAX_PATH 未満でも子は超え得るため、再帰ごとに拡張形式へ揃える。
			auto removed = DeleteTreePermanently(ToExtendedPath(std::move(childPath)), childAttributes);
			if (!removed) return removed;
		}
	}
	ClearReadOnlyAttribute(extendedPath, attributes);
	if (!::RemoveDirectoryW(extendedPath.c_str())) return FailureFromLastError<void>(L"RemoveDirectoryW");
	return FileResult<void>::Success();
}

[[nodiscard]] FileResult<void> MoveToRecycleBin(const std::wstring& nativePath)
{
	// SHFileOperationW は \\?\ 接頭辞を受け付けないため、ごみ箱経路は
	// MAX_PATH 未満のパスに限られる。超える場合は黙って恒久削除に落とさず
	// 明示的な Unsupported を返す。
	if (nativePath.size() >= MAX_PATH || IsDevicePath(nativePath)) {
		return FileResult<void>::Failure(
			EFileResultStatus::Unsupported, L"recycle-bin delete does not support extended-length paths");
	}
	std::wstring doubleTerminated = nativePath;
	doubleTerminated.push_back(L'\0');	// pFrom はダブルヌル終端のリスト。
	SHFILEOPSTRUCTW operation{};
	operation.wFunc = FO_DELETE;
	operation.pFrom = doubleTerminated.c_str();
	operation.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
	const int status = ::SHFileOperationW(&operation);
	if (status == 0) {
		if (operation.fAnyOperationsAborted) {
			return FileResult<void>::Failure(EFileResultStatus::Cancelled, L"recycle-bin delete was aborted");
		}
		return FileResult<void>::Success();
	}
	// SHFileOperationW はシェル固有コードを返す。Win32 と同値の not-found と
	// アクセス拒否 (DE_ACCESSDENIEDSRC) だけ対応付け、他は診断付き Failed。
	switch (status) {
	case ERROR_FILE_NOT_FOUND:
	case ERROR_PATH_NOT_FOUND:
		return FileResult<void>::Failure(EFileResultStatus::NotFound, L"recycle-bin delete target was not found");
	case 0x78:
		return FileResult<void>::Failure(EFileResultStatus::PermissionDenied, L"recycle-bin delete was denied access to the source");
	default:
		return FileResult<void>::Failure(
			EFileResultStatus::Failed, L"SHFileOperationW failed (shell error " + std::to_wstring(status) + L")");
	}
}

} // namespace

FileSystemCapabilities CWin32FileSystemProvider::Capabilities() const noexcept
{
	return EFileSystemCapability::Stat
		| EFileSystemCapability::Enumerate
		| EFileSystemCapability::Read
		| EFileSystemCapability::Write
		| EFileSystemCapability::AtomicReplace
		| EFileSystemCapability::Watch
		| EFileSystemCapability::Rename
		| EFileSystemCapability::Delete;
}

FileResult<FileStat> CWin32FileSystemProvider::Stat(const platform::uri::Uri& resource)
{
	auto path = ToLocalPath(resource);
	if (!path) return FileResult<FileStat>::Failure(path.Status(), std::move(path).TakeDiagnostic());

	WIN32_FILE_ATTRIBUTE_DATA data{};
	const auto extendedPath = ToExtendedPath(std::move(path).TakeValue());
	if (!::GetFileAttributesExW(extendedPath.c_str(), GetFileExInfoStandard, &data)) {
		return FailureFromLastError<FileStat>(L"GetFileAttributesExW");
	}
	return FileResult<FileStat>::Success({
		resource,
		EntryType(data.dwFileAttributes),
		FileSize(data.nFileSizeHigh, data.nFileSizeLow),
	});
}

FileResult<std::vector<DirectoryEntry>> CWin32FileSystemProvider::Enumerate(const platform::uri::Uri& directory)
{
	auto path = ToLocalPath(directory);
	if (!path) return FileResult<std::vector<DirectoryEntry>>::Failure(path.Status(), std::move(path).TakeDiagnostic());
	const std::wstring nativePath = std::move(path).TakeValue();
	const auto attributes = ::GetFileAttributesW(ToExtendedPath(nativePath).c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES) return FailureFromLastError<std::vector<DirectoryEntry>>(L"GetFileAttributesW");
	if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
		return FileResult<std::vector<DirectoryEntry>>::Failure(EFileResultStatus::Unsupported, L"directory enumeration does not follow reparse points");
	}
	if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
		return FileResult<std::vector<DirectoryEntry>>::Failure(EFileResultStatus::NotDirectory, L"enumeration requires a directory URI");
	}
	const std::wstring search = ToExtendedPath(AppendPath(nativePath, L"*"));

	WIN32_FIND_DATAW data{};
	HANDLE find = ::FindFirstFileExW(search.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
	if (find == INVALID_HANDLE_VALUE) return FailureFromLastError<std::vector<DirectoryEntry>>(L"FindFirstFileExW");
	CFindHandleGuard findGuard(find);

	std::vector<DirectoryEntry> entries;
	do {
		if (std::wcscmp(data.cFileName, L".") == 0 || std::wcscmp(data.cFileName, L"..") == 0) continue;
		auto child = ChildUri(nativePath, data.cFileName);
		if (!child) {
			return FileResult<std::vector<DirectoryEntry>>::Failure(child.Status(), std::move(child).TakeDiagnostic());
		}
		entries.emplace_back(data.cFileName, FileStat{ std::move(child).TakeValue(),
			EntryType(data.dwFileAttributes), FileSize(data.nFileSizeHigh, data.nFileSizeLow) });
	} while (::FindNextFileW(findGuard.Get(), &data));

	const DWORD lastError = ::GetLastError();
	if (lastError != ERROR_NO_MORE_FILES) {
		return FileResult<std::vector<DirectoryEntry>>::Failure(MapWin32Error(lastError), L"FindNextFileW failed (Win32 error " + std::to_wstring(lastError) + L")");
	}
	return FileResult<std::vector<DirectoryEntry>>::Success(std::move(entries));
}

FileResult<FileBytes> CWin32FileSystemProvider::Read(
	const platform::uri::Uri& resource,
	const FileReadOptions& options)
{
	auto path = ToLocalPath(resource);
	if (!path) return FileResult<FileBytes>::Failure(path.Status(), std::move(path).TakeDiagnostic());
	if (options.maximumBytes == 0) {
		return FileResult<FileBytes>::Failure(EFileResultStatus::Failed, L"file read requires a nonzero maximumBytes");
	}

	const auto extendedPath = ToExtendedPath(std::move(path).TakeValue());
	const auto attributes = ::GetFileAttributesW(extendedPath.c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES) return FailureFromLastError<FileBytes>(L"GetFileAttributesW");
	if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
		return FileResult<FileBytes>::Failure(EFileResultStatus::NotDirectory, L"file read requires a file URI");
	}

	HANDLE handle = ::CreateFileW(extendedPath.c_str(), GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	if (handle == INVALID_HANDLE_VALUE) return FailureFromLastError<FileBytes>(L"CreateFileW for file read");

	LARGE_INTEGER size{};
	if (!::GetFileSizeEx(handle, &size)) {
		const auto failure = FailureFromLastError<FileBytes>(L"GetFileSizeEx");
		::CloseHandle(handle);
		return failure;
	}
	if (size.QuadPart < 0) {
		::CloseHandle(handle);
		return FileResult<FileBytes>::Failure(EFileResultStatus::Failed, L"GetFileSizeEx returned a negative file size");
	}
	const auto byteCount = static_cast<std::uint64_t>(size.QuadPart);
	if (byteCount > options.maximumBytes || byteCount > (std::numeric_limits<std::size_t>::max)()) {
		::CloseHandle(handle);
		return FileResult<FileBytes>::Failure(EFileResultStatus::Failed, L"file size exceeds the requested read limit");
	}

	FileBytes bytes;
	if (byteCount > bytes.max_size()) {
		::CloseHandle(handle);
		return FileResult<FileBytes>::Failure(EFileResultStatus::Failed, L"file size exceeds the platform allocation limit");
	}
	try {
		bytes.resize(static_cast<std::size_t>(byteCount));
	}
	catch (const std::bad_alloc&) {
		::CloseHandle(handle);
		return FileResult<FileBytes>::Failure(EFileResultStatus::Failed, L"file read allocation failed");
	}
	catch (const std::length_error&) {
		::CloseHandle(handle);
		return FileResult<FileBytes>::Failure(EFileResultStatus::Failed, L"file size exceeds the platform allocation limit");
	}

	std::size_t offset = 0;
	while (offset < bytes.size()) {
		const auto remaining = bytes.size() - offset;
		const DWORD request = static_cast<DWORD>((std::min)(remaining, static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
		DWORD read = 0;
		if (!::ReadFile(handle, bytes.data() + offset, request, &read, nullptr)) {
			const auto failure = FailureFromLastError<FileBytes>(L"ReadFile");
			::CloseHandle(handle);
			return failure;
		}
		if (read == 0 || read > request) {
			::CloseHandle(handle);
			return FileResult<FileBytes>::Failure(EFileResultStatus::Failed, L"ReadFile returned a short read");
		}
		offset += read;
	}

	::CloseHandle(handle);
	return FileResult<FileBytes>::Success(std::move(bytes));
}

FileResult<FileContentSnapshot> CWin32FileSystemProvider::ReadVersioned(
	const platform::uri::Uri& resource,
	const FileReadOptions& options)
{
	auto path = ToLocalPath(resource);
	if (!path) {
		return FileResult<FileContentSnapshot>::Failure(
			path.Status(), std::move(path).TakeDiagnostic());
	}
	if (options.maximumBytes == 0) {
		return FileResult<FileContentSnapshot>::Failure(
			EFileResultStatus::Failed, L"versioned file read requires a nonzero maximumBytes");
	}

	const auto extendedPath = ToExtendedPath(std::move(path).TakeValue());
	// FILE_FLAG_BACKUP_SEMANTICS is required to obtain a directory handle at all.
	// Without it a directory URI fails the open with ERROR_ACCESS_DENIED and the
	// caller would observe PermissionDenied instead of the NotDirectory terminal
	// that the handle-based check below owns.
	HANDLE handle = ::CreateFileW(
		extendedPath.c_str(),
		GENERIC_READ | FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT
			| FILE_FLAG_BACKUP_SEMANTICS,
		nullptr);
	if (handle == INVALID_HANDLE_VALUE) {
		return FailureFromLastError<FileContentSnapshot>(
			L"CreateFileW for versioned file read");
	}
	CKernelHandleGuard guard(handle);

	auto before = SnapshotHandle(handle);
	if (!before) {
		return FileResult<FileContentSnapshot>::Failure(
			before.Status(), std::move(before).TakeDiagnostic());
	}
	if ((before.Value()->attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
		return FileResult<FileContentSnapshot>::Failure(
			EFileResultStatus::NotDirectory, L"versioned file read requires a file URI");
	}
	if ((before.Value()->attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
		return FileResult<FileContentSnapshot>::Failure(
			EFileResultStatus::Unsupported,
			L"versioned file read does not follow reparse points");
	}
	if (before.Value()->size > options.maximumBytes
		|| before.Value()->size > (std::numeric_limits<std::size_t>::max)()) {
		return FileResult<FileContentSnapshot>::Failure(
			EFileResultStatus::Failed, L"file size exceeds the requested versioned read limit");
	}

	FileBytes bytes;
	if (before.Value()->size > bytes.max_size()) {
		return FileResult<FileContentSnapshot>::Failure(
			EFileResultStatus::Failed, L"file size exceeds the platform allocation limit");
	}
	try {
		bytes.resize(static_cast<std::size_t>(before.Value()->size));
	}
	catch (const std::bad_alloc&) {
		return FileResult<FileContentSnapshot>::Failure(
			EFileResultStatus::Failed, L"versioned file read allocation failed");
	}
	catch (const std::length_error&) {
		return FileResult<FileContentSnapshot>::Failure(
			EFileResultStatus::Failed, L"file size exceeds the platform allocation limit");
	}

	std::size_t offset = 0;
	while (offset < bytes.size()) {
		const auto remaining = bytes.size() - offset;
		const DWORD request = static_cast<DWORD>(
			(std::min)(remaining, static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
		DWORD read = 0;
		if (!::ReadFile(handle, bytes.data() + offset, request, &read, nullptr)) {
			return FailureFromLastError<FileContentSnapshot>(
				L"ReadFile for versioned file read");
		}
		if (read == 0 || read > request) {
			return FileResult<FileContentSnapshot>::Failure(
				EFileResultStatus::Failed, L"ReadFile returned a short versioned read");
		}
		offset += read;
	}

	auto after = SnapshotHandle(handle);
	if (!after) {
		return FileResult<FileContentSnapshot>::Failure(
			after.Status(), std::move(after).TakeDiagnostic());
	}
	if (!(before.Value()->version == after.Value()->version)
		|| before.Value()->size != after.Value()->size) {
		return FileResult<FileContentSnapshot>::Failure(
			EFileResultStatus::Failed, L"file changed while the versioned read was in progress");
	}
	return FileResult<FileContentSnapshot>::Success({
		std::move(bytes),
		after.Value()->version,
	});
}

FileConditionalReplaceResult CWin32FileSystemProvider::ConditionalAtomicReplace(
	const platform::uri::Uri& resource,
	const FileBytes& bytes,
	const FileConditionalReplaceOptions& options)
{
	if (options.Expectation() == EFileConditionalReplaceExpectation::Current
		&& options.ExpectedVersion().Empty()) {
		return FileConditionalReplaceResult::Failure(
			L"expected-current conditional replace requires a nonempty version token");
	}

	auto path = ToLocalPath(resource);
	if (!path) {
		return FileConditionalReplaceResult::Failure(std::move(path).TakeDiagnostic());
	}
	const auto extendedPath = ToExtendedPath(std::move(path).TakeValue());
	const auto separator = extendedPath.find_last_of(L"\\/");
	if (separator == std::wstring::npos || separator + 1 >= extendedPath.size()) {
		return FileConditionalReplaceResult::Failure(
			L"conditional atomic replace requires a file path with a parent directory");
	}
	const std::wstring parent = extendedPath.substr(0, separator);

	HANDLE temporaryHandle = INVALID_HANDLE_VALUE;
	std::wstring temporaryPath;
	DWORD createError = ERROR_FILE_EXISTS;
	for (unsigned int attempt = 0; attempt < kTemporaryCreateAttempts; ++attempt) {
		const auto sequence = g_temporarySequence.fetch_add(1, std::memory_order_relaxed);
		const std::wstring temporaryName =
			L".sakura-cas-" + std::to_wstring(::GetCurrentProcessId())
			+ L"-" + std::to_wstring(::GetTickCount64())
			+ L"-" + std::to_wstring(sequence) + L".tmp";
		temporaryPath = ToExtendedPath(AppendPath(parent, temporaryName));
		temporaryHandle = ::CreateFileW(
			temporaryPath.c_str(),
			GENERIC_WRITE | FILE_READ_ATTRIBUTES,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr,
			CREATE_NEW,
			FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH,
			nullptr);
		if (temporaryHandle != INVALID_HANDLE_VALUE) break;
		createError = ::GetLastError();
		if (createError != ERROR_FILE_EXISTS && createError != ERROR_ALREADY_EXISTS) break;
	}
	if (temporaryHandle == INVALID_HANDLE_VALUE) {
		return ReplaceFailure(L"CreateFileW for conditional replace staging", createError);
	}
	CTemporaryFileGuard temporary(temporaryHandle, temporaryPath);

	auto written = WriteAll(temporary.Get(), bytes);
	if (!written) {
		return FileConditionalReplaceResult::Failure(std::move(written).TakeDiagnostic());
	}
	if (!::FlushFileBuffers(temporary.Get())) {
		return ReplaceFailure(
			L"FlushFileBuffers for conditional replace staging", ::GetLastError());
	}
	auto staged = SnapshotHandle(temporary.Get());
	if (!staged) {
		return FileConditionalReplaceResult::Failure(std::move(staged).TakeDiagnostic());
	}
	// The staged content is durable from here on, so the writable handle has no
	// remaining purpose and only blocks ReplaceFileW.  Reacquire it for
	// attributes and prove the reopened handle is still the same staged file.
	if (!temporary.ReopenForAttributesOnly()) {
		return ReplaceFailure(
			L"reopening the conditional replace staging file for attributes", ::GetLastError());
	}
	auto restaged = SnapshotHandle(temporary.Get());
	if (!restaged) {
		return FileConditionalReplaceResult::Failure(std::move(restaged).TakeDiagnostic());
	}
	if (!(restaged.Value()->version == staged.Value()->version)) {
		return FileConditionalReplaceResult::Failure(
			L"the conditional replace staging file changed before publication");
	}

	std::scoped_lock publishLock(g_conditionalReplaceMutex);
	auto observed = SnapshotPath(extendedPath);
	if (options.Expectation() == EFileConditionalReplaceExpectation::Missing) {
		if (observed) {
			return FileConditionalReplaceResult::Conflict(
				L"expected-missing conditional replace found an existing resource");
		}
		if (observed.Status() != EFileResultStatus::NotFound) {
			return observed.Status() == EFileResultStatus::Unsupported
				? FileConditionalReplaceResult::Unsupported(std::move(observed).TakeDiagnostic())
				: FileConditionalReplaceResult::Failure(std::move(observed).TakeDiagnostic());
		}
	} else {
		if (!observed) {
			if (observed.Status() == EFileResultStatus::NotFound) {
				return FileConditionalReplaceResult::Conflict(
					L"expected-current conditional replace found a missing resource");
			}
			return observed.Status() == EFileResultStatus::Unsupported
				? FileConditionalReplaceResult::Unsupported(std::move(observed).TakeDiagnostic())
				: FileConditionalReplaceResult::Failure(std::move(observed).TakeDiagnostic());
		}
		if ((observed.Value()->attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
			return FileConditionalReplaceResult::Failure(
				L"conditional atomic replace cannot replace a directory");
		}
		if ((observed.Value()->attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
			return FileConditionalReplaceResult::Unsupported(
				L"conditional atomic replace does not follow reparse points");
		}
		if (!(observed.Value()->version == options.ExpectedVersion())) {
			return FileConditionalReplaceResult::Conflict(
				L"the resource version changed before conditional replace");
		}
	}

	// The check above and Win32 publish are not one kernel transaction for an
	// arbitrary external writer.  ReplaceFileW/MoveFileExW is the atomic
	// publication point; a non-cooperating writer can still win the narrow gap.
	const BOOL published =
		options.Expectation() == EFileConditionalReplaceExpectation::Missing
		? ::MoveFileExW(
			temporaryPath.c_str(), extendedPath.c_str(), MOVEFILE_WRITE_THROUGH)
		: ::ReplaceFileW(
			extendedPath.c_str(), temporaryPath.c_str(), nullptr,
			REPLACEFILE_WRITE_THROUGH, nullptr, nullptr);
	if (!published) {
		const DWORD publishError = ::GetLastError();
		const auto current = SnapshotPath(extendedPath);
		if (options.Expectation() == EFileConditionalReplaceExpectation::Missing) {
			if (current
				|| publishError == ERROR_FILE_EXISTS
				|| publishError == ERROR_ALREADY_EXISTS) {
				return FileConditionalReplaceResult::Conflict(
					L"resource appeared before expected-missing publish");
			}
		} else {
			if (!current && current.Status() == EFileResultStatus::NotFound) {
				return FileConditionalReplaceResult::Conflict(
					L"resource disappeared before expected-current publish");
			}
			if (current && !(current.Value()->version == options.ExpectedVersion())) {
				return FileConditionalReplaceResult::Conflict(
					L"resource changed before expected-current publish");
			}
		}
		return ReplaceFailure(L"atomic conditional publish", publishError);
	}
	temporary.MarkPublished();

	// Keep the staged handle open across publish.  Its post-publish metadata is
	// the committed file's version even if an external writer immediately
	// supersedes the path before the path readback below.
	auto committed = SnapshotHandle(temporary.Get());
	if (!committed) {
		return FileConditionalReplaceResult::Failure(
			L"conditional publish succeeded but committed-version readback failed: "
			+ committed.Diagnostic());
	}
	auto readback = SnapshotPath(extendedPath);
	if (!readback || !(readback.Value()->version == committed.Value()->version)) {
		return FileConditionalReplaceResult::Success(
			committed.Value()->version,
			L"conditional publish succeeded but an external change superseded the path before readback");
	}
	return FileConditionalReplaceResult::Success(
		committed.Value()->version);
}

FileResult<std::unique_ptr<IFileWatch>> CWin32FileSystemProvider::Watch(
	const platform::uri::Uri& resource,
	const FileWatchOptions& options)
{
	auto path = ToLocalPath(resource);
	if (!path) return FileResult<std::unique_ptr<IFileWatch>>::Failure(path.Status(), std::move(path).TakeDiagnostic());
	if (options.recursive) {
		return FileResult<std::unique_ptr<IFileWatch>>::Failure(EFileResultStatus::Unsupported, L"recursive Win32 watches are not implemented in the first provider slice");
	}
	const std::wstring nativePath = std::move(path).TakeValue();
	const auto extendedPath = ToExtendedPath(nativePath);
	const auto attributes = ::GetFileAttributesW(extendedPath.c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES) return FailureFromLastError<std::unique_ptr<IFileWatch>>(L"GetFileAttributesW");
	if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
		return FileResult<std::unique_ptr<IFileWatch>>::Failure(EFileResultStatus::Unsupported, L"directory watches do not follow reparse points");
	}
	if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
		return FileResult<std::unique_ptr<IFileWatch>>::Failure(EFileResultStatus::NotDirectory, L"watch requires a directory URI");
	}
	HANDLE handle = ::CreateFileW(extendedPath.c_str(), FILE_LIST_DIRECTORY,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
	if (handle == INVALID_HANDLE_VALUE) return FailureFromLastError<std::unique_ptr<IFileWatch>>(L"CreateFileW for directory watch");

	CKernelHandleGuard handleGuard(handle);
	auto watch = std::make_unique<CWin32FileWatch>(resource, nativePath, handle);
	handleGuard.Release();
	auto started = watch->Start();
	if (!started) {
		return FileResult<std::unique_ptr<IFileWatch>>::Failure(started.Status(), std::move(started).TakeDiagnostic());
	}
	return FileResult<std::unique_ptr<IFileWatch>>::Success(std::move(watch));
}

FileResult<void> CWin32FileSystemProvider::MakeDirectory(const platform::uri::Uri& directory)
{
	auto path = ToLocalPath(directory);
	if (!path) return FileResult<void>::Failure(path.Status(), std::move(path).TakeDiagnostic());
	const auto extendedPath = ToExtendedPath(std::move(path).TakeValue());
	// 親ディレクトリの暗黙作成はしない。存在しない親は NotFound の終端になる。
	if (!::CreateDirectoryW(extendedPath.c_str(), nullptr)) {
		return FailureFromLastError<void>(L"CreateDirectoryW");
	}
	return FileResult<void>::Success();
}

FileResult<void> CWin32FileSystemProvider::Rename(
	const platform::uri::Uri& source,
	const platform::uri::Uri& target,
	const FileRenameOptions& options)
{
	auto sourcePath = ToLocalPath(source);
	if (!sourcePath) return FileResult<void>::Failure(sourcePath.Status(), std::move(sourcePath).TakeDiagnostic());
	auto targetPath = ToLocalPath(target);
	if (!targetPath) return FileResult<void>::Failure(targetPath.Status(), std::move(targetPath).TakeDiagnostic());
	const auto extendedSource = ToExtendedPath(std::move(sourcePath).TakeValue());
	const auto extendedTarget = ToExtendedPath(std::move(targetPath).TakeValue());
	DWORD flags = MOVEFILE_WRITE_THROUGH;
	if (options.overwrite) flags |= MOVEFILE_REPLACE_EXISTING;
	if (!::MoveFileExW(extendedSource.c_str(), extendedTarget.c_str(), flags)) {
		const DWORD error = ::GetLastError();
		if (error == ERROR_NOT_SAME_DEVICE) {
			// MOVEFILE_COPY_ALLOWED は copy+delete の非原子的エミュレーション
			// になるため使わない。別ボリュームへの move は明示的に Unsupported。
			return FileResult<void>::Failure(
				EFileResultStatus::Unsupported, L"rename across volumes is not supported by the Win32 provider");
		}
		return FileResult<void>::Failure(
			MapWin32Error(error), L"MoveFileExW failed (Win32 error " + std::to_wstring(error) + L")");
	}
	return FileResult<void>::Success();
}

FileResult<void> CWin32FileSystemProvider::Delete(
	const platform::uri::Uri& resource,
	const FileDeleteOptions& options)
{
	auto path = ToLocalPath(resource);
	if (!path) return FileResult<void>::Failure(path.Status(), std::move(path).TakeDiagnostic());
	const std::wstring nativePath = std::move(path).TakeValue();
	const auto extendedPath = ToExtendedPath(nativePath);
	const DWORD attributes = ::GetFileAttributesW(extendedPath.c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES) return FailureFromLastError<void>(L"GetFileAttributesW for delete");
	// ごみ箱経路は空チェックを SHFileOperationW に委ねられないため、
	// recursive でない削除は経路に依らずここで空ディレクトリを要求する。
	const bool traversableDirectory =
		(attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
	if (traversableDirectory && !options.recursive) {
		auto empty = IsDirectoryEmpty(extendedPath);
		if (!empty) return FileResult<void>::Failure(empty.Status(), std::move(empty).TakeDiagnostic());
		if (!*empty.Value()) {
			return FileResult<void>::Failure(
				EFileResultStatus::Failed, L"non-recursive delete requires an empty directory");
		}
	}
	if (options.useTrash) return MoveToRecycleBin(nativePath);
	return DeleteTreePermanently(extendedPath, attributes);
}

} // namespace platform::filesystem
