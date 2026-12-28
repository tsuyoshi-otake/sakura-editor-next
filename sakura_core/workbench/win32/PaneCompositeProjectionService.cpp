/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/win32/PaneCompositeProjectionService.h"

#include "workbench/layout/WorkbenchIds.h"
#include <numeric>
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <array>
#include <limits>
#include <ranges>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace workbench::win32 {
namespace {

using Location = layout::EWorkbenchViewContainerLocation;
using HostStates = std::array<PaneCompositeHostState, kPaneCompositeHostCount>;
using platform::foundation::CallbackBoundary;

static_assert(std::is_nothrow_move_constructible_v<PaneCompositeProjection>);
static_assert(std::is_nothrow_move_constructible_v<HostStates>);
static_assert(std::is_nothrow_move_assignable_v<std::optional<PaneCompositeHostState>>);

constexpr std::array<Location, kPaneCompositeHostCount> kLocations{
	Location::SideBar,
	Location::Panel,
	Location::AuxiliaryBar,
};

[[nodiscard]] constexpr std::size_t LocationIndex(const Location location) noexcept
{
	switch (location) {
	case Location::SideBar: return 0;
	case Location::Panel: return 1;
	case Location::AuxiliaryBar: return 2;
	}
	return kPaneCompositeHostCount;
}

[[nodiscard]] constexpr layout::EWorkbenchPartPosition PartPositionForLocation(
	const Location location) noexcept
{
	switch (location) {
	case Location::SideBar: return layout::EWorkbenchPartPosition::Left;
	case Location::Panel: return layout::EWorkbenchPartPosition::Bottom;
	case Location::AuxiliaryBar: return layout::EWorkbenchPartPosition::Right;
	}
	return layout::EWorkbenchPartPosition::Center;
}

[[nodiscard]] bool IsValidExtent(const std::optional<std::uint32_t>& extent) noexcept
{
	return !extent || (*extent > 0
		&& *extent <= layout::kMaximumWorkbenchLayoutCommittedExtentDip);
}

} // namespace

bool PaneCompositeSupportedLocationsResult::Contains(const Location location) const noexcept
{
	return std::ranges::find(locations, location) != locations.end();
}

class PaneCompositeProjectionService::Impl final {
public:
	explicit Impl(std::array<PaneCompositeHostBinding, kPaneCompositeHostCount> bindings)
		: m_bindings(std::move(bindings))
	{
	}

private:
	// Host callbacks can pump messages. Never allow a nested operation to cancel
	// the current token, replace its rollback data or destroy a host mid-call.
	class HostOperation final {
	public:
		explicit HostOperation(Impl& owner) noexcept : m_owner(owner) { m_owner.m_busy = true; }
		~HostOperation() { m_owner.m_busy = false; }

	private:
		Impl& m_owner;
	};

	class PreparedState final {
	public:
		PreparedState(PaneCompositePreparationToken token, PaneCompositeProjection&& projection,
			HostStates&& previous) noexcept
			: m_token(token), m_projection(std::move(projection)), m_previous(std::move(previous)) {}

		[[nodiscard]] bool Matches(PaneCompositePreparationToken token) const noexcept { return m_token == token; }
		[[nodiscard]] const HostStates& Desired() const noexcept { return m_projection.hosts; }
		[[nodiscard]] const HostStates& Previous() const noexcept { return m_previous; }
		[[nodiscard]] PaneCompositeProjection Publish() && noexcept { return std::move(m_projection); }

	private:
		const PaneCompositePreparationToken m_token;
		PaneCompositeProjection m_projection;
		const HostStates m_previous;
	};

	[[nodiscard]] bool BindingsValid() const noexcept
	{
		std::array<bool, kPaneCompositeHostCount> seen{};
		for (const auto& binding : m_bindings) {
			const auto index = LocationIndex(binding.location);
			if (index >= seen.size() || seen[index] || !binding.supportsContainer
				|| !binding.canApply || !binding.readState || !binding.applyState
				|| !binding.closeProjection) {
				return false;
			}
			seen[index] = true;
		}
		return std::ranges::all_of(seen, [](const bool value) { return value; });
	}

