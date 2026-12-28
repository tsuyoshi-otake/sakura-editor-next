/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "workbench/layout/WorkbenchContributionRegistry.h"
#include "workbench/layout/WorkbenchIds.h"
#include "workbench/layout/WorkbenchLayoutStateService.h"

namespace workbench::layout {

struct WorkbenchLayoutStateServiceTestAccess {
	static void SetTransactionChangeHook(WorkbenchLayoutStateService& service,
		std::function<bool(std::size_t)> hook)
	{
		service.m_transactionChangeHookForTesting = std::move(hook);
	}
};

namespace {

WorkbenchContributionSnapshot Contribute(WorkbenchContributionRegistry& registry)
{
	const auto snapshot = registry.Snapshot();
	auto containers = snapshot.ViewContainers();
	auto views = snapshot.Views();
	containers.emplace_back(WorkbenchViewContainerDescriptor{
		.id = "sample.movable", .title = "Movable", .location = EViewContainerLocation::Sidebar, .order = 40,
		.supportedLocations = { EViewContainerLocation::Sidebar, EViewContainerLocation::Panel } });
	containers.emplace_back(WorkbenchViewContainerDescriptor{
		.id = "sample.fixed", .title = "Fixed", .location = EViewContainerLocation::Panel, .order = 50,
		.supportedLocations = { EViewContainerLocation::Panel } });
	views.emplace_back(WorkbenchViewDescriptor{
		.id = "sample.movable.view", .containerId = "sample.movable", .title = "Movable view", .order = 20,
		.canToggleVisibility = true, .canMove = true });
	views.emplace_back(WorkbenchViewDescriptor{
		.id = "sample.fixed.view", .containerId = "sample.fixed", .title = "Fixed view", .order = 10,
		.canToggleVisibility = false, .canMove = false });
	return { snapshot.Revision(), snapshot.Parts(), std::move(containers), std::move(views), snapshot.Owners() };
}

const WorkbenchViewContainerDescriptor& ContainerDescriptor(
	const WorkbenchContributionSnapshot& snapshot, std::string_view id)
{
	const auto found = std::find_if(snapshot.ViewContainers().begin(), snapshot.ViewContainers().end(),
		[id](const auto& value) { return value.Descriptor().id == id; });
	EXPECT_NE(snapshot.ViewContainers().end(), found);
	return found->Descriptor();
}

WorkbenchContributionSnapshot ExplorerAt(const WorkbenchContributionSnapshot& original,
	EViewContainerLocation location, SupportedViewContainerLocations supported)
{
	auto containers = original.ViewContainers();
	const auto item = std::ranges::find_if(containers, [](const auto& registered) {
		return registered.Descriptor().id == ids::viewContainer::Explorer;
	});
	if (item != containers.end()) {
		const auto& source = item->Descriptor();
		*item = RegisteredWorkbenchViewContainer{
			{ source.id, source.title, location, source.order, source.icon, source.hideIfEmpty, supported }, item->Owner() };
	}
	return { original.Revision(), original.Parts(), std::move(containers), original.Views(), original.Owners() };
}

void ExpectSameSnapshot(const WorkbenchLayoutStateSnapshot& expected,
	const WorkbenchLayoutStateSnapshot& actual)
{
	EXPECT_EQ(expected.SchemaVersion(), actual.SchemaVersion());
	EXPECT_EQ(expected.ContainerOrderBaseline(), actual.ContainerOrderBaseline());
	EXPECT_EQ(expected.Generation(), actual.Generation());
	EXPECT_EQ(expected.Revision(), actual.Revision());
	EXPECT_EQ(expected.Parts(), actual.Parts());
	EXPECT_EQ(expected.Containers(), actual.Containers());
	EXPECT_EQ(expected.Views(), actual.Views());
	EXPECT_EQ(expected.ActiveContainers(), actual.ActiveContainers());
	EXPECT_EQ(expected.PanelAlignment(), actual.PanelAlignment());
	EXPECT_EQ(expected.Focus(), actual.Focus());
}

const WorkbenchPartState& Part(const WorkbenchLayoutStateSnapshot& snapshot, std::string_view id)
{
	const auto found = std::find_if(snapshot.Parts().begin(), snapshot.Parts().end(), [id](const auto& value) { return value.PartId() == id; });
	EXPECT_NE(snapshot.Parts().end(), found);
	return *found;
}

const WorkbenchViewContainerState& Container(const WorkbenchLayoutStateSnapshot& snapshot, std::string_view id)
{
	const auto found = std::find_if(snapshot.Containers().begin(), snapshot.Containers().end(), [id](const auto& value) { return value.ContainerId() == id; });
	EXPECT_NE(snapshot.Containers().end(), found);
	return *found;
}

const WorkbenchViewState& View(const WorkbenchLayoutStateSnapshot& snapshot, std::string_view id)
{
	const auto found = std::find_if(snapshot.Views().begin(), snapshot.Views().end(), [id](const auto& value) { return value.ViewId() == id; });
	EXPECT_NE(snapshot.Views().end(), found);
	return *found;
}

bool HasPart(const WorkbenchLayoutStateSnapshot& snapshot, std::string_view id)
{
	return std::any_of(snapshot.Parts().begin(), snapshot.Parts().end(), [id](const auto& value) { return value.PartId() == id; });
}

bool HasContainer(const WorkbenchLayoutStateSnapshot& snapshot, std::string_view id)
{
	return std::any_of(snapshot.Containers().begin(), snapshot.Containers().end(), [id](const auto& value) { return value.ContainerId() == id; });
}

bool HasView(const WorkbenchLayoutStateSnapshot& snapshot, std::string_view id)
{
	return std::any_of(snapshot.Views().begin(), snapshot.Views().end(), [id](const auto& value) { return value.ViewId() == id; });
}

std::vector<WorkbenchLayoutTransactionChange> AtomicLayoutChanges()
{
	return {
		WorkbenchLayoutSetPartVisibilityChange{
			.partId = std::string(ids::part::Auxiliarybar), .visible = true },
		WorkbenchLayoutMoveContainerChange{
			.containerId = std::string(ids::viewContainer::Explorer),
			.location = EWorkbenchViewContainerLocation::AuxiliaryBar, .order = 72 },
		WorkbenchLayoutActivateViewChange{ .viewId = std::string(ids::view::Outline) },
		WorkbenchLayoutSetFocusChange{ .focus = {
			std::string(ids::part::Auxiliarybar),
			std::string(ids::viewContainer::Explorer),
			std::string(ids::view::Outline),
		} },
	};
}

TEST(WorkbenchLayoutStateService, EditingADetachedMementoDoesNotMutatePublishedState)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(Contribute(registry));
	const auto retained = state.Snapshot();
	ASSERT_TRUE(HasPart(retained, ids::part::Panel));
	auto draft = state.MementoSnapshot();
	ASSERT_FALSE(draft.Parts().empty());
	ASSERT_FALSE(draft.Containers().empty());
	ASSERT_FALSE(draft.Views().empty());
	draft.EditParts().clear();
	draft.EditContainers().clear();
	draft.EditViews().clear();
	draft.SetSource(10, 17);
	EXPECT_TRUE(HasPart(state.Snapshot(), ids::part::Panel));
	draft.SetFocus({ std::nullopt, "future.container", "future.view" });
	draft.Selections().Select(EWorkbenchViewContainerLocation::Panel, "future.container");
	ExpectSameSnapshot(retained, state.Snapshot());
	ExpectSameSnapshot(retained, state.MementoSnapshot());
}

TEST(WorkbenchLayoutStateService, IndependentLocationsRejectUnknownSelectionWithoutChangingAnyPart)
{
	using Location = EWorkbenchViewContainerLocation;
	WorkbenchActiveContainerState selected;
	selected.Select(Location::SideBar, "explorer");
	selected.Select(Location::Panel, "output");
	selected.Select(Location::AuxiliaryBar, "secondary");
	EXPECT_EQ(selected.At(Location::SideBar), "explorer");
	EXPECT_EQ(selected.At(Location::Panel), "output");
	EXPECT_EQ(selected.At(Location::AuxiliaryBar), "secondary");
	const auto saved = selected;
	const auto unknown = static_cast<Location>(255);
	EXPECT_TRUE(ContainerPartId(unknown).empty());
	EXPECT_THROW(selected.Select(unknown, "unrelated"), std::out_of_range);
	EXPECT_THROW((void)selected.At(unknown), std::out_of_range);
	EXPECT_EQ(selected, saved);
	selected.Select(Location::Panel, std::nullopt);
	EXPECT_FALSE(selected.At(Location::Panel));
	EXPECT_EQ(selected.At(Location::SideBar), "explorer");
	EXPECT_EQ(selected.At(Location::AuxiliaryBar), "secondary");
}

TEST(WorkbenchLayoutTransaction, CommitsOneRevisionAndOneOrderedCallbackThenReplaysExactly)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	std::vector<WorkbenchLayoutChangeBatch> notifications;
	auto subscription = state.Observe(
		[&notifications](const auto& batch) { notifications.push_back(batch); });
	ASSERT_TRUE(subscription);
	const ApplyWorkbenchLayoutTransactionRequest request{
		.operation = { .operationId = "atomic-layout-success", .expectedRevision = 0 },
		.changes = AtomicLayoutChanges(),
	};

