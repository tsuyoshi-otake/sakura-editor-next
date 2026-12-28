/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include <sakura/serialization/JsoncDocument.h>
#include <sakura/uri/UriIdentity.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace workbench::workspace {

//! The well-known files in a VS Code workspace. Their contents are never
//! implicitly configuration settings merely because they are JSON/JSONC.
enum class EWorkspaceFileMember : std::uint8_t {
	Settings,
	Tasks,
	Launch,
};

//! Every document read for these members must retain the whole document. This
//! prevents task/debug data from entering IConfigurationService.
enum class EWorkspaceResourceContentMode : std::uint8_t {
	WholeDocument,
};

struct WorkspaceConfigurationFolder final {
	const platform::uri::Uri uri;
	const std::wstring displayName;
};

//! A typed value retained from a .code-workspace document. Settings is held
//! separately as an object because it alone can be adapted to configuration.
struct WorkspaceFileMemberDescriptor final {
	const EWorkspaceFileMember member = EWorkspaceFileMember::Tasks;
	const platform::serialization::JsoncValue value;
};

struct WorkspaceResourceDescriptor final {
	const EWorkspaceFileMember member = EWorkspaceFileMember::Settings;
	const platform::uri::Uri resource;
	const EWorkspaceResourceContentMode contentMode = EWorkspaceResourceContentMode::WholeDocument;
};

enum class EWorkspaceConfigurationDiagnosticCode : std::uint8_t {
	JsoncParseFailed,
	RootMustBeObject,
	FoldersMustBeArray,
	FolderMustBeObject,
	FolderMustSpecifyExactlyOneLocation,
	FolderPathMustBeString,
	FolderUriMustBeString,
	FolderNameMustBeString,
	UnsupportedFolderMember,
	InvalidFolderUri,
	InvalidFolderName,
	SettingsMustBeObject,
	MaximumFoldersExceeded,
	DuplicateFolderUri,
};

//! Diagnostics contain no raw path or URI text so workspace details never leak
//! into logs. Duplicate folders are non-fatal and keep the first descriptor.
struct WorkspaceConfigurationDiagnostic final {
	const EWorkspaceConfigurationDiagnosticCode code = EWorkspaceConfigurationDiagnosticCode::JsoncParseFailed;
	const std::string message;
};

//! Parse each accepted document once. Readers can keep it after replacement
//! without copying the JSONC subtrees or observing a partially built model.
struct WorkspaceConfigurationDocument final {
	const std::vector<WorkspaceConfigurationFolder> folders;
	const std::optional<platform::serialization::JsoncValue::Object> settings;
	const std::vector<WorkspaceFileMemberDescriptor> fileMembers;
};

//! The runtime-owned, read-only view of one accepted `.code-workspace`
//! document. It deliberately retains settings and task/debug members in
//! different fields: only `document.settings` is eligible for the
//! configuration service.  Folder resource descriptors are metadata; reading
//! one never authorizes interpreting a sibling JSON document as settings.
struct WorkspaceFolderResourceSnapshot final {
	const WorkspaceConfigurationFolder folder;
	const std::vector<WorkspaceResourceDescriptor> resources;
};

struct WorkspaceConfigurationRuntimeSnapshot final {
	const std::uint64_t revision = 0;
	const std::optional<platform::uri::Uri> resource;
	const std::shared_ptr<const WorkspaceConfigurationDocument> document;
	const std::vector<WorkspaceFolderResourceSnapshot> folderResources;
};

struct WorkspaceConfigurationParseResult final {
	const std::shared_ptr<const WorkspaceConfigurationDocument> document;
	const std::vector<WorkspaceConfigurationDiagnostic> diagnostics;

	[[nodiscard]] bool Succeeded() const noexcept { return document != nullptr; }
};

} // namespace workbench::workspace