	[[nodiscard]] const PaneCompositeHostBinding* BindingFor(const Location location) const noexcept
	{
		const auto found = std::ranges::find(m_bindings, location,
			&PaneCompositeHostBinding::location);
		return found == m_bindings.end() ? nullptr : &*found;
	}

	[[nodiscard]] bool Apply(const Location location, const PaneCompositeHostState& state) const noexcept
	{
		const auto* binding = BindingFor(location);
		if (!binding) return false;
		const auto status = CallbackBoundary::Invoke([&] { return binding->applyState(state); },
			[]() noexcept { return EPaneCompositeHostApplyStatus::Failed; });
		return status == EPaneCompositeHostApplyStatus::Applied
			|| status == EPaneCompositeHostApplyStatus::AlreadyApplied;
	}

	[[nodiscard]] std::array<std::optional<PaneCompositeHostState>, kPaneCompositeHostCount>
		ReadStates() const noexcept
	{
		std::array<std::optional<PaneCompositeHostState>, kPaneCompositeHostCount> states;
		for (const auto location : kLocations) {
			const auto* binding = BindingFor(location);
			if (binding == nullptr) continue;
			states[LocationIndex(location)] = CallbackBoundary::Invoke(binding->readState,
				[]() noexcept { return std::optional<PaneCompositeHostState>{}; });
		}
		return states;
	}

