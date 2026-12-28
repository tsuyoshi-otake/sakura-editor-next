/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "platform/controlipc/ControlProjectLaunchBroker.h"
#include "cxx/ResourceHolder.hpp"
#include <sakura/foundation/CallbackBoundary.h>

#include <Windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <array>
#include <mutex>
#include <string>
#include <utility>

namespace platform::controlipc {
namespace {
using Clock = IProjectLaunchEnvironment::Clock;
using Pin = std::unique_ptr<IProjectLaunchProcess>;
using Handle = cxx::ResourceHolder<&::CloseHandle>;
using Status = EControlIpcTerminalStatus;
using Operation = EProjectLaunchOperation;
using Boundary = foundation::CallbackBoundary;
constexpr auto kLifetime = std::chrono::seconds(15);
constexpr auto kLifetimeTicks = static_cast<std::uint64_t>(kLifetime.count()) * 10'000'000ULL;
constexpr std::size_t kMaxOutstanding = 16;
constexpr std::size_t kMaxPerConnection = 4;

std::uint64_t Ticks(FILETIME value) noexcept
{
	return (static_cast<std::uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}

std::wstring NativeImage(HANDLE process)
{
	std::wstring image(32768, L'\0');
	auto length = static_cast<DWORD>(image.size());
	if (!::QueryFullProcessImageNameW(process, PROCESS_NAME_NATIVE, image.data(), &length)
		|| !length || length >= image.size()) return {};
	image.resize(length);
	return image;
}

class EditorPin final : public IProjectLaunchProcess {
public:
	EditorPin(Handle process, std::uint32_t pid, std::uint64_t creation) noexcept
		: m_process(std::move(process)), m_pid(pid), m_creation(creation) {}

	std::uint32_t Pid() const noexcept override { return m_pid; }
	std::uint64_t CreationTicks() const noexcept override { return m_creation; }

	bool Alive() const noexcept override
	{
		// Zero-time signal probe. An exit code of STILL_ACTIVE is ambiguous.
		return ::WaitForSingleObject(m_process.get(), 0) == WAIT_TIMEOUT;
	}

	bool DirectChildOf(std::uint32_t parentPid) const noexcept override
	{
		if (!parentPid || parentPid == m_pid || !Alive()) return false;
		const auto raw = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (raw == INVALID_HANDLE_VALUE || !raw) return false;
		const Handle snapshot(raw);
		PROCESSENTRY32W entry{};
		entry.dwSize = static_cast<DWORD>(sizeof(entry));
		if (!::Process32FirstW(snapshot.get(), &entry)) return false;
		// The two live pins fence PID reuse across this OS snapshot. Discard
		// unrelated rows and fail closed on an incomplete or excessive scan.
		for (std::size_t count = 0; count < 65536; ++count) {
			if (entry.th32ProcessID == m_pid) return entry.th32ParentProcessID == parentPid && Alive();
			if (!::Process32NextW(snapshot.get(), &entry)) break;
		}
		return false;
	}

private:
	Handle m_process;
	const std::uint32_t m_pid;
	const std::uint64_t m_creation;
};

class WindowsEnvironment final : public IProjectLaunchEnvironment {
public:
	Pin PinEditor(std::uint32_t pid) override
	{
		if (!pid || pid == ::GetCurrentProcessId()) return {};
		Handle process(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
		if (!process.get() || ::GetProcessId(process.get()) != pid) return {};
		FILETIME creation{}, exitTime{}, kernel{}, user{};
		if (!::GetProcessTimes(process.get(), &creation, &exitTime, &kernel, &user) || !Ticks(creation)) return {};
		const auto expected = NativeImage(::GetCurrentProcess());
		if (expected.empty() || NativeImage(process.get()) != expected) return {};
		return std::make_unique<EditorPin>(std::move(process), pid, Ticks(creation));
	}

	Clock::time_point Now() const noexcept override { return Clock::now(); }
	std::uint64_t FileTimeTicks() const noexcept override
	{
		FILETIME now{};
		::GetSystemTimePreciseAsFileTime(&now);
		return Ticks(now);
	}

	bool Schedule(std::chrono::milliseconds delay, std::function<void()> expire) override
	{
		auto action = std::make_unique<Action>(std::move(expire));
		const auto timer = ::CreateThreadpoolTimer(OnExpiry, action.get(), nullptr);
		if (!timer) return false;
		LARGE_INTEGER relative{};
		relative.QuadPart = -delay.count() * 10'000LL;
		FILETIME due{ relative.LowPart, static_cast<DWORD>(relative.HighPart) };
		(void)action.release();
		::SetThreadpoolTimer(timer, &due, 0, 0);
		return true;
	}

private:
	using Action = std::function<void()>;
	static void CALLBACK OnExpiry(PTP_CALLBACK_INSTANCE, void* context, PTP_TIMER timer) noexcept
	{
		const std::unique_ptr<Action> action(static_cast<Action*>(context));
		::CloseThreadpoolTimer(timer);
		(*action)();
	}
};

bool HasShape(const ProjectLaunchRequest& request) noexcept
{
	const auto& target = request.Target();
	switch (request.Operation()) {
	case Operation::Publish:
		return request.ChildPid() && request.CreationTicks() && target
			&& !target->SelectedProfileId().empty() && target->SelectedProfileId().size() <= 128
			&& !target->IdentityJson().empty() && target->IdentityJson().size() <= kControlIpcMaximumUtf8FieldBytes;
	case Operation::Take:
		return !request.ChildPid() && !request.CreationTicks() && !target;
	case Operation::Revoke:
		return request.ChildPid() && request.CreationTicks() && !target;
	default:
		return false;
	}
}
} // namespace

struct CControlProjectLaunchBroker::State final : std::enable_shared_from_this<State> {
	explicit State(std::shared_ptr<IProjectLaunchEnvironment> host) : environment(std::move(host)) {}

private:
	friend class CControlProjectLaunchBroker;
	friend class CControlProjectLaunchBroker::Session;
	class Peer final {
		friend struct State;
		const Session* owner{};
		Pin process;
	};

	class Delivery final {
		friend struct State;
	public:
		Delivery(const Session* session, const IProjectLaunchProcess& peer, Pin process, const ProjectLaunchTarget& value)
			: publisher(session), parent(peer), child(std::move(process)), target(value) {}
	private:
		const Session* const publisher;
		// Detach and Stop always release pending deliveries before their peer.
		const IProjectLaunchProcess& parent;
		Pin child;
		ProjectLaunchTarget target;
	};

	class Slot final {
		friend struct State;
		std::uint32_t pid{};
		std::uint64_t created{};
		Clock::time_point deadline{};
		std::unique_ptr<Delivery> pending;
	};

	const std::shared_ptr<IProjectLaunchEnvironment> environment;
	std::mutex mutex;
	// One peer per pipe, bounded by the transport. A session's address is
	// compared only under mutex and detached before the session is destroyed.
	std::array<Peer, 63> peers{};
	// Keep only the process stamp for spent/revoked slots until the freshness
	// window closes. Never evict a live receipt to admit another Publish.
	std::array<Slot, 64> slots{};
	bool stopped{};
	bool armed{};

	bool Attach(const Session* owner, const ControlIpcSessionContext& context)
	{
		if (!context.IsObserved() || !environment) return false;
		auto process = environment->PinEditor(context.ClientProcessId());
		if (!process || process->Pid() != context.ClientProcessId() || !process->CreationTicks()) return false;
		const std::lock_guard lock(mutex);
		if (stopped || !process->Alive()) return false;
		for (auto& peer : peers) {
			if (peer.owner) continue;
			peer.owner = owner;
			peer.process = std::move(process);
			return true;
		}
		return false;
	}

	IProjectLaunchProcess* Find(const Session* owner) noexcept
	{
		for (const auto& peer : peers) if (peer.owner == owner) return peer.process.get();
		return nullptr;
	}

	void Detach(const Session* owner) noexcept
	{
		const std::lock_guard lock(mutex);
		for (auto& slot : slots) {
			if (slot.pending && slot.pending->publisher == owner) slot.pending.reset();
		}
		for (auto& peer : peers) if (peer.owner == owner) peer = {};
	}

	void Stop() noexcept
	{
		const std::lock_guard lock(mutex);
		CloseLocked();
	}

	void CloseLocked() noexcept
	{
		stopped = true;
		for (auto& slot : slots) slot = {};
		for (auto& peer : peers) peer = {};
	}

	void Sweep(Clock::time_point now) noexcept
	{
		for (auto& slot : slots) {
			if (!slot.pid) continue;
			if (now >= slot.deadline) {
				slot = {};
				continue;
			}
			if (!slot.pending) continue;
			if (!slot.pending->parent.Alive() || !slot.pending->child->Alive()) slot.pending.reset();
		}
	}

	// One deferred wakeup owns no pin, payload or strong reference to Control.
	// A stopped or destroyed broker cannot be revived by a late timer.
	bool Arm(Clock::time_point due)
	{
		if (armed) return true;
		const auto delay = (std::max)(std::chrono::milliseconds(1),
			std::chrono::ceil<std::chrono::milliseconds>(due - environment->Now()));
		armed = environment->Schedule(delay, [weak = weak_from_this()]() noexcept {
			if (const auto state = weak.lock()) state->Expire();
		});
		return armed;
	}

	void Expire() noexcept
	{
		const std::lock_guard lock(mutex);
		armed = false;
		if (stopped) return;
		Sweep(environment->Now());
		auto due = Clock::time_point::max();
		for (const auto& slot : slots) if (slot.pid) due = (std::min)(due, slot.deadline);
		if (due == Clock::time_point::max()) return;
		if (!Boundary::Try([&] { (void)Arm(due); }) || !armed) {
			// Fail closed if cleanup cannot be rescheduled. No retained payload
			// can become available through a subsequent request.
			CloseLocked();
		}
	}

	Status Room(const Session* owner, const ProjectLaunchRequest& request) const noexcept
	{
		std::size_t active = 0;
		std::size_t owned = 0;
		bool vacant = false;
		for (const auto& slot : slots) {
			if (!slot.pid) vacant = true;
			if (slot.pid == request.ChildPid() && slot.created == request.CreationTicks()) return Status::AccessDenied;
			if (!slot.pending) continue;
			++active;
			if (slot.pending->publisher == owner) ++owned;
		}
		return vacant && active < kMaxOutstanding && owned < kMaxPerConnection
			? Status::Succeeded : Status::ResourceExhausted;
	}

	Status Preflight(const Session* owner, const ProjectLaunchRequest& request)
	{
		const std::lock_guard lock(mutex);
		if (stopped) return Status::ServerStopping;
		Sweep(environment->Now());
		const auto peer = Find(owner);
		if (!peer || !peer->Alive() || request.ChildPid() == peer->Pid()
			|| request.CreationTicks() <= peer->CreationTicks()) return Status::AccessDenied;
		return Room(owner, request);
	}

	Status Publish(const Session* owner, const IProjectLaunchProcess& peer,
		const ProjectLaunchRequest& request, Pin child)
	{
		const auto capacity = Room(owner, request);
		if (capacity != Status::Succeeded) return capacity;
		const auto wall = environment->FileTimeTicks();
		if (wall < child->CreationTicks() || wall - child->CreationTicks() >= kLifetimeTicks)
			return Status::DeadlineExceeded;
		auto pending = std::make_unique<Delivery>(owner, peer, std::move(child), *request.Target());
		const auto due = environment->Now() + kLifetime;
		if (!Arm(due)) return Status::ResourceExhausted;
		if (!peer.Alive() || !pending->child->Alive()) return Status::AccessDenied;
		for (auto& slot : slots) {
			if (slot.pid) continue;
			slot.pid = pending->child->Pid();
			slot.created = pending->child->CreationTicks();
			slot.deadline = due;
			slot.pending = std::move(pending);
			return Status::Succeeded;
		}
		return Status::ResourceExhausted;
	}

	ProjectLaunchResponse Take(const Session* owner, const IProjectLaunchProcess& peer)
	{
		for (auto& slot : slots) {
			if (!slot.pending || slot.pid != peer.Pid() || slot.created != peer.CreationTicks()) continue;
			// The two simultaneous process pins must describe the same live PID.
			// Detach before constructing the response, including on allocation failure.
			auto delivery = std::move(slot.pending);
			if (delivery->publisher == owner || !delivery->parent.Alive() || !delivery->child->Alive()
				|| !peer.Alive() || environment->Now() >= slot.deadline) break;
			return ProjectLaunchResponse{ Status::Succeeded, std::move(delivery->target) };
		}
		return ProjectLaunchResponse{ Status::AccessDenied };
	}

	Status Revoke(const Session* owner, const ProjectLaunchRequest& request) noexcept
	{
		for (auto& slot : slots) {
			if (!slot.pending || slot.pending->publisher != owner || slot.pid != request.ChildPid()
				|| slot.created != request.CreationTicks()) continue;
			slot.pending.reset();
			return Status::Succeeded;
		}
		return Status::AccessDenied;
	}

	ProjectLaunchResponse Dispatch(const Session* owner, const ControlIpcSessionContext& context,
		const ProjectLaunchRequest& request)
	{
		if (!HasShape(request)) return ProjectLaunchResponse{ Status::InvalidRequest };
		Pin child;
		if (request.Operation() == Operation::Publish) {
			const auto status = Preflight(owner, request);
			if (status != Status::Succeeded) return ProjectLaunchResponse{ status };
			// No broker lock across process discovery. Recheck the two handles,
			// duplicate key and quotas at the commit point.
			child = environment->PinEditor(request.ChildPid());
			if (!child || child->Pid() != request.ChildPid() || child->CreationTicks() != request.CreationTicks()
				|| !child->DirectChildOf(context.ClientProcessId())) return ProjectLaunchResponse{ Status::AccessDenied };
		}
		const std::lock_guard lock(mutex);
		if (stopped) return ProjectLaunchResponse{ Status::ServerStopping };
		Sweep(environment->Now());
		const auto peer = Find(owner);
		if (!peer || !peer->Alive() || peer->Pid() != context.ClientProcessId())
			return ProjectLaunchResponse{ Status::AccessDenied };
		if (request.Operation() == Operation::Take) return Take(owner, *peer);
		if (request.Operation() == Operation::Revoke) return ProjectLaunchResponse{ Revoke(owner, request) };
		return ProjectLaunchResponse{ Publish(owner, *peer, request, std::move(child)) };
	}
};

CControlProjectLaunchBroker::CControlProjectLaunchBroker()
	: CControlProjectLaunchBroker(std::make_shared<WindowsEnvironment>()) {}

CControlProjectLaunchBroker::CControlProjectLaunchBroker(std::shared_ptr<IProjectLaunchEnvironment> environment)
	: m_state(std::make_shared<State>(std::move(environment))) {}

CControlProjectLaunchBroker::~CControlProjectLaunchBroker() { Stop(); }

std::unique_ptr<CControlProjectLaunchBroker::Session> CControlProjectLaunchBroker::Open(
	const ControlIpcSessionContext& context) noexcept
{
	return Boundary::Invoke([&]() -> std::unique_ptr<Session> {
		auto session = std::make_unique<Session>(*m_state, context);
		if (!m_state->Attach(session.get(), context)) return {};
		return session;
	}, []() noexcept { return std::unique_ptr<Session>{}; });
}

void CControlProjectLaunchBroker::Stop() noexcept { m_state->Stop(); }

CControlProjectLaunchBroker::Session::Session(State& state, ControlIpcSessionContext context)
	: m_state(state.shared_from_this()), m_context(context) {}

CControlProjectLaunchBroker::Session::~Session() { m_state->Detach(this); }

ProjectLaunchResponse CControlProjectLaunchBroker::Session::Process(const ProjectLaunchRequest& request)
{
	return m_state->Dispatch(this, m_context, request);
}

} // namespace platform::controlipc