	const auto committed = state.ApplyTransaction(request);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, committed.status);
	EXPECT_EQ(1U, committed.revision);
	EXPECT_FALSE(committed.replayed);
	EXPECT_FALSE(committed.failedChangeIndex);
	ASSERT_TRUE(committed.changeBatch);
	EXPECT_EQ(committed.Snapshot().Generation(), committed.changeBatch->Generation());
	EXPECT_EQ(0U, committed.changeBatch->BaseRevision());
	EXPECT_EQ(1U, committed.changeBatch->Revision());
	ASSERT_EQ(6U, committed.changeBatch->Changes().size());
	EXPECT_EQ(EWorkbenchLayoutChangeKind::PartVisibilityChanged,
		committed.changeBatch->Changes()[0].kind);
	EXPECT_EQ(EWorkbenchLayoutChangeKind::ContainerMoved,
		committed.changeBatch->Changes()[1].kind);
	EXPECT_EQ(EWorkbenchLayoutChangeKind::ContainerActivated,
		committed.changeBatch->Changes()[2].kind);
	EXPECT_EQ(EWorkbenchLayoutChangeKind::ContainerActivated,
		committed.changeBatch->Changes()[3].kind);
	EXPECT_EQ(EWorkbenchLayoutChangeKind::ViewRevealed,
		committed.changeBatch->Changes()[4].kind);
	EXPECT_EQ(EWorkbenchLayoutChangeKind::FocusChanged,
		committed.changeBatch->Changes()[5].kind);
	EXPECT_TRUE(Part(committed.Snapshot(), ids::part::Auxiliarybar).Visible());
	EXPECT_EQ(EWorkbenchViewContainerLocation::AuxiliaryBar,
		Container(committed.Snapshot(), ids::viewContainer::Explorer).Location());
	EXPECT_EQ(std::string(ids::view::Outline),
		*Container(committed.Snapshot(), ids::viewContainer::Explorer).ActiveViewId());
	EXPECT_EQ(std::string(ids::part::Auxiliarybar), *committed.Snapshot().Focus().PartId());
	ASSERT_EQ(1U, notifications.size());
	EXPECT_EQ(committed.changeBatch->Changes().size(), notifications.front().Changes().size());
	EXPECT_EQ(committed.changeBatch->Changes().data(), notifications.front().Changes().data());

	const auto replayed = state.ApplyTransaction(request);
	EXPECT_EQ(&committed.Snapshot(), &replayed.Snapshot());
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, replayed.status);
	EXPECT_TRUE(replayed.replayed);
	EXPECT_EQ(1U, replayed.revision);
	EXPECT_EQ(1U, notifications.size());
	ExpectSameSnapshot(committed.Snapshot(), state.Snapshot());

	auto otherChanges = request.changes;
	otherChanges.pop_back();
	otherChanges.emplace_back(WorkbenchLayoutSetFocusChange{
		.focus = WorkbenchFocusState{ std::string(ids::part::Editor) } });
	const ApplyWorkbenchLayoutTransactionRequest conflicting{
		.operation = request.operation,
		.changes = std::move(otherChanges),
	};
	const auto conflict = state.ApplyTransaction(conflicting);
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Conflict, conflict.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::OperationIdConflict, conflict.reason);
	EXPECT_EQ(1U, notifications.size());
	ExpectSameSnapshot(committed.Snapshot(), state.Snapshot());
}

TEST(WorkbenchLayoutTransaction, InjectedFailureAndThrowAtEveryIndexAreTypedAndLeaveNoPartialStateOrIntent)
{
	// An indexed change can refuse by returning false or by throwing, and the two
	// are typed differently - InjectedFailure against InternalFailure. Sweep both
	// modes across every index instead of letting one hand-picked index stand in
	// for the throwing path.
	WorkbenchContributionRegistry registry;
	const auto changes = AtomicLayoutChanges();
	for (std::size_t attempt = 0; attempt < changes.size() * 2U; ++attempt) {
		const std::size_t failureIndex = attempt % changes.size();
		const bool throwsAtIndex = attempt >= changes.size();
		WorkbenchLayoutStateService state(registry.Snapshot());
		const auto before = state.Snapshot();
		const auto mementoBefore = state.MementoSnapshot();
		std::vector<WorkbenchLayoutChangeBatch> notifications;
		auto subscription = state.Observe(
			[&notifications](const auto& batch) { notifications.push_back(batch); });
		ASSERT_TRUE(subscription);
		WorkbenchLayoutStateServiceTestAccess::SetTransactionChangeHook(state,
			[failureIndex, throwsAtIndex](const std::size_t index) {
				if (index != failureIndex) return true;
				if (throwsAtIndex) throw std::runtime_error("injected transaction failure");
				return false;
			});
		const ApplyWorkbenchLayoutTransactionRequest request{
			.operation = { .operationId = "atomic-index-failure", .expectedRevision = 0 },
			.changes = changes,
		};

		const auto failed = state.ApplyTransaction(request);
		EXPECT_EQ(EWorkbenchLayoutOperationStatus::Failed, failed.status);
		EXPECT_EQ(throwsAtIndex ? EWorkbenchLayoutOperationReason::InternalFailure
			: EWorkbenchLayoutOperationReason::InjectedFailure, failed.reason);
		ASSERT_TRUE(failed.failedChangeIndex);
		EXPECT_EQ(failureIndex, *failed.failedChangeIndex);
		EXPECT_FALSE(failed.changeBatch);
		ExpectSameSnapshot(before, failed.Snapshot());
		ExpectSameSnapshot(before, state.Snapshot());
		ExpectSameSnapshot(mementoBefore, state.MementoSnapshot());
		EXPECT_TRUE(notifications.empty());

		// The failed attempt consumed neither state nor replay intent.
		WorkbenchLayoutStateServiceTestAccess::SetTransactionChangeHook(state, {});
		const auto retry = state.ApplyTransaction(request);
		EXPECT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, retry.status);
		EXPECT_FALSE(retry.replayed);
		EXPECT_EQ(1U, retry.revision);
		EXPECT_EQ(1U, notifications.size());
	}
}

TEST(WorkbenchLayoutTransaction, AChangeThatThrowsOutsideTheExceptionHierarchyIsStillTypedInternalFailure)
{
	// The transaction boundary is a catch(...), not a catch(const std::exception&),
	// because a change can be contributed code. A throw the service has no type for
	// must still land as InternalFailure at the index that threw, must roll the
	// shadow state back, and must leave the operation ID free to be retried.
	struct OutsideTheExceptionHierarchy {};
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	const auto before = state.Snapshot();
	const auto mementoBefore = state.MementoSnapshot();
	WorkbenchLayoutStateServiceTestAccess::SetTransactionChangeHook(state,
		[](const std::size_t index) {
			if (index == 1U) throw OutsideTheExceptionHierarchy{};
			return true;
		});
	const ApplyWorkbenchLayoutTransactionRequest request{
		.operation = { .operationId = "atomic-index-throws-outside-the-hierarchy", .expectedRevision = 0 },
		.changes = AtomicLayoutChanges(),
	};

	const auto failed = state.ApplyTransaction(request);
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Failed, failed.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::InternalFailure, failed.reason);
	ASSERT_TRUE(failed.failedChangeIndex);
	EXPECT_EQ(1U, *failed.failedChangeIndex);
	EXPECT_FALSE(failed.changeBatch);
	ExpectSameSnapshot(before, state.Snapshot());
	ExpectSameSnapshot(mementoBefore, state.MementoSnapshot());

	WorkbenchLayoutStateServiceTestAccess::SetTransactionChangeHook(state, {});
	const auto retry = state.ApplyTransaction(request);
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, retry.status);
	EXPECT_FALSE(retry.replayed);
	EXPECT_EQ(1U, retry.revision);
}