	[[nodiscard]] static std::optional<Location> FirstStateMismatch(
		const std::array<std::optional<PaneCompositeHostState>, kPaneCompositeHostCount>& actual,
		const std::array<PaneCompositeHostState, kPaneCompositeHostCount>& expected) noexcept
	{
		for (const auto location : kLocations) {
			const auto index = LocationIndex(location);
			if (!actual[index] || *actual[index] != expected[index]) return location;
		}
		return std::nullopt;
	}

public:
	[[nodiscard]] PaneCompositePrepareResult Prepare(
		const layout::WorkbenchLayoutStateSnapshot& snapshot) noexcept
	{
		PaneCompositePrepareResult result;
		if (m_closed) {
			result.status = EPaneCompositePrepareStatus::Closed;
			return result;
		}
		if (m_faulted) {
			result.status = EPaneCompositePrepareStatus::Faulted;
			return result;
		}
		if (m_busy || m_prepared) {
			result.status = EPaneCompositePrepareStatus::Busy;
			return result;
		}
		const HostOperation operation(*this);
		result.finalStates = ReadStates();
		if (!BindingsValid()) {
			result.status = EPaneCompositePrepareStatus::HostUnavailable;
			return result;
		}
		try {
			if (snapshot.SchemaVersion() != layout::kWorkbenchLayoutStateSchemaVersion
				|| snapshot.Generation() == 0) {
				result.status = EPaneCompositePrepareStatus::InvalidSnapshot;
				return result;
			}

			PaneCompositeProjection projection;
			projection.generation = snapshot.Generation();
			projection.revision = snapshot.Revision();
			HostStates previous;

			for (const auto location : kLocations) {
				const auto index = LocationIndex(location);
				const auto partId = layout::ContainerPartId(location);
				const auto first = std::ranges::find(snapshot.Parts(), partId,
					&layout::WorkbenchPartState::PartId);
				if (first == snapshot.Parts().end()) {
					result.status = EPaneCompositePrepareStatus::MissingRequiredPart;
					result.failedLocation = location;
					return result;
				}
				if (std::ranges::count(snapshot.Parts(), partId,
					&layout::WorkbenchPartState::PartId) != 1) {
					result.status = EPaneCompositePrepareStatus::DuplicateRequiredPart;
					result.failedLocation = location;
					return result;
				}
				if (first->Position() != PartPositionForLocation(location)) {
					result.status = EPaneCompositePrepareStatus::UnsupportedPartPosition;
					result.failedLocation = location;
					return result;
				}
				if (!IsValidExtent(first->CommittedExtentDip())) {
					result.status = EPaneCompositePrepareStatus::InvalidExtent;
					result.failedLocation = location;
					return result;
				}

				const auto& activeId = snapshot.ActiveContainers().At(location);
				if (activeId) {
					if (std::ranges::any_of(projection.hosts, [&](const auto& host) {
						return host.ActiveContainerId() == activeId;
					})) {
						result.status = EPaneCompositePrepareStatus::DuplicateActiveContainer;
						result.failedLocation = location;
						return result;
					}
					const auto container = std::ranges::find(snapshot.Containers(), *activeId,
						&layout::WorkbenchViewContainerState::ContainerId);
					if (container == snapshot.Containers().end() || !container->Visible()
						|| container->Location() != location
						|| std::ranges::count(snapshot.Containers(), *activeId,
							&layout::WorkbenchViewContainerState::ContainerId) != 1) {
						result.status = EPaneCompositePrepareStatus::InvalidActiveContainer;
						result.failedLocation = location;
						return result;
					}
					const auto* binding = BindingFor(location);
					const bool supported = binding && CallbackBoundary::Invoke(
						[&] { return binding->supportsContainer(*activeId); }, []() noexcept { return false; });
					if (!supported) {
						result.status = EPaneCompositePrepareStatus::UnsupportedContainerLocation;
						result.failedLocation = location;
						return result;
					}
				}

				const auto& current = result.finalStates[index];
				if (!current || current->Location() != location
					|| current->PartId() != partId) {
					result.status = EPaneCompositePrepareStatus::HostUnavailable;
					result.failedLocation = location;
					return result;
				}
				previous[index] = *current;
				// An omitted logical extent means that this transaction does not request
				// an extent change. Native hosts still expose their initialized positive
				// extent, so compare the final frame against that observed value instead
				// of treating absence as an observable native value.
				const auto extent = first->CommittedExtentDip();
				auto& desired = projection.hosts[index];
				desired = PaneCompositeHostState{ location, partId, first->Visible(),
					extent ? extent : current->CommittedExtentDip(), activeId, activeId };
				const auto* binding = BindingFor(location);
				const bool canApply = binding && CallbackBoundary::Invoke(
					[&] { return binding->canApply(desired); }, []() noexcept { return false; });
				if (!canApply) {
					result.status = EPaneCompositePrepareStatus::HostPrepareFailed;
					result.failedLocation = location;
					return result;
				}
			}

			if (!ValidateFocus(snapshot, projection)) {
				result.status = EPaneCompositePrepareStatus::InvalidFocus;
				return result;
			}
			if (m_nextToken == std::numeric_limits<std::uint64_t>::max()) {
				result.status = EPaneCompositePrepareStatus::InternalFailure;
				return result;
			}
			const PaneCompositePreparationToken token{ ++m_nextToken };
			m_prepared.emplace(token, std::move(projection), std::move(previous));
			result.status = EPaneCompositePrepareStatus::Prepared;
			result.token = token;
			return result;
		} catch (const std::bad_alloc&) {
			result.status = EPaneCompositePrepareStatus::InternalFailure;
		} catch (const std::length_error&) {
			result.status = EPaneCompositePrepareStatus::InternalFailure;
		}
		return result;
	}

private:
	[[nodiscard]] static bool ValidateFocus(const layout::WorkbenchLayoutStateSnapshot& snapshot,
		PaneCompositeProjection& projection)
	{
		const auto& focus = snapshot.Focus();
		if (!focus.PartId() && !focus.ContainerId() && !focus.ViewId()) return true;
		if (focus.PartId() == layout::ids::part::Editor && !focus.ContainerId() && !focus.ViewId()) {
			projection.focus = PaneCompositeFocusProjection{
				std::string(layout::ids::part::Editor), std::nullopt, std::nullopt, std::nullopt };
			return true;
		}

		std::optional<Location> location;
		const layout::WorkbenchViewContainerState* container = nullptr;
		if (focus.ContainerId()) {
			const auto found = std::ranges::find(snapshot.Containers(), *focus.ContainerId(),
				&layout::WorkbenchViewContainerState::ContainerId);
			if (found == snapshot.Containers().end() || !found->Visible()
				|| std::ranges::count(snapshot.Containers(), *focus.ContainerId(),
					&layout::WorkbenchViewContainerState::ContainerId) != 1) {
				return false;
			}
			container = &*found;
			location = found->Location();
			const auto index = LocationIndex(*location);
			if (index >= projection.hosts.size()
				|| projection.hosts[index].ActiveContainerId() != focus.ContainerId()
				|| !projection.hosts[index].Visible()) {
				return false;
			}
		}
		if (!location && focus.PartId()) {
			const auto match = std::ranges::find_if(kLocations, [&](const auto candidate) {
				return *focus.PartId() == layout::ContainerPartId(candidate);
			});
			if (match != kLocations.end()) location = *match;
		}
		if (!location || (focus.PartId() && *focus.PartId() != layout::ContainerPartId(*location))) {
			return false;
		}
		const auto index = LocationIndex(*location);
		if (!projection.hosts[index].Visible()) return false;
		if (focus.ViewId()) {
			if (container == nullptr) return false;
			const auto view = std::ranges::find(snapshot.Views(), *focus.ViewId(),
				&layout::WorkbenchViewState::ViewId);
			if (view == snapshot.Views().end() || !view->Visible()
				|| view->ContainerId() != container->ContainerId()
				|| container->ActiveViewId() != focus.ViewId()
				|| std::ranges::count(snapshot.Views(), *focus.ViewId(),
					&layout::WorkbenchViewState::ViewId) != 1) {
				return false;
			}
		}
		projection.focus = PaneCompositeFocusProjection{
			focus.PartId() ? *focus.PartId() : std::string(layout::ContainerPartId(*location)),
			location,
			focus.ContainerId(),
			focus.ViewId(),
		};
		return true;
	}

public:
	[[nodiscard]] PaneCompositeCommitResult Commit(
		const PaneCompositePreparationToken token) noexcept
	{
		PaneCompositeCommitResult result;
		if (m_closed) {
			result.status = EPaneCompositeCommitStatus::Closed;
			return result;
		}
		if (m_faulted) {
			result.status = EPaneCompositeCommitStatus::Faulted;
			return result;
		}
		if (m_busy || !m_prepared || !m_prepared->Matches(token)) {
			result.status = EPaneCompositeCommitStatus::StalePreparation;
			return result;
		}

		const HostOperation operation(*this);
		// Prepare owns every string needed for verification and rollback. From
		// the first native mutation on, only host callbacks may fail.
		const auto& desired = m_prepared->Desired();
		// Apply in host order. After the first failure no further native host
		// may be touched until rollback has begun.
		result.failedLocation = std::accumulate(kLocations.begin(), kLocations.end(),
			std::optional<Location>{}, [&](std::optional<Location> failure, Location location) {
				if (!failure && !Apply(location, desired[LocationIndex(location)])) failure = location;
				return failure;
			});

		const bool applied = !result.failedLocation;
		if (applied) {
			result.finalStates = ReadStates();
			result.failedLocation = FirstStateMismatch(result.finalStates, desired);
			if (!result.failedLocation) {
				m_lastCommitted.emplace(std::move(*m_prepared).Publish());
				m_prepared.reset();
				result.status = EPaneCompositeCommitStatus::Committed;
				return result;
			}
		}

		// A shared page pool can change an unvisited host's physical owner while
		// attaching another host. Restore every staged owner, in reverse order.
		const auto& previous = m_prepared->Previous();
		for (auto iterator = kLocations.rbegin(); iterator != kLocations.rend(); ++iterator) {
			if (!Apply(*iterator, previous[LocationIndex(*iterator)]) && !result.compensationFailedLocation) {
				result.compensationFailedLocation = *iterator;
			}
		}
		result.finalStates = ReadStates();
		const auto mismatch = FirstStateMismatch(result.finalStates, previous);
		if (!result.compensationFailedLocation) result.compensationFailedLocation = mismatch;
		m_prepared.reset();
		if (result.compensationFailedLocation) {
			m_faulted = true;
			result.status = EPaneCompositeCommitStatus::CompensationFailed;
		} else {
			result.status = applied
				? EPaneCompositeCommitStatus::HostVerificationFailedCompensated
				: EPaneCompositeCommitStatus::HostCommitFailedCompensated;
		}
		return result;
	}

