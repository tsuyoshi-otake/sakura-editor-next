/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/viewcontainer/ViewContainerPagePool.h"

#include <map>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace workbench::viewcontainer {
namespace {

static_assert(std::is_nothrow_move_constructible_v<ViewContainerPageHost>);
static_assert(std::is_nothrow_move_constructible_v<std::optional<ViewContainerPageHost>>);
static_assert(std::is_nothrow_move_assignable_v<std::optional<ViewContainerPageHost>>);
static_assert(std::is_nothrow_move_constructible_v<ViewContainerPageState>);
static_assert(std::is_nothrow_move_constructible_v<std::optional<ViewContainerPageState>>);
static_assert(std::is_nothrow_move_assignable_v<std::optional<ViewContainerPageState>>);
static_assert(std::is_nothrow_move_constructible_v<ViewContainerPagePoolAttachResult>);
static_assert(std::is_nothrow_move_constructible_v<ViewContainerPagePoolDetachResult>);

} // namespace

class ViewContainerPagePool::Impl final {
public:
	explicit Impl(const ViewContainerPageRegistry& registry) : m_registry(registry) {}

private:
	class Entry final {
		friend class Impl;
		std::unique_ptr<IViewContainerPage> page;
		std::optional<ViewContainerPageHost> attachedHost;
		std::optional<ViewContainerFocusToken> pendingFocus;
		ViewContainerNativeHandle currentParent{};

	public:
		explicit Entry(std::unique_ptr<IViewContainerPage> value) : page(std::move(value)) {}
		Entry(Entry&&) noexcept = default;
		Entry& operator=(Entry&&) = delete;
		Entry(const Entry&) = delete;
		Entry& operator=(const Entry&) = delete;
		~Entry() { (void)Finalize(); }

		[[nodiscard]] EViewContainerPageCloseStatus Finalize() noexcept
		{
			if (!page) return EViewContainerPageCloseStatus::Closed;
			// Observers called by Close must not reacquire a dying page.
			auto closing = std::move(page);
			attachedHost.reset();
			pendingFocus.reset();
			currentParent = 0;
			return closing->Close();
		}
	};

	// The destination and rollback snapshots must be copied before any native
	// work. The pool consumes only the copy reserved for its own attachment.
	class AttachStaging final {
		friend class Impl;
		ViewContainerPageHost destinationForPool;
		ViewContainerPageState destinationState;
		std::optional<ViewContainerPageState> previousState;

	public:
		AttachStaging(const Entry& entry, const ViewContainerPageHost& destination)
			: destinationForPool(destination)
			, destinationState{ destination }
		{
			if (entry.attachedHost) {
				previousState.emplace(*entry.attachedHost);
			}
		}
	};

	using EntryMap = std::map<std::string, Entry, std::less<>>;

	// A factory may request another container synchronously. Reject only cycles,
	// keeping incomplete products out of the publicly observable pool.
	class Creation final {
	public:
		Creation(Impl& pool, std::string_view id) noexcept
			: m_pool(pool), m_id(id), m_previous(std::exchange(pool.m_creating, this)) {}
		Creation(const Creation&) = delete;
		Creation& operator=(const Creation&) = delete;
		~Creation() { m_pool.m_creating = m_previous; }

		[[nodiscard]] bool Includes(std::string_view id) const noexcept
		{
			for (auto* item = this; item; item = item->m_previous) {
				if (item->m_id == id) return true;
			}
			return false;
		}

	private:
		Impl& m_pool;
		const std::string_view m_id;
		const Creation* const m_previous;
	};

public:
	void FailNextStateStagingForTest() noexcept { m_failNextStateStagingForTest = true; }

