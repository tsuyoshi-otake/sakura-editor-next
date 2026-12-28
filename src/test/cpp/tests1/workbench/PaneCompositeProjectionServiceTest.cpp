/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "workbench/win32/PaneCompositeProjectionService.h"

#include "workbench/layout/WorkbenchIds.h"

#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using Location = workbench::layout::EWorkbenchViewContainerLocation;
using HostState = workbench::win32::PaneCompositeHostState;
using ApplyStatus = workbench::win32::EPaneCompositeHostApplyStatus;

// Deliberately outside std::exception: native host callbacks are not noexcept.
enum class HostFault { Apply, Read, Restore, Support, Prepare, Close };

constexpr std::string_view kCompositeId = "publisher.test.composite";
constexpr std::string_view kCompositeViewId = "publisher.test.composite.view";

constexpr std::array<Location, workbench::win32::kPaneCompositeHostCount> kLocations{
	Location::SideBar,
	Location::Panel,
	Location::AuxiliaryBar,
};

constexpr std::size_t LocationIndex(const Location location)
{
	switch (location) {
	case Location::SideBar: return 0;
	case Location::Panel: return 1;
	case Location::AuxiliaryBar: return 2;
	}
	return kLocations.size();
}

std::string_view PartIdForLocation(const Location location)
{
	switch (location) {
	case Location::SideBar: return workbench::layout::ids::part::Sidebar;
	case Location::Panel: return workbench::layout::ids::part::Panel;
	case Location::AuxiliaryBar: return workbench::layout::ids::part::Auxiliarybar;
	}
	return {};
}

workbench::layout::WorkbenchLayoutStateSnapshot CompositeSnapshot(
	const Location location, const bool explicitFocus = false)
{
	using namespace workbench::layout;
	WorkbenchLayoutStateSnapshot snapshot;
	snapshot.SetSource(17, 41);
	snapshot.EditParts() = {
		{ std::string(ids::part::Sidebar), true, EWorkbenchPartPosition::Left, 280U },
		{ std::string(ids::part::Panel), true, EWorkbenchPartPosition::Bottom, 240U },
		{ std::string(ids::part::Auxiliarybar), true, EWorkbenchPartPosition::Right, 320U },
	};
	snapshot.EditContainers() = {
		{ std::string(kCompositeId), location, 10, true, std::string(kCompositeViewId) },
		{ std::string(ids::viewContainer::Terminal),
			EWorkbenchViewContainerLocation::Panel, 20, true,
			std::string(ids::view::Terminal) },
	};
	snapshot.EditViews() = {
		{ std::string(kCompositeViewId), std::string(kCompositeId), 10, true },
		{ std::string(ids::view::Terminal), std::string(ids::viewContainer::Terminal), 20, true },
	};
	snapshot.Selections().Select(location, std::string(kCompositeId));
	if (location != Location::Panel) {
		snapshot.Selections().Select(Location::Panel, std::string(ids::viewContainer::Terminal));
	}
	if (explicitFocus) {
		snapshot.SetFocus({
			std::string(PartIdForLocation(location)),
			std::string(kCompositeId),
			std::string(kCompositeViewId),
		});
	}
	return snapshot;
}

HostState ProjectedHostState(
	const workbench::layout::WorkbenchLayoutStateSnapshot& snapshot, const Location location)
{
	const auto partId = PartIdForLocation(location);
	const auto part = std::ranges::find(snapshot.Parts(), partId,
		&workbench::layout::WorkbenchPartState::PartId);
	const auto& active = snapshot.ActiveContainers().At(location);
	const bool found = part != snapshot.Parts().end();
	return { location, partId, found && part->Visible(),
		found ? part->CommittedExtentDip() : std::nullopt, active, active };
}

class FakePaneCompositeHosts final {
public:
	explicit FakePaneCompositeHosts(
		const workbench::layout::WorkbenchLayoutStateSnapshot& initialSnapshot)
	{
		for (const auto location : kLocations) {
			const auto index = LocationIndex(location);
			states[index] = ProjectedHostState(initialSnapshot, location);
			initial[index] = states[index];
			if (states[index].AttachedContainerId() == kCompositeId) {
				compositeOwner = location;
				attachedCompositeInstances[index] = compositeInstance;
			}
		}
	}