TEST(WorkbenchLayoutTransaction, RejectsInvalidUnknownUnsupportedAndStaleSequencesAtomically)
{
	WorkbenchContributionRegistry registry;
	const auto assertRejected = [&](const std::vector<WorkbenchLayoutTransactionChange>& changes,
		const EWorkbenchLayoutOperationStatus expectedStatus,
		const EWorkbenchLayoutOperationReason expectedReason,
		const std::size_t expectedIndex) {
		WorkbenchLayoutStateService state(registry.Snapshot());
		const auto before = state.Snapshot();
		const auto mementoBefore = state.MementoSnapshot();
		std::vector<WorkbenchLayoutChangeBatch> notifications;
		auto subscription = state.Observe(
			[&notifications](const auto& batch) { notifications.push_back(batch); });
		EXPECT_TRUE(subscription);
		const auto rejected = state.ApplyTransaction({
			.operation = { .operationId = "atomic-rejected", .expectedRevision = 0 },
			.changes = changes,
		});
		EXPECT_EQ(expectedStatus, rejected.status);
		EXPECT_EQ(expectedReason, rejected.reason);
		ASSERT_TRUE(rejected.failedChangeIndex);
		EXPECT_EQ(expectedIndex, *rejected.failedChangeIndex);
		ExpectSameSnapshot(before, state.Snapshot());
		ExpectSameSnapshot(mementoBefore, state.MementoSnapshot());
		EXPECT_TRUE(notifications.empty());
	};
	const WorkbenchLayoutTransactionChange validPrefix = WorkbenchLayoutSetPartVisibilityChange{
		.partId = std::string(ids::part::Panel), .visible = true };
	assertRejected({ validPrefix, WorkbenchLayoutSetPartVisibilityChange{
		.partId = std::string("bad\0part", 8), .visible = true } },
		EWorkbenchLayoutOperationStatus::Invalid,
		EWorkbenchLayoutOperationReason::InvalidRequest, 1U);
	assertRejected({ validPrefix, WorkbenchLayoutActivateContainerChange{
		.containerId = "unknown.container" } },
		EWorkbenchLayoutOperationStatus::UnknownId,
		EWorkbenchLayoutOperationReason::UnknownContainer, 1U);
	assertRejected({ validPrefix, WorkbenchLayoutMoveContainerChange{
		.containerId = std::string(ids::viewContainer::Explorer),
		.location = EWorkbenchViewContainerLocation::Panel, .order = 80 } },
		EWorkbenchLayoutOperationStatus::Unsupported,
		EWorkbenchLayoutOperationReason::CapabilityNotSupported, 1U);

	WorkbenchLayoutStateService staleState(registry.Snapshot());
	const auto before = staleState.Snapshot();
	const auto stale = staleState.ApplyTransaction({
		.operation = { .operationId = "atomic-stale", .expectedRevision = 9 },
		.changes = AtomicLayoutChanges(),
	});
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Conflict, stale.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::RevisionConflict, stale.reason);
	EXPECT_FALSE(stale.failedChangeIndex);
	ExpectSameSnapshot(before, staleState.Snapshot());
	const auto corrected = staleState.ApplyTransaction({
		.operation = { .operationId = "atomic-stale", .expectedRevision = 0 },
		.changes = AtomicLayoutChanges(),
	});
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, corrected.status);
	EXPECT_FALSE(corrected.replayed);
}

TEST(WorkbenchLayoutTransaction, RejectsEmptyAndOversizedInputAndKeepsReplayBounded)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot(), { .maxCompletedOperations = 1 });
	const auto before = state.Snapshot();
	const auto empty = state.ApplyTransaction({
		.operation = { .operationId = "atomic-empty", .expectedRevision = 0 },
	});
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Invalid, empty.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::InvalidRequest, empty.reason);
	ExpectSameSnapshot(before, state.Snapshot());

	std::vector<WorkbenchLayoutTransactionChange> oversized(
		kMaxWorkbenchLayoutTransactionChanges + 1U,
		WorkbenchLayoutSetPartVisibilityChange{
			.partId = std::string(ids::part::Panel), .visible = true });
	const auto tooLarge = state.ApplyTransaction({
		.operation = { .operationId = "atomic-oversized", .expectedRevision = 0 },
		.changes = std::move(oversized),
	});
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Invalid, tooLarge.status);
	ExpectSameSnapshot(before, state.Snapshot());

	const ApplyWorkbenchLayoutTransactionRequest first{
		.operation = { .operationId = "atomic-replay-first", .expectedRevision = 0 },
		.changes = { WorkbenchLayoutSetPartVisibilityChange{
			.partId = std::string(ids::part::Panel), .visible = true } },
	};
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, state.ApplyTransaction(first).status);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.ApplyTransaction({
			.operation = { .operationId = "atomic-replay-second", .expectedRevision = 1 },
			.changes = { WorkbenchLayoutSetPartVisibilityChange{
				.partId = std::string(ids::part::Panel), .visible = false } },
		}).status);
	const auto evicted = state.ApplyTransaction(first);
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Conflict, evicted.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::RevisionConflict, evicted.reason);
	EXPECT_FALSE(evicted.replayed);
	EXPECT_EQ(2U, state.Snapshot().Revision());
}

TEST(WorkbenchContributionRegistry, BuiltinsDeclareOnlyValidatedSupportedLocations)
{
	WorkbenchContributionRegistry registry;
	const auto base = registry.Snapshot();
	EXPECT_EQ(base.ViewContainers().end(), std::ranges::find_if(base.ViewContainers(), [](const auto& entry) {
		return entry.Descriptor().id == ids::viewContainer::Projects;
	}));
	const std::array containers{ WorkbenchViewContainerDescriptor{
		.id = std::string(ids::viewContainer::Projects),
		.title = "Projects",
		.location = EViewContainerLocation::Sidebar,
		.order = 5,
		.icon = "project",
		.supportedLocations = { EViewContainerLocation::Sidebar,
			EViewContainerLocation::AuxiliaryBar },
	} };
	const std::array views{ WorkbenchViewDescriptor{
		.id = std::string(ids::view::Projects),
		.containerId = std::string(ids::viewContainer::Projects),
		.title = "Projects",
		.order = 10,
		.provider = "sakura.projects",
	} };
	ASSERT_TRUE(registry.RegisterExtensionContributions(containers, views));
	EXPECT_FALSE(registry.RegisterExtensionContributions(containers, views));
	const auto snapshot = registry.Snapshot();
	ASSERT_TRUE(WorkbenchContributionRegistry::IsValidContributionSnapshot(snapshot));
	EXPECT_EQ(2U, snapshot.Revision());

	const auto& explorer = ContainerDescriptor(snapshot, ids::viewContainer::Explorer);
	EXPECT_TRUE(explorer.supportedLocations.Contains(EViewContainerLocation::Sidebar));
	EXPECT_TRUE(explorer.supportedLocations.Contains(EViewContainerLocation::AuxiliaryBar));
	EXPECT_FALSE(explorer.supportedLocations.Contains(EViewContainerLocation::Panel));

	const auto& agent = ContainerDescriptor(snapshot, ids::viewContainer::Projects);
	EXPECT_EQ(EViewContainerLocation::Sidebar, agent.location);
	EXPECT_TRUE(agent.supportedLocations.Contains(EViewContainerLocation::Sidebar));
	EXPECT_TRUE(agent.supportedLocations.Contains(EViewContainerLocation::AuxiliaryBar));
	EXPECT_FALSE(agent.supportedLocations.Contains(EViewContainerLocation::Panel));
	const auto worktree = std::ranges::find_if(snapshot.Views(), [](const auto& entry) {
		return entry.Descriptor().id == ids::view::Projects;
	});
	ASSERT_NE(snapshot.Views().end(), worktree);
	EXPECT_EQ(ids::viewContainer::Projects, worktree->Descriptor().containerId);
	EXPECT_EQ("sakura.projects", worktree->Descriptor().provider);
	EXPECT_EQ("project", agent.icon);

	const auto& problems = ContainerDescriptor(snapshot, ids::viewContainer::Problems);
	EXPECT_TRUE(problems.supportedLocations.Contains(EViewContainerLocation::Panel));
	EXPECT_FALSE(problems.supportedLocations.Contains(EViewContainerLocation::Sidebar));
	EXPECT_FALSE(problems.supportedLocations.Contains(EViewContainerLocation::AuxiliaryBar));
}