	[[nodiscard]] EPaneCompositeCancelStatus Cancel(
		const PaneCompositePreparationToken token) noexcept
	{
		if (m_closed) return EPaneCompositeCancelStatus::Closed;
		if (m_busy || !m_prepared || !m_prepared->Matches(token)) {
			return EPaneCompositeCancelStatus::StalePreparation;
		}
		m_prepared.reset();
		return EPaneCompositeCancelStatus::Cancelled;
	}

	[[nodiscard]] PaneCompositeSupportedLocationsResult SupportedLocations(
		const std::string_view containerId) noexcept
	{
		if (m_closed || m_faulted || m_busy || containerId.empty() || !BindingsValid()) return {};
		const HostOperation operation(*this);
		// A partial capability list would advertise a different move policy.
		return CallbackBoundary::Invoke([&] {
			PaneCompositeSupportedLocationsResult result;
			result.locations.reserve(kPaneCompositeHostCount);
			for (const auto location : kLocations) {
				const auto* binding = BindingFor(location);
				if (binding && binding->supportsContainer(containerId)) result.locations.push_back(location);
			}
			result.complete = true;
			return result;
		}, []() noexcept { return PaneCompositeSupportedLocationsResult{}; });
	}

	[[nodiscard]] EPaneCompositeCloseStatus Close() noexcept
	{
		if (m_closed) return EPaneCompositeCloseStatus::AlreadyClosed;
		if (m_busy) return EPaneCompositeCloseStatus::HostCloseFailed;
		m_closed = true;
		m_prepared.reset();
		bool failed = false;
		for (auto iterator = kLocations.rbegin(); iterator != kLocations.rend(); ++iterator) {
			const auto* binding = BindingFor(*iterator);
			if (!binding || !CallbackBoundary::Invoke(binding->closeProjection,
				[]() noexcept { return false; })) failed = true;
		}
		return failed ? EPaneCompositeCloseStatus::HostCloseFailed
			: EPaneCompositeCloseStatus::Closed;
	}

