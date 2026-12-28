/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "CFileService.h"

#include <algorithm>
#include <utility>

namespace platform::filesystem {
namespace {

[[nodiscard]] bool IsAsciiAlpha(wchar_t value) noexcept
{
	return (value >= L'a' && value <= L'z') || (value >= L'A' && value <= L'Z');
}

[[nodiscard]] bool IsValidScheme(std::wstring_view scheme) noexcept
{
	if (scheme.empty() || !IsAsciiAlpha(scheme.front())) {
		return false;
	}
	return std::all_of(scheme.begin(), scheme.end(), [](wchar_t character) {
		return IsAsciiAlpha(character) || (character >= L'0' && character <= L'9')
			|| character == L'+' || character == L'-' || character == L'.';
	});
}

[[nodiscard]] std::wstring NormalizeScheme(std::wstring_view scheme)
{
	std::wstring normalized(scheme);
	std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](wchar_t character) {
		return character >= L'A' && character <= L'Z' ? static_cast<wchar_t>(character - L'A' + L'a') : character;
	});
	return normalized;
}

} // namespace

FileResult<void> CFileSystemProviderRegistry::RegisterProvider(
	std::wstring_view scheme,
	std::shared_ptr<IFileSystemProvider> provider)
{
	if (!IsValidScheme(scheme)) {
		return FileResult<void>::Failure(EFileResultStatus::Failed, L"filesystem provider scheme is invalid");
	}
	if (!provider) {
		return FileResult<void>::Failure(EFileResultStatus::Failed, L"filesystem provider is required");
	}

	auto key = NormalizeScheme(scheme);
	std::scoped_lock lock(m_registration);
	const auto previous = m_providers.load();
	if (previous && previous->contains(key)) {
		// The rejected provider's last reference must be released after
		// unlocking: its destructor may use this service.
		return FileResult<void>::Failure(EFileResultStatus::Failed, L"filesystem provider scheme is already registered");
	}
	auto next = previous ? std::make_shared<Table>(*previous) : std::make_shared<Table>();
	next->emplace(std::move(key), provider);
	m_providers.store(std::move(next));
	return FileResult<void>::Success();
}

std::shared_ptr<IFileSystemProvider> CFileSystemProviderRegistry::FindProvider(std::wstring_view scheme) const
{
	if (!IsValidScheme(scheme)) {
		return {};
	}

	const auto table = m_providers.load();
	if (!table) return {};
	const auto entry = table->find(NormalizeScheme(scheme));
	return entry == table->end() ? std::shared_ptr<IFileSystemProvider>{} : entry->second;
}

FileResult<void> CFileService::RegisterProvider(
	std::wstring_view scheme,
	std::shared_ptr<IFileSystemProvider> provider)
{
	return m_providers.RegisterProvider(scheme, std::move(provider));
}

FileResult<FileStat> CFileService::Stat(const platform::uri::Uri& resource)
{
	const auto provider = m_providers.FindProvider(resource.Scheme());
	if (!provider) {
		return FileResult<FileStat>::Failure(EFileResultStatus::Unsupported, L"no filesystem provider is registered for the URI scheme");
	}
	if (!HasCapability(provider->Capabilities(), EFileSystemCapability::Stat)) {
		return FileResult<FileStat>::Failure(EFileResultStatus::Unsupported, L"filesystem provider does not support stat");
	}
	return provider->Stat(resource);
}

FileResult<std::vector<DirectoryEntry>> CFileService::Enumerate(const platform::uri::Uri& directory)
{
	const auto provider = m_providers.FindProvider(directory.Scheme());
	if (!provider) {
		return FileResult<std::vector<DirectoryEntry>>::Failure(EFileResultStatus::Unsupported, L"no filesystem provider is registered for the URI scheme");
	}
	if (!HasCapability(provider->Capabilities(), EFileSystemCapability::Enumerate)) {
		return FileResult<std::vector<DirectoryEntry>>::Failure(EFileResultStatus::Unsupported, L"filesystem provider does not support enumerate");
	}
	return provider->Enumerate(directory);
}

FileResult<FileBytes> CFileService::Read(
	const platform::uri::Uri& resource,
	const FileReadOptions& options)
{
	if (options.maximumBytes == 0) {
		return FileResult<FileBytes>::Failure(
			EFileResultStatus::Failed, L"file read requires a nonzero maximumBytes");
	}
	const auto provider = m_providers.FindProvider(resource.Scheme());
	if (!provider) {
		return FileResult<FileBytes>::Failure(EFileResultStatus::Unsupported, L"no filesystem provider is registered for the URI scheme");
	}
	if (!HasCapability(provider->Capabilities(), EFileSystemCapability::Read)) {
		return FileResult<FileBytes>::Failure(EFileResultStatus::Unsupported, L"filesystem provider does not support read");
	}
	return provider->Read(resource, options);
}

