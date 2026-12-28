/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/viewcontainer/ViewContainerPageRegistry.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

namespace workbench::viewcontainer {

enum class EViewContainerPageStableState : std::uint8_t {
	Detached,
	Attached,
	Closed,
};

class ViewContainerPageState final {
public:
	explicit ViewContainerPageState(ViewContainerPageHost host) noexcept
		: m_state(EViewContainerPageStableState::Attached), m_host(std::move(host)) {}
	[[nodiscard]] static ViewContainerPageState Detached() noexcept
	{
		return ViewContainerPageState(EViewContainerPageStableState::Detached);
	}
	[[nodiscard]] static ViewContainerPageState Closed() noexcept
	{
		return ViewContainerPageState(EViewContainerPageStableState::Closed);
	}

	[[nodiscard]] EViewContainerPageStableState State() const noexcept { return m_state; }
	[[nodiscard]] const std::optional<ViewContainerPageHost>& Host() const noexcept { return m_host; }
	[[nodiscard]] bool IsAttachedTo(ViewContainerNativeHandle parent) const noexcept
	{
		return m_host && m_host->NativeParent() == parent;
	}

private:
	explicit ViewContainerPageState(EViewContainerPageStableState state) noexcept : m_state(state) {}
	EViewContainerPageStableState m_state;
	std::optional<ViewContainerPageHost> m_host;
};

enum class EViewContainerPageCleanupOwner : std::uint8_t {
	None,
	PagePool,
	PageDestructor,
};

enum class EViewContainerPageAcquireStatus : std::uint8_t {
	Created,
	Existing,
	UnknownContainer,
	PageClosed,
	PoolClosed,
	FactoryFailed,
	InvalidPage,
	Failed,
};

struct ViewContainerPageAcquireResult final {
	const EViewContainerPageAcquireStatus status{ EViewContainerPageAcquireStatus::Failed };
	IViewContainerPage* const page{};
	const EViewContainerPageCleanupOwner cleanupOwner{ EViewContainerPageCleanupOwner::None };

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EViewContainerPageAcquireStatus::Created
			|| status == EViewContainerPageAcquireStatus::Existing;
	}
};

enum class EViewContainerPageTransitionStage : std::uint8_t {
	None,
	CaptureFocus,
	Detach,
	Reparent,
	Attach,
	RestoreFocus,
};

enum class EViewContainerPagePoolAttachStatus : std::uint8_t {
	Attached,
	AlreadyAttached,
	UnknownContainer,
	InvalidHost,
	DestinationNotSupported,
	PageUnavailable,
	PageClosed,
	PoolClosed,
	FocusCaptureFailed,
	DetachFailed,
	ReparentFailed,
	AttachFailed,
	FocusRestoreFailed,
	RollbackFailed,
	InternalFailure,
};

enum class EViewContainerPagePoolDetachStatus : std::uint8_t {
	Detached,
	AlreadyDetached,
	UnknownContainer,
	NotAcquired,
	PageClosed,
	PoolClosed,
	FocusCaptureFailed,
	DetachFailed,
	ReparentFailed,
	RollbackFailed,
	InternalFailure,
};

//! Attach and Detach use the same staged-state and compensation contract.
//! The selected snapshot moves into the result without allocating after native work.
template<class Status, Status Changed, Status Unchanged>
class ViewContainerPageTransitionResult final {
public:
	ViewContainerPageTransitionResult(Status outcome,
		EViewContainerPageTransitionStage failure = EViewContainerPageTransitionStage::None,
		EViewContainerPageTransitionStage rollback = EViewContainerPageTransitionStage::None,
		std::optional<ViewContainerPageState> finalState = {},
		EViewContainerPageCleanupOwner owner = EViewContainerPageCleanupOwner::None) noexcept
		: status(outcome), failedStage(failure), rollbackFailedStage(rollback),
		  cleanupOwner(owner), m_finalState(std::move(finalState)) {}

	const Status status;
	const EViewContainerPageTransitionStage failedStage;
	const EViewContainerPageTransitionStage rollbackFailedStage;
	const EViewContainerPageCleanupOwner cleanupOwner;