	[[nodiscard]] ViewContainerPageAcquireResult Acquire(const std::string_view containerId) noexcept
	{
		if (m_shutdown) {
			return { EViewContainerPageAcquireStatus::PoolClosed, nullptr,
				EViewContainerPageCleanupOwner::None };
		}
		if (const auto found = m_entries.find(containerId); found != m_entries.end()) {
			if (!found->second.page) {
				return { EViewContainerPageAcquireStatus::PageClosed, nullptr,
					EViewContainerPageCleanupOwner::None };
			}
			return { EViewContainerPageAcquireStatus::Existing, found->second.page.get(),
				EViewContainerPageCleanupOwner::PagePool };
		}
		if (m_creating && m_creating->Includes(containerId)) {
			return { EViewContainerPageAcquireStatus::FactoryFailed, nullptr,
				EViewContainerPageCleanupOwner::None };
		}

		const auto descriptor = m_registry.RetainFactory(containerId);
		if (!descriptor) {
			return { EViewContainerPageAcquireStatus::UnknownContainer, nullptr,
				EViewContainerPageCleanupOwner::None };
		}
		const auto revision = m_registry.m_revision;
		const Creation creating(*this, descriptor->ContainerId());
		Entry candidate(descriptor->Create());
		if (!candidate.page) {
			return { EViewContainerPageAcquireStatus::FactoryFailed, nullptr,
				EViewContainerPageCleanupOwner::None };
		}
		if (candidate.page->ContainerId() != descriptor->ContainerId()
			|| !layout::WorkbenchContributionRegistry::IsValidStableId(candidate.page->ContainerId())) {
			return { EViewContainerPageAcquireStatus::InvalidPage, nullptr,
				EViewContainerPageCleanupOwner::PageDestructor };
		}

		// The factory can pump messages, revoke its registration or shut down
		// the pool. Discard such a product through Entry's exactly-once cleanup.
		if (m_shutdown || !m_registry.StillRegistered(descriptor, revision)) {
			return { m_shutdown ? EViewContainerPageAcquireStatus::PoolClosed
					: EViewContainerPageAcquireStatus::FactoryFailed,
				nullptr, EViewContainerPageCleanupOwner::PageDestructor };
		}
		try {
			const auto [inserted, created] = m_entries.try_emplace(
				descriptor->ContainerId(), std::move(candidate));
			return { created ? EViewContainerPageAcquireStatus::Created
					: EViewContainerPageAcquireStatus::Existing,
				inserted->second.page.get(), EViewContainerPageCleanupOwner::PagePool };
		} catch (const std::bad_alloc&) {
			return { EViewContainerPageAcquireStatus::Failed, nullptr,
				EViewContainerPageCleanupOwner::PageDestructor };
		} catch (const std::length_error&) {
			return { EViewContainerPageAcquireStatus::Failed, nullptr,
				EViewContainerPageCleanupOwner::PageDestructor };
		}
	}

private:
	[[nodiscard]] static EViewContainerPageTransitionStage Rollback(Entry& entry,
		std::optional<ViewContainerPageHost>& targetHost,
		const std::optional<ViewContainerFocusToken>& focusToken) noexcept
	{
		if (entry.attachedHost) {
			if (entry.page->Detach(*entry.attachedHost)
				!= EViewContainerPageDetachStatus::Detached) {
				return EViewContainerPageTransitionStage::Detach;
			}
			entry.attachedHost.reset();
		}
		const auto targetParent = targetHost ? targetHost->NativeParent() : 0;
		if (entry.currentParent != targetParent) {
			if (entry.page->Reparent(targetParent)
				!= EViewContainerPageReparentStatus::Reparented) {
				return EViewContainerPageTransitionStage::Reparent;
			}
			entry.currentParent = targetParent;
		}
		if (targetHost) {
			if (entry.page->Attach(*targetHost) != EViewContainerPageAttachStatus::Attached) {
				return EViewContainerPageTransitionStage::Attach;
			}
			entry.attachedHost = std::move(targetHost);
			if (focusToken && entry.page->RestoreFocusToken(*focusToken)
				!= EViewContainerFocusRestoreStatus::Restored) {
				return EViewContainerPageTransitionStage::RestoreFocus;
			}
		}
		return EViewContainerPageTransitionStage::None;
	}

public:
	[[nodiscard]] ViewContainerPagePoolAttachResult Attach(const std::string_view containerId,
		const ViewContainerPageHost& destination) noexcept
	{
		if (m_shutdown) return AttachEmpty(EViewContainerPagePoolAttachStatus::PoolClosed);
		const auto* descriptor = m_registry.Find(containerId);
		if (descriptor == nullptr) return AttachEmpty(EViewContainerPagePoolAttachStatus::UnknownContainer);
		if (!destination.IsValid()) return AttachEmpty(EViewContainerPagePoolAttachStatus::InvalidHost);
		if (!descriptor->Supports(destination.Location())) {
			return AttachEmpty(EViewContainerPagePoolAttachStatus::DestinationNotSupported);
		}

		const auto acquired = Acquire(containerId);
		if (!acquired.Succeeded()) {
			const auto status = acquired.status == EViewContainerPageAcquireStatus::PageClosed
				? EViewContainerPagePoolAttachStatus::PageClosed
				: acquired.status == EViewContainerPageAcquireStatus::PoolClosed
					? EViewContainerPagePoolAttachStatus::PoolClosed
					: EViewContainerPagePoolAttachStatus::PageUnavailable;
			return { status, EViewContainerPageTransitionStage::None,
				EViewContainerPageTransitionStage::None, std::nullopt, acquired.cleanupOwner };
		}

		auto found = m_entries.find(acquired.page->ContainerId());
		if (found == m_entries.end() || !found->second.page) {
			return AttachEmpty(EViewContainerPagePoolAttachStatus::PageUnavailable);
		}
		auto& entry = found->second;
		if (entry.attachedHost == destination) {
			auto state = StageCurrentState(entry);
			if (!state) return AttachInternalFailure(entry);
			return AttachWithState(EViewContainerPagePoolAttachStatus::AlreadyAttached,
				std::move(*state));
		}

		auto staging = Stage<AttachStaging>(entry, destination);
		if (!staging) return AttachInternalFailure(entry);
		// The owning copies are complete. Native work below uses only noexcept moves,
		// scalar state changes, and the noexcept page contract.
		auto focusToken = entry.pendingFocus;
		std::optional<ViewContainerPageHost> rollbackHost;
		if (entry.attachedHost) {
			const auto capture = entry.page->CaptureFocusToken();
			if (capture.status == EViewContainerFocusCaptureStatus::Failed
				|| (capture.status == EViewContainerFocusCaptureStatus::Captured && !capture.token)) {
				return AttachFailure(EViewContainerPagePoolAttachStatus::FocusCaptureFailed,
					EViewContainerPageTransitionStage::CaptureFocus, std::move(staging->previousState));
			}
			if (capture.status == EViewContainerFocusCaptureStatus::Captured) focusToken = capture.token;
			if (entry.page->Detach(*entry.attachedHost)
				!= EViewContainerPageDetachStatus::Detached) {
				return AttachFailure(EViewContainerPagePoolAttachStatus::DetachFailed,
					EViewContainerPageTransitionStage::Detach, std::move(staging->previousState));
			}
			rollbackHost = std::move(entry.attachedHost);
			entry.attachedHost.reset();
		}

		if (entry.currentParent != destination.NativeParent()) {
			if (entry.page->Reparent(destination.NativeParent())
				!= EViewContainerPageReparentStatus::Reparented) {
				return AttachRollback(EViewContainerPagePoolAttachStatus::ReparentFailed,
					EViewContainerPageTransitionStage::Reparent, entry, rollbackHost,
					focusToken, *staging);
			}
			entry.currentParent = destination.NativeParent();
		}
		if (entry.page->Attach(destination) != EViewContainerPageAttachStatus::Attached) {
			return AttachRollback(EViewContainerPagePoolAttachStatus::AttachFailed,
				EViewContainerPageTransitionStage::Attach, entry, rollbackHost,
				focusToken, *staging);
		}
		entry.attachedHost.emplace(std::move(staging->destinationForPool));
		if (focusToken && entry.page->RestoreFocusToken(*focusToken)
			!= EViewContainerFocusRestoreStatus::Restored) {
			return AttachRollback(EViewContainerPagePoolAttachStatus::FocusRestoreFailed,
				EViewContainerPageTransitionStage::RestoreFocus, entry, rollbackHost,
				focusToken, *staging);
		}
		entry.pendingFocus.reset();
		return AttachWithState(EViewContainerPagePoolAttachStatus::Attached,
			std::move(staging->destinationState));
	}