	std::array<workbench::win32::PaneCompositeHostBinding,
		workbench::win32::kPaneCompositeHostCount> Bindings()
	{
		std::array<workbench::win32::PaneCompositeHostBinding,
			workbench::win32::kPaneCompositeHostCount> bindings;
		for (const auto location : kLocations) {
			const auto index = LocationIndex(location);
			auto& binding = bindings[index];
			binding.location = location;
			binding.supportsContainer = [this, location](const std::string_view containerId) {
				const auto& ids = supported[LocationIndex(location)];
				return std::ranges::find(ids, containerId) != ids.end();
			};
			binding.canApply = [this, location](const HostState& state) {
				return state.Location() == location && state.PartId() == PartIdForLocation(location)
					&& (!state.ActiveContainerId()
						|| Supports(location, *state.ActiveContainerId()))
					&& (!state.AttachedContainerId()
						|| state.AttachedContainerId() == state.ActiveContainerId());
			};
			binding.readState = [this, index] {
				++readCalls[index];
				return std::optional<HostState>(states[index]);
			};
			binding.applyState = [this, location](const HostState& desired) {
				return Apply(location, desired);
			};
			binding.closeProjection = [this, index] {
				++closeCalls[index];
				return true;
			};
		}
		return bindings;
	}

	void SetInitialExtent(Location location, std::uint32_t extent)
	{
		const auto index = LocationIndex(location);
		auto& current = states[index];
		current = HostState{ location, current.PartId(), current.Visible(), extent,
			current.ActiveContainerId(), current.AttachedContainerId() };
		initial[index] = states[index];
	}

	void ExcludeComposite(Location location)
	{
		auto& ids = supported[LocationIndex(location)];
		std::erase(ids, std::string(kCompositeId));
	}

	void FailNextApply(Location location) { failNext = location; }
	void IgnoreNextApply(Location location) { lieNext = location; }
	void ApplyVisibilityOnly(Location location) { partialNext = location; }
	void IgnoreRollback(Location location) { lieDuringCompensation = location; }

	[[nodiscard]] const HostState& Initial(Location location) const { return initial[LocationIndex(location)]; }
	[[nodiscard]] const HostState& Current(Location location) const { return states[LocationIndex(location)]; }
	[[nodiscard]] const auto& ApplyCalls() const { return applyCalls; }
	[[nodiscard]] const auto& ReadCalls() const { return readCalls; }
	[[nodiscard]] const auto& CloseCalls() const { return closeCalls; }
	[[nodiscard]] auto Instance() const { return compositeInstance; }
	[[nodiscard]] auto Owner() const { return compositeOwner; }
	[[nodiscard]] const auto& AttachedInstance(Location location) const
	{
		return attachedCompositeInstances[LocationIndex(location)];
	}

private:
	bool Supports(const Location location, const std::string_view containerId) const
	{
		const auto& ids = supported[LocationIndex(location)];
		return std::ranges::find(ids, containerId) != ids.end();
	}

	ApplyStatus Apply(const Location location, const HostState& desired)
	{
		const auto index = LocationIndex(location);
		++applyCalls[index];
		if (compensating && lieDuringCompensation == location
			&& desired == initial[index]) {
			lieDuringCompensation.reset();
			return ApplyStatus::Applied;
		}
		if (failNext == location) {
			failNext.reset();
			compensating = true;
			return ApplyStatus::Failed;
		}
		if (lieNext == location) {
			lieNext.reset();
			compensating = true;
			return ApplyStatus::Applied;
		}
		if (partialNext == location) {
			partialNext.reset();
			auto& current = states[index];
			current = HostState{ location, current.PartId(), desired.Visible(), current.CommittedExtentDip(),
				current.ActiveContainerId(), current.AttachedContainerId() };
			compensating = true;
			return ApplyStatus::Applied;
		}
		if (states[index].AttachedContainerId() == kCompositeId
			&& desired.AttachedContainerId() != states[index].AttachedContainerId()) {
			attachedCompositeInstances[index].reset();
			if (compositeOwner == location) compositeOwner.reset();
		}
		if (desired.AttachedContainerId()) {
			for (const auto otherLocation : kLocations) {
				const auto otherIndex = LocationIndex(otherLocation);
				if (otherIndex != index
					&& states[otherIndex].AttachedContainerId() == desired.AttachedContainerId()) {
					auto& other = states[otherIndex];
					other = HostState{ other.Location(), other.PartId(), other.Visible(),
						other.CommittedExtentDip(), std::nullopt, std::nullopt };
					if (*desired.AttachedContainerId() == kCompositeId) {
						attachedCompositeInstances[otherIndex].reset();
					}
				}
			}
			if (*desired.AttachedContainerId() == kCompositeId) {
				compositeOwner = location;
				attachedCompositeInstances[index] = compositeInstance;
			}
		}
		states[index] = desired;
		return ApplyStatus::Applied;
	}

