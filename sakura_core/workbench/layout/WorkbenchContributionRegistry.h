/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <cstdint>
#include <algorithm>
#include <array>
#include <memory>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace workbench::layout {

enum class EViewContainerLocation : std::uint8_t {
	Sidebar,
	Panel,
	AuxiliaryBar,
};

//! Reserved Activity Bar band for extension-contributed ViewContainers.
//!
//! A package declares its own `order`, but that number is only the package's
//! opinion about its own icons. It carries no authority over where the editor's
//! own navigation sits, so every extension-contributed container is folded into
//! a band that starts below Source Control. Without the fold a package that
//! declares `"order": 0` silently pushes itself above Explorer.
inline constexpr std::int32_t kExtensionViewContainerOrderBase = 1'000;
//! Widest declared order the band accepts. Manifest parsing already refuses
//! anything outside +-10'000; a negative declaration folds onto the band floor.
inline constexpr std::int32_t kMaximumDeclaredViewContainerOrder = 10'000;
//! Built-in Extensions keeps the last Activity Bar seat, below the whole band.
inline constexpr std::int32_t kExtensionsViewContainerOrder = 100'000;

//! ViewContainers that are the editor's own navigation despite shipping as
//! packages. Projects is the workspace switcher the editor opens with, so it
//! belongs beside Explorer rather than behind Source Control; the band would
//! otherwise push the editor's own entry point below every built-in. The list is
//! the host's, not a manifest field, so no installed package can join it.
inline constexpr std::array<std::string_view, 1> kFirstPartyNavigationViewContainers{
	std::string_view("sakura.view.projects"),
};

//! Whether this container's declared order is honoured literally.
[[nodiscard]] inline bool IsFirstPartyNavigationViewContainer(std::string_view id) noexcept
{
	return std::find(kFirstPartyNavigationViewContainers.begin(),
		kFirstPartyNavigationViewContainers.end(), id) != kFirstPartyNavigationViewContainers.end();
}

//! Folds one declared order into the reserved band, preserving relative order.
[[nodiscard]] constexpr std::int32_t ExtensionViewContainerOrder(std::int32_t declared) noexcept
{
	return kExtensionViewContainerOrderBase
		+ std::clamp(declared, std::int32_t{ 0 }, kMaximumDeclaredViewContainerOrder);
}

//! Bounded destination contract for one ViewContainer contribution.
class SupportedViewContainerLocations final {
public:
	constexpr SupportedViewContainerLocations() noexcept = default;
	constexpr SupportedViewContainerLocations(
		std::initializer_list<EViewContainerLocation> locations) noexcept
	{
		for (const auto location : locations) {
			const auto bit = BitFor(location);
			if (bit == 0) m_bits |= kInvalidBit;
			else m_bits |= bit;
		}
	}

	[[nodiscard]] constexpr bool Contains(EViewContainerLocation location) const noexcept
	{
		const auto bit = BitFor(location);
		return bit != 0 && (m_bits & kInvalidBit) == 0 && (m_bits & bit) != 0;
	}
	[[nodiscard]] constexpr bool IsValid() const noexcept
	{
		return (m_bits & kInvalidBit) == 0 && (m_bits & kLocationBits) != 0;
	}
	[[nodiscard]] constexpr bool operator==(const SupportedViewContainerLocations& other) const noexcept
	{
		// Preserve the invalid bit too. An unsupported declaration is never
		// interchangeable with its subset of recognized locations.
		return m_bits == other.m_bits;
	}

private:
	static constexpr std::uint8_t kSidebarBit = 1U << 0;
	static constexpr std::uint8_t kPanelBit = 1U << 1;
	static constexpr std::uint8_t kAuxiliaryBarBit = 1U << 2;
	static constexpr std::uint8_t kLocationBits = kSidebarBit | kPanelBit | kAuxiliaryBarBit;
	static constexpr std::uint8_t kInvalidBit = 1U << 7;

