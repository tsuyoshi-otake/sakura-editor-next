/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <chrono>
#include <functional>
#include <memory>

#include "update/IUpdateService.h"

namespace update {

//! One background thread that runs at most one delayed callback at a time.
//!
//! This is what turns `update.mode`'s policy decisions (`AllowsAutomaticCheck`,
//! `AllowsPeriodicCheck`) into an observed side effect: `UpdateService::Impl`
//! arms this timer instead of ever spinning its own sleep loop, so the state
//! machine stays free of wall-clock waits and remains exercisable through a
//! fake `IUpdateScheduler` in tests. See `sakura_core/update/CLAUDE.md`.
class UpdateAutoCheckTimer final : public IUpdateScheduler {
public:
	UpdateAutoCheckTimer();
	~UpdateAutoCheckTimer() override;

	UpdateAutoCheckTimer(const UpdateAutoCheckTimer&) = delete;
	UpdateAutoCheckTimer& operator=(const UpdateAutoCheckTimer&) = delete;

	//! Replaces any pending item, so `UpdateService` never has to track whether
	//! one is already armed before arming another.
	void PostDelayed(std::chrono::milliseconds delay, std::function<void()> work) override;

	//! Discards the pending item, if any, and joins the worker. Idempotent, and
	//! safe to call from the destructor of an owner that is shutting a window
	//! down — the same contract as `UpdateWorkerExecutor::Stop`.
	//! From a running callback, Stop requests exit without waiting for itself.
	//! A subsequent call from another thread still waits for worker exit.
	void Stop() noexcept;

private:
	// A callback can release the public owner. The worker keeps its state
	// through callback return, including when Stop is requested from inside.
	class State;
	const std::shared_ptr<State> m_state;
};

} // namespace update