	std::array<HostState, workbench::win32::kPaneCompositeHostCount> states;
	std::array<HostState, workbench::win32::kPaneCompositeHostCount> initial;
	std::array<std::vector<std::string>, workbench::win32::kPaneCompositeHostCount> supported{
		std::vector<std::string>{ std::string(kCompositeId) },
		std::vector<std::string>{ std::string(kCompositeId),
			std::string(workbench::layout::ids::viewContainer::Terminal) },
		std::vector<std::string>{ std::string(kCompositeId) },
	};
	std::array<int, workbench::win32::kPaneCompositeHostCount> applyCalls{};
	std::array<int, workbench::win32::kPaneCompositeHostCount> readCalls{};
	std::array<int, workbench::win32::kPaneCompositeHostCount> closeCalls{};
	const std::shared_ptr<const int> compositeInstance = std::make_shared<const int>(17);
	std::array<std::shared_ptr<const int>, workbench::win32::kPaneCompositeHostCount>
		attachedCompositeInstances;
	std::optional<Location> compositeOwner;
	std::optional<Location> failNext;
	std::optional<Location> lieNext;
	std::optional<Location> partialNext;
	std::optional<Location> lieDuringCompensation;
	bool compensating{};
};

TEST(PaneCompositeProjectionService, ProjectsThreePartsWithoutInferringFocus)
{
	const auto snapshot = CompositeSnapshot(Location::SideBar);
	FakePaneCompositeHosts hosts(snapshot);
	workbench::win32::PaneCompositeProjectionService service(hosts.Bindings());

	const auto prepared = service.Prepare(snapshot);
	ASSERT_TRUE(prepared.Succeeded());
	const auto committed = service.Commit(*prepared.Token());
	ASSERT_EQ(workbench::win32::EPaneCompositeCommitStatus::Committed, committed.Status());
	const auto* projection = service.LastCommittedProjection();
	ASSERT_NE(nullptr, projection);
	EXPECT_FALSE(projection->Focus());
	EXPECT_EQ(snapshot.Generation(), projection->Generation());
	EXPECT_EQ(snapshot.Revision(), projection->Revision());
	for (const auto location : kLocations) {
		EXPECT_EQ(ProjectedHostState(snapshot, location),
			projection->Hosts()[LocationIndex(location)]);
	}
}

TEST(PaneCompositeProjectionService, FirstRunAndRestartHydrationKeepObservedNativeExtents)
{
	auto snapshot = CompositeSnapshot(Location::SideBar);
	for (auto& part : snapshot.EditParts()) part = { part.PartId(), part.Visible(), part.Position(), std::nullopt };
	FakePaneCompositeHosts hosts(snapshot);
	constexpr std::array<std::uint32_t, workbench::win32::kPaneCompositeHostCount>
		nativeExtents{ 280U, 240U, 320U };
	for (const auto location : kLocations) {
		const auto index = LocationIndex(location);
		hosts.SetInitialExtent(location, nativeExtents[index]);
	}

	{
		workbench::win32::PaneCompositeProjectionService firstRun(hosts.Bindings());
		const auto prepared = firstRun.Prepare(snapshot);
		ASSERT_TRUE(prepared.Succeeded());
		ASSERT_EQ(workbench::win32::EPaneCompositeCommitStatus::Committed,
			firstRun.Commit(*prepared.Token()).Status());
		const auto* projection = firstRun.LastCommittedProjection();
		ASSERT_NE(nullptr, projection);
		for (const auto location : kLocations) {
			EXPECT_EQ(nativeExtents[LocationIndex(location)],
				projection->Hosts()[LocationIndex(location)].CommittedExtentDip());
		}
	}

	// A restarted service receives the same hydrated logical absence while the
	// existing native hosts retain their initialized extents. It must not invent
	// a mismatch or require the memento to persist default geometry.
	snapshot.SetSource(snapshot.Generation() + 1, snapshot.Revision() + 1);
	workbench::win32::PaneCompositeProjectionService restarted(hosts.Bindings());
	const auto prepared = restarted.Prepare(snapshot);
	ASSERT_TRUE(prepared.Succeeded());
	const auto committed = restarted.Commit(*prepared.Token());
	ASSERT_EQ(workbench::win32::EPaneCompositeCommitStatus::Committed, committed.Status());
	for (const auto location : kLocations) {
		ASSERT_TRUE(committed.FinalStates()[LocationIndex(location)]);
		EXPECT_EQ(nativeExtents[LocationIndex(location)],
			committed.FinalStates()[LocationIndex(location)]->CommittedExtentDip());
	}
}

