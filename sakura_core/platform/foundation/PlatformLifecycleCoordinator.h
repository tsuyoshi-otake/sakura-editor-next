/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include "platform/foundation/PlatformServiceRegistry.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace platform::foundation {

//! A participant returns false only after it has completed its own failed-start
//! cleanup.  The coordinator subsequently stops every participant that returned
//! true, in reverse dependency order.
using LifecycleAction = std::function<bool()>;

class LifecycleParticipant final {
public:
	LifecycleParticipant(ServiceId serviceId, std::vector<ServiceId> dependencies,
		LifecycleAction start, LifecycleAction shutdown) noexcept
		: m_id(std::move(serviceId)), m_dependencies(std::move(dependencies)),
		  m_start(std::move(start)), m_shutdown(std::move(shutdown)) {}

private:
	friend class PlatformLifecycleCoordinator;
	ServiceId m_id;
	std::vector<ServiceId> m_dependencies;
	LifecycleAction m_start;
	LifecycleAction m_shutdown;
};

enum class LifecycleRegistrationOutcome : unsigned char {
	Registered,
	InvalidParticipant,
	DuplicateServiceId,
	OperationInProgress,
};

enum class LifecycleState : unsigned char {
	Stopped,
	Starting,
	Running,
	Stopping,
};

//! Each operation terminates in one of these values.  In particular, a failed
//! start never leaves the coordinator in an indeterminate intermediate state.
enum class LifecycleOperationOutcome : unsigned char {
	Started,
	AlreadyRunning,
	ShutdownSucceeded,
	AlreadyStopped,
	DependencyMissing,
	DependencyCycle,
	StartupFailedRolledBack,
	StartupFailedRollbackFailed,
	ShutdownCompletedWithFailures,
	OperationInProgress,
};

struct LifecycleOperationResult {
	const LifecycleOperationOutcome outcome = LifecycleOperationOutcome::AlreadyStopped;
	//! The participant or dependency responsible for a non-success outcome.
	const ServiceId failedServiceId;
	//! Participants whose start action returned true, in startup order.
	const std::vector<ServiceId> startedServices;
	//! Participants whose shutdown action was attempted, in shutdown order.
	const std::vector<ServiceId> stoppedServices;
};

//! Starts independent platform services in dependency order and always provides a
//! deterministic terminal result.  It has no OS, UI, or legacy-process dependency.
class PlatformLifecycleCoordinator final {
public:
	PlatformLifecycleCoordinator() = default;
	~PlatformLifecycleCoordinator() = default;
	PlatformLifecycleCoordinator(const PlatformLifecycleCoordinator&) = delete;
	PlatformLifecycleCoordinator& operator=(const PlatformLifecycleCoordinator&) = delete;

	[[nodiscard]] LifecycleRegistrationOutcome Register(LifecycleParticipant participant)
	{
		if (participant.m_id.empty() || !participant.m_start || !participant.m_shutdown) {
			return LifecycleRegistrationOutcome::InvalidParticipant;
		}

		std::lock_guard lock(m_mutex);
		if (m_state != LifecycleState::Stopped) {
			return LifecycleRegistrationOutcome::OperationInProgress;
		}
		// Register the ordinal and participant in a single insertion. A failed
		// allocation cannot reserve an ID without recording its participant.
		auto id = participant.m_id;
		const bool inserted = m_participants.try_emplace(std::move(id), m_participants.size(), std::move(participant)).second;
		return inserted ? LifecycleRegistrationOutcome::Registered
			: LifecycleRegistrationOutcome::DuplicateServiceId;
	}

	[[nodiscard]] LifecycleOperationResult Start()
	{
		{
			std::lock_guard lock(m_mutex);
			if (m_state == LifecycleState::Running) {
				return { LifecycleOperationOutcome::AlreadyRunning };
			}
			if (m_state != LifecycleState::Stopped) {
				return { LifecycleOperationOutcome::OperationInProgress };
			}
			m_state = LifecycleState::Starting;
		}

		// Registration is closed until the operation is finished. Even a
		// throwing callback copy can reenter here without holding the mutex.
		StartupPhase phase(m_state);
		std::vector<const LifecycleParticipant*> participants(m_participants.size());
		for (const auto& entry : m_participants) {
			const auto& registration = entry.second;
			participants[registration.ordinal] = &registration.participant;
		}
		const auto order = ResolveStartupOrder(participants);
		if (order.outcome != LifecycleOperationOutcome::Started) {
			return { order.outcome, order.failedServiceId };
		}

		// Prepare both journals and all per-run callbacks before any service
		// starts. From the first action on, rollback needs no allocation.
		std::vector<LifecycleParticipant> run;
		std::vector<ServiceId> started;
		std::vector<ServiceId> stopped;
		run.reserve(order.indices.size());
		started.reserve(order.indices.size());
		stopped.reserve(order.indices.size());
		for (const auto index : order.indices) {
			const auto& participant = *participants[index];
			run.emplace_back(participant);
			started.emplace_back(participant.m_id);
			stopped.emplace_back(participant.m_id);
		}

		for (std::size_t index = 0; index < run.size(); ++index) {
			if (!Invoke(run[index].m_start)) {
				started.resize(index);
				auto failure = std::move(run[index].m_id);
				const bool rolledBack = Rollback(run, index, stopped).empty();
				return { rolledBack ? LifecycleOperationOutcome::StartupFailedRolledBack
						: LifecycleOperationOutcome::StartupFailedRollbackFailed,
					std::move(failure), std::move(started), std::move(stopped) };
			}
		}

		m_running = std::move(run);
		m_stopJournal = std::move(stopped);
		phase.Commit();
		return { LifecycleOperationOutcome::Started, {}, std::move(started), {} };
	}

