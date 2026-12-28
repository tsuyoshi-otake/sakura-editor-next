/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"

#include "workbench/WorkbenchBootstrapContext.h"

#include "platform/profiles/UserDataProfileIdentity.h"

#include <algorithm>
#include <cwctype>
#include <utility>

namespace workbench {
namespace {

constexpr std::size_t kMaximumWindowIdentityLength = 256;
constexpr std::size_t kMaximumFolderDisplayNameLength = 256;
constexpr std::size_t kMaximumUriTextLength = 4096;
constexpr std::size_t kMaximumWorkspaceFolders = 256;

bool IsValidUtf16(std::wstring_view value) noexcept
{
	for (std::size_t index = 0; index < value.size(); ++index) {
		const auto character = static_cast<std::uint32_t>(value[index]);
		if constexpr (sizeof(wchar_t) == 2) {
			if (character >= 0xd800 && character <= 0xdbff) {
				if (++index >= value.size()) return false;
				const auto trailing = static_cast<std::uint32_t>(value[index]);
				if (trailing < 0xdc00 || trailing > 0xdfff) return false;
			} else if (character >= 0xdc00 && character <= 0xdfff) {
				return false;
			}
		}
	}
	return true;
}

bool IsBoundedIdentity(std::wstring_view value) noexcept
{
	if (value.empty() || value.size() > kMaximumWindowIdentityLength || !IsValidUtf16(value)) return false;
	return std::none_of(value.begin(), value.end(), [](wchar_t character) {
		return character <= 0x1f || character == 0x7f;
	});
}

bool IsBoundedFolderDisplayName(std::wstring_view value) noexcept
{
	if (value.empty() || value.size() > kMaximumFolderDisplayNameLength || !IsValidUtf16(value)) return false;
	return std::none_of(value.begin(), value.end(), [](wchar_t character) {
		return character <= 0x1f || character == 0x7f;
	});
}

std::optional<std::wstring> DeriveFolderDisplayName(const platform::uri::Uri& uri)
{
	std::wstring_view path = uri.Path();
	while (path.size() > 1 && path.back() == L'/') path.remove_suffix(1);
	const auto separator = path.find_last_of(L'/');
	const auto name = separator == std::wstring_view::npos ? path : path.substr(separator + 1);
	if (!IsBoundedFolderDisplayName(name)) return std::nullopt;
	return std::wstring(name);
}

bool HasBoundedUriEncoding(const platform::uri::Uri& uri) noexcept
{
	auto underBound = [](std::wstring_view value) { return value.size() <= kMaximumUriTextLength / 12; };
	return underBound(uri.Scheme()) && underBound(uri.Authority()) && underBound(uri.Path())
		&& (!uri.Query() || underBound(*uri.Query())) && (!uri.Fragment() || underBound(*uri.Fragment()));
}

std::wstring ToLowerInvariant(std::wstring_view value)
{
	std::wstring result(value);
	std::ranges::transform(result, result.begin(), [](wchar_t character) {
		if (character > 0x7f) return static_cast<wchar_t>(std::towlower(character));
		return character >= L'A' && character <= L'Z' ? static_cast<wchar_t>(character - L'A' + L'a') : character;
	});
	return result;
}

std::optional<platform::uri::Uri> Canonicalize(const platform::uri::Uri& uri)
{
	if (!HasBoundedUriEncoding(uri)) return std::nullopt;
	const bool isFile = ToLowerInvariant(uri.Scheme()) == L"file";
	const bool localFileAuthority = isFile && (uri.Authority().empty() || ToLowerInvariant(uri.Authority()) == L"localhost");
	auto canonical = platform::uri::Uri::FromComponents(
		ToLowerInvariant(uri.Scheme()), localFileAuthority ? std::wstring{} : uri.Authority(), uri.Path(),
		uri.Query(), uri.Fragment(), isFile ? true : uri.HasAuthority());
	return std::move(canonical).ToOptional();
}

bool IsWorkspaceResourceUri(const platform::uri::Uri& uri) noexcept
{
	return !uri.Path().empty() && !uri.Query() && !uri.Fragment();
}

bool IsGeneralResourceUri(const platform::uri::Uri& uri) noexcept
{
	return !uri.Scheme().empty() && !uri.Path().empty();
}

void AppendIdentityPart(std::wstring& target, std::wstring_view value)
{
	target += std::to_wstring(value.size());
	target += L':';
	target += value;
}

std::optional<std::wstring> MakeIdentity(config::EWorkspaceKind kind, std::wstring_view windowId,
	const std::optional<std::wstring>& configKey, const std::vector<std::wstring>& folderKeys)
{
	std::wstring identity;
	switch (kind) {
	case config::EWorkspaceKind::Empty:
		identity = L"empty:";
		AppendIdentityPart(identity, windowId);
		break;
	case config::EWorkspaceKind::Folder:
		if (configKey || folderKeys.size() != 1) return std::nullopt;
		identity = L"folder:";
		AppendIdentityPart(identity, folderKeys.front());
		break;
	case config::EWorkspaceKind::Workspace:
		if (!configKey) return std::nullopt;
		identity = L"workspace:";
		AppendIdentityPart(identity, *configKey);
		break;
	}
	return identity.size() <= kMaximumUriTextLength * 4 ? std::optional<std::wstring>(std::move(identity)) : std::nullopt;
}

bool IsProfileShapeValid(const platform::profiles::ProfileBootstrapSnapshot& profile)
{
	if (!platform::profiles::IsCanonicalProfileAuthorityId(profile.ProfileId()) || profile.AuthorityGeneration() == 0) return false;
	const auto& resources = profile.Resources();
	return IsWorkspaceResourceUri(resources.ProfileHome())
		&& IsWorkspaceResourceUri(resources.Settings())
		&& IsWorkspaceResourceUri(resources.Tasks())
		&& IsWorkspaceResourceUri(resources.Keybindings())
		&& IsWorkspaceResourceUri(resources.Snippets())
		&& IsWorkspaceResourceUri(resources.GlobalStorage());
}

bool IsValidUserDataProfileKind(platform::profiles::UserDataProfileKind kind) noexcept
{
	return kind == platform::profiles::UserDataProfileKind::Default
		|| kind == platform::profiles::UserDataProfileKind::Normal
		|| kind == platform::profiles::UserDataProfileKind::Transient;
}

bool IsUserDataDescriptorShapeValid(const platform::profiles::UserDataProfileDescriptor& descriptor) noexcept
{
	if (!platform::profiles::IsOpaqueUserDataProfileId(descriptor.ProfileId()) || descriptor.DisplayName().empty()
		|| descriptor.DisplayName().size() > 1024 || !IsValidUtf16(descriptor.DisplayName())
		|| !IsValidUserDataProfileKind(descriptor.Kind())) return false;
	return std::all_of(descriptor.LegacyAliases().begin(), descriptor.LegacyAliases().end(), [](const std::wstring& alias) {
		return !alias.empty() && alias.size() <= 1024 && IsValidUtf16(alias);
	});
}

bool IsUserDataResourcesShapeValid(const platform::profiles::UserDataProfileResourceUris& resources) noexcept
{
	return IsWorkspaceResourceUri(resources.ProfileHome())
		&& IsWorkspaceResourceUri(resources.Settings())
		&& IsWorkspaceResourceUri(resources.Keybindings())
		&& IsWorkspaceResourceUri(resources.Snippets())
		&& IsWorkspaceResourceUri(resources.Tasks())
		&& IsWorkspaceResourceUri(resources.GlobalState())
		&& IsWorkspaceResourceUri(resources.WorkingCopies())
		&& IsWorkspaceResourceUri(resources.WorkbenchLayout())
		&& HasBoundedUriEncoding(resources.ProfileHome())
		&& HasBoundedUriEncoding(resources.Settings())
		&& HasBoundedUriEncoding(resources.Keybindings())
		&& HasBoundedUriEncoding(resources.Snippets())
		&& HasBoundedUriEncoding(resources.Tasks())
		&& HasBoundedUriEncoding(resources.GlobalState())
		&& HasBoundedUriEncoding(resources.WorkingCopies())
		&& HasBoundedUriEncoding(resources.WorkbenchLayout());
}

bool IsUserDataProfileShapeValid(const platform::profiles::UserDataProfileBootstrapSnapshot& profile,
	const platform::profiles::ProfileBootstrapSnapshot& controlProfile) noexcept
{
	const auto& authority = profile.ControlAuthority();
	if (!platform::profiles::IsCanonicalProfileAuthorityId(authority.AuthorityId())
		|| authority.Generation() == 0 || authority.AuthorityId() != controlProfile.ProfileId()
		|| authority.Generation() != controlProfile.AuthorityGeneration()) return false;
	const auto& descriptor = profile.SelectedProfile();
	return IsUserDataDescriptorShapeValid(descriptor)
		&& profile.SelectedProfileId() == descriptor.ProfileId()
		&& IsUserDataResourcesShapeValid(profile.Resources());
}

} // namespace

WorkbenchBootstrapContext::WorkbenchBootstrapContext(
	platform::profiles::ProfileBootstrapSnapshot controlProfile,
	platform::profiles::UserDataProfileBootstrapSnapshot userDataProfile,
	std::wstring windowInstanceIdentity,
	config::WorkspaceContextSnapshot workspace,
	std::optional<platform::uri::Uri> initialDocumentUri,
	std::optional<platform::uri::Uri> terminalLaunchDirectoryUri) noexcept
	: m_controlProfile(std::move(controlProfile))
	, m_userDataProfile(std::move(userDataProfile))
	, m_windowInstanceIdentity(std::move(windowInstanceIdentity))
	, m_workspace(std::move(workspace))
	, m_initialDocumentUri(std::move(initialDocumentUri))
	, m_terminalLaunchDirectoryUri(std::move(terminalLaunchDirectoryUri))
{
}

WorkbenchBootstrapResult ResolveWorkbenchBootstrapContext(
	WorkbenchBootstrapRequest request, const WorkbenchLaunchTargets& targets)
{
	if (!IsProfileShapeValid(request.controlProfile)) return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidProfileSnapshot);
	if (!IsUserDataProfileShapeValid(request.userDataProfile, request.controlProfile)) {
		return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidUserDataProfileSnapshot);
	}
	if (!IsBoundedIdentity(request.windowInstanceIdentity)) return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidWindowInstanceIdentity);
	if (targets.explicitFolderUri && (targets.explicitWorkspaceConfigUri || !targets.workspaceFolders.empty())) {
		return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidWorkspaceShape);
	}
	if (!targets.explicitWorkspaceConfigUri && !targets.workspaceFolders.empty()) {
		return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidWorkspaceShape);
	}
	if (targets.workspaceFolders.size() > kMaximumWorkspaceFolders) return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidWorkspaceShape);

	std::optional<platform::uri::Uri> folder;
	if (targets.explicitFolderUri) {
		folder = Canonicalize(*targets.explicitFolderUri);
		if (!folder || !IsWorkspaceResourceUri(*folder)) return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidFolderUri);
	}
	std::optional<platform::uri::Uri> workspaceConfig;
	if (targets.explicitWorkspaceConfigUri) {
		workspaceConfig = Canonicalize(*targets.explicitWorkspaceConfigUri);
		if (!workspaceConfig || !IsWorkspaceResourceUri(*workspaceConfig)) return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidWorkspaceConfigUri);
	}
	std::optional<platform::uri::Uri> initialDocument;
	if (targets.initialDocumentUri) {
		initialDocument = Canonicalize(*targets.initialDocumentUri);
		if (!initialDocument || !IsGeneralResourceUri(*initialDocument)) return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidInitialDocumentUri);
	}
	std::optional<platform::uri::Uri> terminalDirectory;
	if (targets.terminalLaunchDirectoryUri) {
		terminalDirectory = Canonicalize(*targets.terminalLaunchDirectoryUri);
		if (!terminalDirectory || !IsWorkspaceResourceUri(*terminalDirectory)) return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidTerminalLaunchDirectoryUri);
	}

	config::WorkspaceContextSnapshot workspace;
	if (folder) {
		const auto key = platform::uri::UriIdentityService::MakeComparisonKey(*folder);
		const auto displayName = DeriveFolderDisplayName(*folder);
		if (!displayName) return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidFolderDisplayName);
		const auto identity = MakeIdentity(config::EWorkspaceKind::Folder, request.windowInstanceIdentity, std::nullopt, { key });
		if (key.empty() || !identity) return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidFolderUri);
		workspace = { 1, 0, config::EWorkspaceKind::Folder, std::nullopt,
			{ { std::move(*folder), *displayName } }, *identity };
	} else if (workspaceConfig) {
		std::vector<std::wstring> folderKeys;
		std::vector<config::WorkspaceFolderDescriptor> folders;
		folders.reserve(targets.workspaceFolders.size());
		for (const auto& descriptor : targets.workspaceFolders) {
			auto canonical = Canonicalize(descriptor.uri);
			if (!canonical || !IsWorkspaceResourceUri(*canonical)) return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidFolderUri);
			if (!IsBoundedFolderDisplayName(descriptor.displayName)) {
				return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidFolderDisplayName);
			}
			const auto key = platform::uri::UriIdentityService::MakeComparisonKey(*canonical);
			if (key.empty() || std::find(folderKeys.begin(), folderKeys.end(), key) != folderKeys.end()) {
				return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::DuplicateWorkspaceFolderIdentity);
			}
			folderKeys.push_back(key);
			folders.emplace_back(std::move(*canonical), descriptor.displayName);
		}
		const auto configKey = platform::uri::UriIdentityService::MakeComparisonKey(*workspaceConfig);
		const auto identity = MakeIdentity(config::EWorkspaceKind::Workspace, request.windowInstanceIdentity, configKey, folderKeys);
		if (configKey.empty() || !identity) return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidWorkspaceConfigUri);
		workspace = { 1, 0, config::EWorkspaceKind::Workspace, std::move(*workspaceConfig),
			std::move(folders), *identity };
	} else {
		const auto identity = MakeIdentity(config::EWorkspaceKind::Empty, request.windowInstanceIdentity, std::nullopt, {});
		if (!identity) return WorkbenchBootstrapResult(EWorkbenchBootstrapStatus::InvalidWindowInstanceIdentity);
		workspace = { 1, 0, config::EWorkspaceKind::Empty, std::nullopt, {}, *identity };
	}

	return WorkbenchBootstrapResult{ WorkbenchBootstrapContext(std::move(request.controlProfile), std::move(request.userDataProfile),
			std::move(request.windowInstanceIdentity), std::move(workspace),
			std::move(initialDocument), std::move(terminalDirectory)) };
}

} // namespace workbench