	[[nodiscard]] bool Succeeded() const noexcept { return status == Changed || status == Unchanged; }
	//! Empty when no page is available or an owning copy could not be staged.
	[[nodiscard]] const std::optional<ViewContainerPageState>& FinalState() const noexcept { return m_finalState; }

private:
	std::optional<ViewContainerPageState> m_finalState;
};

using ViewContainerPagePoolAttachResult = ViewContainerPageTransitionResult<
	EViewContainerPagePoolAttachStatus, EViewContainerPagePoolAttachStatus::Attached,
	EViewContainerPagePoolAttachStatus::AlreadyAttached>;
using ViewContainerPagePoolDetachResult = ViewContainerPageTransitionResult<
	EViewContainerPagePoolDetachStatus, EViewContainerPagePoolDetachStatus::Detached,
	EViewContainerPagePoolDetachStatus::AlreadyDetached>;

enum class EViewContainerPagePoolCloseStatus : std::uint8_t {
	Closed,
	AlreadyClosed,
	UnknownContainer,
	NotAcquired,
	CloseFailed,
};

struct ViewContainerPagePoolCloseResult final {
	const EViewContainerPagePoolCloseStatus status;
	const EViewContainerPageCleanupOwner cleanupOwner;

	//! Finalize relinquishes the page even on a native close failure.
	[[nodiscard]] std::optional<ViewContainerPageState> FinalState() const noexcept
	{
		if (status == EViewContainerPagePoolCloseStatus::UnknownContainer
			|| status == EViewContainerPagePoolCloseStatus::NotAcquired) return std::nullopt;
		return ViewContainerPageState::Closed();
	}
};

enum class EViewContainerPagePoolShutdownStatus : std::uint8_t {
	Closed,
	CloseFailed,
	AlreadyClosed,
};

struct ViewContainerPagePoolShutdownResult final {
	const EViewContainerPagePoolShutdownStatus status{ EViewContainerPagePoolShutdownStatus::AlreadyClosed };
	const std::size_t closedCount{};
	const std::size_t failedCount{};
};

enum class EViewContainerPageStateStatus : std::uint8_t {
	Found,
	NotAcquired,
	InternalFailure,
};

class ViewContainerPageStateResult final {
public:
	ViewContainerPageStateResult(EViewContainerPageStateStatus outcome,
		std::optional<ViewContainerPageState> state) noexcept
		: status(outcome), m_state(std::move(state)) {}

	const EViewContainerPageStateStatus status;
	[[nodiscard]] const std::optional<ViewContainerPageState>& Snapshot() const noexcept { return m_state; }

private:
	std::optional<ViewContainerPageState> m_state;
};

struct ViewContainerPagePoolTestPeer;

//! Indexed, single-owner pool. One container ID maps to one page lifetime and a
//! copied zero-or-one host value; the pool never retains host ownership. The
//! borrowed registry must outlive the pool. Every non-close terminal that owns a
//! page reports PagePool cleanup ownership; Close releases the page immediately.
class ViewContainerPagePool final {
public:
	explicit ViewContainerPagePool(const ViewContainerPageRegistry& registry);
	~ViewContainerPagePool();

	ViewContainerPagePool(const ViewContainerPagePool&) = delete;
	ViewContainerPagePool& operator=(const ViewContainerPagePool&) = delete;

	[[nodiscard]] ViewContainerPageAcquireResult Acquire(std::string_view containerId) noexcept;
	[[nodiscard]] ViewContainerPagePoolAttachResult Attach(
		std::string_view containerId, const ViewContainerPageHost& destination) noexcept;
	[[nodiscard]] ViewContainerPagePoolDetachResult Detach(std::string_view containerId) noexcept;
	[[nodiscard]] ViewContainerPagePoolCloseResult Close(std::string_view containerId) noexcept;
	//! Requires the factory to be revoked first; releases even a closed tombstone.
	[[nodiscard]] bool Release(std::string_view containerId) noexcept;
	[[nodiscard]] ViewContainerPagePoolShutdownResult Shutdown() noexcept;
	[[nodiscard]] ViewContainerPageStateResult State(
		std::string_view containerId) const noexcept;
	[[nodiscard]] std::size_t Size() const noexcept;

private:
	friend struct ViewContainerPagePoolTestPeer;
	//! Deterministic private seam; production callers cannot inject staging failure.
	void FailNextStateStagingForTest() noexcept;

	class Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace workbench::viewcontainer