	[[nodiscard]] static constexpr std::uint8_t BitFor(EViewContainerLocation location) noexcept
	{
		switch (location) {
		case EViewContainerLocation::Sidebar: return kSidebarBit;
		case EViewContainerLocation::Panel: return kPanelBit;
		case EViewContainerLocation::AuxiliaryBar: return kAuxiliaryBarBit;
		}
		return 0;
	}

	std::uint8_t m_bits{};
};

class WorkbenchPartDescriptor {
public:
	WorkbenchPartDescriptor() = default;
	WorkbenchPartDescriptor(std::string id, std::string title, bool supportsVisibility = true)
		: m_id(std::move(id)), m_title(std::move(title)), m_supportsVisibility(supportsVisibility)
	{
	}

	[[nodiscard]] const std::string& Id() const noexcept { return m_id; }
	[[nodiscard]] const std::string& Title() const noexcept { return m_title; }
	[[nodiscard]] bool SupportsVisibility() const noexcept { return m_supportsVisibility; }
	[[nodiscard]] bool operator==(const WorkbenchPartDescriptor& other) const noexcept
	{
		return m_id == other.m_id && m_title == other.m_title && m_supportsVisibility == other.m_supportsVisibility;
	}

private:
	std::string m_id;
	std::string m_title;
	bool m_supportsVisibility{ true };
};

struct WorkbenchViewContainerDescriptor final {
	const std::string id{};
	const std::string title{};
	const EViewContainerLocation location{ EViewContainerLocation::Sidebar };
	const std::int32_t order{};
	const std::string icon{};
	const bool hideIfEmpty{};
	const SupportedViewContainerLocations supportedLocations{};
	[[nodiscard]] bool operator==(const WorkbenchViewContainerDescriptor& other) const noexcept
	{
		return id == other.id && title == other.title && location == other.location && order == other.order
			&& icon == other.icon && hideIfEmpty == other.hideIfEmpty && supportedLocations == other.supportedLocations;
	}
};

struct WorkbenchViewDescriptor final {
	const std::string id{};
	const std::string containerId{};
	const std::string title{};
	const std::int32_t order{};
	const bool canToggleVisibility{ true };
	const bool canMove{ true };
	//! Empty for product-owned built-ins. Extension-contributed native Views use
	//! a stable host provider id that the page projection resolves.
	const std::string provider{};
	[[nodiscard]] bool operator==(const WorkbenchViewDescriptor& other) const noexcept
	{
		return std::tie(id, containerId, title, order, canToggleVisibility, canMove, provider)
			== std::tie(other.id, other.containerId, other.title, other.order,
				other.canToggleVisibility, other.canMove, other.provider);
	}
};

class RegisteredWorkbenchPart final {
public:
	explicit RegisteredWorkbenchPart(WorkbenchPartDescriptor descriptor) : m_descriptor(std::move(descriptor)) {}
	[[nodiscard]] const WorkbenchPartDescriptor& Descriptor() const noexcept { return m_descriptor; }

private:
	WorkbenchPartDescriptor m_descriptor;
};

//! A native-issued, process-local identity. Empty/zero denotes a built-in.
//! Generations never enter a durable layout memento.
class WorkbenchContributionOwner final {
public:
	WorkbenchContributionOwner() = default;
	WorkbenchContributionOwner(std::string id, std::uint64_t generation) noexcept
		: m_id(std::move(id)), m_generation(generation) {}
	[[nodiscard]] const std::string& Id() const noexcept { return m_id; }
	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] bool IsBuiltIn() const noexcept { return m_id.empty() && m_generation == 0; }
	[[nodiscard]] bool operator==(const WorkbenchContributionOwner& other) const noexcept
	{
		return m_id == other.m_id && m_generation == other.m_generation;
	}
private:
	std::string m_id;
	std::uint64_t m_generation{};
};

