/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <Windows.h>
#include <filesystem>
#include <memory>
#include <string_view>
#include <system_error>

namespace fixture_tree {

// MinGW's directory iterator can miss entries beyond MAX_PATH. Preserve the
// caller's extended path and report enumeration failures even during cleanup.
template<class Visitor>
std::error_code Visit(const std::filesystem::path& root, const Visitor& visitor)
{
	const auto failure = [] { return std::error_code(static_cast<int>(::GetLastError()), std::system_category()); };
	const auto attributes = ::GetFileAttributesW(root.c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES) return failure();
	if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
		return std::make_error_code(std::errc::invalid_argument);
	WIN32_FIND_DATAW entry{};
	const auto handle = ::FindFirstFileW((root / L"*").c_str(), &entry);
	if (handle == INVALID_HANDLE_VALUE) {
		if (::GetLastError() != ERROR_FILE_NOT_FOUND) return failure();
	} else {
		const std::unique_ptr<void, decltype(&::FindClose)> search(handle, ::FindClose);
		do {
			const std::wstring_view name(entry.cFileName);
			if (name == L"." || name == L"..") continue;
			if (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
				return std::make_error_code(std::errc::too_many_symbolic_link_levels);
			const auto child = root / entry.cFileName;
			const auto error = (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
				? Visit(child, visitor) : visitor(child, entry.dwFileAttributes);
			if (error) return error;
		} while (::FindNextFileW(handle, &entry));
		if (::GetLastError() != ERROR_NO_MORE_FILES) return failure();
	}
	return visitor(root, attributes);
}

// Only for newly created, private test directories. Git makes its objects
// read-only, which prevents libstdc++ remove_all from deleting them.
inline std::error_code Remove(const std::filesystem::path& root)
{
	return Visit(root, [](const std::filesystem::path& path, DWORD attributes) -> std::error_code {
		if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
			if (::RemoveDirectoryW(path.c_str())) return {};
		} else if (!(attributes & FILE_ATTRIBUTE_READONLY) ||
			::SetFileAttributesW(path.c_str(), attributes & ~FILE_ATTRIBUTE_READONLY)) {
			if (::DeleteFileW(path.c_str())) return {};
		}
		return { static_cast<int>(::GetLastError()), std::system_category() };
	});
}

} // namespace fixture_tree
