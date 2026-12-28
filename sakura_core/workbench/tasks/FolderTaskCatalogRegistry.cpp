/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/tasks/FolderTaskCatalogRegistry.h"

#include <sakura/uri/UriIdentity.h>

#include <algorithm>
#include <exception>
#include <set>
#include <utility>

namespace workbench::tasks {
namespace {

constexpr std::size_t kMaximumWorkspaceFolders = 64U;

FolderTaskCatalogRegistryResult Failure(EFolderTaskCatalogRegistryStatus status, const char* diagnostic) noexcept
{
	return { status, diagnostic };
}

std::uint64_t EffectiveGeneration(
	const config::WorkspaceContextSnapshot& workspace,
	const workspace::WorkspaceArtifactDocumentServiceSnapshot& artifacts) noexcept
{
	return (std::max)(workspace.Generation(), artifacts.generation);
}

} // namespace

TaskCommandSelection SelectTaskCommandCandidates(
	std::vector<FolderTaskCatalogSnapshot> folders, std::wstring_view group)
{
	std::vector<TaskConfigurationDefinition> candidates;
	std::set<std::wstring> sources;
	bool defaultsOnly = false;
	for (auto& folder : folders) {
		auto catalog = std::move(folder).Catalog();
		// Several folders can select the very same workspace-file fallback.
		if (catalog.Stopped() || !catalog.SourceUri()
			|| !sources.insert(platform::uri::UriIdentityService::MakeComparisonKey(*catalog.SourceUri())).second) continue;
		for (auto& task : std::move(catalog).Definitions()) {
			if (!task.IsRunnable()) continue;
			if (!group.empty()) {
				if (!task.Group() || task.Group()->Id() != group) continue;
				if (defaultsOnly && !task.Group()->IsDefault()) continue;
				if (!defaultsOnly && task.Group()->IsDefault()) {
					candidates.clear();
					defaultsOnly = true;
				}
			}
			candidates.push_back(std::move(task));
		}
	}
	const bool runDirectly = candidates.size() == 1 && (group.empty() || defaultsOnly);
	return { std::move(candidates), runDirectly };
}

TaskConfigurationCatalogResult CFolderTaskCatalogRegistry::Slot::Load(
	const workspace::TasksDocumentSnapshot& selected)
{
	if (!selected.document) return { ETaskConfigurationCatalogStatus::Cleared, {} };
	auto identity = platform::uri::UriIdentityService::MakeComparisonKey(selected.document->resource);
	if (identity.empty()) {
		return { ETaskConfigurationCatalogStatus::InvalidArtifact, "selected tasks document identity is invalid" };
	}
	const auto applied = m_catalog.Apply(selected);
	if (applied.Succeeded()) {
		m_identity = std::move(identity);
		m_generation = selected.document->generation;
		m_revision = selected.document->revision;
	}
	return applied;
}

bool CFolderTaskCatalogRegistry::Slot::SameSelection(const Slot& other) const noexcept
{
	// The canonical folder identity is already the map key. Equivalent URI
	// spellings do not change the topology or the selected source fence.
	return m_identity == other.m_identity && m_generation == other.m_generation && m_revision == other.m_revision;
}

FolderTaskCatalogRegistryResult CFolderTaskCatalogRegistry::Reconcile(
	const config::WorkspaceContextSnapshot& context,
	const workspace::CWorkspaceArtifactDocumentService& artifacts)
{
	if (m_registry.Read([](const Registry& registry) { return registry.stopped; })) {
		return Failure(EFolderTaskCatalogRegistryStatus::Stopped, "folder task catalog registry is stopped");
	}

	return platform::foundation::CallbackBoundary::Invoke([&]() -> FolderTaskCatalogRegistryResult {
		try {
			std::vector<std::pair<std::wstring, platform::uri::Uri>> folders;
			if (context.Kind() != config::EWorkspaceKind::Empty) {
				if (context.Folders().size() > kMaximumWorkspaceFolders) {
					return Failure(EFolderTaskCatalogRegistryStatus::TooManyFolders, "workspace folder limit exceeded");
				}
				folders.reserve(context.Folders().size());
				std::set<std::wstring, std::less<>> folderIdentities;
				for (const auto& folder : context.Folders()) {
					const auto identity = platform::uri::UriIdentityService::MakeComparisonKey(folder.uri);
					if (identity.empty()) return Failure(EFolderTaskCatalogRegistryStatus::InvalidFolder, "workspace folder identity is invalid");
					if (!folderIdentities.emplace(identity).second) {
						return Failure(EFolderTaskCatalogRegistryStatus::DuplicateFolder, "workspace contains duplicate folder identities");
					}
					folders.emplace_back(identity, folder.uri);
				}
			}

			std::vector<platform::uri::Uri> folderUris;
			folderUris.reserve(folders.size());
			for (const auto& [identity, folderUri] : folders) {
				static_cast<void>(identity);
				folderUris.push_back(folderUri);
			}
			const auto batch = artifacts.TasksForFolders(folderUris);
			if (!batch.Succeeded() || batch.documents.size() != folders.size()) {
				return Failure(EFolderTaskCatalogRegistryStatus::CatalogRejected, "tasks batch snapshot was not accepted");
			}

			Slots nextSlots;
			for (std::size_t index = 0; index < folders.size(); ++index) {
				const auto& [identity, folderUri] = folders[index];
				const auto [slot, inserted] = nextSlots.try_emplace(identity, folderUri);
				if (!inserted) {
					return Failure(EFolderTaskCatalogRegistryStatus::DuplicateFolder, "workspace contains duplicate folder identities");
				}
				const auto applied = slot->second.Load(batch.documents[index]);
				if (!applied.Succeeded()) {
					return { EFolderTaskCatalogRegistryStatus::CatalogRejected, applied.diagnostic };
				}
			}

			const auto effectiveGeneration = EffectiveGeneration(context, batch.service);
			// Publish every slot and its generation together. The old catalogs
			// are released from nextSlots after the transaction has ended.
			return m_registry.Write([&](Registry& registry) -> FolderTaskCatalogRegistryResult {
				if (registry.stopped) return Failure(EFolderTaskCatalogRegistryStatus::Stopped, "folder task catalog registry is stopped");
				if (registry.generation == effectiveGeneration && IsEquivalent(registry.slots, nextSlots)) {
					return { EFolderTaskCatalogRegistryStatus::NoChange, {} };
				}
				registry.generation = effectiveGeneration;
				++registry.revision;
				registry.slots.swap(nextSlots);
				return { EFolderTaskCatalogRegistryStatus::Applied, {} };
			});
		} catch (const std::exception& exception) {
			return { EFolderTaskCatalogRegistryStatus::Exception, exception.what() };
		}
	}, [&]() -> FolderTaskCatalogRegistryResult {
		return Failure(EFolderTaskCatalogRegistryStatus::Exception, "unknown folder task catalog registry failure");
	});
}

FolderTaskCatalogRegistryResult CFolderTaskCatalogRegistry::Stop() noexcept
{
	return m_registry.Write([](Registry& registry) -> FolderTaskCatalogRegistryResult {
		if (registry.stopped) return Failure(EFolderTaskCatalogRegistryStatus::Stopped, "folder task catalog registry is stopped");
		registry.stopped = true;
		for (auto& entry : registry.slots) {
			entry.second.Stop();
		}
		registry.slots.clear();
		++registry.revision;
		return { EFolderTaskCatalogRegistryStatus::Applied, "folder task catalog registry stopped" };
	});
}

FolderTaskCatalogRegistrySnapshot CFolderTaskCatalogRegistry::Snapshot() const
{
	return m_registry.Read([](const Registry& registry) {
		std::vector<FolderTaskCatalogSnapshot> folders;
		folders.reserve(registry.slots.size());
		for (const auto& entry : registry.slots) folders.push_back(entry.second.Snapshot());
		return FolderTaskCatalogRegistrySnapshot{
			registry.generation, registry.revision, registry.stopped, std::move(folders) };
	});
}

std::optional<FolderTaskCatalogSnapshot> CFolderTaskCatalogRegistry::SnapshotForFolder(
	const platform::uri::Uri& folderUri) const
{
	const auto identity = platform::uri::UriIdentityService::MakeComparisonKey(folderUri);
	if (identity.empty()) return std::nullopt;
	return m_registry.Read([&](const Registry& registry) -> std::optional<FolderTaskCatalogSnapshot> {
		const auto found = registry.slots.find(identity);
		if (found == registry.slots.end()) return std::nullopt;
		return found->second.Snapshot();
	});
}

bool CFolderTaskCatalogRegistry::IsEquivalent(const Slots& left, const Slots& right) noexcept
{
	// Both maps have the same canonical ordering. Compare each slot once.
	return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(),
		[](const auto& a, const auto& b) {
			return a.first == b.first && a.second.SameSelection(b.second);
		});
}

} // namespace workbench::tasks
