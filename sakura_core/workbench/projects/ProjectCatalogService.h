/*! @file
 * @brief Profile-scoped saved Project catalog.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/identity/RemoteIdentity.h"
#include <sakura/uri/UriIdentity.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace workbench::projects {

inline constexpr std::size_t kMaximumProjects = 64;
inline constexpr std::uint32_t kProjectCatalogSchemaVersion = 2;

enum class EProjectKind : std::uint8_t {
	Folder,
	Workspace,
};

//! A Project is a saved navigation entry. It never owns or replaces the active
//! WorkspaceContext; opening its URI goes through the existing workspace path.
struct ProjectEntry final {
	EProjectKind kind{ EProjectKind::Folder };
	platform::uri::Uri uri;
	std::optional<std::wstring> label;
	//! Required for vscode-remote only. Carries the previously accepted
	//! account and root, not session state or credentials.
	std::optional<remote::RemoteProjectIdentity> remoteIdentity;
};

//! Use for page selection and branch caches. An authority may be shared
//! between users, and its spelling and POSIX path are case-sensitive.
[[nodiscard]] std::wstring ProjectComparisonKey(const ProjectEntry& project);

enum class EProjectCatalogOutcome : std::uint8_t {
	Succeeded,
	Failed,
};

enum class EProjectCatalogState : std::uint8_t {
	Unloaded,
	Ready,
	Unavailable,
};

struct ProjectCatalogResult final {
	EProjectCatalogOutcome outcome{ EProjectCatalogOutcome::Failed };
	std::string diagnostic;
};

enum class EProjectCatalogStoreLoadStatus : std::uint8_t {
	Succeeded,
	NotFound,
	Unavailable,
	Failed,
};

struct ProjectCatalogStoreLoadResult final {
	EProjectCatalogStoreLoadStatus status{ EProjectCatalogStoreLoadStatus::Failed };
	std::optional<std::string> payload;
	std::string diagnostic;
};

enum class EProjectCatalogStoreSaveStatus : std::uint8_t {
	Succeeded,
	Unavailable,
	Conflict,
	Failed,
};

struct ProjectCatalogStoreSaveResult final {
	EProjectCatalogStoreSaveStatus status{ EProjectCatalogStoreSaveStatus::Failed };
	std::string diagnostic;
};

class IProjectCatalogStore {
public:
	virtual ~IProjectCatalogStore() = default;
	virtual ProjectCatalogStoreLoadResult Load() = 0;
	virtual ProjectCatalogStoreSaveResult Save(std::string payload) = 0;
};

//! #416: the outcome of the pure reorder. `Moved` carries the new order;
//! every other status leaves the input unchanged and must write nothing.
enum class EProjectMoveStatus : std::uint8_t {
	Moved,
	Unchanged,
	UnknownProject,
	UnknownTarget,
};

struct ProjectMoveResult final {
	EProjectMoveStatus status{ EProjectMoveStatus::UnknownProject };
	std::vector<ProjectEntry> entries;
};

//! #416: move `project` so it sits immediately before `before`, or at the end
//! when `before` is empty. Both are addressed by identity, never by index, so a
//! reload that inserted or removed other Projects keeps the same meaning.
//! Moving a Project before itself, or to the place it already holds, is
//! `Unchanged`. A pure function over the entries; it never touches a store.
[[nodiscard]] ProjectMoveResult MoveProjectEntry(const std::vector<ProjectEntry>& entries,
	const platform::uri::Uri& project, const std::optional<platform::uri::Uri>& before);
[[nodiscard]] ProjectMoveResult MoveProjectEntry(const std::vector<ProjectEntry>& entries,
	const ProjectEntry& project, const std::optional<ProjectEntry>& before);

class IProjectCatalogService {
public:
	virtual ~IProjectCatalogService() = default;
	virtual ProjectCatalogResult Load() = 0;
	[[nodiscard]] virtual EProjectCatalogState State() const noexcept = 0;
	[[nodiscard]] virtual std::vector<ProjectEntry> Snapshot() const = 0;
	//! Promote only a Folder or Workspace which has crossed the workbench ready
	//! boundary. Reopening an existing Project updates it without reordering it.
	virtual ProjectCatalogResult RecordSuccessfulOpen(ProjectEntry entry) = 0;
	//! Remote operations must address a bound entry. A bare URI cannot
	//! distinguish accounts or a replacement folder at the same path.
	virtual ProjectCatalogResult Remove(const ProjectEntry& project) = 0;
	ProjectCatalogResult Remove(const platform::uri::Uri& uri);
	//! #416: reorder by identity (see MoveProjectEntry). An unchanged order writes
	//! nothing. A Conflict reloads and applies once; when the reloaded catalog no
	//! longer holds `project` or `before`, the move fails and writes nothing.
	virtual ProjectCatalogResult Move(const ProjectEntry& project,
		const std::optional<ProjectEntry>& before) = 0;
	ProjectCatalogResult Move(const platform::uri::Uri& project,
		const std::optional<platform::uri::Uri>& before);
};

class CProjectCatalogService final : public IProjectCatalogService {
public:
	explicit CProjectCatalogService(std::unique_ptr<IProjectCatalogStore> store) noexcept;

	ProjectCatalogResult Load() override;
	[[nodiscard]] EProjectCatalogState State() const noexcept override { return m_state; }
	[[nodiscard]] std::vector<ProjectEntry> Snapshot() const override;
	ProjectCatalogResult RecordSuccessfulOpen(ProjectEntry entry) override;
	using IProjectCatalogService::Remove;
	using IProjectCatalogService::Move;
	ProjectCatalogResult Remove(const ProjectEntry& project) override;
	ProjectCatalogResult Move(const ProjectEntry& project,
		const std::optional<ProjectEntry>& before) override;

	[[nodiscard]] static std::optional<ProjectEntry> Normalize(ProjectEntry entry);

private:
	[[nodiscard]] static std::optional<std::vector<ProjectEntry>> Decode(
		std::string_view payload, std::string& diagnostic);
	[[nodiscard]] static std::optional<std::string> Encode(
		const std::vector<ProjectEntry>& entries);
	[[nodiscard]] ProjectCatalogStoreSaveResult SaveEntries(
		const std::vector<ProjectEntry>& entries);

	std::unique_ptr<IProjectCatalogStore> m_store;
	std::vector<ProjectEntry> m_entries;
	EProjectCatalogState m_state{ EProjectCatalogState::Unloaded };
};

} // namespace workbench::projects