FileResult<FileContentSnapshot> CFileService::ReadVersioned(
	const platform::uri::Uri& resource,
	const FileReadOptions& options)
{
	if (options.maximumBytes == 0) {
		return FileResult<FileContentSnapshot>::Failure(
			EFileResultStatus::Failed, L"versioned file read requires a nonzero maximumBytes");
	}
	const auto provider = m_providers.FindProvider(resource.Scheme());
	if (!provider) {
		return FileResult<FileContentSnapshot>::Failure(
			EFileResultStatus::Unsupported, L"no filesystem provider is registered for the URI scheme");
	}
	if (!HasCapability(provider->Capabilities(), EFileSystemCapability::Read)) {
		return FileResult<FileContentSnapshot>::Failure(
			EFileResultStatus::Unsupported, L"filesystem provider does not support read");
	}
	return provider->ReadVersioned(resource, options);
}

FileConditionalReplaceResult CFileService::ConditionalAtomicReplace(
	const platform::uri::Uri& resource,
	const FileBytes& bytes,
	const FileConditionalReplaceOptions& options)
{
	if (options.Expectation() == EFileConditionalReplaceExpectation::Current
		&& options.ExpectedVersion().Empty()) {
		return FileConditionalReplaceResult::Failure(
			L"expected-current conditional replace requires a nonempty version token");
	}
	const auto provider = m_providers.FindProvider(resource.Scheme());
	if (!provider) {
		return FileConditionalReplaceResult::Unsupported(
			L"no filesystem provider is registered for the URI scheme");
	}
	const auto capabilities = provider->Capabilities();
	if (!HasCapability(capabilities, EFileSystemCapability::Write)
		|| !HasCapability(capabilities, EFileSystemCapability::AtomicReplace)) {
		return FileConditionalReplaceResult::Unsupported(
			L"filesystem provider does not support conditional atomic replace");
	}
	return provider->ConditionalAtomicReplace(resource, bytes, options);
}

FileResult<std::unique_ptr<IFileWatch>> CFileService::Watch(
	const platform::uri::Uri& resource,
	const FileWatchOptions& options)
{
	const auto provider = m_providers.FindProvider(resource.Scheme());
	if (!provider) {
		return FileResult<std::unique_ptr<IFileWatch>>::Failure(EFileResultStatus::Unsupported, L"no filesystem provider is registered for the URI scheme");
	}
	if (!HasCapability(provider->Capabilities(), EFileSystemCapability::Watch)) {
		return FileResult<std::unique_ptr<IFileWatch>>::Failure(EFileResultStatus::Unsupported, L"filesystem provider does not support watch");
	}
	return provider->Watch(resource, options);
}

FileResult<void> CFileService::MakeDirectory(const platform::uri::Uri& directory)
{
	const auto provider = m_providers.FindProvider(directory.Scheme());
	if (!provider) {
		return FileResult<void>::Failure(EFileResultStatus::Unsupported, L"no filesystem provider is registered for the URI scheme");
	}
	if (!HasCapability(provider->Capabilities(), EFileSystemCapability::Write)) {
		return FileResult<void>::Failure(EFileResultStatus::Unsupported, L"filesystem provider does not support directory creation");
	}
	return provider->MakeDirectory(directory);
}

FileResult<void> CFileService::Rename(
	const platform::uri::Uri& source,
	const platform::uri::Uri& target,
	const FileRenameOptions& options)
{
	const auto provider = m_providers.FindProvider(source.Scheme());
	if (!provider) {
		return FileResult<void>::Failure(EFileResultStatus::Unsupported, L"no filesystem provider is registered for the URI scheme");
	}
	// Rename は同一 provider 内の操作。scheme をまたぐ move はここでは提供しない。
	if (m_providers.FindProvider(target.Scheme()) != provider) {
		return FileResult<void>::Failure(EFileResultStatus::Unsupported, L"rename requires source and target on the same filesystem provider");
	}
	if (!HasCapability(provider->Capabilities(), EFileSystemCapability::Rename)) {
		return FileResult<void>::Failure(EFileResultStatus::Unsupported, L"filesystem provider does not support rename");
	}
	return provider->Rename(source, target, options);
}

FileResult<void> CFileService::Delete(
	const platform::uri::Uri& resource,
	const FileDeleteOptions& options)
{
	const auto provider = m_providers.FindProvider(resource.Scheme());
	if (!provider) {
		return FileResult<void>::Failure(EFileResultStatus::Unsupported, L"no filesystem provider is registered for the URI scheme");
	}
	if (!HasCapability(provider->Capabilities(), EFileSystemCapability::Delete)) {
		return FileResult<void>::Failure(EFileResultStatus::Unsupported, L"filesystem provider does not support delete");
	}
	return provider->Delete(resource, options);
}

} // namespace platform::filesystem