TEST(WorkbenchContributionRegistry, EqualityIncludesPresentationMovementAndUnsupportedLocations)
{
	const auto sidebar = EViewContainerLocation::Sidebar;
	const auto panel = EViewContainerLocation::Panel;
	const SupportedViewContainerLocations both{ sidebar, panel };
	EXPECT_EQ(both, (SupportedViewContainerLocations{ panel, sidebar, sidebar }));
	EXPECT_NE(both, (SupportedViewContainerLocations{ sidebar, panel, static_cast<EViewContainerLocation>(255) }));
	EXPECT_NE(WorkbenchPartDescriptor("part", "Part", true), WorkbenchPartDescriptor("part", "Part", false));
	const WorkbenchViewContainerDescriptor page{ "page", "Page", sidebar, 1, "project", true, both };
	EXPECT_EQ(page, (WorkbenchViewContainerDescriptor{ "page", "Page", sidebar, 1, "project", true, both }));
	EXPECT_NE(page, (WorkbenchViewContainerDescriptor{ "page", "Page", sidebar, 1, "other", true, both }));
	EXPECT_NE(page, (WorkbenchViewContainerDescriptor{ "page", "Page", sidebar, 1, "project", true, { sidebar } }));
	const WorkbenchViewDescriptor view{ "view", "page", "View", 1, true, true, "provider" };
	EXPECT_EQ(view, (WorkbenchViewDescriptor{ "view", "page", "View", 1, true, true, "provider" }));
	EXPECT_NE(view, (WorkbenchViewDescriptor{ "view", "page", "View", 1, true, false, "provider" }));
	EXPECT_NE(view, (WorkbenchViewDescriptor{ "view", "page", "View", 1, true, true, "other" }));
}

TEST(WorkbenchContributionRegistry, RejectsEmptyInvalidAndPartialDescriptorBatches)
{
	WorkbenchContributionRegistry registry;
	const auto original = registry.Snapshot();

	const auto invalid = static_cast<EViewContainerLocation>(255);
	const auto& explorer = ContainerDescriptor(original, ids::viewContainer::Explorer);
	EXPECT_FALSE(WorkbenchContributionRegistry::IsValidContributionSnapshot(
		ExplorerAt(original, explorer.location, {})));
	EXPECT_FALSE(WorkbenchContributionRegistry::IsValidContributionSnapshot(
		ExplorerAt(original, explorer.location, { EViewContainerLocation::Sidebar, invalid })));
	EXPECT_FALSE(WorkbenchContributionRegistry::IsValidContributionSnapshot(
		ExplorerAt(original, explorer.location, { EViewContainerLocation::AuxiliaryBar })));
	EXPECT_FALSE(WorkbenchContributionRegistry::IsValidContributionSnapshot(
		ExplorerAt(original, invalid, explorer.supportedLocations)));
	auto duplicate = original.ViewContainers();
	duplicate.push_back(duplicate.front());
	EXPECT_FALSE(WorkbenchContributionRegistry::IsValidContributionSnapshot({
		original.Revision(), original.Parts(), std::move(duplicate), original.Views(), original.Owners() }));

	const auto unchanged = registry.Snapshot();
	EXPECT_EQ(original.Parts().size(), unchanged.Parts().size());
	EXPECT_EQ(original.ViewContainers().size(), unchanged.ViewContainers().size());
	EXPECT_EQ(original.Views().size(), unchanged.Views().size());
	EXPECT_EQ(ContainerDescriptor(original, ids::viewContainer::Explorer).id,
		ContainerDescriptor(unchanged, ids::viewContainer::Explorer).id);
}

TEST(WorkbenchContributionRegistry, InvalidReconcileBatchCannotPartiallyRegister)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	const auto before = state.Snapshot();
	const auto mementoBefore = state.MementoSnapshot();
	std::vector<WorkbenchLayoutChangeBatch> notifications;
	auto subscription = state.Observe(
		[&notifications](const auto& batch) { notifications.push_back(batch); });
	ASSERT_TRUE(subscription);

	const auto invalid = ExplorerAt(registry.Snapshot(), EViewContainerLocation::Sidebar, {});
	const auto result = state.Reconcile(invalid, {
		.operation = { .operationId = "reject-invalid-contribution-batch" },
	});

	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Failed, result.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::InternalFailure, result.reason);
	ExpectSameSnapshot(before, state.Snapshot());
	ExpectSameSnapshot(mementoBefore, state.MementoSnapshot());
	EXPECT_TRUE(notifications.empty());
}

TEST(WorkbenchLayoutStateService, InitializesCanonicalIdsAndKeepsRightPartSeparateFromOutlineView)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	const auto snapshot = state.Snapshot();

	EXPECT_EQ(0U, snapshot.Revision());
	EXPECT_EQ(EWorkbenchPartPosition::Right, Part(snapshot, ids::part::Auxiliarybar).Position());
	EXPECT_EQ(EWorkbenchPartPosition::Left, Part(snapshot, ids::part::Sidebar).Position());
	EXPECT_TRUE(Part(snapshot, ids::part::Sidebar).Visible());
	EXPECT_FALSE(Part(snapshot, ids::part::Panel).Visible());
	EXPECT_FALSE(Part(snapshot, ids::part::Auxiliarybar).Visible());
	// The Auxiliary Bar Part exists as a physical right-side Part with no built-in
	// ViewContainer, exactly like VS Code's empty Secondary Side Bar. Outline stays an
	// Explorer view rather than the legacy tool's unrelated "right edge" alias.
	EXPECT_FALSE(std::any_of(snapshot.Containers().begin(), snapshot.Containers().end(),
		[](const auto& value) { return value.Location() == EWorkbenchViewContainerLocation::AuxiliaryBar; }));
	EXPECT_FALSE(snapshot.ActiveContainers().At(EWorkbenchViewContainerLocation::AuxiliaryBar).has_value());
	EXPECT_EQ(std::string(ids::view::Explorer), *Container(snapshot, ids::viewContainer::Explorer).ActiveViewId());
	EXPECT_EQ(std::string(ids::viewContainer::Explorer), *snapshot.ActiveContainers().At(EWorkbenchViewContainerLocation::SideBar));
	EXPECT_EQ(std::string(ids::viewContainer::Problems), *snapshot.ActiveContainers().At(EWorkbenchViewContainerLocation::Panel));
	EXPECT_TRUE(HasView(snapshot, ids::view::Outline));
}

TEST(WorkbenchLayoutStateService, ContainerAndViewActivationPreserveSelectionAndSwitchTheLocationOwner)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());

	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.ActivateView({ .operation = { .operationId = "select-outline" },
			.viewId = std::string(ids::view::Outline) }).status);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.ActivateContainer({ .operation = { .operationId = "select-scm" },
			.containerId = std::string(ids::viewContainer::SourceControl) }).status);
	EXPECT_EQ(std::string(ids::viewContainer::SourceControl),
		*state.Snapshot().ActiveContainers().At(EWorkbenchViewContainerLocation::SideBar));

	const auto explorer = state.ActivateContainer({
		.operation = { .operationId = "restore-explorer" },
		.containerId = std::string(ids::viewContainer::Explorer),
	});
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, explorer.status);
	EXPECT_EQ(std::string(ids::view::Outline),
		*Container(explorer.Snapshot(), ids::viewContainer::Explorer).ActiveViewId());

	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.ActivateContainer({ .operation = { .operationId = "select-scm-again" },
			.containerId = std::string(ids::viewContainer::SourceControl) }).status);
	const auto alreadySelectedView = state.ActivateView({
		.operation = { .operationId = "activate-selected-explorer-view" },
		.viewId = std::string(ids::view::Outline),
	});
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, alreadySelectedView.status);
	EXPECT_EQ(std::string(ids::viewContainer::Explorer),
		*alreadySelectedView.Snapshot().ActiveContainers().At(EWorkbenchViewContainerLocation::SideBar));
	EXPECT_FALSE(alreadySelectedView.Snapshot().Focus().ViewId());
}