TEST(PaneCompositeProjectionService, AcceptsTheCompleteNativeHostExtentDomain)
{
	for (const std::uint32_t extent : { 10'000U, 10'001U,
		workbench::layout::kMaximumWorkbenchLayoutCommittedExtentDip }) {
		const auto initial = CompositeSnapshot(Location::SideBar);
		auto desired = initial;
		for (auto& part : desired.EditParts()) part = { part.PartId(), part.Visible(), part.Position(), extent };
		FakePaneCompositeHosts hosts(initial);
		workbench::win32::PaneCompositeProjectionService service(hosts.Bindings());

		const auto prepared = service.Prepare(desired);
		ASSERT_TRUE(prepared.Succeeded()) << extent;
		const auto committed = service.Commit(*prepared.Token());
		ASSERT_EQ(workbench::win32::EPaneCompositeCommitStatus::Committed,
			committed.Status()) << extent;
		for (const auto location : kLocations) {
			ASSERT_TRUE(committed.FinalStates()[LocationIndex(location)]);
			EXPECT_EQ(extent,
				committed.FinalStates()[LocationIndex(location)]->CommittedExtentDip());
		}
	}

	auto oversized = CompositeSnapshot(Location::SideBar);
	auto& oversizedPart = oversized.EditParts().front();
	oversizedPart = { oversizedPart.PartId(), oversizedPart.Visible(), oversizedPart.Position(),
		workbench::layout::kMaximumWorkbenchLayoutCommittedExtentDip + 1U };
	FakePaneCompositeHosts hosts(CompositeSnapshot(Location::SideBar));
	workbench::win32::PaneCompositeProjectionService service(hosts.Bindings());
	const auto rejected = service.Prepare(oversized);
	EXPECT_EQ(workbench::win32::EPaneCompositePrepareStatus::InvalidExtent,
		rejected.Status());
	EXPECT_EQ((std::array<int, 3>{}), hosts.ApplyCalls());
}

TEST(PaneCompositeProjectionService, MovesOneGenericCompositeAcrossAllThreeHostsWithoutRecreation)
{
	auto snapshot = CompositeSnapshot(Location::SideBar, true);
	FakePaneCompositeHosts hosts(snapshot);
	workbench::win32::PaneCompositeProjectionService service(hosts.Bindings());
	const auto physicalCompositeIdentity = hosts.Instance();

	for (const auto location : kLocations) {
		snapshot = CompositeSnapshot(location, true);
		snapshot.SetSource(snapshot.Generation(), snapshot.Revision() + LocationIndex(location));
		const auto prepared = service.Prepare(snapshot);
		ASSERT_TRUE(prepared.Succeeded());
		ASSERT_EQ(workbench::win32::EPaneCompositeCommitStatus::Committed,
			service.Commit(*prepared.Token()).Status());
		EXPECT_EQ(location, hosts.Owner());
		const auto* projection = service.LastCommittedProjection();
		ASSERT_NE(nullptr, projection);
		ASSERT_TRUE(projection->Focus());
		EXPECT_EQ(std::string(kCompositeId), projection->Focus()->ContainerId());
		EXPECT_EQ(location, projection->Focus()->Location());
		for (const auto candidate : kLocations) {
			const auto& attached = hosts.AttachedInstance(candidate);
			if (candidate == location) EXPECT_EQ(physicalCompositeIdentity, attached);
			else EXPECT_EQ(nullptr, attached);
		}
	}
}

