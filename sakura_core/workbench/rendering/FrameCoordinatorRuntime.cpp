#include "StdAfx.h"
#include "workbench/rendering/FrameCoordinatorRuntime.h"

#include <iterator>
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace workbench::rendering {

namespace {

using RuntimeState = EFrameCoordinatorRuntimeState;
using RuntimeStatus = EFrameCoordinatorRuntimeStatus;

[[nodiscard]] FrameCoordinatorRuntimeResult MakeResult(
	const RuntimeStatus status,
	const RuntimeState state) noexcept
{
	return FrameCoordinatorRuntimeResult{status, state};
}

[[nodiscard]] bool IsAccepting(const RuntimeState state) noexcept
{
	return state == RuntimeState::Created || state == RuntimeState::Running;
}

[[nodiscard]] bool IsTerminal(const RuntimeState state) noexcept
{
	return state == RuntimeState::Stopped || state == RuntimeState::Failed;
}

[[nodiscard]] bool IsValidFailureBoundary(
	const EFrameDeviceFailureBoundary boundary) noexcept
{
	switch (boundary) {
	case EFrameDeviceFailureBoundary::Present:
	case EFrameDeviceFailureBoundary::ResizeBuffers:
	case EFrameDeviceFailureBoundary::CompositionCommit:
		return true;
	default:
		return false;
	}
}

} // namespace

class FrameCoordinatorRuntime::Shared final {
	friend class FrameCoordinatorRuntime;

	enum class CommandKind : std::uint8_t {
		Register,
		RegisterPresented,
		UpdatePresented,
		Close,
		Request,
		CpuComplete,
		ResetDevice,
		DeviceFailure,
		GdiCommit,
		NativePresent,
		NativeSurfaceFrame,
		Readback,
		Cadence,
	};

	// Only the public producer methods build commands. Admission either moves
	// a complete command into the mailbox or leaves the mailbox unchanged.
	class Command final {
		friend class FrameCoordinatorRuntime;
		friend class Shared;

		// A control message carries exactly one value. Immutable requests can
		// be moved into a new queue slot without assigning individual fields.
		using Payload = std::variant<std::monostate, FrameSurfaceRequest, FrameWorkTicket,
			FrameNativeSurfaceRegistration, FrameGdiSurfaceCommit, FrameNativePresentationRequest,
			FrameReadbackObservation, FrameCadenceInput>;

		explicit Command(CommandKind operation, FrameSurfaceId id = 0,
			std::uint64_t lifetime = 0, Payload message = {}) noexcept
			: kind(operation), surfaceId(id), surfaceLifetimeEpoch(lifetime), payload(std::move(message)) {}

		template<typename T>
		[[nodiscard]] const T& Read() const noexcept { return std::get<T>(payload); }

	public:
		Command(Command&&) noexcept = default;
		Command& operator=(Command&& other) noexcept
		{
			if (this == &other) return *this;
			kind = other.kind;
			surfaceId = other.surfaceId;
			surfaceLifetimeEpoch = other.surfaceLifetimeEpoch;
			deviceEpoch = other.deviceEpoch;
			failureBoundary = other.failureBoundary;
			failureCode = other.failureCode;
			std::visit([this](auto&& item) noexcept {
				using Value = std::remove_cvref_t<decltype(item)>;
				static_assert(std::is_nothrow_move_constructible_v<Value>);
				payload.emplace<Value>(std::move(item));
			}, std::move(other.payload));
			nativeSurfaceFrame = std::move(other.nativeSurfaceFrame);
			return *this;
		}

	private:
		[[nodiscard]] bool SupersededByClose() const noexcept;
		[[nodiscard]] bool RecordsControlDepth(bool replaced = false) const noexcept;
		[[nodiscard]] RuntimeStatus ReplacementStatus(const Command& queued) const noexcept;

		CommandKind kind;
		FrameSurfaceId surfaceId;
		std::uint64_t surfaceLifetimeEpoch;
		std::uint64_t deviceEpoch = 0;
		EFrameDeviceFailureBoundary failureBoundary = EFrameDeviceFailureBoundary::Present;
		long failureCode = 0;
		Payload payload;
		// A displaced native payload must outlive the admission lock. The
		// close path retains this reference before compacting the queue.
		std::shared_ptr<const FrameNativeSurfaceFrame> nativeSurfaceFrame;
	};

	static_assert(std::is_nothrow_move_constructible_v<Command>);
	static_assert(std::is_nothrow_move_assignable_v<Command>);
	class RuntimeMutexGuard;

	[[nodiscard]] FrameCoordinatorRuntimeResult Submit(Command command) noexcept;
	[[nodiscard]] RuntimeStatus CheckAdmission(const Command& command) const noexcept;
	[[nodiscard]] FrameCoordinatorRuntimeResult Accepted(const Command& command, bool replaced) noexcept;
	[[nodiscard]] FrameCoordinatorRuntimeResult RequestClose(bool failed) noexcept;
	void WakeForWork() noexcept;

	// The presentation owner is the sole model writer and finalizer.
	void OwnerMain() noexcept;
	void RunOwner(FramePresentationOwner& presentationOwner, std::vector<Command>& batch);
	void CloseRegisteredSurfaces(FramePresentationOwner& presentationOwner) noexcept;
	void RefreshTelemetryAndSnapshot(FrameSurfaceId surfaceId);
	void RefreshAllSnapshots();
	void RefreshPresentationSnapshot(const FramePresentationOwner& owner, FrameSurfaceId surfaceId);
	void ReprojectPresentationSurfaces(FramePresentationOwner& owner, std::uint64_t deviceEpoch);
	void CompleteCpuWork(const FrameWorkTicket& ticket);
	void CompleteNativeAdmission(const FrameNativePresentationRequest& request) noexcept;
	void ApplyNativePresentation(FramePresentationOwner& presentationOwner,
		const FrameNativePresentationRequest& request, bool& shouldTick);
	void ApplyNativeSurfaceFrame(FramePresentationOwner& presentationOwner,
		const FrameNativeSurfaceFrame& frame, bool& shouldTick);
	void ApplyReadbackObservation(FramePresentationOwner& presentationOwner, const FrameReadbackObservation& observation);
	void ApplyCadence(const FrameCadenceInput& input, bool& shouldTick);
	void ApplyCommand(FramePresentationOwner& presentationOwner, const Command& command,
		bool& shouldTick, std::uint64_t& commitLayoutEpoch);
	void ProcessTick(std::uint64_t commitLayoutEpoch);

public:
	explicit Shared(const FrameCoordinatorRuntimeOptions& runtimeOptions)
		: model(1)
		, options{
			.maxControlQueueDepth = std::max<std::size_t>(runtimeOptions.maxControlQueueDepth, 1),
			.maxCpuWorkQueueDepth = std::max<std::size_t>(runtimeOptions.maxCpuWorkQueueDepth, 1),
			.maxPublicationsPerTick = std::max<std::size_t>(runtimeOptions.maxPublicationsPerTick, 1),
			.presentationOwner = runtimeOptions.presentationOwner,
			.cadence = runtimeOptions.cadence,
			.backpressure = runtimeOptions.backpressure,
		}
		, cadence(FrameCadence::Calculate(options.cadence))
		, backpressure(options.backpressure)
	{
		runtimeTelemetry.ConfigureCadence(
			cadence->effectiveRefreshRateHz,
			cadence->refreshInterval.count() > 0
				? static_cast<std::uint64_t>(cadence->refreshInterval.count())
				: 0,
			cadence->displayEpoch);
	}

private:
	// The model and lifetime index are owner-only. Producers synchronize
	// admission, the close fence and published snapshots through mutex.
	FrameCoordinatorModel model;
	const FrameCoordinatorRuntimeOptions options;
	std::optional<FrameCadenceResult> cadence;
	FrameBackpressureController backpressure;
	std::mutex mutex;
	std::condition_variable wake;
	std::vector<Command> commands;
	bool tickPending = false;
	bool closeRequested = false;
	RuntimeState state = RuntimeState::Created;
	std::thread::id ownerThreadId{};

	std::deque<FrameWorkTicket> cpuWork;
	std::shared_ptr<const FrameCommitCohort> publication;

	std::unordered_map<FrameSurfaceId, std::uint64_t> registeredLifetimes;
	std::unordered_map<FrameSurfaceId, std::optional<FrameSurfaceSnapshot>> surfaceSnapshots;
	std::unordered_map<FrameSurfaceId, std::optional<FramePresentationSurfaceSnapshot>> presentationSnapshots;
	std::optional<FrameCoordinatorTelemetry> telemetry{ std::in_place };
	FrameRuntimeTelemetry runtimeTelemetry;
	FramePresentationOwnerTelemetry presentationTelemetry{};
	std::optional<FrameDeviceDomainTelemetry> presentationDeviceTelemetry{ std::in_place };
	EFramePresentationOwnerState presentationState = EFramePresentationOwnerState::Created;
	std::uint64_t presentationDeviceEpoch = 0;
	std::uint64_t requestedTickCount = 0;
	std::uint64_t processedTickCount = 0;
	std::uint64_t replacedPublications = 0;
	std::uint64_t processedDeviceFailures = 0;
	std::uint64_t nextWindowFrameId = 1;
	bool shutdownFailed = false;
};

//! Measures only mutex acquisition. The lock itself remains the existing
//! bounded coordinator boundary; no callback or wait is added by telemetry.
class FrameCoordinatorRuntime::Shared::RuntimeMutexGuard final {
public:
	explicit RuntimeMutexGuard(Shared& shared) noexcept
		: m_shared(shared)
		, m_startedMicroseconds(FrameRuntimeTelemetry::NowMicroseconds())
		, m_lock(shared.mutex)
	{
		const auto finished = FrameRuntimeTelemetry::NowMicroseconds();
		m_shared.runtimeTelemetry.RecordLockWaitDuration(
			finished >= m_startedMicroseconds ? finished - m_startedMicroseconds : 0);
	}

	RuntimeMutexGuard(const RuntimeMutexGuard&) = delete;
	RuntimeMutexGuard& operator=(const RuntimeMutexGuard&) = delete;

private:
	Shared& m_shared;
	std::uint64_t m_startedMicroseconds = 0;
	std::lock_guard<std::mutex> m_lock;
};

bool FrameCoordinatorRuntime::Shared::Command::SupersededByClose() const noexcept
{
	return kind == CommandKind::Request || kind == CommandKind::UpdatePresented
		|| kind == CommandKind::GdiCommit || kind == CommandKind::NativePresent
		|| kind == CommandKind::NativeSurfaceFrame || kind == CommandKind::Readback;
}

bool FrameCoordinatorRuntime::Shared::Command::RecordsControlDepth(bool replaced) const noexcept
{
	// Preserve the C8 mailbox sample population, including updates that were
	// previously counted on first admission only.
	return kind != CommandKind::ResetDevice && kind != CommandKind::DeviceFailure
		&& kind != CommandKind::GdiCommit && kind != CommandKind::Close
		&& !(kind == CommandKind::UpdatePresented && replaced);
}

RuntimeStatus FrameCoordinatorRuntime::Shared::Command::ReplacementStatus(const Command& queued) const noexcept
{
	switch (kind) {
	case CommandKind::UpdatePresented:
		if (surfaceLifetimeEpoch != queued.surfaceLifetimeEpoch) {
			return surfaceLifetimeEpoch < queued.surfaceLifetimeEpoch ? RuntimeStatus::Stale : RuntimeStatus::Invalid;
		}
		if (Read<FrameNativeSurfaceRegistration>().presentation.layoutEpoch < queued.Read<FrameNativeSurfaceRegistration>().presentation.layoutEpoch) {
			return RuntimeStatus::Stale;
		}
		break;
	case CommandKind::NativePresent:
		if (surfaceLifetimeEpoch < queued.surfaceLifetimeEpoch
			|| Read<FrameNativePresentationRequest>().requestId < queued.Read<FrameNativePresentationRequest>().requestId) return RuntimeStatus::Stale;
		break;
	case CommandKind::NativeSurfaceFrame:
		if (!queued.nativeSurfaceFrame || surfaceLifetimeEpoch < queued.surfaceLifetimeEpoch
			|| (surfaceLifetimeEpoch == queued.surfaceLifetimeEpoch
				&& nativeSurfaceFrame->requestId < queued.nativeSurfaceFrame->requestId)) return RuntimeStatus::Stale;
		break;
	case CommandKind::Readback:
		if (surfaceLifetimeEpoch < queued.surfaceLifetimeEpoch
			|| Read<FrameReadbackObservation>().requestId < queued.Read<FrameReadbackObservation>().requestId) return RuntimeStatus::Stale;
		break;
	case CommandKind::Cadence:
		if (Read<FrameCadenceInput>().displayEpoch < queued.Read<FrameCadenceInput>().displayEpoch) return RuntimeStatus::Stale;
		break;
	default:
		break;
	}
	return RuntimeStatus::Replaced;
}

RuntimeStatus FrameCoordinatorRuntime::Shared::CheckAdmission(const Command& command) const noexcept
{
	if (!IsAccepting(state)) return RuntimeStatus::Closed;
	switch (command.kind) {
	case CommandKind::NativeSurfaceFrame:
		if (command.nativeSurfaceFrame->PayloadBytes() > options.presentationOwner.maximumNativeSurfaceBytes) {
			return RuntimeStatus::Invalid;
		}
		if (command.nativeSurfaceFrame->displayEpoch < cadence->displayEpoch) return RuntimeStatus::Stale;
		break;
	case CommandKind::NativePresent:
		if (command.Read<FrameNativePresentationRequest>().displayEpoch < cadence->displayEpoch) return RuntimeStatus::Stale;
		break;
	case CommandKind::Readback:
		if (command.Read<FrameReadbackObservation>().displayEpoch < cadence->displayEpoch) return RuntimeStatus::Stale;
		break;
	case CommandKind::Cadence:
		if (command.Read<FrameCadenceInput>().displayEpoch < cadence->displayEpoch) return RuntimeStatus::Stale;
		break;
	default:
		break;
	}
	return RuntimeStatus::Succeeded;
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::Shared::Accepted(const Command& command, bool replaced) noexcept
{
	if (command.RecordsControlDepth(replaced)) {
		runtimeTelemetry.RecordMailboxAccepted(
			EFrameTelemetryMailbox::Control, commands.size(), options.maxControlQueueDepth, replaced);
	}
	if (command.kind == CommandKind::Request) {
		runtimeTelemetry.RecordRequest(command.surfaceId, command.Read<FrameSurfaceRequest>().requestId,
			FrameRuntimeTelemetry::NowMicroseconds());
	}
	wake.notify_one();
	return MakeResult(replaced ? RuntimeStatus::Replaced : RuntimeStatus::Succeeded, state);
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::Shared::Submit(Command command) noexcept
{
	// Command and retiredFrame outlive the lock. Payload destructors can
	// release large pixel vectors or call back into the producer API.
	std::shared_ptr<const FrameNativeSurfaceFrame> retiredFrame;
	RuntimeMutexGuard lock(*this);
	const auto admission = CheckAdmission(command);
	if (admission != RuntimeStatus::Succeeded) return MakeResult(admission, state);

	if (command.kind == CommandKind::Close) {
		const auto closing = std::ranges::find_if(commands, [&](const auto& queued) {
			return queued.kind == CommandKind::Close && queued.surfaceId == command.surfaceId;
		});
		if (closing != commands.end()) {
			return MakeResult(closing->surfaceLifetimeEpoch == command.surfaceLifetimeEpoch
				? RuntimeStatus::Replaced : RuntimeStatus::Stale, state);
		}
		// Compact once. A removed entry guarantees room for Close without
		// allocation. At most one native frame is queued for this surface.
		std::erase_if(commands, [&](const Command& queued) {
			if (queued.surfaceId != command.surfaceId || !queued.SupersededByClose()) return false;
			if (queued.nativeSurfaceFrame) retiredFrame = queued.nativeSurfaceFrame;
			return true;
		});
	} else if (command.kind != CommandKind::Register && command.kind != CommandKind::RegisterPresented
		&& command.kind != CommandKind::CpuComplete) {
		for (auto& queued : commands) {
			if (queued.surfaceId != command.surfaceId) continue;
			// Readback observations can arrive after Close. They are fenced
			// by their own lifetime and display epochs on the owner thread.
			if (queued.kind == CommandKind::Close && command.kind != CommandKind::Readback) {
				return MakeResult(RuntimeStatus::Closed, state);
			}
			if (queued.kind != command.kind) continue;
			const auto status = command.ReplacementStatus(queued);
			if (status != RuntimeStatus::Replaced) return MakeResult(status, state);
			std::swap(queued, command);
			return Accepted(queued, true);
		}
	}

	if (commands.size() >= options.maxControlQueueDepth) {
		if (command.RecordsControlDepth()) {
			runtimeTelemetry.RecordMailboxSaturation(
				EFrameTelemetryMailbox::Control, commands.size(), options.maxControlQueueDepth);
		}
		return MakeResult(RuntimeStatus::QueueFull, state);
	}
	// Command moves cannot throw. Only vector growth can fail here, before
	// a new entry or acceptance telemetry becomes visible to the owner.
	try {
		commands.push_back(std::move(command));
	} catch (const std::bad_alloc&) {
		return MakeResult(RuntimeStatus::Failed, state);
	} catch (const std::length_error&) {
		return MakeResult(RuntimeStatus::Failed, state);
	}
	return Accepted(commands.back(), false);
}

FrameCoordinatorRuntime::FrameCoordinatorRuntime(const FrameCoordinatorRuntimeOptions options)
	: m_shared(std::make_shared<Shared>(options))
	, m_ownerThread([shared = m_shared] { shared->OwnerMain(); })
{
}

FrameCoordinatorRuntime::~FrameCoordinatorRuntime()
{
	// Destruction is legal only after an external owner has joined the thread.
	// Silently detaching here would bypass bounded retirement and make a UI-path
	// ownership bug look successful.
	std::lock_guard<std::mutex> joinLock(m_joinMutex);
	if (m_ownerThread.joinable()) {
		std::terminate();
	}
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::RegisterSurface(
	const FrameSurfaceId surfaceId,
	const std::uint64_t surfaceLifetimeEpoch) noexcept
{
	if (surfaceId == 0 || surfaceLifetimeEpoch == 0) {
		const auto state = Snapshot().state;
		return MakeResult(RuntimeStatus::Invalid, state);
	}

	Shared::Command command(Shared::CommandKind::Register, surfaceId, surfaceLifetimeEpoch);
	return m_shared->Submit(std::move(command));
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::RegisterPresentedSurface(
	const FramePresentationSurfaceSpec& spec) noexcept
{
	return RegisterPresentedSurface(FrameNativeSurfaceRegistration{
		.presentation = spec,
	});
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::RegisterPresentedSurface(
	const FrameNativeSurfaceRegistration& registration) noexcept
{
	if (!registration.IsValid()) {
		return MakeResult(RuntimeStatus::Invalid, Snapshot().state);
	}

	Shared::Command command(Shared::CommandKind::RegisterPresented,
		registration.presentation.surfaceId, registration.presentation.surfaceLifetimeEpoch, registration);
	return m_shared->Submit(std::move(command));
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::UpdatePresentedSurface(
	const FrameNativeSurfaceRegistration& registration) noexcept
{
	if (!registration.IsValid()) {
		return MakeResult(RuntimeStatus::Invalid, Snapshot().state);
	}

	Shared::Command command(Shared::CommandKind::UpdatePresented,
		registration.presentation.surfaceId, registration.presentation.surfaceLifetimeEpoch, registration);
	return m_shared->Submit(std::move(command));
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::CloseSurface(
	const FrameSurfaceId surfaceId,
	const std::uint64_t surfaceLifetimeEpoch) noexcept
{
	if (surfaceId == 0 || surfaceLifetimeEpoch == 0) {
		return MakeResult(RuntimeStatus::Invalid, Snapshot().state);
	}

	Shared::Command command(Shared::CommandKind::Close, surfaceId, surfaceLifetimeEpoch);
	return m_shared->Submit(std::move(command));
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::Request(const FrameSurfaceRequest& request) noexcept
{
	if (!request.IsValid()) return MakeResult(RuntimeStatus::Invalid, Snapshot().state);
	Shared::Command command(Shared::CommandKind::Request, request.surfaceId, request.surfaceLifetimeEpoch, request);
	return m_shared->Submit(std::move(command));
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::SubmitCpuCompletion(
	const FrameWorkTicket& ticket) noexcept
{
	if (!ticket.IsValid()) {
		return MakeResult(RuntimeStatus::Invalid, Snapshot().state);
	}

	Shared::Command command(Shared::CommandKind::CpuComplete, ticket.surfaceId, ticket.surfaceLifetimeEpoch, ticket);
	return m_shared->Submit(std::move(command));
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::ResetDevice(const std::uint64_t deviceEpoch) noexcept
{
	if (deviceEpoch == 0) {
		return MakeResult(RuntimeStatus::Invalid, Snapshot().state);
	}

	Shared::Command command(Shared::CommandKind::ResetDevice);
	command.deviceEpoch = deviceEpoch;
	return m_shared->Submit(std::move(command));
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::InjectPresentationFailure(
	const EFrameDeviceFailureBoundary boundary, const long failureCode) noexcept
{
	if (!IsValidFailureBoundary(boundary)) {
		return MakeResult(RuntimeStatus::Invalid, Snapshot().state);
	}

	Shared::Command command(Shared::CommandKind::DeviceFailure);
	command.failureBoundary = boundary;
	command.failureCode = failureCode;
	return m_shared->Submit(std::move(command));
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::RecordGdiFallback(
	const FrameGdiSurfaceCommit& commit) noexcept
{
	if (!commit.IsValid()) {
		return MakeResult(RuntimeStatus::Invalid, Snapshot().state);
	}

	Shared::Command command(Shared::CommandKind::GdiCommit, commit.surfaceId, commit.surfaceLifetimeEpoch, commit);
	return m_shared->Submit(std::move(command));
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::PresentSurface(
	const FrameNativePresentationRequest& request) noexcept
{
	if (!request.IsValid()) {
		return MakeResult(RuntimeStatus::Invalid, Snapshot().state);
	}

	Shared::Command command(Shared::CommandKind::NativePresent, request.surfaceId, request.surfaceLifetimeEpoch, request);
	return m_shared->Submit(std::move(command));
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::SubmitNativeSurfaceFrame(
	std::shared_ptr<const FrameNativeSurfaceFrame> frame) noexcept
{
	if (!frame || !frame->IsValid()) {
		return MakeResult(RuntimeStatus::Invalid, Snapshot().state);
	}

	Shared::Command command(Shared::CommandKind::NativeSurfaceFrame, frame->surfaceId, frame->surfaceLifetimeEpoch);
	command.nativeSurfaceFrame = std::move(frame);
	return m_shared->Submit(std::move(command));
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::SubmitNativeSurfaceFrame(
	FrameNativeSurfaceFrame frame) noexcept
{
	static_assert(std::is_nothrow_move_constructible_v<FrameNativeSurfaceFrame>);
	try {
		return SubmitNativeSurfaceFrame(
			std::make_shared<const FrameNativeSurfaceFrame>(std::move(frame)));
	} catch (const std::bad_alloc&) {
		return MakeResult(RuntimeStatus::Failed, Snapshot().state);
	}
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::RecordReadbackObservation(
	const FrameReadbackObservation& observation) noexcept
{
	if (!observation.IsValid()) {
		return MakeResult(RuntimeStatus::Invalid, Snapshot().state);
	}

	Shared::Command command(Shared::CommandKind::Readback, observation.surfaceId, observation.surfaceLifetimeEpoch, observation);
	return m_shared->Submit(std::move(command));
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::UpdateCadence(
	const FrameCadenceInput& cadenceInput) noexcept
{
	if (cadenceInput.displayEpoch == 0) {
		return MakeResult(RuntimeStatus::Invalid, Snapshot().state);
	}

	Shared::Command command(Shared::CommandKind::Cadence, 0, 0, cadenceInput);
	return m_shared->Submit(std::move(command));
}

void FrameCoordinatorRuntime::Shared::WakeForWork() noexcept
{
	if (!IsAccepting(state) || tickPending) return;
	tickPending = true;
	++requestedTickCount;
	wake.notify_one();
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::Tick() noexcept
{
	Shared::RuntimeMutexGuard lock(*m_shared);
	if (!IsAccepting(m_shared->state)) return MakeResult(RuntimeStatus::Closed, m_shared->state);
	if (m_shared->tickPending) return MakeResult(RuntimeStatus::Replaced, m_shared->state);
	m_shared->WakeForWork();
	return MakeResult(RuntimeStatus::Succeeded, m_shared->state);
}

std::optional<FrameWorkTicket> FrameCoordinatorRuntime::TakeCpuWork() noexcept
{
	Shared::RuntimeMutexGuard lock(*m_shared);
	if (m_shared->cpuWork.empty()) return std::nullopt;
	const auto ticket = m_shared->cpuWork.front();
	m_shared->cpuWork.pop_front();
	m_shared->WakeForWork();
	return ticket;
}

std::shared_ptr<const FrameCommitCohort> FrameCoordinatorRuntime::TakePublication() noexcept
{
	Shared::RuntimeMutexGuard lock(*m_shared);
	auto publication = std::exchange(m_shared->publication, {});
	// Consumption is an explicit wake source for backpressured work.
	if (publication) m_shared->WakeForWork();
	return publication;
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::Shared::RequestClose(bool failed) noexcept
{
	// No allocation during shutdown. Both a UI close and a failed owner
	// fence new submissions before releasing any payload outside the lock.
	std::vector<Command> retired;
	std::shared_ptr<const FrameCommitCohort> retiredPublication;
	RuntimeMutexGuard lock(*this);
	if (IsTerminal(state)) return MakeResult(RuntimeStatus::Closed, state);
	if (failed) shutdownFailed = true;
	if (state == RuntimeState::Closing) return MakeResult(RuntimeStatus::Replaced, state);
	state = RuntimeState::Closing;
	closeRequested = true;
	retired.swap(commands);
	retiredPublication.swap(publication);
	cpuWork.clear();
	tickPending = false;
	wake.notify_all();
	return MakeResult(RuntimeStatus::Succeeded, state);
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::BeginClose() noexcept
{
	return m_shared->RequestClose(false);
}

FrameCoordinatorRuntimeResult FrameCoordinatorRuntime::Wait() noexcept
{
	// Do not hold the join lock while the owner is still releasing payloads.
	// A reentrant owner-side wait must be able to report SelfWait immediately.
	std::unique_lock lock(m_shared->mutex);
	if (m_shared->ownerThreadId == std::this_thread::get_id()) {
		return MakeResult(RuntimeStatus::SelfWait, m_shared->state);
	}
	if (!m_shared->closeRequested && !IsTerminal(m_shared->state)) {
		return MakeResult(RuntimeStatus::Busy, m_shared->state);
	}
	m_shared->wake.wait(lock, [this] { return IsTerminal(m_shared->state); });
	const auto finalState = m_shared->state;
	lock.unlock();
	std::lock_guard joinLock(m_joinMutex);
	if (m_ownerThread.joinable()) m_ownerThread.join();
	return MakeResult(finalState == RuntimeState::Failed ? RuntimeStatus::Failed : RuntimeStatus::Succeeded, finalState);
}

FrameCoordinatorRuntimeSnapshot FrameCoordinatorRuntime::Snapshot() const noexcept
{
	const auto shared = m_shared;
	Shared::RuntimeMutexGuard lock(*shared);
	return FrameCoordinatorRuntimeSnapshot{
		.state = shared->state,
		.closeRequested = shared->closeRequested,
		.ownerThreadRunning = shared->ownerThreadId != std::thread::id{},
		.controlQueueDepth = shared->commands.size(),
		.cpuWorkQueueDepth = shared->cpuWork.size(),
		.publicationPending = shared->publication != nullptr,
		.tickPending = shared->tickPending,
		.requestedTickCount = shared->requestedTickCount,
		.processedTickCount = shared->processedTickCount,
		.replacedPublications = shared->replacedPublications,
		.processedDeviceFailures = shared->processedDeviceFailures,
		.presentationState = shared->presentationState,
		.presentationDeviceEpoch = shared->presentationDeviceEpoch,
	};
}

std::optional<FrameSurfaceSnapshot> FrameCoordinatorRuntime::SurfaceSnapshot(const FrameSurfaceId surfaceId) const noexcept
{
	const auto shared = m_shared;
	Shared::RuntimeMutexGuard lock(*shared);
	const auto iterator = shared->surfaceSnapshots.find(surfaceId);
	if (iterator == shared->surfaceSnapshots.end()) {
		return std::nullopt;
	}
	return iterator->second;
}

std::optional<FramePresentationSurfaceSnapshot>
FrameCoordinatorRuntime::PresentationSurfaceSnapshot(const FrameSurfaceId surfaceId) const noexcept
{
	const auto shared = m_shared;
	Shared::RuntimeMutexGuard lock(*shared);
	const auto iterator = shared->presentationSnapshots.find(surfaceId);
	if (iterator == shared->presentationSnapshots.end()) return std::nullopt;
	return iterator->second;
}

FramePresentationOwnerTelemetry FrameCoordinatorRuntime::PresentationTelemetry() const noexcept
{
	const auto shared = m_shared;
	Shared::RuntimeMutexGuard lock(*shared);
	return shared->presentationTelemetry;
}

FrameDeviceDomainTelemetry FrameCoordinatorRuntime::PresentationDeviceTelemetry() const noexcept
{
	const auto shared = m_shared;
	Shared::RuntimeMutexGuard lock(*shared);
	return *shared->presentationDeviceTelemetry;
}

FrameCoordinatorTelemetry FrameCoordinatorRuntime::Telemetry() const noexcept
{
	const auto shared = m_shared;
	Shared::RuntimeMutexGuard lock(*shared);
	return *shared->telemetry;
}

FrameRuntimeTelemetrySnapshot FrameCoordinatorRuntime::RuntimeTelemetry() const noexcept
{
	return m_shared->runtimeTelemetry.Snapshot();
}

FrameCadenceResult FrameCoordinatorRuntime::Cadence() const noexcept
{
	const auto shared = m_shared;
	Shared::RuntimeMutexGuard lock(*shared);
	return *shared->cadence;
}

FrameBackpressureSnapshot FrameCoordinatorRuntime::Backpressure() const noexcept
{
	const auto shared = m_shared;
	Shared::RuntimeMutexGuard lock(*shared);
	return shared->backpressure.Snapshot();
}

void FrameCoordinatorRuntime::Shared::RefreshTelemetryAndSnapshot(const FrameSurfaceId surfaceId)
{
	const auto snapshot = model.SurfaceSnapshot(surfaceId);
	const auto latest = model.Telemetry();
	RuntimeMutexGuard lock(*this);
	if (snapshot) surfaceSnapshots[surfaceId].emplace(*snapshot);
	telemetry.emplace(latest);
}

void FrameCoordinatorRuntime::Shared::RefreshAllSnapshots()
{
	std::vector<FrameSurfaceId> surfaceIds;
	{
		RuntimeMutexGuard lock(*this);
		surfaceIds.reserve(surfaceSnapshots.size() + registeredLifetimes.size());
		std::ranges::transform(surfaceSnapshots, std::back_inserter(surfaceIds),
			[](const auto& entry) { return entry.first; });
		for (const auto& entry : registeredLifetimes) {
			if (!surfaceSnapshots.contains(entry.first)) surfaceIds.push_back(entry.first);
		}
	}
	for (const auto surfaceId : surfaceIds) RefreshTelemetryAndSnapshot(surfaceId);
}

void FrameCoordinatorRuntime::Shared::RefreshPresentationSnapshot(
	const FramePresentationOwner& owner,
	const FrameSurfaceId surfaceId)
{
	const auto snapshot = owner.SurfaceRegistry().Snapshot(surfaceId);
	const auto latest = owner.Telemetry();
	const auto deviceTelemetry = owner.DeviceTelemetry();
	const auto ownerState = owner.State();
	const auto deviceEpoch = owner.DeviceEpoch();
	RuntimeMutexGuard lock(*this);
	if (snapshot) presentationSnapshots[surfaceId].emplace(*snapshot);
	presentationTelemetry = latest;
	presentationDeviceTelemetry.emplace(deviceTelemetry);
	presentationState = ownerState;
	presentationDeviceEpoch = deviceEpoch;
}

void FrameCoordinatorRuntime::Shared::ReprojectPresentationSurfaces(
	FramePresentationOwner& owner,
	const std::uint64_t deviceEpoch)
{
	const bool softwareOnly = owner.State() == EFramePresentationOwnerState::SoftwareOnly;
	for (const auto& entry : registeredLifetimes) {
		(void)owner.SurfaceRegistry().ReprojectDevice(
			entry.first, entry.second, deviceEpoch, softwareOnly);
		RefreshPresentationSnapshot(owner, entry.first);
	}
}

void FrameCoordinatorRuntime::Shared::CompleteCpuWork(
	const FrameWorkTicket& ticket)
{
	const auto cpuResult = model.CompleteCpu(ticket);
	if (cpuResult.status == EFrameOperationStatus::Succeeded) {
		const auto queueResult = model.QueueGpu(ticket);
		if (queueResult.status == EFrameOperationStatus::Succeeded) {
			const auto beginResult = model.BeginGpu(ticket);
			if (beginResult.status == EFrameOperationStatus::Succeeded) {
				(void)model.CompleteGpu(ticket);
			} else if (beginResult.phase == EFrameSurfacePhase::Withdrawn) {
				(void)model.RetireWithdrawn(ticket);
			}
		} else if (queueResult.phase == EFrameSurfacePhase::Withdrawn) {
			(void)model.RetireWithdrawn(ticket);
		}
	} else if (cpuResult.phase == EFrameSurfacePhase::Withdrawn) {
		(void)model.RetireWithdrawn(ticket);
	}
	RefreshTelemetryAndSnapshot(ticket.surfaceId);
}

void FrameCoordinatorRuntime::Shared::CompleteNativeAdmission(
	const FrameNativePresentationRequest& request) noexcept
{
	RuntimeMutexGuard lock(*this);
	(void)backpressure.Complete(request.surfaceId, request.requestId);
}

void FrameCoordinatorRuntime::Shared::ApplyNativePresentation(
	FramePresentationOwner& presentationOwner,
	const FrameNativePresentationRequest& request,
	bool& shouldTick)
{
	const auto snapshot = presentationOwner.SurfaceRegistry().Snapshot(request.surfaceId);
	std::uint64_t currentDisplayEpoch = 0;
	{
		RuntimeMutexGuard lock(*this);
		currentDisplayEpoch = cadence->displayEpoch;
	}
	if (!snapshot.has_value()
		|| snapshot->surfaceLifetimeEpoch != request.surfaceLifetimeEpoch
		|| snapshot->deviceEpoch != request.deviceEpoch
		|| request.layoutEpoch < snapshot->layoutEpoch
		|| request.requestId <= snapshot->lastPresentedRequestId
		|| (currentDisplayEpoch != 0
			&& request.displayEpoch < currentDisplayEpoch)) {
		runtimeTelemetry.RecordSkippedPresentation(request.surfaceId, false);
		RefreshPresentationSnapshot(presentationOwner, request.surfaceId);
		return;
	}

	const auto admission = [&] {
		RuntimeMutexGuard lock(*this);
		return backpressure.Submit(request.surfaceId, request.requestId);
	}();
	const bool retryingPendingRequest = admission.status
		== EFrameBackpressureStatus::SkippedSaturated
		&& admission.requestId == request.requestId;
	if (!admission.Accepted() && !retryingPendingRequest) {
		// This is bounded owner-path admission pressure, not a CPU publication
		// mailbox signal and not evidence that Present1 was attempted.
		runtimeTelemetry.RecordSkippedPresentation(request.surfaceId, true);
		RefreshPresentationSnapshot(presentationOwner, request.surfaceId);
		return;
	}

	const auto presentResult = presentationOwner.Present();
	const auto& ownerTelemetry = presentationOwner.Telemetry();
	const auto duration = ownerTelemetry.LastPresentDurationMicroseconds();
	const auto resultCode = static_cast<std::int64_t>(presentResult.hresult);
	switch (presentResult.status) {
	case EFramePresentationOwnerStatus::Succeeded: {
		CompleteNativeAdmission(request);
		(void)presentationOwner.SurfaceRegistry().MarkPresented(
			request.surfaceId, request.surfaceLifetimeEpoch, request.deviceEpoch,
			request.layoutEpoch, request.requestId);
		runtimeTelemetry.RecordNativePresent(
			EFrameNativePresentOutcome::Presented, resultCode, duration,
			request.surfaceId, request.requestId);
		RefreshPresentationSnapshot(presentationOwner, request.surfaceId);
		break;
	}
	case EFramePresentationOwnerStatus::SkippedBackpressure:
		// Keep the admission pending. A later explicit display event may retry
		// this surface; no timer, wait, or all-surface barrier is introduced.
		(void)presentationOwner.SurfaceRegistry().MarkBackpressure(
			request.surfaceId, request.surfaceLifetimeEpoch);
		runtimeTelemetry.RecordSkippedPresentation(request.surfaceId, true);
		runtimeTelemetry.RecordNativePresent(
			EFrameNativePresentOutcome::Backpressured, resultCode, duration,
			request.surfaceId, request.requestId);
		RefreshPresentationSnapshot(presentationOwner, request.surfaceId);
		break;
	case EFramePresentationOwnerStatus::NotReady:
		CompleteNativeAdmission(request);
		runtimeTelemetry.RecordSkippedPresentation(request.surfaceId, false);
		runtimeTelemetry.RecordNativePresent(
			EFrameNativePresentOutcome::NotReady, resultCode, duration,
			request.surfaceId, request.requestId);
		if (presentationOwner.State() == EFramePresentationOwnerState::SoftwareOnly) {
			(void)presentationOwner.SurfaceRegistry().MarkSoftwareOnly(
				request.surfaceId, request.surfaceLifetimeEpoch,
				presentationOwner.DeviceEpoch());
		}
		RefreshPresentationSnapshot(presentationOwner, request.surfaceId);
		break;
	case EFramePresentationOwnerStatus::DeviceLost: {
		CompleteNativeAdmission(request);
		runtimeTelemetry.RecordNativePresent(
			EFrameNativePresentOutcome::DeviceLost, resultCode, duration,
			request.surfaceId, request.requestId);
		const auto recoveredDeviceEpoch = presentationOwner.DeviceEpoch();
		const auto resetResult = model.ResetDevice(recoveredDeviceEpoch);
		if (resetResult.status != EFrameOperationStatus::Succeeded) {
			(void)RequestClose(true);
			break;
		}
		{
			RuntimeMutexGuard lock(*this);
			nextWindowFrameId = 1;
			++processedDeviceFailures;
		}
		ReprojectPresentationSurfaces(presentationOwner,
			recoveredDeviceEpoch);
		RefreshAllSnapshots();
		shouldTick = true;
		break;
	}
	case EFramePresentationOwnerStatus::Failed:
	case EFramePresentationOwnerStatus::Closed:
	case EFramePresentationOwnerStatus::WrongThread:
	case EFramePresentationOwnerStatus::Invalid:
	case EFramePresentationOwnerStatus::Backoff:
	default:
		CompleteNativeAdmission(request);
		runtimeTelemetry.RecordNativePresent(
			EFrameNativePresentOutcome::Failed, resultCode, duration,
			request.surfaceId, request.requestId);
		(void)presentationOwner.SurfaceRegistry().MarkFailed(
			request.surfaceId, request.surfaceLifetimeEpoch);
		RefreshPresentationSnapshot(presentationOwner, request.surfaceId);
		(void)RequestClose(true);
		break;
	}
}

void FrameCoordinatorRuntime::Shared::ApplyNativeSurfaceFrame(
	FramePresentationOwner& presentationOwner,
	const FrameNativeSurfaceFrame& frame,
	bool& shouldTick)
{
	const auto snapshot = presentationOwner.SurfaceRegistry().Snapshot(
		frame.surfaceId);
	std::uint64_t currentDisplayEpoch = 0;
	{
		RuntimeMutexGuard lock(*this);
		currentDisplayEpoch = cadence->displayEpoch;
	}
	if (!snapshot.has_value()
		|| snapshot->surfaceLifetimeEpoch != frame.surfaceLifetimeEpoch
		|| snapshot->deviceEpoch != frame.deviceEpoch
		|| frame.layoutEpoch < snapshot->layoutEpoch
		|| frame.requestId <= snapshot->lastPresentedRequestId
		|| (currentDisplayEpoch != 0 && frame.displayEpoch < currentDisplayEpoch)) {
		runtimeTelemetry.RecordSkippedPresentation(frame.surfaceId, false);
		RefreshPresentationSnapshot(presentationOwner, frame.surfaceId);
		return;
	}

	const auto presentResult = presentationOwner.PresentNativeSurface(frame);
	const auto& ownerTelemetry = presentationOwner.Telemetry();
	const auto duration = ownerTelemetry.LastPresentDurationMicroseconds();
	const auto resultCode = static_cast<std::int64_t>(presentResult.hresult);
	switch (presentResult.status) {
	case EFramePresentationOwnerStatus::Succeeded:
		(void)presentationOwner.SurfaceRegistry().MarkPresented(
			frame.surfaceId, frame.surfaceLifetimeEpoch, frame.deviceEpoch,
			frame.layoutEpoch, frame.requestId);
		runtimeTelemetry.RecordNativePresent(
			EFrameNativePresentOutcome::Presented, resultCode, duration,
			frame.surfaceId, frame.requestId);
		RefreshPresentationSnapshot(presentationOwner, frame.surfaceId);
		break;
	case EFramePresentationOwnerStatus::SkippedBackpressure:
		(void)presentationOwner.SurfaceRegistry().MarkBackpressure(
			frame.surfaceId, frame.surfaceLifetimeEpoch);
		runtimeTelemetry.RecordSkippedPresentation(frame.surfaceId, true);
		runtimeTelemetry.RecordNativePresent(
			EFrameNativePresentOutcome::Backpressured, resultCode, duration,
			frame.surfaceId, frame.requestId);
		RefreshPresentationSnapshot(presentationOwner, frame.surfaceId);
		break;
	case EFramePresentationOwnerStatus::NotReady:
		runtimeTelemetry.RecordSkippedPresentation(frame.surfaceId, false);
		runtimeTelemetry.RecordNativePresent(
			EFrameNativePresentOutcome::NotReady, resultCode, duration,
			frame.surfaceId, frame.requestId);
		if (presentationOwner.State() == EFramePresentationOwnerState::SoftwareOnly) {
			(void)presentationOwner.SurfaceRegistry().MarkSoftwareOnly(
				frame.surfaceId, frame.surfaceLifetimeEpoch,
				presentationOwner.DeviceEpoch());
		}
		RefreshPresentationSnapshot(presentationOwner, frame.surfaceId);
		break;
	case EFramePresentationOwnerStatus::DeviceLost: {
		runtimeTelemetry.RecordNativePresent(
			EFrameNativePresentOutcome::DeviceLost, resultCode, duration,
			frame.surfaceId, frame.requestId);
		const auto recoveredDeviceEpoch = presentationOwner.DeviceEpoch();
		const auto resetResult = model.ResetDevice(recoveredDeviceEpoch);
		if (resetResult.status != EFrameOperationStatus::Succeeded) {
			(void)RequestClose(true);
			break;
		}
		{
			RuntimeMutexGuard lock(*this);
			nextWindowFrameId = 1;
			++processedDeviceFailures;
		}
		ReprojectPresentationSurfaces(presentationOwner,
			recoveredDeviceEpoch);
		RefreshAllSnapshots();
		shouldTick = true;
		break;
	}
	case EFramePresentationOwnerStatus::Failed:
	case EFramePresentationOwnerStatus::Closed:
	case EFramePresentationOwnerStatus::WrongThread:
	case EFramePresentationOwnerStatus::Invalid:
	case EFramePresentationOwnerStatus::Backoff:
	default:
		runtimeTelemetry.RecordNativePresent(
			EFrameNativePresentOutcome::Failed, resultCode, duration,
			frame.surfaceId, frame.requestId);
		(void)presentationOwner.SurfaceRegistry().MarkFailed(
			frame.surfaceId, frame.surfaceLifetimeEpoch);
		RefreshPresentationSnapshot(presentationOwner, frame.surfaceId);
		(void)RequestClose(true);
		break;
	}
}

void FrameCoordinatorRuntime::Shared::ApplyReadbackObservation(
	FramePresentationOwner& presentationOwner,
	const FrameReadbackObservation& observation)
{
	std::uint64_t currentDisplayEpoch = 0;
	{
		RuntimeMutexGuard lock(*this);
		currentDisplayEpoch = cadence->displayEpoch;
	}
	if (currentDisplayEpoch != 0
		&& observation.displayEpoch < currentDisplayEpoch) {
		return;
	}
	const auto result = presentationOwner.ObserveReadback(observation);
	if (result.status == EFramePresentationOwnerStatus::Succeeded) {
		runtimeTelemetry.RecordReadbackObservation(observation);
	}
	RefreshPresentationSnapshot(presentationOwner, observation.surfaceId);
}

void FrameCoordinatorRuntime::Shared::ApplyCadence(
	const FrameCadenceInput& input,
	bool& shouldTick)
{
	const auto calculated = FrameCadence::Calculate(input);
	{
		RuntimeMutexGuard lock(*this);
		if (input.displayEpoch == 0
			|| (cadence->displayEpoch != 0
				&& input.displayEpoch < cadence->displayEpoch)) {
			return;
		}
		cadence.emplace(calculated);
	}
	runtimeTelemetry.ConfigureCadence(
		calculated.effectiveRefreshRateHz,
		calculated.refreshInterval.count() > 0
			? static_cast<std::uint64_t>(calculated.refreshInterval.count())
			: 0,
		calculated.displayEpoch);
	// A cadence event is itself the explicit wake source. It never schedules a
	// timer and does not wait for any other surface.
	shouldTick = true;
}

void FrameCoordinatorRuntime::Shared::ApplyCommand(
	FramePresentationOwner& presentationOwner,
	const Command& command,
	bool& shouldTick,
	std::uint64_t& commitLayoutEpoch)
{
	using OperationStatus = EFrameOperationStatus;
	switch (command.kind) {
	case CommandKind::Register:
	case CommandKind::RegisterPresented: {
		// Reserve the lifetime record before mutating the model. Even if a
		// later allocation fails the finalizer knows which lifetime to close.
		const auto [lifetime, inserted] = registeredLifetimes.try_emplace(
			command.surfaceId, command.surfaceLifetimeEpoch);
		const auto result = model.RegisterSurface(command.surfaceId, command.surfaceLifetimeEpoch);
		const bool presented = command.kind == CommandKind::RegisterPresented;
		const bool nativeReady = !presented || (result.Accepted()
			&& presentationOwner.RegisterNativeSurface(command.Read<FrameNativeSurfaceRegistration>()).Accepted());
		if (result.Accepted() && nativeReady) {
			lifetime->second = command.surfaceLifetimeEpoch;
			RuntimeMutexGuard lock(*this);
			const auto admission = backpressure.RegisterSurface(command.surfaceId, false);
			if (!admission.Accepted()) {
				runtimeTelemetry.RecordMailboxSaturation(
					EFrameTelemetryMailbox::Surface,
					kFrameBackpressureSurfaceSlotCount,
					kFrameBackpressureSurfaceSlotCount);
			}
		} else {
			if (result.Accepted()) {
				// A rejected registration may already have created a native registry entry.
				(void)presentationOwner.CloseNativeSurface(command.surfaceId, command.surfaceLifetimeEpoch);
				(void)model.CloseSurface(command.surfaceId, command.surfaceLifetimeEpoch);
				shutdownFailed = true;
			}
			if (inserted) registeredLifetimes.erase(lifetime);
		}
		RefreshTelemetryAndSnapshot(command.surfaceId);
		if (presented) RefreshPresentationSnapshot(presentationOwner, command.surfaceId);
		else shouldTick = true;
		break;
	}
	case CommandKind::UpdatePresented: {
		const auto presentationResult = presentationOwner.UpdateNativeSurface(
			command.Read<FrameNativeSurfaceRegistration>());
		if (presentationResult.Accepted()) {
			(void)presentationOwner.SurfaceRegistry().Resize(
				command.surfaceId,
				command.surfaceLifetimeEpoch,
				command.Read<FrameNativeSurfaceRegistration>().presentation.width,
				command.Read<FrameNativeSurfaceRegistration>().presentation.height);
		}
		RefreshPresentationSnapshot(presentationOwner, command.surfaceId);
		break;
	}
	case CommandKind::Close: {
		const auto result = model.CloseSurface(command.surfaceId, command.surfaceLifetimeEpoch);
		(void)presentationOwner.CloseNativeSurface(
			command.surfaceId, command.surfaceLifetimeEpoch);
		if (result.status == OperationStatus::Succeeded) {
			RuntimeMutexGuard lock(*this);
			registeredLifetimes.erase(command.surfaceId);
			(void)backpressure.CloseSurface(command.surfaceId);
		}
		RefreshTelemetryAndSnapshot(command.surfaceId);
		RefreshPresentationSnapshot(presentationOwner, command.surfaceId);
		break;
	}
	case CommandKind::Request: {
		const auto result = model.Request(command.Read<FrameSurfaceRequest>());
		if (result.Accepted()) {
			RuntimeMutexGuard lock(*this);
			// Interactive work is the Editor-like lane. Promotion is monotonic
			// and remains bounded even when the request later gets superseded.
			(void)backpressure.RegisterSurface(
				command.Read<FrameSurfaceRequest>().surfaceId,
				command.Read<FrameSurfaceRequest>().workClass == EFrameWorkClass::Interactive);
		}
		RefreshTelemetryAndSnapshot(command.Read<FrameSurfaceRequest>().surfaceId);
		shouldTick = true;
		commitLayoutEpoch = command.Read<FrameSurfaceRequest>().layoutEpoch;
		break;
	}
	case CommandKind::CpuComplete:
		CompleteCpuWork(command.Read<FrameWorkTicket>());
		shouldTick = true;
		commitLayoutEpoch = command.Read<FrameWorkTicket>().layoutEpoch;
		break;
	case CommandKind::ResetDevice: {
		const auto result = model.ResetDevice(command.deviceEpoch);
		if (result.status == OperationStatus::Succeeded) nextWindowFrameId = 1;
		RefreshAllSnapshots();
		shouldTick = true;
		break;
	}
	case CommandKind::DeviceFailure: {
		const auto presentationResult = presentationOwner.InjectDeviceLoss(
			command.failureBoundary, command.failureCode);
		if (presentationResult.status == EFramePresentationOwnerStatus::DeviceLost) {
			const auto recoveredDeviceEpoch = presentationOwner.DeviceEpoch();
			const auto result = model.ResetDevice(recoveredDeviceEpoch);
			if (result.status != OperationStatus::Succeeded) {
				(void)RequestClose(true);
				break;
			}
			{
				RuntimeMutexGuard lock(*this);
				nextWindowFrameId = 1;
				++processedDeviceFailures;
			}
			ReprojectPresentationSurfaces(presentationOwner,
				recoveredDeviceEpoch);
			RefreshAllSnapshots();
			shouldTick = true;
		} else {
			RefreshPresentationSnapshot(presentationOwner, command.surfaceId);
			if (presentationResult.status == EFramePresentationOwnerStatus::Failed
				|| presentationResult.status == EFramePresentationOwnerStatus::Closed) {
				(void)RequestClose(true);
			}
		}
		break;
	}
	case CommandKind::GdiCommit: {
		const auto& commit = command.Read<FrameGdiSurfaceCommit>();
		const auto resizeResult = presentationOwner.SurfaceRegistry().Resize(
			commit.surfaceId, commit.surfaceLifetimeEpoch,
			commit.width, commit.height);
		if (resizeResult.Accepted()) {
			(void)presentationOwner.SurfaceRegistry().MarkGdiFallback(
				commit.surfaceId, commit.surfaceLifetimeEpoch,
				commit.deviceEpoch, commit.layoutEpoch,
				commit.requestId, commit.visible);
		}
		RefreshPresentationSnapshot(presentationOwner, commit.surfaceId);
		break;
	}
	case CommandKind::NativePresent:
		ApplyNativePresentation(presentationOwner,
			command.Read<FrameNativePresentationRequest>(), shouldTick);
		break;
	case CommandKind::NativeSurfaceFrame:
		if (command.nativeSurfaceFrame != nullptr) {
			ApplyNativeSurfaceFrame(presentationOwner,
				*command.nativeSurfaceFrame, shouldTick);
		}
		break;
	case CommandKind::Readback:
		ApplyReadbackObservation(presentationOwner, command.Read<FrameReadbackObservation>());
		break;
	case CommandKind::Cadence:
		ApplyCadence(command.Read<FrameCadenceInput>(), shouldTick);
		break;
	default:
		// Keep the switch total if a new command kind is added without an
		// implementation here.  Failure is terminal and observable.
		(void)RequestClose(true);
		break;
	}
}

void FrameCoordinatorRuntime::Shared::CloseRegisteredSurfaces(FramePresentationOwner& presentationOwner) noexcept
{
	// RequestClose has fenced producers and discarded publications. No new
	// lifetime can appear on this owner thread while the index is drained.
	for (const auto& [id, lifetime] : registeredLifetimes) {
		{
			RuntimeMutexGuard lock(*this);
			(void)backpressure.CloseSurface(id);
		}
		(void)presentationOwner.CloseNativeSurface(id, lifetime);
		const auto closed = model.FinalizeCloseSurface(id, lifetime);
		if (closed.status != EFrameOperationStatus::Succeeded
			&& closed.status != EFrameOperationStatus::UnknownSurface) shutdownFailed = true;

		// Snapshot publication is fallible. Neither a failed model snapshot
		// nor a failed native snapshot may strand the next registered lifetime.
		if (!platform::foundation::CallbackBoundary::Try([&] { RefreshTelemetryAndSnapshot(id); })) {
			shutdownFailed = true;
		}
		if (!platform::foundation::CallbackBoundary::Try([&] { RefreshPresentationSnapshot(presentationOwner, id); })) {
			shutdownFailed = true;
		}
	}
	registeredLifetimes.clear();
}

void FrameCoordinatorRuntime::Shared::ProcessTick(std::uint64_t commitLayoutEpoch)
{
	std::optional<FrameWorkTicket> ticket;
	{
		RuntimeMutexGuard lock(*this);
		if (closeRequested) return;
		if (cpuWork.size() < options.maxCpuWorkQueueDepth) {
			if (const auto selected = model.TakeNextCpuWork()) {
				ticket.emplace(*selected);
				cpuWork.push_back(*ticket);
				runtimeTelemetry.RecordMailboxAccepted(
					EFrameTelemetryMailbox::CpuWork, cpuWork.size(), options.maxCpuWorkQueueDepth, false);
			}
		} else {
			runtimeTelemetry.RecordMailboxSaturation(
				EFrameTelemetryMailbox::CpuWork, cpuWork.size(), options.maxCpuWorkQueueDepth);
		}
	}
	if (ticket) {
		RefreshTelemetryAndSnapshot(ticket->surfaceId);
		commitLayoutEpoch = ticket->layoutEpoch;
	}

	if (nextWindowFrameId == 0 || nextWindowFrameId == std::numeric_limits<std::uint64_t>::max()) {
		(void)RequestClose(true);
		return;
	}
	{
		RuntimeMutexGuard lock(*this);
		if (closeRequested) return;
	}
	auto cohort = model.AssembleCommit(nextWindowFrameId++, commitLayoutEpoch, options.maxPublicationsPerTick);
	if (cohort.Publications().empty()) {
		RefreshAllSnapshots();
		return;
	}

	// CPU publication is independent of compositor readiness. Only a later
	// explicit native present may consume a swap-chain admission slot.
	const auto commitResult = model.CompleteCommit(cohort);
	RefreshAllSnapshots();
	if (commitResult.status != EFrameOperationStatus::Succeeded) return;

	auto immutable = std::make_shared<const FrameCommitCohort>(std::move(cohort));
	RuntimeMutexGuard lock(*this);
	if (closeRequested) return;
	const bool replaced = publication != nullptr;
	if (replaced) ++replacedPublications;
	publication.swap(immutable);
	runtimeTelemetry.RecordMailboxAccepted(EFrameTelemetryMailbox::Publication, 1, 1, replaced);
	for (const auto& item : publication->Publications()) {
		runtimeTelemetry.RecordPublication(item.ticket.surfaceId, item.ticket.requestId,
			FrameRuntimeTelemetry::NowMicroseconds());
	}
}

void FrameCoordinatorRuntime::Shared::RunOwner(FramePresentationOwner& presentationOwner, std::vector<Command>& batch)
{
	// A failed native domain can still serve GDI-authoritative surfaces.
	(void)presentationOwner.Initialize();
	{
		RuntimeMutexGuard lock(*this);
		presentationState = presentationOwner.State();
		presentationDeviceEpoch = presentationOwner.DeviceEpoch();
		presentationTelemetry = presentationOwner.Telemetry();
		presentationDeviceTelemetry.emplace(presentationOwner.DeviceTelemetry());
		if (state == RuntimeState::Created) state = RuntimeState::Running;
		wake.notify_all();
	}

	for (;;) {
		bool shouldTick = false;
		{
			std::unique_lock lock(mutex);
			wake.wait(lock, [this] { return closeRequested || !commands.empty() || tickPending; });
			if (closeRequested) return;
			batch.swap(commands);
			shouldTick = std::exchange(tickPending, false);
		}

		std::uint64_t commitLayoutEpoch = 0;
		for (const auto& command : batch) {
			{
				RuntimeMutexGuard lock(*this);
				if (closeRequested) return;
			}
			FrameUiHandlerTimingScope handlerTiming(runtimeTelemetry);
			ApplyCommand(presentationOwner, command, shouldTick, commitLayoutEpoch);
		}
		if (shouldTick) {
			ProcessTick(commitLayoutEpoch);
			RuntimeMutexGuard lock(*this);
			++processedTickCount;
		}
		// Reuse queue capacity across wakes. Release the current payloads
		// before waiting, including deleters that submit more commands.
		batch.clear();
	}
}

void FrameCoordinatorRuntime::Shared::OwnerMain() noexcept
{
	{
		RuntimeMutexGuard lock(*this);
		ownerThreadId = std::this_thread::get_id();
	}
	std::unique_ptr<FramePresentationOwner> presentationOwner;
	std::vector<Command> batch;
	const bool completed = platform::foundation::CallbackBoundary::Try([&] {
		presentationOwner = std::make_unique<FramePresentationOwner>(options.presentationOwner);
		RunOwner(*presentationOwner, batch);
	});
	if (!completed) (void)RequestClose(true);
	// On an exception, fence admission before pending frame deleters can reenter.
	batch.clear();

	// Every exit, including initialization and publication failures, comes
	// through this owner-thread finalizer exactly once before Wait can return.
	if (presentationOwner) {
		CloseRegisteredSurfaces(*presentationOwner);
		const auto result = presentationOwner->Close();
		if (!result.Accepted() && result.status != EFramePresentationOwnerStatus::Closed) shutdownFailed = true;
	}

	RuntimeMutexGuard lock(*this);
	ownerThreadId = {};
	if (presentationOwner) {
		presentationState = presentationOwner->State();
		presentationDeviceEpoch = presentationOwner->DeviceEpoch();
		presentationTelemetry = presentationOwner->Telemetry();
		presentationDeviceTelemetry.emplace(presentationOwner->DeviceTelemetry());
	} else {
		presentationState = EFramePresentationOwnerState::Failed;
	}
	state = shutdownFailed ? RuntimeState::Failed : RuntimeState::Stopped;
	wake.notify_all();
}

} // namespace workbench::rendering