	[[nodiscard]] ViewContainerPagePoolDetachResult Detach(const std::string_view containerId) noexcept
	{
		if (m_shutdown) return DetachEmpty(EViewContainerPagePoolDetachStatus::PoolClosed);
		if (m_registry.Find(containerId) == nullptr) {
			return DetachEmpty(EViewContainerPagePoolDetachStatus::UnknownContainer);
		}
		auto found = m_entries.find(containerId);
		if (found == m_entries.end()) return DetachEmpty(EViewContainerPagePoolDetachStatus::NotAcquired);
		auto& entry = found->second;
		if (!entry.page) {
			return DetachWithState(EViewContainerPagePoolDetachStatus::PageClosed,
				ViewContainerPageState::Closed(), EViewContainerPageCleanupOwner::None);
		}
		if (!entry.attachedHost) {
			return DetachWithState(EViewContainerPagePoolDetachStatus::AlreadyDetached,
				ViewContainerPageState::Detached(), EViewContainerPageCleanupOwner::PagePool);
		}

		auto previousState = StageCurrentState(entry);
		if (!previousState) return DetachInternalFailure();
		// The owning result copy is complete before the first native page operation.
		auto focusToken = entry.pendingFocus;
		const auto capture = entry.page->CaptureFocusToken();
		if (capture.status == EViewContainerFocusCaptureStatus::Failed
			|| (capture.status == EViewContainerFocusCaptureStatus::Captured && !capture.token)) {
			return DetachFailure(EViewContainerPagePoolDetachStatus::FocusCaptureFailed,
				EViewContainerPageTransitionStage::CaptureFocus, std::move(*previousState));
		}
		if (capture.status == EViewContainerFocusCaptureStatus::Captured) focusToken = capture.token;
		if (entry.page->Detach(*entry.attachedHost) != EViewContainerPageDetachStatus::Detached) {
			return DetachFailure(EViewContainerPagePoolDetachStatus::DetachFailed,
				EViewContainerPageTransitionStage::Detach, std::move(*previousState));
		}
		auto rollbackHost = std::move(entry.attachedHost);
		entry.attachedHost.reset();
		if (entry.currentParent != 0) {
			if (entry.page->Reparent(0) != EViewContainerPageReparentStatus::Reparented) {
				return DetachRollback(EViewContainerPagePoolDetachStatus::ReparentFailed,
					EViewContainerPageTransitionStage::Reparent, entry, rollbackHost,
					focusToken, std::move(*previousState));
			}
			entry.currentParent = 0;
		}
		entry.pendingFocus = focusToken;
		return DetachWithState(EViewContainerPagePoolDetachStatus::Detached,
			ViewContainerPageState::Detached(), EViewContainerPageCleanupOwner::PagePool);
	}