TEST(PaneCompositeProjectionService, ReportsOnlyLocationsEveryHostCanActuallySupport)
{
	const auto snapshot = CompositeSnapshot(Location::SideBar);
	FakePaneCompositeHosts hosts(snapshot);
	hosts.ExcludeComposite(Location::Panel);
	workbench::win32::PaneCompositeProjectionService service(hosts.Bindings());

	const auto locations = service.SupportedLocations(kCompositeId);
	ASSERT_TRUE(locations.Complete());
	EXPECT_TRUE(locations.Contains(Location::SideBar));
	EXPECT_FALSE(locations.Contains(Location::Panel));
	EXPECT_TRUE(locations.Contains(Location::AuxiliaryBar));
	const auto rejected = service.Prepare(CompositeSnapshot(Location::Panel));
	EXPECT_EQ(workbench::win32::EPaneCompositePrepareStatus::UnsupportedContainerLocation,
		rejected.Status());
	EXPECT_EQ(Location::Panel, rejected.FailedLocation());
	EXPECT_EQ((std::array<int, 3>{}), hosts.ApplyCalls());
}

TEST(PaneCompositeProjectionService, CompensatesAnExplicitHostFailureExactly)
{
	const auto initial = CompositeSnapshot(Location::SideBar);
	FakePaneCompositeHosts hosts(initial);
	hosts.FailNextApply(Location::Panel);
	workbench::win32::PaneCompositeProjectionService service(hosts.Bindings());

	const auto prepared = service.Prepare(CompositeSnapshot(Location::AuxiliaryBar));
	ASSERT_TRUE(prepared.Succeeded());
	const auto failed = service.Commit(*prepared.Token());
	EXPECT_EQ(workbench::win32::EPaneCompositeCommitStatus::HostCommitFailedCompensated,
		failed.Status());
	EXPECT_EQ(Location::Panel, failed.FailedLocation());
	EXPECT_FALSE(failed.CompensationFailedLocation());
	for (const auto location : kLocations) {
		EXPECT_EQ(hosts.Initial(location), hosts.Current(location));
	}
}

TEST(PaneCompositeProjectionService, DetectsLyingAndPartialCallbacksByReadingAllHostsBack)
{
	for (const bool partial : { false, true }) {
		const auto initial = CompositeSnapshot(Location::SideBar);
		FakePaneCompositeHosts hosts(initial);
		if (partial) hosts.ApplyVisibilityOnly(Location::AuxiliaryBar);
		else hosts.IgnoreNextApply(Location::AuxiliaryBar);
		workbench::win32::PaneCompositeProjectionService service(hosts.Bindings());

		const auto prepared = service.Prepare(CompositeSnapshot(Location::AuxiliaryBar));
		ASSERT_TRUE(prepared.Succeeded());
		const auto failed = service.Commit(*prepared.Token());
		EXPECT_EQ(
			workbench::win32::EPaneCompositeCommitStatus::HostVerificationFailedCompensated,
			failed.Status());
		EXPECT_EQ(Location::AuxiliaryBar, failed.FailedLocation());
		EXPECT_FALSE(failed.CompensationFailedLocation());
		for (const auto location : kLocations) {
			EXPECT_EQ(hosts.Initial(location),
				hosts.Current(location));
		}
	}
}

TEST(PaneCompositeProjectionService, FaultsWhenCompensationClaimsSuccessWithoutRestoringState)
{
	const auto initial = CompositeSnapshot(Location::SideBar);
	FakePaneCompositeHosts hosts(initial);
	hosts.FailNextApply(Location::Panel);
	hosts.IgnoreRollback(Location::SideBar);
	workbench::win32::PaneCompositeProjectionService service(hosts.Bindings());

	const auto prepared = service.Prepare(CompositeSnapshot(Location::AuxiliaryBar));
	ASSERT_TRUE(prepared.Succeeded());
	const auto failed = service.Commit(*prepared.Token());
	EXPECT_EQ(workbench::win32::EPaneCompositeCommitStatus::CompensationFailed,
		failed.Status());
	EXPECT_EQ(Location::SideBar, failed.CompensationFailedLocation());
	EXPECT_EQ(workbench::win32::EPaneCompositePrepareStatus::Faulted,
		service.Prepare(initial).Status());
}