TEST(WorkbenchLayoutStateService, ActiveSideBarContainerIgnoresTheNestedViewSelection)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());

	// VS Code's Activity Bar click compares the clicked ViewContainer with
	// `getActivePaneComposite()`, never with the active View, so selecting Outline inside the
	// Explorer container must keep Explorer the active Primary Side Bar container. A view-level
	// comparison here would make the Explorer icon fail to collapse the Part.
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.ActivateView({ .operation = { .operationId = "select-outline" },
			.viewId = std::string(ids::view::Outline) }).status);
	const auto outlineActive = state.Snapshot();
	EXPECT_EQ(std::string(ids::view::Outline),
		*Container(outlineActive, ids::viewContainer::Explorer).ActiveViewId());
	EXPECT_EQ(std::string(ids::viewContainer::Explorer), *outlineActive.ActiveContainers().At(EWorkbenchViewContainerLocation::SideBar));
	EXPECT_TRUE(Container(outlineActive, ids::viewContainer::Explorer).Visible());
	EXPECT_EQ(EWorkbenchViewContainerLocation::SideBar,
		Container(outlineActive, ids::viewContainer::Explorer).Location());
	EXPECT_TRUE(Part(outlineActive, ids::part::Sidebar).Visible());

	// Hiding the Part is the whole effect of the toggle gesture: the container selection
	// survives so the next click can restore exactly the same Primary Side Bar content.
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.SetPartVisibility({ .operation = { .operationId = "collapse-sidebar" },
			.partId = std::string(ids::part::Sidebar), .visible = false }).status);
	const auto collapsed = state.Snapshot();
	EXPECT_FALSE(Part(collapsed, ids::part::Sidebar).Visible());
	EXPECT_EQ(std::string(ids::viewContainer::Explorer), *collapsed.ActiveContainers().At(EWorkbenchViewContainerLocation::SideBar));
	EXPECT_EQ(std::string(ids::view::Outline),
		*Container(collapsed, ids::viewContainer::Explorer).ActiveViewId());
}

TEST(WorkbenchLayoutStateService, FocusRequiresAVisibleActiveCoherentHierarchy)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(Contribute(registry));

	const auto wrongPart = state.SetFocus({
		.operation = { .operationId = "focus-wrong-part" },
		.focus = {
			std::string(ids::part::Editor),
			std::string(ids::viewContainer::Explorer),
			std::string(ids::view::Explorer),
		},
	});
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Invalid, wrongPart.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::InconsistentHierarchy, wrongPart.reason);

	const auto wrongContainer = state.SetFocus({
		.operation = { .operationId = "focus-wrong-container" },
		.focus = {
			std::nullopt,
			std::string(ids::viewContainer::Explorer),
			std::string(ids::view::SourceControl),
		},
	});
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Invalid, wrongContainer.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::InconsistentHierarchy, wrongContainer.reason);

	const auto inactive = state.SetFocus({
		.operation = { .operationId = "focus-inactive" },
		.focus = { std::nullopt, std::string(ids::viewContainer::SourceControl) },
	});
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Invalid, inactive.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::TargetNotActive, inactive.reason);

	const auto hiddenPanel = state.SetFocus({
		.operation = { .operationId = "focus-hidden-panel" },
		.focus = {
			std::nullopt,
			std::string(ids::viewContainer::Problems),
			std::string(ids::view::Problems),
		},
	});
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Invalid, hiddenPanel.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::TargetNotVisible, hiddenPanel.reason);
}

TEST(WorkbenchLayoutStateService, ToggleActivateAndFocusAreSeparateStateTransitions)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(Contribute(registry));
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.SetPartVisibility({ .operation = { .operationId = "show-panel" }, .partId = std::string(ids::part::Panel), .visible = true }).status);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.SetPartVisibility({ .operation = { .operationId = "hide-panel" }, .partId = std::string(ids::part::Panel), .visible = false }).status);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.SetViewVisibility({ .operation = { .operationId = "hide-movable" }, .viewId = "sample.movable.view", .visible = false }).status);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.ActivateView({ .operation = { .operationId = "activate-movable" }, .viewId = "sample.movable.view" }).status);
	auto snapshot = state.Snapshot();
	EXPECT_FALSE(Part(snapshot, ids::part::Panel).Visible());
	EXPECT_EQ("sample.movable.view", *Container(snapshot, "sample.movable").ActiveViewId());
	EXPECT_TRUE(View(snapshot, "sample.movable.view").Visible());
	EXPECT_FALSE(snapshot.Focus().ViewId());

	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.SetFocus({ .operation = { .operationId = "focus-movable" }, .focus = { std::nullopt, "sample.movable", "sample.movable.view" } }).status);
	snapshot = state.Snapshot();
	EXPECT_EQ("sample.movable", *snapshot.Focus().ContainerId());
	EXPECT_EQ("sample.movable.view", *snapshot.Focus().ViewId());
	EXPECT_FALSE(Part(snapshot, ids::part::Panel).Visible());
}

TEST(WorkbenchLayoutStateService, HidingOrMovingTheFocusedHierarchyFallsBackToEditor)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(Contribute(registry));
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.ActivateView({ .operation = { .operationId = "activate-focused-sample" },
			.viewId = "sample.movable.view" }).status);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.SetFocus({ .operation = { .operationId = "focus-sample-before-hide" },
			.focus = { std::string(ids::part::Sidebar), "sample.movable", "sample.movable.view" } }).status);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.SetPartVisibility({ .operation = { .operationId = "hide-focused-sidebar" },
			.partId = std::string(ids::part::Sidebar), .visible = false }).status);
	EXPECT_EQ(std::string(ids::part::Editor), *state.Snapshot().Focus().PartId());
	EXPECT_FALSE(state.Snapshot().Focus().ContainerId());

	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.SetPartVisibility({ .operation = { .operationId = "show-sidebar-again" },
			.partId = std::string(ids::part::Sidebar), .visible = true }).status);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.SetFocus({ .operation = { .operationId = "focus-sample-before-move" },
			.focus = { std::string(ids::part::Sidebar), "sample.movable", "sample.movable.view" } }).status);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.MoveView({ .operation = { .operationId = "move-focused-sample" },
			.viewId = "sample.movable.view", .targetContainerId = "sample.fixed", .order = -3 }).status);
	EXPECT_EQ(std::string(ids::part::Editor), *state.Snapshot().Focus().PartId());
	EXPECT_FALSE(state.Snapshot().Focus().ContainerId());
	EXPECT_FALSE(state.Snapshot().Focus().ViewId());
}

TEST(WorkbenchLayoutStateService, AppliesCapabilitiesAndUsesStableViewMoveState)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(Contribute(registry));
	const auto moved = state.MoveView({ .operation = { .operationId = "move-movable" }, .viewId = "sample.movable.view", .targetContainerId = "sample.fixed", .order = -3 });
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, moved.status);
	EXPECT_EQ("sample.fixed", View(state.Snapshot(), "sample.movable.view").ContainerId());
	EXPECT_EQ(-3, View(state.Snapshot(), "sample.movable.view").Order());

	const auto fixed = state.MoveView({ .operation = { .operationId = "move-fixed" }, .viewId = "sample.fixed.view", .targetContainerId = "sample.movable", .order = 4 });
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Unsupported, fixed.status);
	const auto container = state.MoveContainer({ .operation = { .operationId = "move-container" }, .containerId = "sample.movable", .location = EWorkbenchViewContainerLocation::Panel, .order = -1 });
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, container.status);
	EXPECT_EQ(EWorkbenchViewContainerLocation::Panel, Container(state.Snapshot(), "sample.movable").Location());
	EXPECT_EQ(-1, Container(state.Snapshot(), "sample.movable").Order());
	const auto fixedContainer = state.MoveContainer({ .operation = { .operationId = "move-fixed-container" }, .containerId = "sample.fixed", .location = EWorkbenchViewContainerLocation::SideBar, .order = 1 });
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Unsupported, fixedContainer.status);
}