//! The declaration and its issuing owner have one lifetime. A candidate
//! copies the existing registrations without duplicating their strings.
//! Reordering or revoking registrations never assigns to a declaration.
template<class Declaration>
class RegisteredWorkbenchContribution final {
public:
	explicit RegisteredWorkbenchContribution(const Declaration& descriptor)
		: RegisteredWorkbenchContribution(descriptor, {}) {}
	RegisteredWorkbenchContribution(const Declaration& descriptor, WorkbenchContributionOwner owner)
		: m_descriptor(std::make_shared<const Declaration>(descriptor)), m_owner(std::move(owner)) {}

	[[nodiscard]] const Declaration& Descriptor() const noexcept { return *m_descriptor; }
	[[nodiscard]] const WorkbenchContributionOwner& Owner() const noexcept { return m_owner; }

private:
	std::shared_ptr<const Declaration> m_descriptor;
	WorkbenchContributionOwner m_owner;
};

using RegisteredWorkbenchViewContainer = RegisteredWorkbenchContribution<WorkbenchViewContainerDescriptor>;
using RegisteredWorkbenchView = RegisteredWorkbenchContribution<WorkbenchViewDescriptor>;

//! The registry owns mutation. Consumers may supply an entire alternative
//! input to validation, but never change the membership of a published batch.
struct WorkbenchContributionSnapshot final {
	WorkbenchContributionSnapshot() = default;
	WorkbenchContributionSnapshot(std::uint64_t version, std::vector<RegisteredWorkbenchPart> registeredParts,
		std::vector<RegisteredWorkbenchViewContainer> containers, std::vector<RegisteredWorkbenchView> registeredViews,
		std::vector<WorkbenchContributionOwner> registeredOwners) noexcept
		: revision(version), parts(std::move(registeredParts)), viewContainers(std::move(containers)),
		  views(std::move(registeredViews)), owners(std::move(registeredOwners)) {}

	[[nodiscard]] std::uint64_t Revision() const noexcept { return revision; }
	[[nodiscard]] const auto& Parts() const & noexcept { return parts; }
	[[nodiscard]] const auto& ViewContainers() const & noexcept { return viewContainers; }
	[[nodiscard]] const auto& Views() const & noexcept { return views; }
	[[nodiscard]] const auto& Owners() const & noexcept { return owners; }
	//! Loops over a temporary registry.Snapshot() must retain the selected range.
	[[nodiscard]] auto Parts() && noexcept { return std::move(parts); }
	[[nodiscard]] auto ViewContainers() && noexcept { return std::move(viewContainers); }
	[[nodiscard]] auto Views() && noexcept { return std::move(views); }
	[[nodiscard]] auto Owners() && noexcept { return std::move(owners); }

private:
	friend class WorkbenchContributionRegistry;
	std::uint64_t revision{ 1 };
	std::vector<RegisteredWorkbenchPart> parts;
	std::vector<RegisteredWorkbenchViewContainer> viewContainers;
	std::vector<RegisteredWorkbenchView> views;
	std::vector<WorkbenchContributionOwner> owners;
};

enum class EWorkbenchContributionChangeStatus : std::uint8_t {
	Prepared, Committed, Invalid, Conflict, Exhausted, Failed, Unsupported,
};

class WorkbenchContributionRegistry;

//! An unpublished catalog candidate. Destruction aborts preparation. Consumers
//! may validate native page/layout candidates against its immutable snapshot.
class PreparedWorkbenchContributions final {
public:
	[[nodiscard]] const WorkbenchContributionSnapshot& Snapshot() const noexcept { return m_snapshot; }
private:
	friend class WorkbenchContributionRegistry;
	WorkbenchContributionSnapshot m_snapshot;
	std::uint64_t m_baseRevision{};
	std::uint64_t m_lastGeneration{};
	const WorkbenchContributionRegistry* m_registry{};
};

class PrepareWorkbenchContributionsResult final {
public:
	PrepareWorkbenchContributionsResult(EWorkbenchContributionChangeStatus outcome,
		std::unique_ptr<PreparedWorkbenchContributions> change) noexcept
		: status(outcome), m_change(std::move(change)) {}