	[[nodiscard]] LifecycleOperationResult Shutdown()
	{
		{
			std::lock_guard lock(m_mutex);
			if (m_state == LifecycleState::Stopped) {
				return { LifecycleOperationOutcome::AlreadyStopped };
			}
			if (m_state != LifecycleState::Running) {
				return { LifecycleOperationOutcome::OperationInProgress };
			}
			m_state = LifecycleState::Stopping;
		}

		auto failure = Rollback(m_running, m_running.size(), m_stopJournal);
		auto stopped = std::move(m_stopJournal);
		m_running.clear();
		m_state = LifecycleState::Stopped;
		return { failure.empty() ? LifecycleOperationOutcome::ShutdownSucceeded
				: LifecycleOperationOutcome::ShutdownCompletedWithFailures,
			std::move(failure), {}, std::move(stopped) };
	}

	[[nodiscard]] LifecycleState State() const noexcept
	{
		return m_state.load();
	}

private:
	// A failed dependency lookup or an exception during preparation leaves
	// the registry open for another attempt. Publish only after local callback
	// objects are destroyed, so their destructors cannot start a nested run.
	class StartupPhase final {
	public:
		explicit StartupPhase(std::atomic<LifecycleState>& state) noexcept : m_state(state) {}
		StartupPhase(const StartupPhase&) = delete;
		StartupPhase& operator=(const StartupPhase&) = delete;
		~StartupPhase() { m_state = m_destination; }
		void Commit() noexcept { m_destination = LifecycleState::Running; }

	private:
		std::atomic<LifecycleState>& m_state;
		LifecycleState m_destination = LifecycleState::Stopped;
	};

	struct Registration {
		Registration(std::size_t index, LifecycleParticipant&& service) noexcept
			: ordinal(index), participant(std::move(service)) {}
		const std::size_t ordinal;
		const LifecycleParticipant participant;
	};

	// The mutex serializes registration and admission. Only the caller in
	// Starting or Stopping may access the running callbacks and stop journal.
	std::mutex m_mutex;
	std::atomic<LifecycleState> m_state{ LifecycleState::Stopped };
	std::unordered_map<ServiceId, Registration> m_participants;
	std::vector<LifecycleParticipant> m_running;
	std::vector<ServiceId> m_stopJournal;

	struct StartupOrder {
		explicit StartupOrder(std::vector<std::size_t> sorted) noexcept
			: outcome(LifecycleOperationOutcome::Started), failedServiceId(), indices(std::move(sorted)) {}
		StartupOrder(LifecycleOperationOutcome failure, ServiceId service) noexcept
			: outcome(failure), failedServiceId(std::move(service)), indices() {}

		const LifecycleOperationOutcome outcome;
		const ServiceId failedServiceId;
		const std::vector<std::size_t> indices;
	};

	[[nodiscard]] StartupOrder ResolveStartupOrder(const std::vector<const LifecycleParticipant*>& participants) const
	{
		std::vector<std::vector<std::size_t>> dependents(participants.size());
		std::vector<std::size_t> dependencyCounts(participants.size());
		for (std::size_t index = 0; index < participants.size(); ++index) {
			std::unordered_set<ServiceId> seenDependencies;
			for (const auto& dependency : participants[index]->m_dependencies) {
				const auto dependencyIndex = m_participants.find(dependency);
				if (dependencyIndex == m_participants.end()) {
					return { LifecycleOperationOutcome::DependencyMissing, dependency };
				}
				if (!seenDependencies.insert(dependency).second) {
					continue;
				}
				dependents[dependencyIndex->second.ordinal].emplace_back(index);
				++dependencyCounts[index];
			}
		}

		std::vector<std::size_t> ready;
		ready.reserve(participants.size());
		for (std::size_t index = 0; index < participants.size(); ++index) {
			if (dependencyCounts[index] == 0) {
				ready.emplace_back(index);
			}
		}

		for (std::size_t readyIndex = 0; readyIndex < ready.size(); ++readyIndex) {
			const auto participantIndex = ready[readyIndex];
			for (const auto dependentIndex : dependents[participantIndex]) {
				if (--dependencyCounts[dependentIndex] == 0) {
					ready.emplace_back(dependentIndex);
				}
			}
		}

		if (ready.size() == participants.size()) {
			return StartupOrder(std::move(ready));
		}
		for (std::size_t index = 0; index < participants.size(); ++index) {
			if (dependencyCounts[index] != 0) {
				return { LifecycleOperationOutcome::DependencyCycle, participants[index]->m_id };
			}
		}
		return { LifecycleOperationOutcome::DependencyCycle, {} };
	}

	[[nodiscard]] static bool Invoke(const LifecycleAction& action) noexcept
	{
		return CallbackBoundary::Invoke(action, []() noexcept { return false; });
	}

	// Only successfully started participants own a shutdown obligation.
	// Preserve every attempt in order and report the first failure by ID.
	[[nodiscard]] static ServiceId Rollback(std::vector<LifecycleParticipant>& run,
		std::size_t started, std::vector<ServiceId>& stopped) noexcept
	{
		stopped.resize(started);
		std::reverse(stopped.begin(), stopped.end());
		ServiceId firstFailure;
		while (started != 0) {
			auto& participant = run[--started];
			if (!Invoke(participant.m_shutdown) && firstFailure.empty()) {
				firstFailure = std::move(participant.m_id);
			}
		}
		return firstFailure;
	}
};

} // namespace platform::foundation
