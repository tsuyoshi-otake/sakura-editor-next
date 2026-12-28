/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "platform/foundation/ChangeNotifications.h"
#include "workbench/layout/WorkbenchLayoutStateTypes.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace workbench::layout {

struct WorkbenchContributionSnapshot;
struct WorkbenchLayoutStateMutator;

//! Requests describe one immutable operation. A retry with different arguments
//! must be a new request and is checked against the retained operation ID.
struct SetWorkbenchPartVisibilityRequest {
	const WorkbenchLayoutOperationMetadata operation;
	const std::string partId;
	const bool visible = true;
};

struct SetWorkbenchPartExtentRequest {
	const WorkbenchLayoutOperationMetadata operation;
	const std::string partId;
	const std::optional<std::uint32_t> committedExtentDip;
};

struct RevealWorkbenchContainerRequest {
	const WorkbenchLayoutOperationMetadata operation;
	const std::string containerId;
};

//! Activation selects a deterministic active view for the container but never changes keyboard focus.
struct ActivateWorkbenchContainerRequest {
	const WorkbenchLayoutOperationMetadata operation;
	const std::string containerId;
};

//! Reveal never changes the active view or the focus target.
struct RevealWorkbenchViewRequest {
	const WorkbenchLayoutOperationMetadata operation;
	const std::string viewId;
};

struct SetWorkbenchViewVisibilityRequest {
	const WorkbenchLayoutOperationMetadata operation;
	const std::string viewId;
	const bool visible = true;
};

//! Activation selects this view in its current container but never changes keyboard focus.
struct ActivateWorkbenchViewRequest {
	const WorkbenchLayoutOperationMetadata operation;
	const std::string viewId;
};

struct MoveWorkbenchContainerRequest {
	const WorkbenchLayoutOperationMetadata operation;
	const std::string containerId;
	const EWorkbenchViewContainerLocation location = EWorkbenchViewContainerLocation::SideBar;
	const std::int32_t order = 0;
};

struct MoveWorkbenchViewRequest {
	const WorkbenchLayoutOperationMetadata operation;
	const std::string viewId;
	const std::string targetContainerId;
	const std::int32_t order = 0;
};

struct SetWorkbenchFocusRequest {
	const WorkbenchLayoutOperationMetadata operation;
	const WorkbenchFocusState focus;
};

struct SetWorkbenchPanelAlignmentRequest {
	const WorkbenchLayoutOperationMetadata operation;
	const EWorkbenchPanelAlignment alignment = EWorkbenchPanelAlignment::Center;
};

struct ReconcileWorkbenchContributionsRequest {
	const WorkbenchLayoutOperationMetadata operation;
};

struct ApplyWorkbenchLayoutTransactionRequest {
	const WorkbenchLayoutOperationMetadata operation;
	const std::vector<WorkbenchLayoutTransactionChange> changes;
};

/*!
	@brief Revisioned, pure layout state derived from stable workbench contribution IDs.

	The service never stores HWNDs, drag state, hover state, maximized state, CShareData,
	or persistence handles. A platform adapter serializes `MementoSnapshot()` through a separate
	memento boundary. Failed operations return the last stable snapshot and cannot mutate it.
*/
class WorkbenchLayoutStateService final {
public:
	//! Each instance owns its replay history. A new generation starts with an
	//! empty history even when hydrated from the previous instance's memento.
	struct Session {
		const std::uint64_t generation = 1;
		const std::size_t maxCompletedOperations = kMaxWorkbenchLayoutCompletedOperations;
	};
	explicit WorkbenchLayoutStateService(const WorkbenchContributionSnapshot& contributions);
	WorkbenchLayoutStateService(const WorkbenchContributionSnapshot& contributions, Session session);
	~WorkbenchLayoutStateService();
	WorkbenchLayoutStateService(const WorkbenchLayoutStateService&) = delete;
	WorkbenchLayoutStateService& operator=(const WorkbenchLayoutStateService&) = delete;

