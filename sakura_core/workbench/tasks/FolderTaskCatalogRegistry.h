/*! @file
 * @brief Folder-scoped coordinator for pure task configuration catalogs.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "config/WorkspaceContextTypes.h"
#include "platform/foundation/LockedModel.h"
#include "workbench/tasks/TaskConfigurationCatalog.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::tasks {

//! A copied folder-scoped value.  An empty catalog means that the folder is
//! known but neither its `.vscode/tasks.json` nor the workspace fallback has
//! an accepted Tasks document.  It is not a request to use another folder.
class FolderTaskCatalogSnapshot final {
public:
	FolderTaskCatalogSnapshot(platform::uri::Uri folder, TaskConfigurationCatalogSnapshot selected)
		: m_folderUri(std::move(folder)), m_catalog(std::move(selected)) {}

	[[nodiscard]] const platform::uri::Uri& FolderUri() const noexcept { return m_folderUri; }
	[[nodiscard]] const TaskConfigurationCatalogSnapshot& Catalog() const & noexcept { return m_catalog; }
	[[nodiscard]] TaskConfigurationCatalogSnapshot Catalog() && { return std::move(m_catalog); }

private:
	platform::uri::Uri m_folderUri;
	TaskConfigurationCatalogSnapshot m_catalog;
};

struct TaskCommandSelection final {
	const std::vector<TaskConfigurationDefinition> candidates{};
	const bool runDirectly{};
};

//! Empty group means Run Task. Build/test prefer the group's defaults across
//! all folders and bypass the picker only for a unique explicit default.
[[nodiscard]] TaskCommandSelection SelectTaskCommandCandidates(
	std::vector<FolderTaskCatalogSnapshot> folders, std::wstring_view group);

struct FolderTaskCatalogRegistrySnapshot final {
	//! The maximum current workspace/artifact generation observed at reconcile.
	const std::uint64_t generation = 0;
	//! Advances only when a caller-visible slot, generation, or stopped state changes.
	const std::uint64_t revision = 0;
	const bool stopped = false;
	//! Sorted by canonical URI identity, never by workspace-folder input order.
	const std::vector<FolderTaskCatalogSnapshot> folders;
};

enum class EFolderTaskCatalogRegistryStatus : std::uint8_t {
	Applied,
	NoChange,
	Stopped,
	TooManyFolders,
	InvalidFolder,
	DuplicateFolder,
	CatalogRejected,
	Exception,
};

struct FolderTaskCatalogRegistryResult final {
	FolderTaskCatalogRegistryResult() = default;
	FolderTaskCatalogRegistryResult(EFolderTaskCatalogRegistryStatus outcome, std::string detail) noexcept
		: status(outcome), m_diagnostic(std::move(detail)) {}

	const EFolderTaskCatalogRegistryStatus status = EFolderTaskCatalogRegistryStatus::Exception;
	[[nodiscard]] const std::string& Diagnostic() const noexcept { return m_diagnostic; }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EFolderTaskCatalogRegistryStatus::Applied
			|| status == EFolderTaskCatalogRegistryStatus::NoChange;
	}

private:
	std::string m_diagnostic;
};

//! Owns one pure CTaskConfigurationCatalog per explicit semantic workspace
//! folder.  It owns neither artifact-file reads/watchers nor the artifact
//! service lifecycle; callers reconcile it after an accepted topology or
//! artifact change.
class CFolderTaskCatalogRegistry final {
public:
	//! Rebuilds the complete folder set before publishing it.  One bounded
	//! `artifacts.TasksForFolders` snapshot supplies every exact folder selection
	//! and the matching artifact-service generation/stopped state.
	[[nodiscard]] FolderTaskCatalogRegistryResult Reconcile(
		const config::WorkspaceContextSnapshot& context,
		const workspace::CWorkspaceArtifactDocumentService& artifacts);
	//! Terminal: clears every slot.  Reconcile is rejected after Stop.
	[[nodiscard]] FolderTaskCatalogRegistryResult Stop() noexcept;
	[[nodiscard]] FolderTaskCatalogRegistrySnapshot Snapshot() const;
	//! Explicit folder lookup only; there is deliberately no global/default catalog.
	[[nodiscard]] std::optional<FolderTaskCatalogSnapshot> SnapshotForFolder(
		const platform::uri::Uri& folderUri) const;

private:
	//! Construct in a fresh map. A rejected selection discards the whole map
	//! before any reader can observe a catalog with a different source fence.
	class Slot final {
	public:
		explicit Slot(const platform::uri::Uri& uri) : m_folderUri(uri) {}
		[[nodiscard]] TaskConfigurationCatalogResult Load(const workspace::TasksDocumentSnapshot& selected);
		[[nodiscard]] bool SameSelection(const Slot& other) const noexcept;
		[[nodiscard]] FolderTaskCatalogSnapshot Snapshot() const { return { m_folderUri, m_catalog.Snapshot() }; }
		void Stop() noexcept { static_cast<void>(m_catalog.Stop()); }

	private:
		const platform::uri::Uri m_folderUri;
		std::wstring m_identity;
		std::uint64_t m_generation{};
		std::uint64_t m_revision{};
		CTaskConfigurationCatalog m_catalog;
	};

	using Slots = std::map<std::wstring, Slot, std::less<>>;
	[[nodiscard]] static bool IsEquivalent(const Slots& left, const Slots& right) noexcept;

	class Registry final {
		friend class CFolderTaskCatalogRegistry;
		std::uint64_t generation = 0;
		std::uint64_t revision = 0;
		bool stopped = false;
		Slots slots;
	};
	platform::foundation::LockedModel<Registry> m_registry;
};

} // namespace workbench::tasks