TEST(WorkbenchLayoutStateService, UnsupportedContainerLocationPreservesAllIntentBeforeAllowedMove)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	const auto before = state.Snapshot();
	const auto mementoBefore = state.MementoSnapshot();
	std::vector<WorkbenchLayoutChangeBatch> notifications;
	auto subscription = state.Observe(
		[&notifications](const auto& batch) { notifications.push_back(batch); });
	ASSERT_TRUE(subscription);

	const auto unsupported = state.MoveContainer({
		.operation = { .operationId = "move-explorer-supported-contract", .expectedRevision = 0 },
		.containerId = std::string(ids::viewContainer::Explorer),
		.location = EWorkbenchViewContainerLocation::Panel,
		.order = 71,
	});
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Unsupported, unsupported.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::CapabilityNotSupported, unsupported.reason);
	EXPECT_FALSE(unsupported.replayed);
	EXPECT_FALSE(unsupported.changeBatch.has_value());
	ExpectSameSnapshot(before, unsupported.Snapshot());
	ExpectSameSnapshot(before, state.Snapshot());
	ExpectSameSnapshot(mementoBefore, state.MementoSnapshot());
	EXPECT_TRUE(notifications.empty());

	// Reusing the exact operation ID with a supported destination proves that the
	// rejected destination did not consume replay intent.
	const auto allowed = state.MoveContainer({
		.operation = { .operationId = "move-explorer-supported-contract", .expectedRevision = 0 },
		.containerId = std::string(ids::viewContainer::Explorer),
		.location = EWorkbenchViewContainerLocation::AuxiliaryBar,
		.order = 72,
	});
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, allowed.status);
	EXPECT_FALSE(allowed.replayed);
	EXPECT_EQ(1U, allowed.revision);
	ASSERT_TRUE(allowed.changeBatch.has_value());
	EXPECT_EQ(0U, allowed.changeBatch->BaseRevision());
	EXPECT_EQ(1U, allowed.changeBatch->Revision());
	ASSERT_FALSE(allowed.changeBatch->Changes().empty());
	EXPECT_EQ(EWorkbenchLayoutChangeKind::ContainerMoved,
		allowed.changeBatch->Changes().front().kind);
	EXPECT_EQ(EWorkbenchViewContainerLocation::AuxiliaryBar,
		Container(allowed.Snapshot(), ids::viewContainer::Explorer).Location());
	ASSERT_EQ(1U, notifications.size());
	EXPECT_EQ(0U, notifications.front().BaseRevision());
	EXPECT_EQ(1U, notifications.front().Revision());
	EXPECT_EQ(allowed.changeBatch->Changes().size(), notifications.front().Changes().size());
}

TEST(WorkbenchLayoutStateService, EnforcesCasAndExactBoundedReplay)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	const SetWorkbenchPartExtentRequest request{ .operation = { .operationId = "set-sidebar-extent", .expectedRevision = 0 },
		.partId = std::string(ids::part::Sidebar), .committedExtentDip = 300 };
	const auto committed = state.SetPartExtent(request);
	const auto replayed = state.SetPartExtent(request);
	const auto stale = state.SetPartVisibility({ .operation = { .operationId = "stale", .expectedRevision = 0 }, .partId = std::string(ids::part::Panel), .visible = false });
	const SetWorkbenchPartExtentRequest conflicting{
		.operation = request.operation, .partId = request.partId, .committedExtentDip = 301,
	};
	const auto conflict = state.SetPartExtent(conflicting);

	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, committed.status);
	EXPECT_TRUE(replayed.replayed);
	EXPECT_EQ(committed.revision, replayed.revision);
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Conflict, stale.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::RevisionConflict, stale.reason);
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Conflict, conflict.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::OperationIdConflict, conflict.reason);
	EXPECT_EQ(1U, state.Snapshot().Revision());
}

TEST(WorkbenchLayoutTransaction, AFailedChangeDoesNotDisplaceTheLastReplayAtCapacity)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot(), { .maxCompletedOperations = 1 });
	const SetWorkbenchPartExtentRequest resize{
		.operation = { .operationId = "only-retained", .expectedRevision = 0 },
		.partId = std::string(ids::part::Sidebar),
		.committedExtentDip = 300,
	};
	const auto saved = state.SetPartExtent(resize);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, saved.status);

	const ApplyWorkbenchLayoutTransactionRequest reveal{
		.operation = { .operationId = "candidate", .expectedRevision = saved.revision },
		.changes = { WorkbenchLayoutSetPartVisibilityChange{
			.partId = std::string(ids::part::Panel), .visible = true } },
	};
	WorkbenchLayoutStateServiceTestAccess::SetTransactionChangeHook(state,
		[](std::size_t) -> bool { throw std::bad_alloc(); });
	const auto refused = state.ApplyTransaction(reveal);
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Failed, refused.status);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::InternalFailure, refused.reason);
	EXPECT_EQ(0U, refused.failedChangeIndex);
	ExpectSameSnapshot(saved.Snapshot(), state.Snapshot());
	const auto retained = state.SetPartExtent(resize);
	EXPECT_TRUE(retained.replayed);
	ExpectSameSnapshot(saved.Snapshot(), retained.Snapshot());

	WorkbenchLayoutStateServiceTestAccess::SetTransactionChangeHook(state, {});
	const auto accepted = state.ApplyTransaction(reveal);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, accepted.status);
	EXPECT_FALSE(accepted.replayed);
	EXPECT_TRUE(state.ApplyTransaction(reveal).replayed);
	const auto evicted = state.SetPartExtent(resize);
	EXPECT_FALSE(evicted.replayed);
	EXPECT_EQ(EWorkbenchLayoutOperationReason::RevisionConflict, evicted.reason);
	ExpectSameSnapshot(accepted.Snapshot(), state.Snapshot());
}

TEST(WorkbenchLayoutStateService, RejectsInvalidPersistedEnumsWithoutMutation)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	const auto invalidAlignment = state.SetPanelAlignment({ .operation = { .operationId = "invalid-alignment" },
		.alignment = static_cast<EWorkbenchPanelAlignment>(255) });
	const auto invalidLocation = state.MoveContainer({ .operation = { .operationId = "invalid-location" },
		.containerId = std::string(ids::viewContainer::Explorer), .location = static_cast<EWorkbenchViewContainerLocation>(255) });
	const auto invalidExtent = state.SetPartExtent({ .operation = { .operationId = "invalid-extent" },
		.partId = std::string(ids::part::Sidebar), .committedExtentDip = kMaximumWorkbenchLayoutCommittedExtentDip + 1U });
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Invalid, invalidAlignment.status);
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Invalid, invalidLocation.status);
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Invalid, invalidExtent.status);
	EXPECT_EQ(0U, state.Snapshot().Revision());
}





TEST(WorkbenchLayoutStateService, DeliversOrderedNotificationsAndIsolatesThrowingListeners)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	std::vector<std::uint64_t> revisions;
	auto throwing = state.Observe([](const WorkbenchLayoutChangeBatch&) { throw std::runtime_error("expected"); });
	auto recorder = state.Observe([&revisions](const WorkbenchLayoutChangeBatch& batch) { revisions.push_back(batch.Revision()); });
	ASSERT_TRUE(throwing && recorder);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.SetPartVisibility({ .operation = { .operationId = "show" }, .partId = std::string(ids::part::Panel), .visible = true }).status);
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded,
		state.SetPanelAlignment({ .operation = { .operationId = "align" }, .alignment = EWorkbenchPanelAlignment::Right }).status);
	EXPECT_EQ((std::vector<std::uint64_t>{ 1, 2 }), revisions);
	EXPECT_TRUE(std::is_sorted(revisions.begin(), revisions.end()));
}

