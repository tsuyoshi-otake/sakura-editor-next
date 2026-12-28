/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "workbench/rendering/FrameRuntimeRetirementService.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

namespace workbench::rendering {
namespace {

using namespace std::chrono_literals;

template<class Poll>
bool WaitUntil(Poll&& poll)
{
	const auto deadline = std::chrono::steady_clock::now() + 3s;
	for (;;) {
		if (poll()) return true;
		if (std::chrono::steady_clock::now() >= deadline) return false;
		std::this_thread::sleep_for(1ms);
	}
}

TEST(FrameRuntimeRetirementService, ReservesCapacityBeforeHandoff)
{
	auto& service = FrameRuntimeRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));

	std::array<std::optional<FrameRuntimeRetirementService::Reservation>,
		FrameRuntimeRetirementService::kMaximumSlots> reservations;
	for (auto& reservation : reservations) {
		reservation = service.TryReserve();
		ASSERT_TRUE(reservation.has_value());
	}

	EXPECT_EQ(
		FrameRuntimeRetirementService::kMaximumSlots,
		service.ReservedOrPendingCount());
	EXPECT_FALSE(service.TryReserve().has_value());

	for (auto& reservation : reservations) reservation.reset();
	EXPECT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
}

TEST(FrameRuntimeRetirementService, HandoffStatusRemainsObservableUntilWaitCompletes)
{
	auto& service = FrameRuntimeRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));

	auto reservation = service.TryReserve();
	ASSERT_TRUE(reservation.has_value());
	auto runtime = std::make_unique<FrameCoordinatorRuntime>();
	const auto started = std::chrono::steady_clock::now();
	const auto result = service.Retire(runtime, std::move(*reservation));
	reservation.reset();

	EXPECT_TRUE(result.Accepted());
	EXPECT_EQ(EFrameRuntimeRetirementStatus::Retired, result.status);
	EXPECT_EQ(nullptr, runtime);
	EXPECT_LT(std::chrono::steady_clock::now() - started, 250ms);
	ASSERT_TRUE(result.observation);

	EXPECT_TRUE(WaitUntil([&] {
		return result.observation->Snapshot().phase
			== EFrameRuntimeRetirementPhase::Completed;
	}));
	const auto snapshot = result.observation->Snapshot();
	EXPECT_EQ(EFrameRuntimeRetirementStatus::Retired, snapshot.status);
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded, snapshot.waitStatus);
	EXPECT_EQ(EFrameCoordinatorRuntimeState::Stopped, snapshot.runtimeState);
}

TEST(FrameRuntimeRetirementService, LeaseScopeExitAlwaysTransfersAStartedRuntime)
{
	auto& service = FrameRuntimeRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));

	std::shared_ptr<FrameRuntimeRetirementObservation> observation;
	{
		auto lease = FrameRuntimeRetirementLease::TryCreate();
		ASSERT_TRUE(lease);
		ASSERT_NE(nullptr, lease->Runtime());
		observation = lease->Observation();
	}

	ASSERT_TRUE(observation);
	EXPECT_TRUE(WaitUntil([&] {
		return observation->Snapshot().phase == EFrameRuntimeRetirementPhase::Completed;
	}));
	EXPECT_EQ(EFrameCoordinatorRuntimeStatus::Succeeded,
		observation->Snapshot().waitStatus);
	EXPECT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
}

TEST(FrameRuntimeRetirementService, LifetimeCanCallBackIntoServiceAfterJoin)
{
	auto& service = FrameRuntimeRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
	auto reservation = service.TryReserve();
	ASSERT_TRUE(reservation);

	// Have a second thread reserve while the finalizer runs. The timeout
	// lets the reaper return even if a regression holds the queue lock.
	auto entered = std::make_shared<std::promise<void>>();
	auto started = entered->get_future();
	auto done = std::make_shared<std::promise<bool>>();
	auto finished = done->get_future();
	std::promise<void> release;
	auto confirmation = release.get_future().share();
	std::shared_ptr<void> lifetime(nullptr, [entered, done, confirmation](void*) {
		entered->set_value();
		done->set_value(confirmation.wait_for(2s) == std::future_status::ready);
	});
	std::thread worker([] {});
	const auto result = service.RetireWorker(worker, std::move(*reservation), std::move(lifetime));
	if (worker.joinable()) worker.join();
	ASSERT_TRUE(result.Accepted());
	ASSERT_EQ(std::future_status::ready, started.wait_for(3s));
	auto another = service.TryReserve();
	release.set_value();
	ASSERT_TRUE(another);
	another.reset();
	ASSERT_EQ(std::future_status::ready, finished.wait_for(3s));
	EXPECT_TRUE(finished.get());
	EXPECT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
}

TEST(FrameRuntimeRetirementService, AStalledReaperDoesNotBlockAnotherSlot)
{
	auto& service = FrameRuntimeRetirementService::Instance();
	ASSERT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));

	auto stalledReservation = service.TryReserve();
	ASSERT_TRUE(stalledReservation.has_value());
	// An early assertion also releases the worker through broken_promise.
	std::promise<void> release;
	auto gate = std::make_shared<std::future<void>>(release.get_future());
	auto entered = std::make_shared<std::promise<void>>();
	auto ready = entered->get_future();
	std::thread stalled([gate, entered] {
		entered->set_value();
		gate->wait();
	});
	const auto stalledResult = service.RetireWorker(
		stalled,
		std::move(*stalledReservation),
		std::static_pointer_cast<void>(gate));
	if (stalled.joinable()) {
		release.set_value();
		stalled.join();
		FAIL() << "Reaper did not take the worker";
	}
	stalledReservation.reset();
	ASSERT_TRUE(stalledResult.Accepted());
	ASSERT_TRUE(stalledResult.observation);
	ASSERT_EQ(std::future_status::ready, ready.wait_for(3s));
	ASSERT_TRUE(WaitUntil([&] {
		return stalledResult.observation->Snapshot().phase
			== EFrameRuntimeRetirementPhase::Joining;
	}));

	auto otherReservation = service.TryReserve();
	ASSERT_TRUE(otherReservation.has_value());
	auto otherCompleted = std::make_shared<std::atomic<bool>>(false);
	std::thread other([otherCompleted] { otherCompleted->store(true, std::memory_order_release); });
	const auto otherResult = service.RetireWorker(other, std::move(*otherReservation));
	if (other.joinable()) other.join();
	otherReservation.reset();
	ASSERT_TRUE(otherResult.Accepted());
	ASSERT_TRUE(otherResult.observation);
	EXPECT_TRUE(WaitUntil([&] {
		return otherCompleted->load(std::memory_order_acquire)
			&& otherResult.observation->Snapshot().phase
			== EFrameRuntimeRetirementPhase::Completed;
	}));
	EXPECT_EQ(EFrameRuntimeRetirementPhase::Joining,
		stalledResult.observation->Snapshot().phase);

	release.set_value();
	EXPECT_TRUE(WaitUntil([&] {
		return stalledResult.observation->Snapshot().phase
			== EFrameRuntimeRetirementPhase::Completed;
	}));
	EXPECT_TRUE(WaitUntil([&] { return service.ReservedOrPendingCount() == 0; }));
}

} // namespace
} // namespace workbench::rendering
