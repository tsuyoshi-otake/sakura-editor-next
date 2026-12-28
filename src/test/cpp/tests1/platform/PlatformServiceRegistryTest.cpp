/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"

#include "platform/foundation/ChangeNotifications.h"
#include "platform/foundation/PlatformLifecycleCoordinator.h"
#include "platform/foundation/PlatformServiceRegistry.h"

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace platform::foundation {
namespace {

struct TestService {
	const int value;
};

class TestSubscription {
public:
	virtual ~TestSubscription() = default;
	virtual void Unsubscribe() noexcept = 0;
	[[nodiscard]] virtual bool IsSubscribed() const noexcept = 0;
};

using Notifications = ChangeNotifications<int, TestSubscription>;

LifecycleParticipant Participant(std::string serviceId, std::vector<ServiceId> dependencies,
	std::vector<std::string>& events, bool startSucceeds = true, bool shutdownSucceeds = true)
{
	const auto eventId = serviceId;
	return {
		std::move(serviceId),
		std::move(dependencies),
		[&events, startSucceeds, id = eventId] {
			events.emplace_back("start:" + id);
			return startSucceeds;
		},
		[&events, shutdownSucceeds, id = eventId] {
			events.emplace_back("stop:" + id);
			return shutdownSucceeds;
		},
	};
}

} // namespace

TEST(ChangeNotifications, OnlyAcceptedCommitsElectADrainerAndReachListeners)
{
	Notifications notifications;
	using Result = Notifications::EnqueueResult;
	std::vector<int> delivered;
	auto first = notifications.Observe([&](int revision) {
		delivered.push_back(revision);
		if (revision == 3) {
			EXPECT_EQ(Result::Rejected, notifications.TryEnqueue(4, [] { return false; }));
			EXPECT_EQ(Result::Queued, notifications.TryEnqueue(5, [] { return true; }));
		}
	});
	ASSERT_TRUE(first);
	EXPECT_EQ(Result::Rejected, notifications.TryEnqueue(1, [] { return false; }));
	EXPECT_THROW((void)notifications.TryEnqueue(2, []() -> bool { throw std::runtime_error("commit"); }),
		std::runtime_error);
	std::unique_ptr<TestSubscription> second;
	ASSERT_EQ(Result::Drain, notifications.TryEnqueue(3, [&] {
		// Registration takes the notification lock, so commit itself must not hold it.
		second = notifications.Observe([&](int revision) { delivered.push_back(-revision); });
		return second != nullptr;
	}));
	EXPECT_TRUE(delivered.empty());
	notifications.Drain();
	EXPECT_EQ((std::vector<int>{ 3, -3, 5, -5 }), delivered);
	ASSERT_TRUE(notifications.Enqueue(6));
	notifications.Drain();
	EXPECT_EQ((std::vector<int>{ 3, -3, 5, -5, 6, -6 }), delivered);
}

TEST(PlatformServiceRegistry, UnregisteredLookupHasExplicitMissingOutcome)
{
	PlatformServiceRegistry registry;

	const auto result = registry.Lookup<TestService>("platform.test.service");

	EXPECT_EQ(ServiceLookupOutcome::ServiceNotRegistered, result.outcome);
	EXPECT_FALSE(result.Found());
	EXPECT_EQ(nullptr, result.service);
}

TEST(PlatformServiceRegistry, RejectsDuplicateRegistrationWithoutReplacingOriginal)
{
	PlatformServiceRegistry registry;
	auto first = std::make_shared<TestService>(TestService{ .value = 7 });
	auto replacement = std::make_shared<TestService>(TestService{ .value = 99 });

	EXPECT_EQ(ServiceRegistrationOutcome::Registered, registry.Register("platform.test.service", first));
	EXPECT_EQ(ServiceRegistrationOutcome::DuplicateServiceId, registry.Register("platform.test.service", replacement));

	const auto lookup = registry.Lookup<TestService>("platform.test.service");
	ASSERT_TRUE(lookup.Found());
	EXPECT_EQ(first.get(), lookup.service);
	EXPECT_EQ(7, lookup.service->value);
}

TEST(PlatformLifecycleCoordinator, StartsDependenciesBeforeDependentsAndStopsInReverseOrder)
{
	PlatformLifecycleCoordinator coordinator;
	std::vector<std::string> events;
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered, coordinator.Register(Participant("filesystem", {}, events)));
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered,
		coordinator.Register(Participant("storage", { "filesystem" }, events)));
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered,
		coordinator.Register(Participant("configuration", { "storage" }, events)));

	const auto start = coordinator.Start();
	EXPECT_EQ(LifecycleOperationOutcome::Started, start.outcome);
	EXPECT_EQ((std::vector<ServiceId>{ "filesystem", "storage", "configuration" }), start.startedServices);
	EXPECT_EQ(LifecycleState::Running, coordinator.State());

	const auto shutdown = coordinator.Shutdown();
	EXPECT_EQ(LifecycleOperationOutcome::ShutdownSucceeded, shutdown.outcome);
	EXPECT_EQ((std::vector<ServiceId>{ "configuration", "storage", "filesystem" }), shutdown.stoppedServices);
	EXPECT_EQ((std::vector<std::string>{
		"start:filesystem", "start:storage", "start:configuration",
		"stop:configuration", "stop:storage", "stop:filesystem" }), events);
	EXPECT_EQ(LifecycleState::Stopped, coordinator.State());
}