TEST(WorkbenchLayoutStateService, QueuesObserverTriggeredMutationWithoutRecursiveDelivery)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	std::vector<std::uint64_t> revisions;
	bool delivering = false;
	bool recursivelyDelivered = false;
	std::optional<WorkbenchLayoutOperationResult> nestedResult;
	std::unique_ptr<IWorkbenchLayoutSubscription> removed;
	std::unique_ptr<IWorkbenchLayoutSubscription> added;
	std::vector<std::uint64_t> lateRevisions;
	EXPECT_FALSE(state.Observe({}));
	auto subscription = state.Observe([&](const WorkbenchLayoutChangeBatch& batch) {
		if (delivering) recursivelyDelivered = true;
		delivering = true;
		revisions.push_back(batch.Revision());
		if (batch.Revision() == 1) {
			nestedResult.emplace(state.SetPartVisibility({
				.operation = { .operationId = "observer-hide-panel", .expectedRevision = batch.Revision() },
				.partId = std::string(ids::part::Panel),
				.visible = false,
			}));
			// The first batch already has a snapshot. The queued revision has not begun delivery.
			removed->Unsubscribe();
			added = state.Observe([&](const auto& later) { lateRevisions.push_back(later.Revision()); });
		}
		delivering = false;
	});
	removed = state.Observe([](const auto&) { ADD_FAILURE() << "disconnected during this batch"; });
	ASSERT_TRUE(subscription && removed);

	const auto initial = state.SetPartVisibility({
		.operation = { .operationId = "observer-show-panel", .expectedRevision = 0 },
		.partId = std::string(ids::part::Panel),
		.visible = true,
	});

	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, initial.status);
	ASSERT_TRUE(nestedResult.has_value());
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, nestedResult->status);
	EXPECT_EQ((std::vector<std::uint64_t>{ 1, 2 }), revisions);
	EXPECT_FALSE(recursivelyDelivered);
	EXPECT_FALSE(removed->IsSubscribed());
	ASSERT_TRUE(added && added->IsSubscribed());
	EXPECT_EQ((std::vector<std::uint64_t>{ 2 }), lateRevisions);
	EXPECT_FALSE(Part(state.Snapshot(), ids::part::Panel).Visible());
}

TEST(WorkbenchLayoutStateService, ClosingDuringDeliveryCancelsPendingCallbacks)
{
	WorkbenchContributionRegistry registry;
	auto state = std::make_unique<WorkbenchLayoutStateService>(registry.Snapshot());
	std::vector<std::uint64_t> revisions;
	auto closing = state->Observe([&](const auto& batch) {
		revisions.push_back(batch.Revision());
		if (batch.Revision() != 1) return;
		const auto queued = state->ApplyTransaction({
			.operation = { .operationId = "queued", .expectedRevision = batch.Revision() },
			.changes = AtomicLayoutChanges(),
		});
		EXPECT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, queued.status);
		EXPECT_EQ(2U, queued.revision);
		state.reset();
		EXPECT_EQ(1U, batch.Revision());
	});
	auto skipped = state->Observe([](const auto&) { ADD_FAILURE() << "callback after service shutdown"; });
	ASSERT_TRUE(closing && skipped);
	const auto shown = state->SetPartVisibility({
		.operation = { .operationId = "show-before-close" },
		.partId = std::string(ids::part::Panel), .visible = true,
	});
	EXPECT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, shown.status);
	EXPECT_FALSE(state);
	EXPECT_EQ((std::vector<std::uint64_t>{ 1 }), revisions);
	EXPECT_FALSE(closing->IsSubscribed());
	EXPECT_FALSE(skipped->IsSubscribed());
	skipped->Unsubscribe();
}

TEST(WorkbenchLayoutStateService, HydratesValidMementoAtomicallyWithoutRevisionOrNotification)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	std::vector<WorkbenchLayoutChangeBatch> notifications;
	auto subscription = state.Observe([&](const auto& batch) { notifications.push_back(batch); });
	ASSERT_TRUE(subscription);
	auto persisted = state.Snapshot();
	persisted.EditParts() = { { std::string(ids::part::Sidebar), false,
		EWorkbenchPartPosition::Left, 320 } };
	persisted.EditContainers() = { { "deferred.container", EWorkbenchViewContainerLocation::Panel,
		-7, true, "deferred.view" } };
	persisted.EditViews() = { { "deferred.view", "deferred.container", -9, false } };
	persisted.SetFocus({ std::nullopt, "deferred.container", "deferred.view" });
	persisted.SetPanelAlignment(EWorkbenchPanelAlignment::Right);

	const auto hydrated = state.HydrateInitialState(persisted);
	ASSERT_EQ(EWorkbenchLayoutHydrationStatus::Succeeded, hydrated.status);
	EXPECT_EQ(0U, hydrated.Snapshot().Revision());
	EXPECT_FALSE(Part(hydrated.Snapshot(), ids::part::Sidebar).Visible());
	EXPECT_EQ(320U, *Part(hydrated.Snapshot(), ids::part::Sidebar).CommittedExtentDip());
	EXPECT_TRUE(HasContainer(hydrated.Snapshot(), "deferred.container"));
	EXPECT_TRUE(HasView(hydrated.Snapshot(), "deferred.view"));
	EXPECT_FALSE(hydrated.Snapshot().Focus().ViewId());
	EXPECT_EQ(EWorkbenchPanelAlignment::Right, hydrated.Snapshot().PanelAlignment());
	EXPECT_TRUE(notifications.empty());
}

TEST(WorkbenchLayoutStateService, HydrationFromAnOlderOrderBaselineRestoresTheShippedOrder)
{
	// The memento names every container, so an untouched default is stored the
	// same way a deliberate arrangement is. Reading a stale baseline's orders back
	// would freeze the Activity Bar at whatever shipped when the profile was first
	// saved - the change to the shipped order would never reach an existing user.
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	auto persisted = state.Snapshot();
	persisted.SetContainerOrderBaseline(0);
	auto explorer = std::find_if(persisted.EditContainers().begin(), persisted.EditContainers().end(),
		[](const auto& container) { return container.ContainerId() == ids::viewContainer::Explorer; });
	ASSERT_NE(persisted.EditContainers().end(), explorer);
	const auto shippedOrder = explorer->Order();
	*explorer = { explorer->ContainerId(), explorer->Location(), 9'000, false, explorer->ActiveViewId() };

	const auto hydrated = state.HydrateInitialState(persisted);
	ASSERT_EQ(EWorkbenchLayoutHydrationStatus::Succeeded, hydrated.status);
	const auto& restored = Container(hydrated.Snapshot(), ids::viewContainer::Explorer);
	EXPECT_EQ(shippedOrder, restored.Order());
	// Only the ordinal is retired. What the user chose about the container stands.
	EXPECT_FALSE(restored.Visible());
}

TEST(WorkbenchLayoutStateService, HydrationAtTheCurrentOrderBaselineKeepsAUserArrangedOrder)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	auto persisted = state.Snapshot();
	ASSERT_EQ(kWorkbenchViewContainerOrderBaseline, persisted.ContainerOrderBaseline());
	auto explorer = std::find_if(persisted.EditContainers().begin(), persisted.EditContainers().end(),
		[](const auto& container) { return container.ContainerId() == ids::viewContainer::Explorer; });
	ASSERT_NE(persisted.EditContainers().end(), explorer);
	*explorer = { explorer->ContainerId(), explorer->Location(), 9'000, explorer->Visible(), explorer->ActiveViewId() };

	const auto hydrated = state.HydrateInitialState(persisted);
	ASSERT_EQ(EWorkbenchLayoutHydrationStatus::Succeeded, hydrated.status);
	EXPECT_EQ(9'000, Container(hydrated.Snapshot(), ids::viewContainer::Explorer).Order());
}

TEST(WorkbenchLayoutStateService, AnUnregisteredContainerFromAnOlderBaselineDoesNotCarryItsOrderBack)
{
	// Extension-contributed containers are always unregistered when the memento is
	// read - a package registers later, once its runtime is up - so they take the
	// deferred path. Reconcile adopts a deferred entry verbatim, which is how a
	// retired ordinal used to reach the Activity Bar anyway and put a package's
	// icon somewhere the current defaults never place it.
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	auto persisted = state.Snapshot();
	persisted.SetContainerOrderBaseline(0);
	persisted.EditContainers().push_back(WorkbenchViewContainerState{ "sample.movable",
		EWorkbenchViewContainerLocation::SideBar, 5, true });

	ASSERT_EQ(EWorkbenchLayoutHydrationStatus::Succeeded, state.HydrateInitialState(persisted).status);
	const auto result = state.Reconcile(Contribute(registry), {
		.operation = { .operationId = "register-after-a-retired-baseline" },
	});
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, result.status);

	// 40 is the descriptor's order. 5 is what the stale memento asked for.
	EXPECT_EQ(40, Container(state.Snapshot(), "sample.movable").Order());
}

TEST(WorkbenchLayoutStateService, AnUnregisteredContainerAtTheCurrentBaselineKeepsItsPersistedOrder)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	auto persisted = state.Snapshot();
	ASSERT_EQ(kWorkbenchViewContainerOrderBaseline, persisted.ContainerOrderBaseline());
	persisted.EditContainers().push_back(WorkbenchViewContainerState{ "sample.movable",
		EWorkbenchViewContainerLocation::SideBar, 5, true });

	ASSERT_EQ(EWorkbenchLayoutHydrationStatus::Succeeded, state.HydrateInitialState(persisted).status);
	const auto result = state.Reconcile(Contribute(registry), {
		.operation = { .operationId = "register-at-the-current-baseline" },
	});
	ASSERT_EQ(EWorkbenchLayoutOperationStatus::Succeeded, result.status);

	// The user moved this one. The package's descriptor does not get to undo that.
	EXPECT_EQ(5, Container(state.Snapshot(), "sample.movable").Order());
}