	const EWorkbenchContributionChangeStatus status;
	[[nodiscard]] const PreparedWorkbenchContributions* Change() const noexcept { return m_change.get(); }
	//! The only transfer of publication rights. A second take yields no candidate.
	[[nodiscard]] std::unique_ptr<PreparedWorkbenchContributions> TakeChange() && noexcept
	{
		return status == EWorkbenchContributionChangeStatus::Prepared ? std::move(m_change) : nullptr;
	}
private:
	std::unique_ptr<PreparedWorkbenchContributions> m_change;
};

//! Catalog access and publication are serialized by the native composition
//! owner. Preparation does not mutate the live catalog or invoke callbacks.
class WorkbenchContributionRegistry final {
public:
	WorkbenchContributionRegistry();

	//! Callers retain this revision even if the next commit removes its owner.
	[[nodiscard]] WorkbenchContributionSnapshot Snapshot() const
	{
		return WorkbenchContributionSnapshot{ m_snapshot };
	}
	//! Non-reserving suggestion for serialized composition. Zero means exhausted;
	//! preparing and committing still enforce the catalog revision fence.
	[[nodiscard]] std::uint64_t NextOwnerGeneration() const noexcept;
	//! Atomically appends one validated startup batch. Runtime registration after
	//! native page creation is deliberately unsupported by this checkpoint.
	[[nodiscard]] bool RegisterExtensionContributions(
		std::span<const WorkbenchViewContainerDescriptor> containers,
		std::span<const WorkbenchViewDescriptor> views);
	//! expectedGeneration zero means the owner must be absent. A replacement
	//! generation must exceed every generation previously committed here, even
	//! after disposal. Parallel preparations may conflict and are never retried.
	[[nodiscard]] PrepareWorkbenchContributionsResult PrepareOwnerReplacement(
		WorkbenchContributionOwner replacement, std::uint64_t expectedGeneration,
		std::span<const WorkbenchViewContainerDescriptor> containers,
		std::span<const WorkbenchViewDescriptor> views) const noexcept;
	[[nodiscard]] PrepareWorkbenchContributionsResult PrepareOwnerDisposal(
		const WorkbenchContributionOwner& owner) const noexcept;
	//! Revocation has no allocation or callbacks. Registration reserves revision
	//! capacity for the removal of every live owner, including allocation failure.
	[[nodiscard]] EWorkbenchContributionChangeStatus DisposeOwner(
		const WorkbenchContributionOwner& owner) noexcept;
	//! Preflights the allocation-free commit so native page and catalog
	//! candidates can verify both revision fences before either is published.
	[[nodiscard]] bool CanCommit(const PreparedWorkbenchContributions& change) const noexcept;
	[[nodiscard]] EWorkbenchContributionChangeStatus Commit(
		std::unique_ptr<PreparedWorkbenchContributions> change) noexcept;
	[[nodiscard]] bool IsOwnerCurrent(const WorkbenchContributionOwner& owner) const noexcept;
	[[nodiscard]] static bool IsValidStableId(std::string_view value) noexcept;
	//! Maps a manifest ViewContainer icon to the descriptor icon: the name of a
	//! `$(codicon)` ThemeIcon, or a bounded package-relative image path kept
	//! verbatim (codicon names never contain '/'). The path names an entry of
	//! the host's compiled-in icon vocabulary; no package file is ever read.
	//! Returns nullopt for anything else, the SENP manifest rule mirrored.
	[[nodiscard]] static std::optional<std::string> ContainerIconName(std::string_view manifestIcon);
	[[nodiscard]] static bool IsValidViewContainerDescriptor(
		const WorkbenchViewContainerDescriptor& descriptor) noexcept;
	//! Validates the complete batch before any consumer can register a partial index.
	[[nodiscard]] static bool IsValidContributionSnapshot(
		const WorkbenchContributionSnapshot& snapshot) noexcept;

private:
	static void EraseOwner(WorkbenchContributionSnapshot& snapshot, const WorkbenchContributionOwner& owner) noexcept;
	WorkbenchContributionSnapshot m_snapshot;
	bool m_extensionBatchRegistered = false;
	std::uint64_t m_lastOwnerGeneration{};
};

} // namespace workbench::layout
