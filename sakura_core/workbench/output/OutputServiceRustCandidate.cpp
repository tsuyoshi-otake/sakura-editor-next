/*!
 * @file
 * @brief Observational accepted-commit adapter for the Rust Output shadow.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "OutputServiceRustCandidate.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/output/OutputServiceRustSnapshotCodec.h"

#include <algorithm>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace workbench::output {
namespace {

using platform::foundation::CallbackBoundary;

[[nodiscard]] bool SnapshotsEqualExceptAdvisoryDrop(
	const OutputServiceSnapshot& expected,
	const OutputServiceSnapshot& actual) noexcept
{
	if (expected.Revision() != actual.Revision()
		|| expected.Stopped() != actual.Stopped()
		|| expected.ActiveChannelId() != actual.ActiveChannelId()
		|| expected.Channels().size() != actual.Channels().size()) {
		return false;
	}
	for (std::size_t index = 0; index < expected.Channels().size(); ++index) {
		const auto& left = expected.Channels()[index];
		const auto& right = actual.Channels()[index];
		if (left.channelId != right.channelId
			|| left.label != right.label
			|| left.owner != right.owner
			|| left.kind != right.kind
			|| left.metadata != right.metadata
			|| left.visible != right.visible
			|| left.lastShowPreservedFocus != right.lastShowPreservedFocus
			|| left.droppedCharacterCount != right.droppedCharacterCount
			|| left.text != right.text
			|| left.logEntries != right.logEntries
			|| left.projectedText != right.projectedText) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] SakuraOutputShadowSpanV1 Span(const std::string_view value) noexcept
{
	SakuraOutputShadowSpanV1 span{};
	span.struct_size = sizeof(span);
	span.abi_version = SAKURA_OUTPUT_SHADOW_ABI_VERSION_V1;
	span.data = reinterpret_cast<const std::uint8_t*>(value.data());
	span.length = static_cast<std::uint64_t>(value.size());
	return span;
}

// The ABI borrows the caller's strings and this request's converted log
// array only for Apply. Never copy a descriptor separately from its backing
// entries, or expose a writable pointer/count pair to the caller.
class PendingRequest final {
public:
	PendingRequest() = default;
	PendingRequest(const PendingRequest&) = delete;
	PendingRequest& operator=(const PendingRequest&) = delete;

	[[nodiscard]] const SakuraOutputShadowRequestV1& Raw() const noexcept { return m_raw; }
	void FillCreate(const OutputCreateChannelRequest& request);
	void FillText(std::uint32_t operationKind, const OutputTextMutationRequest& request);
	void FillLog(const OutputLogMutationRequest& request);
	void FillChannel(std::uint32_t operationKind, const OutputChannelMutationRequest& request);
	void FillShow(const OutputShowChannelRequest& request);
	void FillDisposeOwner(const OutputDisposeOwnerRequest& request);

private:
	void FillCommon(std::uint32_t operationKind, const OutputOperation& operation,
		const OutputOwner& owner, std::string_view channelId);
	SakuraOutputShadowRequestV1 m_raw{};
	std::vector<SakuraOutputShadowLogEntryV1> m_logEntries;
};

void PendingRequest::FillCommon(const std::uint32_t operationKind,
	const OutputOperation& operation,
	const OutputOwner& owner,
	const std::string_view channelId)
{
	m_raw = {};
	m_raw.struct_size = sizeof(m_raw);
	m_raw.abi_version = SAKURA_OUTPUT_SHADOW_ABI_VERSION_V1;
	m_raw.operation_kind = operationKind;
	// Rust validates every span descriptor, including fields that are not used
	// by a particular operation.  Start all seven request spans as valid empty
	// descriptors, then replace the fields used below.
	const auto emptySpan = Span(std::string_view{});
	m_raw.operation_id = emptySpan;
	m_raw.owner_id = emptySpan;
	m_raw.channel_id = emptySpan;
	m_raw.label = emptySpan;
	m_raw.metadata_language_id = emptySpan;
	m_raw.metadata_source = emptySpan;
	m_raw.payload = emptySpan;
	m_raw.operation_id = Span(operation.operationId);
	m_raw.owner_id = Span(owner.Id());
	m_raw.owner_generation = owner.Generation();
	m_raw.channel_id = Span(channelId);
	if (operation.expectedRevision) {
		m_raw.flags |= SAKURA_OUTPUT_SHADOW_REQUEST_HAS_EXPECTED_REVISION;
		m_raw.expected_revision = *operation.expectedRevision;
	}
}

void PendingRequest::FillCreate(const OutputCreateChannelRequest& request)
{
	FillCommon(SAKURA_OUTPUT_SHADOW_OP_CREATE_CHANNEL, request.operation,
		request.owner, request.channelId);
	m_raw.channel_kind = static_cast<std::uint32_t>(request.kind);
	m_raw.label = Span(request.label);
	if (request.metadata.languageId) {
		m_raw.flags |= SAKURA_OUTPUT_SHADOW_REQUEST_LANGUAGE_PRESENT;
		m_raw.metadata_language_id = Span(*request.metadata.languageId);
	}
	if (request.metadata.source) {
		m_raw.flags |= SAKURA_OUTPUT_SHADOW_REQUEST_SOURCE_PRESENT;
		m_raw.metadata_source = Span(*request.metadata.source);
	}
}

void PendingRequest::FillText(const std::uint32_t operationKind,
	const OutputTextMutationRequest& request)
{
	FillCommon(operationKind, request.operation, request.owner, request.channelId);
	m_raw.payload = Span(request.text);
}

void PendingRequest::FillLog(const OutputLogMutationRequest& request)
{
	FillCommon(SAKURA_OUTPUT_SHADOW_OP_APPEND_LOG, request.operation,
		request.owner, request.channelId);
	m_logEntries.reserve(request.entries.size());
	for (const auto& entry : request.entries) {
		SakuraOutputShadowLogEntryV1 raw{};
		raw.struct_size = sizeof(raw);
		raw.abi_version = SAKURA_OUTPUT_SHADOW_ABI_VERSION_V1;
		raw.level = static_cast<std::uint32_t>(entry.level);
		raw.message = Span(entry.message);
		raw.source = Span(std::string_view{});
		if (entry.source) {
			raw.flags = SAKURA_OUTPUT_SHADOW_LOG_SOURCE_PRESENT;
			raw.source = Span(*entry.source);
		}
		m_logEntries.push_back(raw);
	}
	m_raw.log_entries = m_logEntries.empty() ? nullptr : m_logEntries.data();
	m_raw.log_entry_count = static_cast<std::uint64_t>(m_logEntries.size());
}

void PendingRequest::FillChannel(const std::uint32_t operationKind,
	const OutputChannelMutationRequest& request)
{
	FillCommon(operationKind, request.operation, request.owner, request.channelId);
}

void PendingRequest::FillShow(const OutputShowChannelRequest& request)
{
	FillCommon(SAKURA_OUTPUT_SHADOW_OP_SHOW, request.operation,
		request.owner, request.channelId);
	if (request.preserveFocus) m_raw.flags |= SAKURA_OUTPUT_SHADOW_REQUEST_PRESERVE_FOCUS;
}

void PendingRequest::FillDisposeOwner(const OutputDisposeOwnerRequest& request)
{
	FillCommon(SAKURA_OUTPUT_SHADOW_OP_DISPOSE_OWNER, request.operation,
		request.owner, {});
}

[[nodiscard]] bool BuildPendingRequest(
	const OutputAcceptedCommit& commit,
	PendingRequest& pending)
{
	switch (commit.kind) {
	case EOutputAcceptedCommitKind::CreateChannel:
		if (!std::holds_alternative<OutputCreateChannelRequest>(commit.data)) return false;
		pending.FillCreate(std::get<OutputCreateChannelRequest>(commit.data));
		return true;
	case EOutputAcceptedCommitKind::AppendOutput:
		if (!std::holds_alternative<OutputTextMutationRequest>(commit.data)) return false;
		pending.FillText(SAKURA_OUTPUT_SHADOW_OP_APPEND_OUTPUT,
			std::get<OutputTextMutationRequest>(commit.data));
		return true;
	case EOutputAcceptedCommitKind::ReplaceOutput:
		if (!std::holds_alternative<OutputTextMutationRequest>(commit.data)) return false;
		pending.FillText(SAKURA_OUTPUT_SHADOW_OP_REPLACE_OUTPUT,
			std::get<OutputTextMutationRequest>(commit.data));
		return true;
	case EOutputAcceptedCommitKind::AppendLog:
		if (!std::holds_alternative<OutputLogMutationRequest>(commit.data)) return false;
		pending.FillLog(std::get<OutputLogMutationRequest>(commit.data));
		return true;
	case EOutputAcceptedCommitKind::Clear:
		if (!std::holds_alternative<OutputChannelMutationRequest>(commit.data)) return false;
		pending.FillChannel(SAKURA_OUTPUT_SHADOW_OP_CLEAR,
			std::get<OutputChannelMutationRequest>(commit.data));
		return true;
	case EOutputAcceptedCommitKind::Show:
		if (!std::holds_alternative<OutputShowChannelRequest>(commit.data)) return false;
		pending.FillShow(std::get<OutputShowChannelRequest>(commit.data));
		return true;
	case EOutputAcceptedCommitKind::Hide:
		if (!std::holds_alternative<OutputChannelMutationRequest>(commit.data)) return false;
		pending.FillChannel(SAKURA_OUTPUT_SHADOW_OP_HIDE,
			std::get<OutputChannelMutationRequest>(commit.data));
		return true;
	case EOutputAcceptedCommitKind::Dispose:
		if (!std::holds_alternative<OutputChannelMutationRequest>(commit.data)) return false;
		pending.FillChannel(SAKURA_OUTPUT_SHADOW_OP_DISPOSE,
			std::get<OutputChannelMutationRequest>(commit.data));
		return true;
	case EOutputAcceptedCommitKind::DisposeOwner:
		if (!std::holds_alternative<OutputDisposeOwnerRequest>(commit.data)) return false;
		pending.FillDisposeOwner(std::get<OutputDisposeOwnerRequest>(commit.data));
		return true;
	}
	return false;
}

[[nodiscard]] bool IsValidApplyResult(const SakuraOutputShadowApplyResultV1& result) noexcept
{
	return result.struct_size == sizeof(result)
		&& result.abi_version == SAKURA_OUTPUT_SHADOW_ABI_VERSION_V1
		&& result.status <= static_cast<std::uint32_t>(SakuraOutputShadowOperationStatus::Stopped)
		&& result.reason <= static_cast<std::uint32_t>(SakuraOutputShadowReason::ExpectedRevisionMismatch)
		&& result.callback_drain_deferred <= 1
		&& std::all_of(std::begin(result.reserved), std::end(result.reserved),
			[](const std::uint8_t value) { return value == 0; });
}

[[nodiscard]] bool IsValidSnapshotInfo(const SakuraOutputShadowSnapshotInfoV1& info) noexcept
{
	return info.struct_size == sizeof(info)
		&& info.abi_version == SAKURA_OUTPUT_SHADOW_ABI_VERSION_V1
		&& info.stopped <= 1
		&& info.active_channel_present <= 1
		&& std::all_of(std::begin(info.reserved0), std::end(info.reserved0),
			[](const std::uint8_t value) { return value == 0; })
		&& std::all_of(std::begin(info.reserved), std::end(info.reserved),
			[](const std::uint64_t value) { return value == 0; });
}

void SaturatingIncrement(std::uint64_t& value) noexcept
{
	if (value != std::numeric_limits<std::uint64_t>::max()) ++value;
}

} // namespace

struct OutputServiceRustCandidate::Control final {
	explicit Control(OutputService& authority) noexcept : service(&authority) {}
	~Control() noexcept;

	[[nodiscard]] std::unique_lock<std::mutex> Lock() noexcept
	{
		return CallbackBoundary::Invoke([this] { return std::unique_lock(m_mutex); },
			[]() noexcept { return std::unique_lock<std::mutex>{}; });
	}

	// Zero is the only detached state. A terminal fault and normal teardown
	// can never both release the same registration.
	[[nodiscard]] OutputAcceptedCommitSubscriptionId TakeFeed() noexcept
	{
		return std::exchange(m_subscriptionId, 0);
	}
	void Attach(OutputAcceptedCommitSubscriptionId id) noexcept { m_subscriptionId = id; }

	// Take the authority and its registration together under Lock(). The
	// provider must be called only after BeginShutdown releases that lock.
	class DetachedFeed final {
	public:
		DetachedFeed(OutputService* provider, OutputAcceptedCommitSubscriptionId registration) noexcept
			: authority(provider), subscriptionId(registration) {}

		void Unsubscribe() const noexcept {
			if (authority && subscriptionId != 0) authority->UnsubscribeAcceptedCommits(subscriptionId);
		}
	private:
		OutputService* const authority;
		const OutputAcceptedCommitSubscriptionId subscriptionId;
	};
	[[nodiscard]] std::optional<DetachedFeed> BeginShutdown() noexcept
	{
		const auto lock = Lock();
		if (!lock || shuttingDown) return std::nullopt;
		shuttingDown = true;
		return DetachedFeed{ std::exchange(service, nullptr), TakeFeed() };
	}

	OutputService* service{};
	OutputServiceRustCandidateDiagnostics diagnostics{};
	std::uint64_t token{};
	bool shuttingDown{};

private:
	std::mutex m_mutex;
	OutputAcceptedCommitSubscriptionId m_subscriptionId{};
};

#if defined(SAKURA_UTF16_RUST_CANDIDATE)
namespace {

void InitializeAbiHeader(SakuraOutputShadowApplyResultV1& result) noexcept
{
	result = {};
	result.struct_size = sizeof(result);
	result.abi_version = SAKURA_OUTPUT_SHADOW_ABI_VERSION_V1;
}

void InitializeAbiHeader(SakuraOutputShadowSnapshotInfoV1& info) noexcept
{
	info = {};
	info.struct_size = sizeof(info);
	info.abi_version = SAKURA_OUTPUT_SHADOW_ABI_VERSION_V1;
}

void InitializeAbiHeader(SakuraOutputShadowSnapshotBufferV1& buffer) noexcept
{
	buffer = {};
	buffer.struct_size = sizeof(buffer);
	buffer.abi_version = SAKURA_OUTPUT_SHADOW_ABI_VERSION_V1;
}

template <typename Control>
void UnsubscribeFeedLocked(Control& control) noexcept
{
	const auto id = control.TakeFeed();
	if (control.service && id != 0) control.service->UnsubscribeAcceptedCommits(id);
}

template <typename Control>
bool StopRustLocked(Control& control) noexcept
{
	if (control.token == 0) return true;
	SakuraOutputShadowApplyResultV1 raw{};
	InitializeAbiHeader(raw);
	const auto status = sakura_output_shadow_stop_v1(control.token, &raw);
	control.diagnostics.lastFfiStatus = status;
	if (status != SakuraOutputShadowStatus::Ok || !IsValidApplyResult(raw)) return false;
	control.diagnostics.lastOperationStatus =
		static_cast<SakuraOutputShadowOperationStatus>(raw.status);
	control.diagnostics.lastOperationReason =
		static_cast<SakuraOutputShadowReason>(raw.reason);
	control.diagnostics.lastOperationRevision = raw.revision;
	return raw.status == static_cast<std::uint32_t>(SakuraOutputShadowOperationStatus::Succeeded)
		&& raw.reason == static_cast<std::uint32_t>(SakuraOutputShadowReason::None);
}

template <typename Control>
bool DestroyRustLocked(Control& control) noexcept
{
	if (control.token == 0) return true;
	const auto status = sakura_output_shadow_destroy_v1(&control.token);
	control.diagnostics.lastFfiStatus = status;
	return status == SakuraOutputShadowStatus::Ok && control.token == 0;
}

template <typename Control>
bool StopAndDestroyRustLocked(Control& control) noexcept
{
	const auto priorStatus = control.diagnostics.lastFfiStatus;
	// A Stopped feed event already owns the Rust stop. Keep the token for
	// final snapshot comparison, then destroy it without another stop.
	const bool stopOk = control.diagnostics.state == EOutputServiceRustCandidateState::Stopped
		|| StopRustLocked(control);
	const auto stopStatus = control.diagnostics.lastFfiStatus;
	const bool destroyOk = DestroyRustLocked(control);
	// DestroyRustLocked records its own status. Preserve the first failure
	// across cleanup even when later operations also fail.
	if (priorStatus != SakuraOutputShadowStatus::Ok) control.diagnostics.lastFfiStatus = priorStatus;
	else if (!stopOk) control.diagnostics.lastFfiStatus = stopStatus;
	return stopOk && destroyOk;
}

template <typename Control>
void TerminalFaultLocked(
	Control& control,
	const EOutputServiceRustCandidateFault fault) noexcept
{
	const auto priorFfiStatus = control.diagnostics.lastFfiStatus;
	const auto priorOperationStatus = control.diagnostics.lastOperationStatus;
	const auto priorOperationReason = control.diagnostics.lastOperationReason;
	const auto priorOperationRevision = control.diagnostics.lastOperationRevision;
	UnsubscribeFeedLocked(control);
	const bool shutdownOk = StopAndDestroyRustLocked(control);
	// Stop/destroy is cleanup, not a new observed commit.  Preserve the
	// operation and (when it was already a failure) FFI diagnostics that caused
	// this terminal transition; otherwise a successful cleanup would hide the
	// original mismatch/fault.
	control.diagnostics.lastOperationStatus = priorOperationStatus;
	control.diagnostics.lastOperationReason = priorOperationReason;
	control.diagnostics.lastOperationRevision = priorOperationRevision;
	if (priorFfiStatus != SakuraOutputShadowStatus::Ok) {
		control.diagnostics.lastFfiStatus = priorFfiStatus;
	}
	control.diagnostics.state = EOutputServiceRustCandidateState::Faulted;
	control.diagnostics.fault = shutdownOk
		? fault : EOutputServiceRustCandidateFault::FfiFailure;
}

template <typename Control>
bool ReadRustSnapshotLocked(
	Control& control,
	OutputServiceSnapshot& snapshot)
{
	SakuraOutputShadowSnapshotInfoV1 info{};
	InitializeAbiHeader(info);
	const auto measured = sakura_output_shadow_snapshot_measure_v1(control.token, &info);
	control.diagnostics.lastFfiStatus = measured;
	if (measured != SakuraOutputShadowStatus::Ok || !IsValidSnapshotInfo(info)) {
		if (measured == SakuraOutputShadowStatus::Ok) {
			control.diagnostics.lastFfiStatus = SakuraOutputShadowStatus::InternalError;
		}
		return false;
	}
	if (info.encoded_size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
		control.diagnostics.lastFfiStatus = SakuraOutputShadowStatus::InternalError;
		return false;
	}
	std::vector<std::uint8_t> bytes(static_cast<std::size_t>(info.encoded_size));
	SakuraOutputShadowSnapshotBufferV1 buffer{};
	InitializeAbiHeader(buffer);
	buffer.data = bytes.empty() ? nullptr : bytes.data();
	buffer.capacity = static_cast<std::uint64_t>(bytes.size());
	const auto written = sakura_output_shadow_snapshot_write_v1(control.token, &buffer);
	control.diagnostics.lastFfiStatus = written;
	if (written != SakuraOutputShadowStatus::Ok
		|| buffer.struct_size != sizeof(buffer)
		|| buffer.abi_version != SAKURA_OUTPUT_SHADOW_ABI_VERSION_V1
		|| buffer.length != info.encoded_size
		|| !std::all_of(std::begin(buffer.reserved), std::end(buffer.reserved),
			[](const std::uint64_t value) { return value == 0; })) {
		if (written == SakuraOutputShadowStatus::Ok) {
			control.diagnostics.lastFfiStatus = SakuraOutputShadowStatus::InternalError;
		}
		return false;
	}
	auto parsed = DecodeOutputServiceRustSnapshotV1(bytes);
	if (!parsed
		|| parsed->Revision() != info.revision
		|| parsed->Stopped() != (info.stopped != 0)
		|| parsed->DroppedNotificationCount() != info.dropped_notification_count
		|| parsed->Channels().size() != info.channel_count
		|| parsed->ActiveChannelId().has_value() != (info.active_channel_present != 0)) {
		return false;
	}
	snapshot = std::move(*parsed);
	return true;
}

template <typename Control>
bool CheckFreshRustLocked(Control& control) noexcept
{
	SakuraOutputShadowSnapshotInfoV1 info{};
	InitializeAbiHeader(info);
	const auto status = sakura_output_shadow_snapshot_measure_v1(control.token, &info);
	control.diagnostics.lastFfiStatus = status;
	if (status != SakuraOutputShadowStatus::Ok || !IsValidSnapshotInfo(info)) {
		if (status == SakuraOutputShadowStatus::Ok) {
			control.diagnostics.lastFfiStatus = SakuraOutputShadowStatus::InternalError;
		}
		return false;
	}
	return info.revision == 1
		&& info.stopped == 0
		&& info.active_channel_present == 0
		&& info.channel_count == 0;
}

template <typename Control>
void HandleEventLocked(
	Control& control,
	const OutputAcceptedCommitEvent& event)
{
	if (control.shuttingDown
		|| control.diagnostics.state != EOutputServiceRustCandidateState::Live
		|| control.token == 0) {
		return;
	}

	if (event.state == EOutputAcceptedCommitFeedState::Gap) {
		control.diagnostics.lastCursor = event.cursor.sequence;
		TerminalFaultLocked(control, EOutputServiceRustCandidateFault::Gap);
		return;
	}
	if (event.state == EOutputAcceptedCommitFeedState::Stopped) {
		if (event.cursor.sequence != control.diagnostics.lastCursor) {
			control.diagnostics.lastCursor = event.cursor.sequence;
			TerminalFaultLocked(control, EOutputServiceRustCandidateFault::CursorMismatch);
			return;
		}
		UnsubscribeFeedLocked(control);
		if (!StopRustLocked(control)) {
			const auto failedStatus = control.diagnostics.lastFfiStatus;
			const bool destroyed = DestroyRustLocked(control);
			if (!destroyed) control.diagnostics.lastFfiStatus = failedStatus;
			control.diagnostics.state = EOutputServiceRustCandidateState::Faulted;
			control.diagnostics.fault = EOutputServiceRustCandidateFault::FfiFailure;
			return;
		}
		// Keep the stopped token until explicit teardown so a final snapshot can
		// still be compared after OutputService::Stop() has fenced callbacks.
		control.diagnostics.state = EOutputServiceRustCandidateState::Stopped;
		control.diagnostics.fault = EOutputServiceRustCandidateFault::None;
		return;
	}
	if (event.state != EOutputAcceptedCommitFeedState::Live || !event.commit) {
		TerminalFaultLocked(control, EOutputServiceRustCandidateFault::CallbackException);
		return;
	}

	const auto& commit = *event.commit;
	if (event.cursor != OutputAcceptedCommitCursor{ commit.sequence }
		|| !event.cursor.ImmediatelyFollows({ control.diagnostics.lastCursor })) {
		control.diagnostics.lastCursor = event.cursor.sequence;
		TerminalFaultLocked(control, EOutputServiceRustCandidateFault::CursorMismatch);
		return;
	}
	if (commit.result.status != EOutputOperationStatus::Succeeded
		|| commit.result.reason != EOutputOperationReason::None
		|| commit.postCommitRevision != commit.result.revision) {
		TerminalFaultLocked(control, EOutputServiceRustCandidateFault::ResultMismatch);
		return;
	}

	PendingRequest pending;
	if (!BuildPendingRequest(commit, pending)) {
		TerminalFaultLocked(control, EOutputServiceRustCandidateFault::ResultMismatch);
		return;
	}
	SakuraOutputShadowApplyResultV1 raw{};
	InitializeAbiHeader(raw);
	const auto status = sakura_output_shadow_apply_v1(control.token, &pending.Raw(), &raw);
	control.diagnostics.lastFfiStatus = status;
	if (status != SakuraOutputShadowStatus::Ok || !IsValidApplyResult(raw)) {
		TerminalFaultLocked(control, EOutputServiceRustCandidateFault::FfiFailure);
		return;
	}
	control.diagnostics.lastOperationStatus =
		static_cast<SakuraOutputShadowOperationStatus>(raw.status);
	control.diagnostics.lastOperationReason =
		static_cast<SakuraOutputShadowReason>(raw.reason);
	control.diagnostics.lastOperationRevision = raw.revision;
	if (raw.status != static_cast<std::uint32_t>(SakuraOutputShadowOperationStatus::Succeeded)
		|| raw.reason != static_cast<std::uint32_t>(SakuraOutputShadowReason::None)
		|| raw.revision != commit.postCommitRevision
		|| raw.callback_drain_deferred != static_cast<std::uint8_t>(commit.result.callbackDrainDeferred)) {
		TerminalFaultLocked(control, EOutputServiceRustCandidateFault::ResultMismatch);
		return;
	}
	control.diagnostics.lastCursor = commit.sequence;
	SaturatingIncrement(control.diagnostics.appliedCommitCount);
}

template <typename ControlPtr>
void HandleEvent(
	const ControlPtr& control,
	const OutputAcceptedCommitEvent& event) noexcept
{
	const auto lock = control->Lock();
	if (!lock) return; // No cursor advance. A later delivery detects the gap.
	// Fault the same live cursor before another event can enter. The callback
	// cannot transfer a failed replay or its exception to C++ authority.
	if (!CallbackBoundary::Try([&] { HandleEventLocked(*control, event); })
		&& !control->shuttingDown && control->diagnostics.state == EOutputServiceRustCandidateState::Live) {
		TerminalFaultLocked(*control, EOutputServiceRustCandidateFault::CallbackException);
	}
}

} // namespace
#endif

OutputServiceRustCandidate::Control::~Control() noexcept
{
#if defined(SAKURA_UTF16_RUST_CANDIDATE)
	// Last-resort ownership after failed destruction. The last shared
	// reference is gone, so no callback can still be using the token.
	if (token != 0) (void)StopAndDestroyRustLocked(*this);
#endif
}

OutputServiceRustCandidate::OutputServiceRustCandidate(
	OutputService& service,
	const OutputServiceLimits& limits) noexcept
{
#if defined(SAKURA_UTF16_RUST_CANDIDATE)
	// This value requires no allocation and is also used if the control
	// block or its synchronization primitive could not be acquired.
	m_fallbackDiagnostics.availability = EOutputServiceRustCandidateAvailability::Available;
	m_fallbackDiagnostics.state = EOutputServiceRustCandidateState::Faulted;
	m_fallbackDiagnostics.fault = EOutputServiceRustCandidateFault::CallbackException;
	if (!CallbackBoundary::Try([&] { m_control = std::make_shared<Control>(service); })) return;
	const auto control = m_control;
	const auto lock = control->Lock();
	if (!lock) {
		m_control.reset();
		return;
	}
	if (!CallbackBoundary::Try([&] {
		control->diagnostics.availability =
			EOutputServiceRustCandidateAvailability::Available;
		control->diagnostics.state = EOutputServiceRustCandidateState::Attaching;
		control->diagnostics.fault = EOutputServiceRustCandidateFault::None;

		SakuraOutputShadowLimitsV1 rawLimits{};
		rawLimits.struct_size = sizeof(rawLimits);
		rawLimits.abi_version = SAKURA_OUTPUT_SHADOW_ABI_VERSION_V1;
		rawLimits.maximum_owners = static_cast<std::uint64_t>(limits.maximumOwners);
		rawLimits.maximum_channels = static_cast<std::uint64_t>(limits.maximumChannels);
		rawLimits.maximum_text_bytes_per_channel = static_cast<std::uint64_t>(limits.maximumTextBytesPerChannel);
		rawLimits.maximum_payload_bytes = static_cast<std::uint64_t>(limits.maximumPayloadBytes);
		rawLimits.maximum_log_entries_per_channel = static_cast<std::uint64_t>(limits.maximumLogEntriesPerChannel);
		rawLimits.maximum_remembered_operations = static_cast<std::uint64_t>(limits.maximumRememberedOperations);
		const auto createStatus = sakura_output_shadow_create_v1(&rawLimits, &control->token);
		control->diagnostics.lastFfiStatus = createStatus;
		if (createStatus != SakuraOutputShadowStatus::Ok || control->token == 0) {
			if (createStatus == SakuraOutputShadowStatus::Ok) {
				control->diagnostics.lastFfiStatus = SakuraOutputShadowStatus::InternalError;
			}
			TerminalFaultLocked(*control, EOutputServiceRustCandidateFault::FfiFailure);
			return;
		}
		if (!CheckFreshRustLocked(*control)) {
			TerminalFaultLocked(*control, EOutputServiceRustCandidateFault::BootstrapMismatch);
			return;
		}

		// The mutex remains held while SubscribeAcceptedCommits performs its
		// atomic snapshot/cursor/subscription operation.  A racing callback can
		// therefore wait until the Attaching state has become Live.
		const auto bootstrap = service.SubscribeAcceptedCommits(
			[control](const OutputAcceptedCommitEvent& event) noexcept {
				HandleEvent(control, event);
			});
		if (bootstrap && bootstrap->subscriptionId != 0) {
			// Record ownership before validating freshness.  A successful
			// subscription with an unsupported/non-fresh bootstrap must still be
			// detached so it cannot retain the feed journal after this fault.
			control->Attach(bootstrap->subscriptionId);
		}
		if (!bootstrap) {
			TerminalFaultLocked(*control, EOutputServiceRustCandidateFault::SubscribeFailed);
			return;
		}
		if (bootstrap->state != EOutputAcceptedCommitFeedState::Live
			|| bootstrap->subscriptionId == 0
			|| bootstrap->cursor.sequence != 0
			|| bootstrap->Snapshot().Revision() != 1
			|| bootstrap->Snapshot().Stopped()
			|| bootstrap->Snapshot().ActiveChannelId()
			|| !bootstrap->Snapshot().Channels().empty()) {
			TerminalFaultLocked(*control, EOutputServiceRustCandidateFault::BootstrapMismatch);
			return;
		}
		control->diagnostics.lastCursor = bootstrap->cursor.sequence;
		control->diagnostics.state = EOutputServiceRustCandidateState::Live;
		control->diagnostics.fault = EOutputServiceRustCandidateFault::None;
	})) {
		TerminalFaultLocked(*control, EOutputServiceRustCandidateFault::CallbackException);
	}
#else
	(void)service;
	(void)limits;
#endif
}

OutputServiceRustCandidate::~OutputServiceRustCandidate() noexcept
{
	ShutdownAfterOutputServiceStop();
}

bool OutputServiceRustCandidate::IsAvailable() const noexcept
{
	return Diagnostics().availability == EOutputServiceRustCandidateAvailability::Available;
}

OutputServiceRustCandidateDiagnostics OutputServiceRustCandidate::Diagnostics() const noexcept
{
	const auto control = m_control;
	if (!control) return m_fallbackDiagnostics;
	const auto lock = control->Lock();
	return lock ? control->diagnostics : m_fallbackDiagnostics;
}

bool OutputServiceRustCandidate::VerifySnapshot() noexcept
{
#if defined(SAKURA_UTF16_RUST_CANDIDATE)
	const auto control = m_control;
	if (!control) return false;
	const auto lock = control->Lock();
	if (!lock || control->shuttingDown || control->token == 0 || !control->service
		|| (control->diagnostics.state != EOutputServiceRustCandidateState::Live
			&& control->diagnostics.state != EOutputServiceRustCandidateState::Stopped)) {
		return false;
	}
	return CallbackBoundary::Invoke([&] {
		const auto authority = control->service->Snapshot();
		OutputServiceSnapshot shadow;
		if (!ReadRustSnapshotLocked(*control, shadow)) {
			const auto fault = control->diagnostics.lastFfiStatus == SakuraOutputShadowStatus::Ok
				? EOutputServiceRustCandidateFault::SnapshotMismatch
				: EOutputServiceRustCandidateFault::FfiFailure;
			TerminalFaultLocked(*control, fault);
			return false;
		}
		if (!SnapshotsEqualExceptAdvisoryDrop(authority, shadow)) {
			TerminalFaultLocked(*control, EOutputServiceRustCandidateFault::SnapshotMismatch);
			return false;
		}
		return true;
	}, [&]() noexcept {
		TerminalFaultLocked(*control, EOutputServiceRustCandidateFault::CallbackException);
		return false;
	});
#else
	return false;
#endif
}

void OutputServiceRustCandidate::ShutdownAfterOutputServiceStop() noexcept
{
	const auto control = m_control;
	if (!control) return;
	const auto feed = control->BeginShutdown();
	if (!feed) return;
	// Unsubscribe is non-draining. The callback state stays alive through
	// its shared reference, and the second lock fences any copied callback.
	feed->Unsubscribe();
	const auto lock = control->Lock();
	if (!lock) return; // The control block still owns any outstanding token.
#if defined(SAKURA_UTF16_RUST_CANDIDATE)
	if (!StopAndDestroyRustLocked(*control)
		&& control->diagnostics.fault == EOutputServiceRustCandidateFault::None) {
		control->diagnostics.fault = EOutputServiceRustCandidateFault::DestroyFailure;
		control->diagnostics.state = EOutputServiceRustCandidateState::Faulted;
	}
#endif
	if (control->diagnostics.state != EOutputServiceRustCandidateState::Faulted
		&& control->diagnostics.availability == EOutputServiceRustCandidateAvailability::Available) {
		control->diagnostics.state = EOutputServiceRustCandidateState::Stopped;
	}
}

} // namespace workbench::output