TEST(WorkbenchLayoutStateService, HydrationRejectsUnsupportedRegisteredLocationAtomically)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	const auto before = state.Snapshot();
	const auto mementoBefore = state.MementoSnapshot();
	std::vector<WorkbenchLayoutChangeBatch> notifications;
	auto subscription = state.Observe(
		[&notifications](const auto& batch) { notifications.push_back(batch); });
	ASSERT_TRUE(subscription);

	auto persisted = before;
	auto explorer = std::find_if(persisted.EditContainers().begin(), persisted.EditContainers().end(),
		[](const auto& container) { return container.ContainerId() == ids::viewContainer::Explorer; });
	ASSERT_NE(persisted.EditContainers().end(), explorer);
	*explorer = { explorer->ContainerId(), EWorkbenchViewContainerLocation::Panel, -91,
		explorer->Visible(), explorer->ActiveViewId() };

	const auto hydrated = state.HydrateInitialState(persisted);
	EXPECT_EQ(EWorkbenchLayoutHydrationStatus::InvalidSnapshot, hydrated.status);
	ExpectSameSnapshot(before, hydrated.Snapshot());
	ExpectSameSnapshot(before, state.Snapshot());
	ExpectSameSnapshot(mementoBefore, state.MementoSnapshot());
	EXPECT_TRUE(notifications.empty());
}

TEST(WorkbenchLayoutStateService, HydrationResolvesActiveViewAfterPersistedViewPlacement)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(Contribute(registry));
	auto persisted = state.Snapshot();
	auto moved = std::find_if(persisted.EditViews().begin(), persisted.EditViews().end(),
		[](const auto& view) { return view.ViewId() == "sample.movable.view"; });
	auto target = std::find_if(persisted.EditContainers().begin(), persisted.EditContainers().end(),
		[](const auto& container) { return container.ContainerId() == "sample.fixed"; });
	ASSERT_NE(persisted.EditViews().end(), moved);
	ASSERT_NE(persisted.EditContainers().end(), target);
	*moved = { moved->ViewId(), "sample.fixed", -25, moved->Visible() };
	*target = { target->ContainerId(), target->Location(), target->Order(), target->Visible(), "sample.movable.view" };

	const auto hydrated = state.HydrateInitialState(persisted);
	ASSERT_EQ(EWorkbenchLayoutHydrationStatus::Succeeded, hydrated.status);
	EXPECT_EQ("sample.fixed", View(hydrated.Snapshot(), "sample.movable.view").ContainerId());
	EXPECT_EQ(-25, View(hydrated.Snapshot(), "sample.movable.view").Order());
	ASSERT_TRUE(Container(hydrated.Snapshot(), "sample.fixed").ActiveViewId());
	EXPECT_EQ("sample.movable.view", *Container(hydrated.Snapshot(), "sample.fixed").ActiveViewId());
}

TEST(WorkbenchLayoutStateService, MementoSnapshotPreservesDeferredFocusAndActiveViewIntent)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	auto persisted = state.Snapshot();
	auto explorer = std::find_if(persisted.EditContainers().begin(), persisted.EditContainers().end(),
		[](const auto& container) { return container.ContainerId() == ids::viewContainer::Explorer; });
	ASSERT_NE(persisted.EditContainers().end(), explorer);
	*explorer = { explorer->ContainerId(), explorer->Location(), explorer->Order(), explorer->Visible(), "deferred.explorer.view" };
	persisted.EditViews().push_back({ "deferred.explorer.view",
		std::string(ids::viewContainer::Explorer), -41, true });
	persisted.SetFocus({
		std::nullopt,
		std::string(ids::viewContainer::Explorer),
		"deferred.explorer.view",
	});
	ASSERT_EQ(EWorkbenchLayoutHydrationStatus::Succeeded, state.HydrateInitialState(persisted).status);

	const auto live = state.Snapshot();
	ASSERT_TRUE(Container(live, ids::viewContainer::Explorer).ActiveViewId());
	EXPECT_NE("deferred.explorer.view", *Container(live, ids::viewContainer::Explorer).ActiveViewId());
	EXPECT_FALSE(live.Focus().ViewId());
	const auto memento = state.MementoSnapshot();
	ASSERT_TRUE(Container(memento, ids::viewContainer::Explorer).ActiveViewId());
	EXPECT_EQ("deferred.explorer.view", *Container(memento, ids::viewContainer::Explorer).ActiveViewId());
	ASSERT_TRUE(memento.Focus().ViewId());
	EXPECT_EQ("deferred.explorer.view", *memento.Focus().ViewId());

	WorkbenchLayoutStateService restored(registry.Snapshot());
	ASSERT_EQ(EWorkbenchLayoutHydrationStatus::Succeeded, restored.HydrateInitialState(memento).status);
	const auto roundTripped = restored.MementoSnapshot();
	EXPECT_EQ("deferred.explorer.view", *Container(roundTripped, ids::viewContainer::Explorer).ActiveViewId());
	EXPECT_EQ("deferred.explorer.view", *roundTripped.Focus().ViewId());
}

TEST(WorkbenchLayoutStateService, InvalidHydrationLeavesDefaultStateUntouched)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	const auto defaults = state.Snapshot();
	auto invalid = defaults;
	invalid.EditParts() = {
		{ std::string(ids::part::Sidebar), false, EWorkbenchPartPosition::Left },
		{ std::string(ids::part::Sidebar), true, EWorkbenchPartPosition::Left },
	};
	const auto hydrated = state.HydrateInitialState(invalid);
	EXPECT_EQ(EWorkbenchLayoutHydrationStatus::InvalidSnapshot, hydrated.status);
	const auto after = state.Snapshot();
	EXPECT_EQ(defaults.Revision(), after.Revision());
	EXPECT_EQ(defaults.Parts(), after.Parts());
	EXPECT_EQ(defaults.Containers(), after.Containers());
	EXPECT_EQ(defaults.Views(), after.Views());
	EXPECT_EQ(defaults.PanelAlignment(), after.PanelAlignment());
	EXPECT_EQ(defaults.Focus(), after.Focus());
}



TEST(WorkbenchLayoutStateService, RehydrateAfterSuccessfulInitialHydrationIsExplicitlyRejected)
{
	WorkbenchContributionRegistry registry;
	WorkbenchLayoutStateService state(registry.Snapshot());
	const auto persisted = state.Snapshot();
	ASSERT_EQ(EWorkbenchLayoutHydrationStatus::Succeeded, state.HydrateInitialState(persisted).status);
	EXPECT_EQ(EWorkbenchLayoutHydrationStatus::AlreadyHydrated, state.HydrateInitialState(persisted).status);
}

} // namespace
} // namespace workbench::layout
