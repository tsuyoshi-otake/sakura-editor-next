/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "workbench/ports/PortForwardingService.h"

namespace workbench::ports {
namespace {

PortOwner Owner(const char* id, const std::uint64_t generation = 1)
{
	return { id, generation };
}

PortOperation Operation(std::string id, const std::optional<std::uint64_t> expectedRevision = std::nullopt)
{
	return { .operationId = std::move(id), .expectedRevision = expectedRevision };
}

PortEndpoint Endpoint(std::string host, const std::uint16_t port)
{
	return { std::move(host), port };
}

DiscoverPortRequest DiscoverRequest(std::string operationId, PortOwner owner, std::string portId, const std::uint16_t port = 3000,
	std::string host = "127.0.0.1", EPortPrivacy privacy = EPortPrivacy::Private,
	std::string description = "Auto Forwarded", std::string label = "Development server")
{
	return {
		.operation = Operation(std::move(operationId)),
		.owner = std::move(owner),
		.portId = std::move(portId),
		.remoteEndpoint = Endpoint(std::move(host), port),
		.privacy = privacy,
		.protocol = EPortProtocol::Http,
		.source = EPortSource::AutoForward,
		.sourceDescription = std::move(description),
		.label = std::move(label),
		.processDescription = std::string("node server.js"),
	};
}

PortMutationRequest Mutation(std::string operationId, PortOwner owner, std::string portId,
	const std::optional<std::uint64_t> expectedRevision = std::nullopt)
{
	return { .operation = Operation(std::move(operationId), expectedRevision), .owner = std::move(owner), .portId = std::move(portId) };
}

PortSnapshot FindPort(const PortForwardingServiceSnapshot& snapshot, const std::string_view portId)
{
	const auto found = std::find_if(snapshot.Ports().begin(), snapshot.Ports().end(), [portId](const PortSnapshot& port) {
		return port.PortId() == portId;
	});
	EXPECT_NE(snapshot.Ports().end(), found);
	return found == snapshot.Ports().end() ? PortSnapshot{} : *found;
}

TEST(PortForwardingService, DiscoversBoundedMetadataAndReturnsStablePortIdOrder)
{
	PortForwardingService service;
	ASSERT_EQ(EPortOperationStatus::Succeeded, service.Discover(DiscoverRequest("discover-z", Owner("extension.z"), "z.port", 8080)).Status());
	ASSERT_EQ(EPortOperationStatus::Succeeded, service.Discover(DiscoverRequest("discover-a", Owner("extension.a"), "a.port", 3000)).Status());

	const auto snapshot = service.Snapshot();
	ASSERT_EQ(2U, snapshot.Ports().size());
	EXPECT_EQ("a.port", snapshot.Ports()[0].PortId());
	EXPECT_EQ("z.port", snapshot.Ports()[1].PortId());
	const auto& port = FindPort(snapshot, "a.port");
	EXPECT_EQ(3000, port.RemoteEndpoint().Port());
	EXPECT_EQ(EPortPrivacy::Private, port.Privacy());
	EXPECT_EQ(EPortProtocol::Http, port.Protocol());
	EXPECT_EQ(EPortSource::AutoForward, port.Source());
	EXPECT_EQ("Auto Forwarded", port.SourceDescription());
	EXPECT_EQ("Development server", *port.Label());
	EXPECT_EQ("node server.js", *port.ProcessDescription());
	EXPECT_TRUE(port.Closeable());
	EXPECT_EQ(EPortForwardingState::Discovered, port.State());
	EXPECT_FALSE(port.TunnelId());
	EXPECT_FALSE(port.LocalAddress());
	EXPECT_FALSE(port.LocalPort());
}

TEST(PortForwardingService, DrivesOnlyExplicitForwardingAndStopTransitions)
{
	PortForwardingService service;
	const auto owner = Owner("extension.lifecycle");
	ASSERT_TRUE(service.Discover(DiscoverRequest("discover", owner, "lifecycle.port")).Succeeded());
	ASSERT_TRUE(service.StartForwarding(Mutation("start", owner, "lifecycle.port")).Succeeded());
	EXPECT_EQ(EPortOperationStatus::NotApplicable, service.CompleteStop(Mutation("early-stop", owner, "lifecycle.port")).Status());

	const CompletePortForwardingRequest complete{
		.mutation = Mutation("complete", owner, "lifecycle.port"),
		.tunnelId = "tunnel.lifecycle",
		.localAddress = "https://127.0.0.1:5443",
		.localPort = 5443,
	};
	ASSERT_TRUE(service.CompleteForwarding(complete).Succeeded());
	const auto forwarded = FindPort(service.Snapshot(), "lifecycle.port");
	EXPECT_EQ(EPortForwardingState::Forwarded, forwarded.State());
	EXPECT_EQ("tunnel.lifecycle", *forwarded.TunnelId());
	EXPECT_EQ("https://127.0.0.1:5443", *forwarded.LocalAddress());
	EXPECT_EQ(5443, *forwarded.LocalPort());

	ASSERT_TRUE(service.RequestStop(Mutation("request-stop", owner, "lifecycle.port")).Succeeded());
	EXPECT_EQ(EPortForwardingState::Stopping, FindPort(service.Snapshot(), "lifecycle.port").State());
	ASSERT_TRUE(service.CompleteStop(Mutation("complete-stop", owner, "lifecycle.port")).Succeeded());
	EXPECT_EQ(EPortForwardingState::Stopped, FindPort(service.Snapshot(), "lifecycle.port").State());
	EXPECT_TRUE(IsTerminalPortForwardingState(FindPort(service.Snapshot(), "lifecycle.port").State()));
}

TEST(PortForwardingService, RejectsInvalidVscodeProjectionMetadataWithoutPartialState)
{
	PortForwardingService service;

	auto invalidEndpoint = DiscoverRequest("invalid-endpoint", Owner("extension.invalid"), "invalid.endpoint", 3000, "");
	EXPECT_EQ(EPortOperationReason::InvalidEndpoint, service.Discover(invalidEndpoint).Reason());

	auto invalidPrivacy = DiscoverRequest("invalid-privacy", Owner("extension.invalid"), "invalid.privacy",
		3000, "127.0.0.1", static_cast<EPortPrivacy>(0xff));
	EXPECT_EQ(EPortOperationReason::InvalidPrivacy, service.Discover(invalidPrivacy).Reason());

	auto invalidSource = DiscoverRequest("invalid-source", Owner("extension.invalid"), "invalid.source",
		3000, "127.0.0.1", EPortPrivacy::Private, "");
	EXPECT_EQ(EPortOperationReason::InvalidSourceDescription, service.Discover(invalidSource).Reason());
	EXPECT_TRUE(service.Snapshot().Ports().empty());

	const auto owner = Owner("extension.valid");
	ASSERT_TRUE(service.Discover(DiscoverRequest("discover-valid", owner, "valid.port")).Succeeded());
	ASSERT_TRUE(service.StartForwarding(Mutation("start-valid", owner, "valid.port")).Succeeded());
	EXPECT_EQ(EPortOperationReason::InvalidLocalAddress,
		service.CompleteForwarding({ .mutation = Mutation("complete-invalid", owner, "valid.port"),
			.tunnelId = "tunnel.valid", .localAddress = "" }).Reason());
	EXPECT_EQ(EPortForwardingState::Forwarding, FindPort(service.Snapshot(), "valid.port").State());
}

TEST(PortForwardingService, RecordsFailureAsATerminalSnapshotAndAllowsAnExplicitNewForwardAttempt)
{
	PortForwardingService service;
	const auto owner = Owner("extension.failure");
	ASSERT_TRUE(service.Discover(DiscoverRequest("discover", owner, "failure.port")).Succeeded());
	ASSERT_TRUE(service.StartForwarding(Mutation("start", owner, "failure.port")).Succeeded());
	ASSERT_TRUE(service.FailForwarding({ .mutation = Mutation("failed", owner, "failure.port"), .error = { 10061, "Connection refused" } }).Succeeded());
	const auto failed = FindPort(service.Snapshot(), "failure.port");
	EXPECT_EQ(EPortForwardingState::Failed, failed.State());
	ASSERT_TRUE(failed.Error());
	EXPECT_EQ(10061U, failed.Error()->Code());
	EXPECT_TRUE(IsTerminalPortForwardingState(failed.State()));

	ASSERT_TRUE(service.StartForwarding(Mutation("retry", owner, "failure.port")).Succeeded());
	const auto retrying = FindPort(service.Snapshot(), "failure.port");
	EXPECT_EQ(EPortForwardingState::Forwarding, retrying.State());
	EXPECT_FALSE(retrying.Error());
}

TEST(PortForwardingService, EnforcesPayloadAndPortLimitsWithoutPartialState)
{
	const PortForwardingServiceLimits limits{ .maximumPorts = 1, .maximumPayloadBytes = 20 };
	PortForwardingService service(limits);
	const auto oversized = DiscoverRequest("oversized", Owner("owner"), "port", 3000,
		"127.0.0.1", EPortPrivacy::Private, "Auto Forwarded", "This label exceeds the configured total payload limit");
	EXPECT_EQ(EPortOperationStatus::Rejected, service.Discover(oversized).Status());
	EXPECT_EQ(EPortOperationReason::PayloadLimitExceeded, service.Discover(DiscoverRequest("oversized-2", Owner("owner"), "other")).Reason());
	EXPECT_TRUE(service.Snapshot().Ports().empty());

	const PortForwardingServiceLimits oneLimit{ .maximumPorts = 1 };
	PortForwardingService onePort(oneLimit);
	ASSERT_TRUE(onePort.Discover(DiscoverRequest("first", Owner("first"), "first")).Succeeded());
	EXPECT_EQ(EPortOperationReason::PortLimitExceeded, onePort.Discover(DiscoverRequest("second", Owner("second"), "second")).Reason());
	EXPECT_EQ(1U, onePort.Snapshot().Ports().size());
}

TEST(PortForwardingService, FencesStaleReplayedAndConflictingOperations)
{
	PortForwardingService service;
	const auto owner = Owner("extension.fence", 3);
	ASSERT_TRUE(service.Discover(DiscoverRequest("discover", owner, "fence.port")).Succeeded());
	const auto before = service.Snapshot();
	EXPECT_EQ(EPortOperationStatus::StaleRevision, service.StartForwarding(Mutation("stale", owner, "fence.port", before.Revision() - 1)).Status());
	ASSERT_EQ(EPortOperationStatus::Succeeded, service.StartForwarding(Mutation("start", owner, "fence.port")).Status());
	EXPECT_EQ(EPortOperationStatus::Replayed, service.StartForwarding(Mutation("start", owner, "fence.port")).Status());
	EXPECT_EQ(EPortOperationStatus::Conflict, service.StartForwarding(Mutation("start", owner, "different.port")).Status());
	EXPECT_EQ(EPortOperationStatus::Conflict, service.StartForwarding(Mutation("late-generation", Owner("extension.fence", 2), "fence.port")).Status());
	EXPECT_EQ(EPortOperationReason::OwnerGenerationConflict,
		service.StartForwarding(Mutation("late-generation-2", Owner("extension.fence", 2), "fence.port")).Reason());
}

TEST(PortForwardingService, ReplacesOnlyWithANewerOwnerGenerationAndDisposalFencesLateWork)
{
	PortForwardingService service;
	const auto oldOwner = Owner("extension.replace", 1);
	ASSERT_TRUE(service.Discover(DiscoverRequest("old-a", oldOwner, "old.a")).Succeeded());
	ASSERT_TRUE(service.Discover(DiscoverRequest("old-b", oldOwner, "old.b")).Succeeded());
	ASSERT_TRUE(service.Discover(DiscoverRequest("new", Owner("extension.replace", 2), "old.a")).Succeeded());
	const auto replaced = service.Snapshot();
	ASSERT_EQ(1U, replaced.Ports().size());
	EXPECT_EQ("old.a", replaced.Ports().front().PortId());
	EXPECT_EQ(2U, replaced.Ports().front().Owner().Generation());
	EXPECT_EQ(EPortOperationStatus::Conflict, service.Discover(DiscoverRequest("late", oldOwner, "late")).Status());

	ASSERT_TRUE(service.DisposeOwner({ .operation = Operation("dispose"), .owner = Owner("extension.replace", 2) }).Succeeded());
	EXPECT_TRUE(service.Snapshot().Ports().empty());
	EXPECT_EQ(EPortOperationReason::OwnerDisposed, service.Discover(DiscoverRequest("late-current", Owner("extension.replace", 2), "late-current")).Reason());
	ASSERT_TRUE(service.Discover(DiscoverRequest("newer", Owner("extension.replace", 3), "newer")).Succeeded());
}

TEST(PortForwardingService, RetainsDisposedOwnerFencesWithinAnExplicitLifetimeCapacity)
{
	const PortForwardingServiceLimits limits{ .maximumOwners = 1 };
	PortForwardingService service(limits);
	const auto original = Owner("extension.original", 4);
	ASSERT_TRUE(service.Discover(DiscoverRequest("discover-original", original, "original.port")).Succeeded());
	ASSERT_TRUE(service.DisposeOwner({ .operation = Operation("dispose-original"), .owner = original }).Succeeded());

	// A disposed identity still occupies the bounded registry; accepting another
	// ID by evicting it would allow a late generation-four producer to revive.
	const auto capacity = service.Discover(DiscoverRequest("discover-other", Owner("extension.other"), "other.port"));
	EXPECT_EQ(EPortOperationStatus::Rejected, capacity.Status());
	EXPECT_EQ(EPortOperationReason::OwnerLimitExceeded, capacity.Reason());
	EXPECT_EQ(EPortOperationReason::OwnerDisposed,
		service.Discover(DiscoverRequest("late-original", original, "late.port")).Reason());
	EXPECT_EQ(EPortOperationStatus::Succeeded,
		service.Discover(DiscoverRequest("newer-original", Owner("extension.original", 5), "newer.port")).Status());
}

TEST(PortForwardingService, DeliversOrderedNotificationsOutsideTheLockAndContainsListenerFaults)
{
	PortForwardingService service({ .maximumSubscriptions = 4 });
	std::vector<std::uint64_t> revisions;
	const auto recording = service.Observe([&](const PortForwardingServiceChange& change) { revisions.push_back(change.Revision()); });
	ASSERT_TRUE(recording);
	const auto faulting = service.Observe([](const PortForwardingServiceChange&) { throw std::runtime_error("expected listener fault"); });
	ASSERT_TRUE(faulting);
	EPortOperationStatus nestedStatus = EPortOperationStatus::Rejected;
	unsigned int revokedCalls{};
	unsigned int replacementCalls{};
	PortForwardingSubscription pending;
	const auto nested = service.Observe([&](const PortForwardingServiceChange& change) {
		if (change.PortId() && *change.PortId() == "one") {
			nestedStatus = service.Discover(DiscoverRequest("nested", Owner("nested"), "nested")).Status();
			// Both notifications are committed. Neither has acquired this callback.
			pending.reset();
			pending = service.Observe([&](const auto&) { ++replacementCalls; });
		}
	});
	ASSERT_TRUE(nested);
	pending = service.Observe([&](const auto&) { ++revokedCalls; });
	ASSERT_TRUE(pending);
	EXPECT_FALSE(service.Observe([](const auto&) {}));
	ASSERT_TRUE(service.Discover(DiscoverRequest("one", Owner("one"), "one")).Succeeded());
	ASSERT_TRUE(pending);
	EXPECT_EQ(0U, revokedCalls);
	EXPECT_EQ(0U, replacementCalls);
	ASSERT_TRUE(service.Discover(DiscoverRequest("two", Owner("two"), "two")).Succeeded());
	EXPECT_EQ(1U, replacementCalls);
	EXPECT_EQ(EPortOperationStatus::Succeeded, nestedStatus);
	ASSERT_EQ(3U, revisions.size());
	EXPECT_LT(revisions[0], revisions[1]);
	EXPECT_LT(revisions[1], revisions[2]);
}

TEST(PortForwardingService, NotificationOverflowKeepsTheCommittedOwnerAndReplayReceipt)
{
	PortForwardingService service({ .maximumOwners = 1, .maximumPorts = 1, .maximumPendingNotifications = 1 });
	const auto replacement = DiscoverRequest("replace", Owner("producer", 2), "new");
	std::vector<std::uint64_t> revisions;
	const auto listener = service.Observe([&](const auto& change) {
		revisions.push_back(change.Revision());
		if (change.PortId() != "old" || change.Kind() != EPortChangeKind::Discovered) return;
		EXPECT_TRUE(service.StartForwarding(Mutation("start", Owner("producer"), "old")).Succeeded());
		EXPECT_TRUE(service.Discover(replacement).Succeeded());
		throw 23;
	});
	ASSERT_TRUE(listener);
	ASSERT_TRUE(service.Discover(DiscoverRequest("discover", Owner("producer"), "old")).Succeeded());
	const auto snapshot = service.Snapshot();
	ASSERT_EQ(1u, snapshot.Ports().size());
	EXPECT_EQ(Owner("producer", 2), snapshot.Ports().front().Owner());
	EXPECT_EQ("new", snapshot.Ports().front().PortId());
	EXPECT_EQ(1u, snapshot.DroppedNotificationCount());
	EXPECT_EQ((std::vector<std::uint64_t>{ 2, 3 }), revisions);
	const auto replay = service.Discover(replacement);
	EXPECT_EQ(EPortOperationStatus::Replayed, replay.Status());
	EXPECT_EQ(snapshot.Revision(), replay.Revision());
	EXPECT_EQ(snapshot.Revision(), service.Snapshot().Revision());
	EXPECT_FALSE(service.Stop().CallbackDrainDeferred());
}

TEST(PortForwardingService, ExhaustedRevisionCannotPartiallyCommitAndStopIsTerminal)
{
	const PortForwardingServiceLimits exhaustedLimits{ .maximumRevision = 1 };
	PortForwardingService exhausted(exhaustedLimits);
	EXPECT_EQ(EPortOperationStatus::RevisionExhausted, exhausted.Discover(DiscoverRequest("discover", Owner("owner"), "port")).Status());
	EXPECT_TRUE(exhausted.Snapshot().Ports().empty());

	PortForwardingSubscription connection;
	PortForwardingService service;
	EXPECT_FALSE(service.Observe({}));
	connection = service.Observe([](const PortForwardingServiceChange&) {});
	ASSERT_TRUE(connection);
	ASSERT_TRUE(service.Discover(DiscoverRequest("discover", Owner("owner"), "port")).Succeeded());
	ASSERT_EQ(EPortOperationStatus::Succeeded, service.Stop().Status());
	const auto stopped = service.Snapshot();
	EXPECT_TRUE(stopped.Stopped());
	EXPECT_TRUE(stopped.Ports().empty());
	EXPECT_EQ(EPortOperationStatus::Stopped, service.Discover(DiscoverRequest("after", Owner("owner"), "after")).Status());
	EXPECT_FALSE(service.Observe([](const PortForwardingServiceChange&) {}));
	EXPECT_EQ(EPortOperationStatus::Succeeded, service.Stop().Status());
}

TEST(PortForwardingService, ExternalAndRepeatedStopWaitForTheStartedListenerDispatch)
{
	using namespace std::chrono_literals;
	PortForwardingService service;
	std::mutex callbackMutex;
	std::condition_variable callbackChanged;
	bool entered{};
	bool release{};
	auto subscription = service.Observe([&](const PortForwardingServiceChange& change) {
		if (change.Kind() != EPortChangeKind::Discovered) return;
		std::unique_lock lock(callbackMutex);
		entered = true;
		callbackChanged.notify_all();
		callbackChanged.wait(lock, [&] { return release; });
	});
	ASSERT_TRUE(subscription);
	std::promise<PortOperationResult> discoverPromise;
	auto discoverFuture = discoverPromise.get_future();
	std::thread discoverer([&] { discoverPromise.set_value(service.Discover(DiscoverRequest("discover", Owner("owner"), "port"))); });
	{
		std::unique_lock lock(callbackMutex);
		EXPECT_TRUE(callbackChanged.wait_for(lock, 2s, [&] { return entered; }));
	}
	// Release is non-draining. Both Stop calls below still wait for the acquired callback.
	subscription.reset();
	std::promise<PortOperationResult> firstPromise;
	std::promise<PortOperationResult> secondPromise;
	std::promise<void> firstStartedPromise;
	std::promise<void> secondStartedPromise;
	auto firstFuture = firstPromise.get_future();
	auto secondFuture = secondPromise.get_future();
	auto firstStarted = firstStartedPromise.get_future();
	auto secondStarted = secondStartedPromise.get_future();
	std::thread first([&] { firstStartedPromise.set_value(); firstPromise.set_value(service.Stop()); });
	std::thread second([&] { secondStartedPromise.set_value(); secondPromise.set_value(service.Stop()); });
	EXPECT_EQ(std::future_status::ready, firstStarted.wait_for(2s));
	EXPECT_EQ(std::future_status::ready, secondStarted.wait_for(2s));
	EXPECT_EQ(std::future_status::timeout, firstFuture.wait_for(50ms));
	EXPECT_EQ(std::future_status::timeout, secondFuture.wait_for(50ms));
	{
		std::lock_guard lock(callbackMutex);
		release = true;
		callbackChanged.notify_all();
	}
	EXPECT_EQ(std::future_status::ready, discoverFuture.wait_for(2s));
	EXPECT_EQ(std::future_status::ready, firstFuture.wait_for(2s));
	EXPECT_EQ(std::future_status::ready, secondFuture.wait_for(2s));
	const auto discover = discoverFuture.get();
	const auto firstStop = firstFuture.get();
	const auto secondStop = secondFuture.get();
	discoverer.join();
	first.join();
	second.join();
	EXPECT_EQ(EPortOperationStatus::Succeeded, discover.Status());
	EXPECT_EQ(EPortOperationStatus::Succeeded, firstStop.Status());
	EXPECT_EQ(EPortOperationStatus::Succeeded, secondStop.Status());
	EXPECT_FALSE(firstStop.CallbackDrainDeferred());
	EXPECT_FALSE(secondStop.CallbackDrainDeferred());
}

TEST(PortForwardingService, ReentrantListenerStopDefersItsOwnDrainWithoutDeadlock)
{
	PortForwardingService service;
	std::optional<PortOperationResult> stopResult;
	const auto subscription = service.Observe([&](const PortForwardingServiceChange&) {
		if (!stopResult) stopResult = service.Stop();
	});
	ASSERT_TRUE(subscription);
	EXPECT_EQ(EPortOperationStatus::Succeeded, service.Discover(DiscoverRequest("discover", Owner("owner"), "port")).Status());
	ASSERT_TRUE(stopResult);
	EXPECT_EQ(EPortOperationStatus::Succeeded, stopResult->Status());
	EXPECT_TRUE(stopResult->CallbackDrainDeferred());
	EXPECT_TRUE(service.Snapshot().Stopped());
}

} // namespace
} // namespace workbench::ports