TEST(PaneCompositeProjectionService, CancellationAndRestartHaveExplicitTerminalLifetimes)
{
	const auto snapshot = CompositeSnapshot(Location::SideBar, true);
	FakePaneCompositeHosts hosts(snapshot);
	{
		workbench::win32::PaneCompositeProjectionService service(hosts.Bindings());
		const auto prepared = service.Prepare(snapshot);
		ASSERT_TRUE(prepared.Succeeded());
		EXPECT_EQ(workbench::win32::EPaneCompositeCancelStatus::Cancelled,
			service.Cancel(*prepared.Token()));
		EXPECT_EQ(workbench::win32::EPaneCompositeCommitStatus::StalePreparation,
			service.Commit(*prepared.Token()).Status());
		EXPECT_EQ(workbench::win32::EPaneCompositeCloseStatus::Closed, service.Close());
		EXPECT_EQ(workbench::win32::EPaneCompositeCloseStatus::AlreadyClosed, service.Close());
	}
	EXPECT_EQ((std::array<int, 3>{ 1, 1, 1 }), hosts.CloseCalls());

	{
		workbench::win32::PaneCompositeProjectionService restarted(hosts.Bindings());
		const auto prepared = restarted.Prepare(snapshot);
		ASSERT_TRUE(prepared.Succeeded());
		EXPECT_EQ(workbench::win32::EPaneCompositeCommitStatus::Committed,
			restarted.Commit(*prepared.Token()).Status());
	}
	EXPECT_EQ((std::array<int, 3>{ 2, 2, 2 }), hosts.CloseCalls());
}

TEST(PaneCompositeProjectionService, ThrowingApplyCannotCancelItsOwnRollbackOrPublishAPartialFrame)
{
	using namespace workbench::win32;
	const auto initial = CompositeSnapshot(Location::SideBar);
	FakePaneCompositeHosts hosts(initial);
	auto bindings = hosts.Bindings();
	auto& apply = bindings[LocationIndex(Location::Panel)].applyState;
	std::function<void()> afterApply;
	apply = [native = std::move(apply), &afterApply](const HostState& state) {
		const auto status = native(state);
		if (afterApply) {
			const auto callback = std::exchange(afterApply, {});
			callback();
		}
		return status;
	};
	PaneCompositeProjectionService service(std::move(bindings));
	const auto baseline = service.Prepare(initial);
	ASSERT_TRUE(baseline.Succeeded());
	ASSERT_TRUE(service.Commit(*baseline.Token()).Succeeded());
	auto next = CompositeSnapshot(Location::Panel);
	next.SetSource(next.Generation(), next.Revision() + 1);
	const auto prepared = service.Prepare(next);
	ASSERT_TRUE(prepared.Succeeded());
	afterApply = [&] {
		EXPECT_EQ(EPaneCompositeCancelStatus::StalePreparation, service.Cancel(*prepared.Token()));
		EXPECT_EQ(EPaneCompositePrepareStatus::Busy, service.Prepare(initial).Status());
		EXPECT_EQ(EPaneCompositeCommitStatus::StalePreparation, service.Commit(*prepared.Token()).Status());
		EXPECT_EQ(EPaneCompositeCloseStatus::HostCloseFailed, service.Close());
		throw HostFault::Apply;
	};

	const auto result = service.Commit(*prepared.Token());
	EXPECT_EQ(EPaneCompositeCommitStatus::HostCommitFailedCompensated, result.Status());
	EXPECT_EQ(Location::Panel, result.FailedLocation());
	EXPECT_FALSE(result.CompensationFailedLocation());
	ASSERT_NE(nullptr, service.LastCommittedProjection());
	EXPECT_EQ(initial.Revision(), service.LastCommittedProjection()->Revision());
	for (const auto location : kLocations) {
		EXPECT_EQ(hosts.Initial(location), hosts.Current(location));
		EXPECT_EQ(hosts.Initial(location), result.FinalStates()[LocationIndex(location)]);
	}
	EXPECT_EQ(EPaneCompositeCommitStatus::StalePreparation, service.Commit(*prepared.Token()).Status());
	const auto retry = service.Prepare(next);
	ASSERT_TRUE(retry.Succeeded());
	EXPECT_TRUE(service.Commit(*retry.Token()).Succeeded());
}