	[[nodiscard]] ViewContainerPagePoolCloseResult Close(const std::string_view containerId) noexcept
	{
		if (m_registry.Find(containerId) == nullptr) {
			return { EViewContainerPagePoolCloseStatus::UnknownContainer,
				EViewContainerPageCleanupOwner::None };
		}
		auto found = m_entries.find(containerId);
		if (found == m_entries.end()) {
			return { EViewContainerPagePoolCloseStatus::NotAcquired,
				EViewContainerPageCleanupOwner::None };
		}
		auto& entry = found->second;
		if (!entry.page) {
			return { EViewContainerPagePoolCloseStatus::AlreadyClosed,
				EViewContainerPageCleanupOwner::None };
		}
		const auto status = entry.Finalize();
		return { status == EViewContainerPageCloseStatus::Closed
				? EViewContainerPagePoolCloseStatus::Closed
				: EViewContainerPagePoolCloseStatus::CloseFailed,
			status == EViewContainerPageCloseStatus::Closed
				? EViewContainerPageCleanupOwner::None
				: EViewContainerPageCleanupOwner::PageDestructor };
	}

	[[nodiscard]] bool Release(const std::string_view containerId) noexcept
	{
		if (m_registry.Find(containerId)) return false;
		const auto found = m_entries.find(containerId);
		if (found == m_entries.end()) return true;
		// Extraction makes reentrant observers see absence before Close/destruction.
		auto removed = m_entries.extract(found);
		(void)removed.mapped().Finalize();
		return true;
	}

	[[nodiscard]] ViewContainerPagePoolShutdownResult Shutdown() noexcept
	{
		if (m_shutdown) return { EViewContainerPagePoolShutdownStatus::AlreadyClosed, 0, 0 };
		m_shutdown = true;
		std::size_t closed{};
		std::size_t failed{};
		for (auto& [id, entry] : m_entries) {
			(void)id;
			if (!entry.page) continue;
			if (entry.Finalize() == EViewContainerPageCloseStatus::Closed) ++closed;
			else ++failed;
		}
		return { failed == 0 ? EViewContainerPagePoolShutdownStatus::Closed
				: EViewContainerPagePoolShutdownStatus::CloseFailed,
			closed, failed };
	}

	[[nodiscard]] ViewContainerPageStateResult State(const std::string_view containerId) noexcept
	{
		const auto found = m_entries.find(containerId);
		if (found == m_entries.end()) {
			return { EViewContainerPageStateStatus::NotAcquired, std::nullopt };
		}
		auto state = StageCurrentState(found->second);
		if (!state) return { EViewContainerPageStateStatus::InternalFailure, std::nullopt };
		return { EViewContainerPageStateStatus::Found, std::move(state) };
	}

