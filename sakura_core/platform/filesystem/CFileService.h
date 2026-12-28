/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include <sakura/filesystem/IFileService.h>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace platform::filesystem {

//! Scheme と provider の明示的な対応表。scheme は ASCII 大小文字を区別しない。
class CFileSystemProviderRegistry final {
public:
	[[nodiscard]] FileResult<void> RegisterProvider(
		std::wstring_view scheme,
		std::shared_ptr<IFileSystemProvider> provider);
	[[nodiscard]] std::shared_ptr<IFileSystemProvider> FindProvider(std::wstring_view scheme) const;

private:
	using Table = std::map<std::wstring, std::shared_ptr<IFileSystemProvider>, std::less<>>;
	// Registration is a composition-time operation. Reads pin the last
	// complete table and never run provider code under a registry lock.
	std::mutex m_registration;
	std::atomic<std::shared_ptr<const Table>> m_providers;
};

//! プロバイダー登録と URI dispatch をまとめる既定のファイルサービス。
class CFileService final : public IFileService {
public:
	[[nodiscard]] FileResult<void> RegisterProvider(
		std::wstring_view scheme,
		std::shared_ptr<IFileSystemProvider> provider) override;

	[[nodiscard]] FileResult<FileStat> Stat(const platform::uri::Uri& resource) override;
	[[nodiscard]] FileResult<std::vector<DirectoryEntry>> Enumerate(const platform::uri::Uri& directory) override;
	[[nodiscard]] FileResult<FileBytes> Read(
		const platform::uri::Uri& resource,
		const FileReadOptions& options) override;
	[[nodiscard]] FileResult<FileContentSnapshot> ReadVersioned(
		const platform::uri::Uri& resource,
		const FileReadOptions& options) override;
	[[nodiscard]] FileConditionalReplaceResult ConditionalAtomicReplace(
		const platform::uri::Uri& resource,
		const FileBytes& bytes,
		const FileConditionalReplaceOptions& options) override;
	[[nodiscard]] FileResult<std::unique_ptr<IFileWatch>> Watch(
		const platform::uri::Uri& resource,
		const FileWatchOptions& options = {}) override;
	[[nodiscard]] FileResult<void> MakeDirectory(const platform::uri::Uri& directory) override;
	[[nodiscard]] FileResult<void> Rename(
		const platform::uri::Uri& source,
		const platform::uri::Uri& target,
		const FileRenameOptions& options = {}) override;
	[[nodiscard]] FileResult<void> Delete(
		const platform::uri::Uri& resource,
		const FileDeleteOptions& options = {}) override;

	//! Uri::Parse / FromComponents などの失敗を明示的な InvalidUri に変換する便利 API。
	using IFileService::Stat;
	using IFileService::Enumerate;
	using IFileService::Read;
	using IFileService::ReadVersioned;
	using IFileService::ConditionalAtomicReplace;
	using IFileService::Watch;
	using IFileService::MakeDirectory;
	using IFileService::Rename;
	using IFileService::Delete;

private:
	CFileSystemProviderRegistry m_providers;
};

} // namespace platform::filesystem