TEST(PlatformLifecycleCoordinator, FailedStartRollsBackSuccessfullyStartedParticipantsAndStops)
{
	PlatformLifecycleCoordinator coordinator;
	std::vector<std::string> events;
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered, coordinator.Register(Participant("first", {}, events)));
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered,
		coordinator.Register(Participant("second", { "first" }, events, false)));

	const auto start = coordinator.Start();
	EXPECT_EQ(LifecycleOperationOutcome::StartupFailedRolledBack, start.outcome);
	EXPECT_EQ("second", start.failedServiceId);
	EXPECT_EQ((std::vector<ServiceId>{ "first" }), start.startedServices);
	EXPECT_EQ((std::vector<ServiceId>{ "first" }), start.stoppedServices);
	EXPECT_EQ((std::vector<std::string>{ "start:first", "start:second", "stop:first" }), events);
	EXPECT_EQ(LifecycleState::Stopped, coordinator.State());

	const auto repeatedShutdown = coordinator.Shutdown();
	EXPECT_EQ(LifecycleOperationOutcome::AlreadyStopped, repeatedShutdown.outcome);
}

TEST(PlatformLifecycleCoordinator, DependencyResolutionFailuresReachStoppedTerminalState)
{
	PlatformLifecycleCoordinator missingDependency;
	std::vector<std::string> events;
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered,
		missingDependency.Register(Participant("configuration", { "storage" }, events)));
	const auto missing = missingDependency.Start();
	EXPECT_EQ(LifecycleOperationOutcome::DependencyMissing, missing.outcome);
	EXPECT_EQ("storage", missing.failedServiceId);
	EXPECT_EQ(LifecycleState::Stopped, missingDependency.State());

	PlatformLifecycleCoordinator dependencyCycle;
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered,
		dependencyCycle.Register(Participant("first", { "second" }, events)));
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered,
		dependencyCycle.Register(Participant("second", { "first" }, events)));
	const auto cycle = dependencyCycle.Start();
	EXPECT_EQ(LifecycleOperationOutcome::DependencyCycle, cycle.outcome);
	EXPECT_EQ(LifecycleState::Stopped, dependencyCycle.State());
}

TEST(PlatformLifecycleCoordinator, ShutdownFailureStillReachesStoppedTerminalState)
{
	PlatformLifecycleCoordinator coordinator;
	std::vector<std::string> events;
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered,
		coordinator.Register(Participant("service", {}, events, true, false)));
	ASSERT_EQ(LifecycleOperationOutcome::Started, coordinator.Start().outcome);

	const auto shutdown = coordinator.Shutdown();
	EXPECT_EQ(LifecycleOperationOutcome::ShutdownCompletedWithFailures, shutdown.outcome);
	EXPECT_EQ("service", shutdown.failedServiceId);
	EXPECT_EQ(LifecycleState::Stopped, coordinator.State());
}