	[[nodiscard]] std::size_t Size() const noexcept { return m_entries.size(); }

private:
	// Only owned strings are copied here. A failed copy consumes no focus token
	// and publishes no native transition. Fault injection follows this same path.
	template<class Snapshot, class... Args>
	[[nodiscard]] std::optional<Snapshot> Stage(Args&&... args) noexcept
	{
		// State() is read-only in production. Only an explicitly armed test
		// fault is consumed, once, by the next actual snapshot attempt.
		if (m_failNextStateStagingForTest) {
			m_failNextStateStagingForTest = false;
			return std::nullopt;
		}
		try {
			return std::optional<Snapshot>(std::in_place, std::forward<Args>(args)...);
		} catch (const std::bad_alloc&) {
			return std::nullopt;
		} catch (const std::length_error&) {
			return std::nullopt;
		}
	}

	[[nodiscard]] std::optional<ViewContainerPageState> StageCurrentState(const Entry& entry) noexcept
	{
		if (!entry.page) return Stage<ViewContainerPageState>(ViewContainerPageState::Closed());
		if (!entry.attachedHost) return Stage<ViewContainerPageState>(ViewContainerPageState::Detached());
		return Stage<ViewContainerPageState>(*entry.attachedHost);
	}

	[[nodiscard]] static ViewContainerPagePoolAttachResult AttachEmpty(
		const EViewContainerPagePoolAttachStatus status) noexcept
	{
		return { status, EViewContainerPageTransitionStage::None,
			EViewContainerPageTransitionStage::None, std::nullopt,
			EViewContainerPageCleanupOwner::None };
	}

	[[nodiscard]] static ViewContainerPagePoolAttachResult AttachInternalFailure(
		const Entry& entry) noexcept
	{
		return { EViewContainerPagePoolAttachStatus::InternalFailure,
			EViewContainerPageTransitionStage::None,
			EViewContainerPageTransitionStage::None, std::nullopt,
			entry.page ? EViewContainerPageCleanupOwner::PagePool
				: EViewContainerPageCleanupOwner::None };
	}

	[[nodiscard]] static ViewContainerPagePoolAttachResult AttachWithState(
		const EViewContainerPagePoolAttachStatus status,
		ViewContainerPageState state) noexcept
	{
		return { status, EViewContainerPageTransitionStage::None,
			EViewContainerPageTransitionStage::None, std::move(state),
			EViewContainerPageCleanupOwner::PagePool };
	}

	[[nodiscard]] static ViewContainerPagePoolAttachResult AttachFailure(
		const EViewContainerPagePoolAttachStatus status,
		const EViewContainerPageTransitionStage failedStage,
		std::optional<ViewContainerPageState> state) noexcept
	{
		return { status, failedStage, EViewContainerPageTransitionStage::None,
			std::move(state), EViewContainerPageCleanupOwner::PagePool };
	}

	[[nodiscard]] static std::optional<ViewContainerPageState> SelectAttachState(
		const Entry& entry, AttachStaging& staging) noexcept
	{
		if (!entry.page) return ViewContainerPageState::Closed();
		if (!entry.attachedHost) return ViewContainerPageState::Detached();
		if (staging.destinationState.Host()
			&& *entry.attachedHost == *staging.destinationState.Host()) {
			return std::move(staging.destinationState);
		}
		if (staging.previousState && staging.previousState->Host()
			&& *entry.attachedHost == *staging.previousState->Host()) {
			return std::move(staging.previousState);
		}
		return std::nullopt;
	}

	[[nodiscard]] static ViewContainerPagePoolAttachResult AttachRollback(
		const EViewContainerPagePoolAttachStatus failureStatus,
		const EViewContainerPageTransitionStage failedStage, Entry& entry,
		std::optional<ViewContainerPageHost>& rollbackHost,
		const std::optional<ViewContainerFocusToken>& focusToken,
		AttachStaging& staging) noexcept
	{
		const auto rollbackStage = Rollback(entry, rollbackHost, focusToken);
		if (rollbackStage == EViewContainerPageTransitionStage::None && staging.previousState) {
			entry.pendingFocus.reset();
		} else if (focusToken) {
			entry.pendingFocus = focusToken;
		}
		return { rollbackStage == EViewContainerPageTransitionStage::None
				? failureStatus : EViewContainerPagePoolAttachStatus::RollbackFailed,
			failedStage, rollbackStage, SelectAttachState(entry, staging),
			EViewContainerPageCleanupOwner::PagePool };
	}