TEST(PaneCompositeProjectionService, ReadbackExceptionRestoresAllHostsEvenIfOneRestoreThrows)
{
	using namespace workbench::win32;
	for (const bool throwOnRestore : { false, true }) {
		const auto initial = CompositeSnapshot(Location::SideBar);
		FakePaneCompositeHosts hosts(initial);
		auto bindings = hosts.Bindings();
		bool failRead = false;
		auto& read = bindings[LocationIndex(Location::Panel)].readState;
		read = [native = std::move(read), &failRead] {
			if (std::exchange(failRead, false)) throw HostFault::Read;
			return native();
		};
		auto& apply = bindings[LocationIndex(Location::AuxiliaryBar)].applyState;
		apply = [native = std::move(apply), &failRead, throwOnRestore](const HostState& state) {
			const auto status = native(state);
			if (state.AttachedContainerId() == kCompositeId) failRead = true;
			else if (throwOnRestore) throw HostFault::Restore;
			return status;
		};

		PaneCompositeProjectionService service(std::move(bindings));
		const auto prepared = service.Prepare(CompositeSnapshot(Location::AuxiliaryBar));
		ASSERT_TRUE(prepared.Succeeded());
		const auto result = service.Commit(*prepared.Token());
		EXPECT_EQ(Location::Panel, result.FailedLocation());
		EXPECT_EQ(nullptr, service.LastCommittedProjection());
		EXPECT_EQ((std::array<int, 3>{ 2, 2, 2 }), hosts.ApplyCalls());
		for (const auto location : kLocations) {
			EXPECT_EQ(hosts.Initial(location), result.FinalStates()[LocationIndex(location)]);
		}
		if (throwOnRestore) {
			EXPECT_EQ(EPaneCompositeCommitStatus::CompensationFailed, result.Status());
			EXPECT_EQ(Location::AuxiliaryBar, result.CompensationFailedLocation());
			EXPECT_EQ(EPaneCompositePrepareStatus::Faulted, service.Prepare(initial).Status());
		} else {
			EXPECT_EQ(EPaneCompositeCommitStatus::HostVerificationFailedCompensated, result.Status());
			EXPECT_FALSE(result.CompensationFailedLocation());
			EXPECT_TRUE(service.Prepare(initial).Succeeded());
		}
	}
}

TEST(PaneCompositeProjectionService, ThrowingCapabilitiesAndCloseHaveExplicitTerminalStates)
{
	using namespace workbench::win32;
	const auto initial = CompositeSnapshot(Location::SideBar);
	FakePaneCompositeHosts hosts(initial);
	auto bindings = hosts.Bindings();
	auto& panel = bindings[LocationIndex(Location::Panel)];
	panel.supportsContainer = [](std::string_view id) {
		if (id == kCompositeId) throw HostFault::Support;
		return id == workbench::layout::ids::viewContainer::Terminal;
	};
	panel.canApply = [](const HostState&) -> bool { throw HostFault::Prepare; };
	panel.closeProjection = [native = std::move(panel.closeProjection)]() -> bool {
		(void)native();
		throw HostFault::Close;
	};
	PaneCompositeProjectionService service(std::move(bindings));
	const auto locations = service.SupportedLocations(kCompositeId);
	EXPECT_FALSE(locations.Complete());
	EXPECT_TRUE(locations.Locations().empty());
	EXPECT_EQ(EPaneCompositePrepareStatus::UnsupportedContainerLocation,
		service.Prepare(CompositeSnapshot(Location::Panel)).Status());
	EXPECT_EQ(EPaneCompositePrepareStatus::HostPrepareFailed, service.Prepare(initial).Status());
	EXPECT_EQ((std::array<int, 3>{}), hosts.ApplyCalls());
	EXPECT_EQ(EPaneCompositeCloseStatus::HostCloseFailed, service.Close());
	const auto reads = hosts.ReadCalls();
	EXPECT_EQ(EPaneCompositePrepareStatus::Closed, service.Prepare(initial).Status());
	EXPECT_EQ(EPaneCompositeCommitStatus::Closed, service.Commit({}).Status());
	EXPECT_EQ(EPaneCompositeCloseStatus::AlreadyClosed, service.Close());
	EXPECT_EQ(reads, hosts.ReadCalls());
	EXPECT_EQ((std::array<int, 3>{ 1, 1, 1 }), hosts.CloseCalls());
}

TEST(PaneCompositeProjectionService, RejectsIncoherentFocusBeforeAnyNativeMutation)
{
	auto snapshot = CompositeSnapshot(Location::SideBar, true);
	snapshot.SetFocus({ std::string(workbench::layout::ids::part::Panel),
		snapshot.Focus().ContainerId(), snapshot.Focus().ViewId() });
	FakePaneCompositeHosts hosts(CompositeSnapshot(Location::SideBar));
	workbench::win32::PaneCompositeProjectionService service(hosts.Bindings());

	const auto rejected = service.Prepare(snapshot);
	EXPECT_EQ(workbench::win32::EPaneCompositePrepareStatus::InvalidFocus, rejected.Status());
	EXPECT_EQ((std::array<int, 3>{}), hosts.ApplyCalls());
}

} // namespace