TEST(PlatformLifecycleCoordinator, ReentrantRequestsHaveExplicitInProgressOutcomeAndStillTerminate)
{
	PlatformLifecycleCoordinator coordinator;
	std::vector<std::string> events;
	LifecycleOperationOutcome nestedStart = LifecycleOperationOutcome::Started;
	LifecycleRegistrationOutcome nestedRegistration = LifecycleRegistrationOutcome::Registered;
	LifecycleOperationOutcome nestedShutdown = LifecycleOperationOutcome::ShutdownSucceeded;
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered, coordinator.Register({
		"service", {},
		[&] {
			nestedStart = coordinator.Start().outcome;
			nestedRegistration = coordinator.Register(Participant("late", {}, events));
			return true;
		},
		[&] {
			nestedShutdown = coordinator.Shutdown().outcome;
			return true;
		},
	}));

	EXPECT_EQ(LifecycleOperationOutcome::Started, coordinator.Start().outcome);
	EXPECT_EQ(LifecycleOperationOutcome::OperationInProgress, nestedStart);
	EXPECT_EQ(LifecycleRegistrationOutcome::OperationInProgress, nestedRegistration);
	EXPECT_EQ(LifecycleOperationOutcome::ShutdownSucceeded, coordinator.Shutdown().outcome);
	EXPECT_EQ(LifecycleOperationOutcome::OperationInProgress, nestedShutdown);
	EXPECT_EQ(LifecycleState::Stopped, coordinator.State());
}

TEST(PlatformLifecycleCoordinator, PreparationFailureLeavesNoStartedServiceAndCanRetry)
{
	class StartAction final {
	public:
		StartAction(bool& rejectCopy, int& calls) : m_rejectCopy(rejectCopy), m_calls(calls) {}
		StartAction(StartAction&&) noexcept = default;
		StartAction(const StartAction& other)
			: m_rejectCopy(other.m_rejectCopy), m_calls(other.m_calls)
		{
			if (m_rejectCopy) throw std::runtime_error("copy");
		}
		bool operator()() const { ++m_calls; return true; }

	private:
		bool& m_rejectCopy;
		int& m_calls;
	};

	PlatformLifecycleCoordinator coordinator;
	std::vector<std::string> events;
	bool rejectCopy = false;
	int calls = 0;
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered, coordinator.Register(Participant("first", {}, events)));
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered, coordinator.Register({
		"last", { "first" }, StartAction(rejectCopy, calls), [] { return true; } }));
	rejectCopy = true;
	EXPECT_THROW((void)coordinator.Start(), std::runtime_error);
	EXPECT_TRUE(events.empty());
	EXPECT_EQ(0, calls);
	EXPECT_EQ(LifecycleState::Stopped, coordinator.State());

	rejectCopy = false;
	EXPECT_EQ(LifecycleOperationOutcome::Started, coordinator.Start().outcome);
	EXPECT_EQ(1, calls);
	EXPECT_EQ(LifecycleOperationOutcome::ShutdownSucceeded, coordinator.Shutdown().outcome);
	EXPECT_EQ((std::vector<std::string>{ "start:first", "stop:first" }), events);
}

TEST(PlatformLifecycleCoordinator, ThrowingShutdownStillAttemptsEveryEarlierService)
{
	PlatformLifecycleCoordinator coordinator;
	std::vector<std::string> events;
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered, coordinator.Register(Participant("first", {}, events)));
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered, coordinator.Register({
		"second", { "first" }, [] { return true; }, []() -> bool { throw 42; } }));
	ASSERT_EQ(LifecycleRegistrationOutcome::Registered, coordinator.Register({
		"last", { "second" }, []() -> bool { throw 23; }, [] { return true; } }));

	const auto failed = coordinator.Start();
	EXPECT_EQ(LifecycleOperationOutcome::StartupFailedRollbackFailed, failed.outcome);
	EXPECT_EQ("last", failed.failedServiceId);
	EXPECT_EQ((std::vector<ServiceId>{ "first", "second" }), failed.startedServices);
	EXPECT_EQ((std::vector<ServiceId>{ "second", "first" }), failed.stoppedServices);
	EXPECT_EQ((std::vector<std::string>{ "start:first", "stop:first" }), events);
	EXPECT_EQ(LifecycleState::Stopped, coordinator.State());
}

} // namespace platform::foundation