	[[nodiscard]] static ViewContainerPagePoolDetachResult DetachEmpty(
		const EViewContainerPagePoolDetachStatus status) noexcept
	{
		return { status, EViewContainerPageTransitionStage::None,
			EViewContainerPageTransitionStage::None, std::nullopt,
			EViewContainerPageCleanupOwner::None };
	}

	[[nodiscard]] static ViewContainerPagePoolDetachResult DetachInternalFailure() noexcept
	{
		return { EViewContainerPagePoolDetachStatus::InternalFailure,
			EViewContainerPageTransitionStage::None,
			EViewContainerPageTransitionStage::None, std::nullopt,
			EViewContainerPageCleanupOwner::PagePool };
	}

	[[nodiscard]] static ViewContainerPagePoolDetachResult DetachWithState(
		const EViewContainerPagePoolDetachStatus status, ViewContainerPageState state,
		const EViewContainerPageCleanupOwner cleanupOwner) noexcept
	{
		return { status, EViewContainerPageTransitionStage::None,
			EViewContainerPageTransitionStage::None, std::move(state), cleanupOwner };
	}

	[[nodiscard]] static ViewContainerPagePoolDetachResult DetachFailure(
		const EViewContainerPagePoolDetachStatus status,
		const EViewContainerPageTransitionStage failedStage,
		ViewContainerPageState state) noexcept
	{
		return { status, failedStage, EViewContainerPageTransitionStage::None,
			std::move(state), EViewContainerPageCleanupOwner::PagePool };
	}

	[[nodiscard]] static ViewContainerPagePoolDetachResult DetachRollback(
		const EViewContainerPagePoolDetachStatus failureStatus,
		const EViewContainerPageTransitionStage failedStage, Entry& entry,
		std::optional<ViewContainerPageHost>& rollbackHost,
		const std::optional<ViewContainerFocusToken>& focusToken,
		ViewContainerPageState previousState) noexcept
	{
		const auto rollbackStage = Rollback(entry, rollbackHost, focusToken);
		if (rollbackStage == EViewContainerPageTransitionStage::None) entry.pendingFocus.reset();
		else if (focusToken) entry.pendingFocus = focusToken;
		std::optional<ViewContainerPageState> finalState;
		if (entry.attachedHost) finalState.emplace(std::move(previousState));
		else finalState.emplace(ViewContainerPageState::Detached());
		return { rollbackStage == EViewContainerPageTransitionStage::None
				? failureStatus : EViewContainerPagePoolDetachStatus::RollbackFailed,
			failedStage, rollbackStage, std::move(finalState),
			EViewContainerPageCleanupOwner::PagePool };
	}

	const ViewContainerPageRegistry& m_registry;
	EntryMap m_entries;
	bool m_shutdown{};
	bool m_failNextStateStagingForTest{};
	const Creation* m_creating{};
};

ViewContainerPagePool::ViewContainerPagePool(const ViewContainerPageRegistry& registry)
	: m_impl(std::make_unique<Impl>(registry))
{
}

ViewContainerPagePool::~ViewContainerPagePool()
{
	if (m_impl) (void)m_impl->Shutdown();
}

ViewContainerPageAcquireResult ViewContainerPagePool::Acquire(
	const std::string_view containerId) noexcept
{
	return m_impl->Acquire(containerId);
}

ViewContainerPagePoolAttachResult ViewContainerPagePool::Attach(
	const std::string_view containerId, const ViewContainerPageHost& destination) noexcept
{
	return m_impl->Attach(containerId, destination);
}

ViewContainerPagePoolDetachResult ViewContainerPagePool::Detach(
	const std::string_view containerId) noexcept
{
	return m_impl->Detach(containerId);
}

ViewContainerPagePoolCloseResult ViewContainerPagePool::Close(
	const std::string_view containerId) noexcept
{
	return m_impl->Close(containerId);
}

bool ViewContainerPagePool::Release(const std::string_view containerId) noexcept
{
	return m_impl->Release(containerId);
}

ViewContainerPagePoolShutdownResult ViewContainerPagePool::Shutdown() noexcept
{
	return m_impl->Shutdown();
}

ViewContainerPageStateResult ViewContainerPagePool::State(
	const std::string_view containerId) const noexcept
{
	return m_impl->State(containerId);
}

std::size_t ViewContainerPagePool::Size() const noexcept
{
	return m_impl->Size();
}

void ViewContainerPagePool::FailNextStateStagingForTest() noexcept
{
	m_impl->FailNextStateStagingForTest();
}

} // namespace workbench::viewcontainer