	[[nodiscard]] WorkbenchLayoutStateSnapshot Snapshot() const;
	//! Persistence projection: includes deferred focus/active intent without exposing it as live UI state.
	[[nodiscard]] WorkbenchLayoutStateSnapshot MementoSnapshot() const;
	/*!
		@brief Atomically applies one already-decoded layout memento before normal use.

		Hydration is intentionally one-shot: a successful call leaves the model at
		revision zero, refreshes the rollback snapshot, and never notifies observers.
		A later call returns `AlreadyHydrated`; callers must create a new runtime for
		a different profile/workspace memento rather than replacing live UI state.
	*/
	[[nodiscard]] WorkbenchLayoutHydrationResult HydrateInitialState(const WorkbenchLayoutStateSnapshot& persisted);
	[[nodiscard]] WorkbenchLayoutOperationResult SetPartVisibility(const SetWorkbenchPartVisibilityRequest& request);
	[[nodiscard]] WorkbenchLayoutOperationResult SetPartExtent(const SetWorkbenchPartExtentRequest& request);
	[[nodiscard]] WorkbenchLayoutOperationResult RevealContainer(const RevealWorkbenchContainerRequest& request);
	[[nodiscard]] WorkbenchLayoutOperationResult ActivateContainer(const ActivateWorkbenchContainerRequest& request);
	[[nodiscard]] WorkbenchLayoutOperationResult RevealView(const RevealWorkbenchViewRequest& request);
	[[nodiscard]] WorkbenchLayoutOperationResult SetViewVisibility(const SetWorkbenchViewVisibilityRequest& request);
	[[nodiscard]] WorkbenchLayoutOperationResult ActivateView(const ActivateWorkbenchViewRequest& request);
	[[nodiscard]] WorkbenchLayoutOperationResult MoveContainer(const MoveWorkbenchContainerRequest& request);
	[[nodiscard]] WorkbenchLayoutOperationResult MoveView(const MoveWorkbenchViewRequest& request);
	[[nodiscard]] WorkbenchLayoutOperationResult SetFocus(const SetWorkbenchFocusRequest& request);
	[[nodiscard]] WorkbenchLayoutOperationResult SetPanelAlignment(const SetWorkbenchPanelAlignmentRequest& request);
	/*! @brief Validates a bounded sequence against a shadow state and commits it as one revision. */
	[[nodiscard]] WorkbenchLayoutOperationResult ApplyTransaction(
		const ApplyWorkbenchLayoutTransactionRequest& request);
	[[nodiscard]] WorkbenchLayoutOperationResult Reconcile(const WorkbenchContributionSnapshot& contributions,
		const ReconcileWorkbenchContributionsRequest& request);
	//! A null result leaves no listener installed. The handle may outlive this service.
	[[nodiscard]] std::unique_ptr<IWorkbenchLayoutSubscription> Observe(WorkbenchLayoutChangeCallback callback) noexcept;

private:
	friend struct WorkbenchLayoutStateMutator;
	friend struct WorkbenchLayoutStateServiceTestAccess;
	struct ContributionIndex;
	class Model;
	class Publication;
	class PendingReplay;

	[[nodiscard]] static std::unique_ptr<ContributionIndex> MakeContributionIndex(const WorkbenchContributionSnapshot& contributions);
	[[nodiscard]] static bool IsValidPersistedSnapshot(const WorkbenchLayoutStateSnapshot& persisted) noexcept;
	[[nodiscard]] WorkbenchLayoutStateSnapshot SnapshotOf(const Model& state) const;
	[[nodiscard]] WorkbenchLayoutOperationResult ResultLocked(EWorkbenchLayoutOperationStatus status,
		EWorkbenchLayoutOperationReason reason, std::optional<std::size_t> rejected = std::nullopt) const;
	[[nodiscard]] std::optional<WorkbenchLayoutOperationResult> CheckOperationLocked(
		const WorkbenchLayoutOperationMetadata& operation, const std::string& fingerprint) const;
	[[nodiscard]] bool IsExpectedRevisionCurrentLocked(const WorkbenchLayoutOperationMetadata& operation) const noexcept;
	[[nodiscard]] WorkbenchLayoutOperationResult CommitLocked(std::vector<WorkbenchLayoutChange> changes);
	//! Serialization, revisions retained for replay and delivery survive model replacement.
	const std::uint64_t m_generation;
	const std::unique_ptr<Publication> m_publication;
	std::unique_ptr<Model> m_model;
	bool m_initialHydrationCompleted = false;
	platform::foundation::ChangeNotifications<WorkbenchLayoutChangeBatch, IWorkbenchLayoutSubscription> m_notifications;
	//! Private deterministic failure seam. Production has no setter; the focused test owns access.
	std::function<bool(std::size_t)> m_transactionChangeHookForTesting;
};

} // namespace workbench::layout