	[[nodiscard]] const PaneCompositeProjection* LastCommittedProjection() const noexcept
	{
		return m_lastCommitted ? &*m_lastCommitted : nullptr;
	}

private:
	bool m_busy{};
	std::array<PaneCompositeHostBinding, kPaneCompositeHostCount> m_bindings;
	std::optional<PreparedState> m_prepared;
	std::optional<PaneCompositeProjection> m_lastCommitted;
	std::uint64_t m_nextToken{};
	bool m_faulted{};
	bool m_closed{};
};

PaneCompositeProjectionService::PaneCompositeProjectionService(
	std::array<PaneCompositeHostBinding, kPaneCompositeHostCount> bindings)
	: m_impl(std::make_unique<Impl>(std::move(bindings)))
{
}

PaneCompositeProjectionService::~PaneCompositeProjectionService()
{
	if (m_impl) (void)m_impl->Close();
}

PaneCompositePrepareResult PaneCompositeProjectionService::Prepare(
	const layout::WorkbenchLayoutStateSnapshot& snapshot) noexcept
{
	return m_impl ? m_impl->Prepare(snapshot) : PaneCompositePrepareResult{};
}

PaneCompositeCommitResult PaneCompositeProjectionService::Commit(
	const PaneCompositePreparationToken token) noexcept
{
	return m_impl ? m_impl->Commit(token) : PaneCompositeCommitResult{};
}

EPaneCompositeCancelStatus PaneCompositeProjectionService::Cancel(
	const PaneCompositePreparationToken token) noexcept
{
	return m_impl ? m_impl->Cancel(token) : EPaneCompositeCancelStatus::Closed;
}

PaneCompositeSupportedLocationsResult PaneCompositeProjectionService::SupportedLocations(
	const std::string_view containerId) const noexcept
{
	return m_impl ? m_impl->SupportedLocations(containerId)
		: PaneCompositeSupportedLocationsResult{};
}

const PaneCompositeProjection* PaneCompositeProjectionService::LastCommittedProjection() const noexcept
{
	return m_impl ? m_impl->LastCommittedProjection() : nullptr;
}

EPaneCompositeCloseStatus PaneCompositeProjectionService::Close() noexcept
{
	return m_impl ? m_impl->Close() : EPaneCompositeCloseStatus::AlreadyClosed;
}

} // namespace workbench::win32
