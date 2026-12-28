/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "workbench/output/OutputServiceRustProvider.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/output/OutputServiceNotificationDispatcher.h"
#include "workbench/output/OutputServiceRustSnapshotCodec.h"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace workbench::output {
namespace {

using platform::foundation::CallbackBoundary;

// The provider archive and its fixed-width descriptors are an x64-only ABI.
// Keep this assertion close to the conversions so an accidental Win32 build
// fails with an explicit contract error instead of relying on layout fallout.
static_assert(sizeof(void*) == sizeof(std::uint64_t),
	"Sakura Output provider ABI V1 requires 64-bit pointers");

// These assertions are deliberately exhaustive.  The provider ABI carries
// operation/channel/log discriminants as uint32_t values, while the C++ model
// uses smaller scoped enums.  Any insertion, reordering, or ABI renumbering
// must therefore fail at this boundary rather than silently changing model
// semantics.
static_assert(static_cast<std::uint32_t>(EOutputChannelKind::Output)
	== SAKURA_OUTPUT_PROVIDER_CHANNEL_OUTPUT);
static_assert(static_cast<std::uint32_t>(EOutputChannelKind::Log)
	== SAKURA_OUTPUT_PROVIDER_CHANNEL_LOG);

static_assert(static_cast<std::uint32_t>(EOutputLogLevel::Trace) == 0);
static_assert(static_cast<std::uint32_t>(EOutputLogLevel::Debug) == 1);
static_assert(static_cast<std::uint32_t>(EOutputLogLevel::Info) == 2);
static_assert(static_cast<std::uint32_t>(EOutputLogLevel::Warning) == 3);
static_assert(static_cast<std::uint32_t>(EOutputLogLevel::Error) == 4);

static_assert(static_cast<std::uint32_t>(EOutputOperationStatus::Succeeded)
	== static_cast<std::uint32_t>(SakuraOutputProviderOperationStatus::Succeeded));
static_assert(static_cast<std::uint32_t>(EOutputOperationStatus::Replayed)
	== static_cast<std::uint32_t>(SakuraOutputProviderOperationStatus::Replayed));
static_assert(static_cast<std::uint32_t>(EOutputOperationStatus::NotApplicable)
	== static_cast<std::uint32_t>(SakuraOutputProviderOperationStatus::NotApplicable));
static_assert(static_cast<std::uint32_t>(EOutputOperationStatus::Rejected)
	== static_cast<std::uint32_t>(SakuraOutputProviderOperationStatus::Rejected));
static_assert(static_cast<std::uint32_t>(EOutputOperationStatus::Conflict)
	== static_cast<std::uint32_t>(SakuraOutputProviderOperationStatus::Conflict));
static_assert(static_cast<std::uint32_t>(EOutputOperationStatus::StaleRevision)
	== static_cast<std::uint32_t>(SakuraOutputProviderOperationStatus::StaleRevision));
static_assert(static_cast<std::uint32_t>(EOutputOperationStatus::RevisionExhausted)
	== static_cast<std::uint32_t>(SakuraOutputProviderOperationStatus::RevisionExhausted));
static_assert(static_cast<std::uint32_t>(EOutputOperationStatus::Stopped)
	== static_cast<std::uint32_t>(SakuraOutputProviderOperationStatus::Stopped));

static_assert(static_cast<std::uint32_t>(EOutputOperationReason::None)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::None));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::InvalidOperationId)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::InvalidOperationId));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::InvalidOwner)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::InvalidOwner));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::InvalidChannelId)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::InvalidChannelId));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::InvalidLabel)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::InvalidLabel));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::InvalidMetadata)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::InvalidMetadata));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::InvalidPayload)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::InvalidPayload));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::PayloadLimitExceeded)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::PayloadLimitExceeded));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::OwnerLimitExceeded)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::OwnerLimitExceeded));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::ChannelLimitExceeded)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::ChannelLimitExceeded));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::TextLimitExceeded)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::TextLimitExceeded));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::LogEntryLimitExceeded)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::LogEntryLimitExceeded));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::ChannelNotFound)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::ChannelNotFound));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::OwnerGenerationConflict)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::OwnerGenerationConflict));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::ChannelKindMismatch)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::ChannelKindMismatch));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::OperationIdConflict)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::OperationIdConflict));
static_assert(static_cast<std::uint32_t>(EOutputOperationReason::ExpectedRevisionMismatch)
	== static_cast<std::uint32_t>(SakuraOutputProviderReason::ExpectedRevisionMismatch));

// Accepted-commit operation kinds use zero-based C++ discriminants and
// one-based provider request operation codes.
static_assert(static_cast<std::uint32_t>(EOutputAcceptedCommitKind::CreateChannel) + 1U
	== SAKURA_OUTPUT_PROVIDER_OP_CREATE_CHANNEL);
static_assert(static_cast<std::uint32_t>(EOutputAcceptedCommitKind::AppendOutput) + 1U
	== SAKURA_OUTPUT_PROVIDER_OP_APPEND_OUTPUT);
static_assert(static_cast<std::uint32_t>(EOutputAcceptedCommitKind::ReplaceOutput) + 1U
	== SAKURA_OUTPUT_PROVIDER_OP_REPLACE_OUTPUT);
static_assert(static_cast<std::uint32_t>(EOutputAcceptedCommitKind::AppendLog) + 1U
	== SAKURA_OUTPUT_PROVIDER_OP_APPEND_LOG);
static_assert(static_cast<std::uint32_t>(EOutputAcceptedCommitKind::Clear) + 1U
	== SAKURA_OUTPUT_PROVIDER_OP_CLEAR);
static_assert(static_cast<std::uint32_t>(EOutputAcceptedCommitKind::Show) + 1U
	== SAKURA_OUTPUT_PROVIDER_OP_SHOW);
static_assert(static_cast<std::uint32_t>(EOutputAcceptedCommitKind::Hide) + 1U
	== SAKURA_OUTPUT_PROVIDER_OP_HIDE);
static_assert(static_cast<std::uint32_t>(EOutputAcceptedCommitKind::Dispose) + 1U
	== SAKURA_OUTPUT_PROVIDER_OP_DISPOSE);
static_assert(static_cast<std::uint32_t>(EOutputAcceptedCommitKind::DisposeOwner) + 1U
	== SAKURA_OUTPUT_PROVIDER_OP_DISPOSE_OWNER);

// ToBoundaryStatus intentionally reserves NotCalled as the zero value, so
// every ABI status maps to the following provider-health status.
static_assert(static_cast<std::uint32_t>(SakuraOutputProviderStatus::Ok) + 1U
	== static_cast<std::uint32_t>(EOutputProviderBoundaryStatus::Ok));
static_assert(static_cast<std::uint32_t>(SakuraOutputProviderStatus::InvalidArgument) + 1U
	== static_cast<std::uint32_t>(EOutputProviderBoundaryStatus::InvalidArgument));
static_assert(static_cast<std::uint32_t>(SakuraOutputProviderStatus::InvalidHandle) + 1U
	== static_cast<std::uint32_t>(EOutputProviderBoundaryStatus::InvalidHandle));
static_assert(static_cast<std::uint32_t>(SakuraOutputProviderStatus::Stopped) + 1U
	== static_cast<std::uint32_t>(EOutputProviderBoundaryStatus::Stopped));
static_assert(static_cast<std::uint32_t>(SakuraOutputProviderStatus::InsufficientCapacity) + 1U
	== static_cast<std::uint32_t>(EOutputProviderBoundaryStatus::InsufficientCapacity));
static_assert(static_cast<std::uint32_t>(SakuraOutputProviderStatus::InternalError) + 1U
	== static_cast<std::uint32_t>(EOutputProviderBoundaryStatus::InternalError));

OutputServiceLimits NormalizeLimits(OutputServiceLimits limits) noexcept
{
	if (limits.maximumOwners == 0) limits.maximumOwners = 1;
	if (limits.maximumChannels == 0) limits.maximumChannels = 1;
	if (limits.maximumTextBytesPerChannel == 0) limits.maximumTextBytesPerChannel = 1;
	if (limits.maximumPayloadBytes == 0) limits.maximumPayloadBytes = 1;
	if (limits.maximumLogEntriesPerChannel == 0) limits.maximumLogEntriesPerChannel = 1;
	if (limits.maximumSubscriptions == 0) limits.maximumSubscriptions = 1;
	if (limits.maximumRememberedOperations == 0) limits.maximumRememberedOperations = 1;
	if (limits.maximumPendingNotifications == 0) limits.maximumPendingNotifications = 1;
	if (limits.maximumAcceptedCommitFeedEntries == 0) limits.maximumAcceptedCommitFeedEntries = 1;
	return limits;
}


[[nodiscard]] SakuraOutputProviderSpanV1 Span(const std::string_view value) noexcept
{
	SakuraOutputProviderSpanV1 span{};
	span.struct_size = sizeof(span);
	span.abi_version = SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1;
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

	[[nodiscard]] const SakuraOutputProviderRequestV1& Raw() const noexcept { return m_raw; }
	void FillCreate(const OutputCreateChannelRequest& request);
	void FillText(std::uint32_t operationKind, const OutputTextMutationRequest& request);
	void FillLog(const OutputLogMutationRequest& request);
	void FillChannel(std::uint32_t operationKind, const OutputChannelMutationRequest& request);
	void FillShow(const OutputShowChannelRequest& request);
	void FillDisposeOwner(const OutputDisposeOwnerRequest& request);

private:
	void FillCommon(std::uint32_t operationKind, const OutputOperation& operation,
		const OutputOwner& owner, std::string_view channelId);
	SakuraOutputProviderRequestV1 m_raw{};
	std::vector<SakuraOutputProviderLogEntryV1> m_logEntries;
};

void PendingRequest::FillCommon(const std::uint32_t operationKind,
	const OutputOperation& operation,
	const OutputOwner& owner,
	const std::string_view channelId)
{
	m_raw = {};
	m_raw.struct_size = sizeof(m_raw);
	m_raw.abi_version = SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1;
	const auto emptySpan = Span(std::string_view{});
	m_raw.operation_id = emptySpan;
	m_raw.owner_id = emptySpan;
	m_raw.channel_id = emptySpan;
	m_raw.label = emptySpan;
	m_raw.metadata_language_id = emptySpan;
	m_raw.metadata_source = emptySpan;
	m_raw.payload = emptySpan;
	m_raw.operation_kind = operationKind;
	m_raw.operation_id = Span(operation.operationId);
	m_raw.owner_id = Span(owner.Id());
	m_raw.owner_generation = owner.Generation();
	m_raw.channel_id = Span(channelId);
	if (operation.expectedRevision) {
		m_raw.flags |= SAKURA_OUTPUT_PROVIDER_REQUEST_HAS_EXPECTED_REVISION;
		m_raw.expected_revision = *operation.expectedRevision;
	}
}

void PendingRequest::FillCreate(const OutputCreateChannelRequest& request)
{
	FillCommon(SAKURA_OUTPUT_PROVIDER_OP_CREATE_CHANNEL, request.operation,
		request.owner, request.channelId);
	m_raw.channel_kind = static_cast<std::uint32_t>(request.kind);
	m_raw.label = Span(request.label);
	if (request.metadata.languageId) {
		m_raw.flags |= SAKURA_OUTPUT_PROVIDER_REQUEST_LANGUAGE_PRESENT;
		m_raw.metadata_language_id = Span(*request.metadata.languageId);
	}
	if (request.metadata.source) {
		m_raw.flags |= SAKURA_OUTPUT_PROVIDER_REQUEST_SOURCE_PRESENT;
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
	FillCommon(SAKURA_OUTPUT_PROVIDER_OP_APPEND_LOG, request.operation,
		request.owner, request.channelId);
	m_logEntries.reserve(request.entries.size());
	for (const auto& entry : request.entries) {
		SakuraOutputProviderLogEntryV1 raw{};
		raw.struct_size = sizeof(raw);
		raw.abi_version = SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1;
		raw.level = static_cast<std::uint32_t>(entry.level);
		raw.message = Span(entry.message);
		raw.source = Span(std::string_view{});
		if (entry.source) {
			raw.flags = SAKURA_OUTPUT_PROVIDER_LOG_SOURCE_PRESENT;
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
	FillCommon(SAKURA_OUTPUT_PROVIDER_OP_SHOW, request.operation,
		request.owner, request.channelId);
	if (request.preserveFocus) m_raw.flags |= SAKURA_OUTPUT_PROVIDER_REQUEST_PRESERVE_FOCUS;
}

void PendingRequest::FillDisposeOwner(const OutputDisposeOwnerRequest& request)
{
	FillCommon(SAKURA_OUTPUT_PROVIDER_OP_DISPOSE_OWNER, request.operation,
		request.owner, {});
}

[[nodiscard]] bool IsValidApplyResult(const SakuraOutputProviderApplyResultV1& result) noexcept
{
	return result.struct_size == sizeof(result)
		&& result.abi_version == SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1
		&& result.status <= static_cast<std::uint32_t>(SakuraOutputProviderOperationStatus::Stopped)
		&& result.reason <= static_cast<std::uint32_t>(SakuraOutputProviderReason::ExpectedRevisionMismatch)
		&& result.callback_drain_deferred <= 1
		&& std::all_of(std::begin(result.reserved), std::end(result.reserved),
			[](const std::uint8_t value) { return value == 0; });
}

[[nodiscard]] bool IsValidSnapshotInfo(const SakuraOutputProviderSnapshotInfoV1& info) noexcept
{
	const auto& receipt = info.receipt;
	const auto receiptValid = receipt.measurement_id != 0
		&& receipt.stopped <= 1
		&& receipt.active_channel_present <= 1
		&& std::all_of(std::begin(receipt.reserved), std::end(receipt.reserved),
			[](const std::uint8_t value) { return value == 0; });
	return info.struct_size == sizeof(info)
		&& info.abi_version == SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1
		&& info.stopped <= 1
		&& info.active_channel_present <= 1
		&& std::all_of(std::begin(info.reserved0), std::end(info.reserved0),
			[](const std::uint8_t value) { return value == 0; })
		&& std::all_of(std::begin(info.reserved), std::end(info.reserved),
			[](const std::uint64_t value) { return value == 0; })
		&& receiptValid
		&& receipt.revision == info.revision
		&& receipt.stopped == info.stopped
		&& receipt.active_channel_present == info.active_channel_present
		&& receipt.dropped_notification_count == info.dropped_notification_count
		&& receipt.channel_count == info.channel_count
		&& receipt.encoded_size == info.encoded_size;
}

[[nodiscard]] bool IsValidSnapshotBuffer(
	const SakuraOutputProviderSnapshotBufferV1& buffer) noexcept
{
	const auto& receipt = buffer.receipt;
	return buffer.struct_size == sizeof(buffer)
		&& buffer.abi_version == SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1
		&& std::all_of(std::begin(buffer.reserved), std::end(buffer.reserved),
			[](const std::uint64_t value) { return value == 0; })
		&& receipt.measurement_id != 0
		&& receipt.stopped <= 1
		&& receipt.active_channel_present <= 1
		&& std::all_of(std::begin(receipt.reserved), std::end(receipt.reserved),
			[](const std::uint8_t value) { return value == 0; });
}

[[nodiscard]] bool IsSameSnapshotReceipt(
	const SakuraOutputProviderSnapshotReceiptV1& left,
	const SakuraOutputProviderSnapshotReceiptV1& right) noexcept
{
	return left.measurement_id == right.measurement_id
		&& left.revision == right.revision
		&& left.dropped_notification_count == right.dropped_notification_count
		&& left.channel_count == right.channel_count
		&& left.encoded_size == right.encoded_size
		&& left.stopped == right.stopped
		&& left.active_channel_present == right.active_channel_present
		&& std::equal(std::begin(left.reserved), std::end(left.reserved),
			std::begin(right.reserved));
}

[[nodiscard]] bool IsValidActiveChannelHeader(
	const SakuraOutputProviderActiveChannelV1& active) noexcept
{
	return active.struct_size == sizeof(active)
		&& active.abi_version == SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1
		&& active.present <= 1
		&& std::all_of(std::begin(active.reserved0), std::end(active.reserved0),
			[](const std::uint8_t value) { return value == 0; })
		&& std::all_of(std::begin(active.reserved), std::end(active.reserved),
			[](const std::uint64_t value) { return value == 0; });
}

void InitializeAbiHeader(SakuraOutputProviderApplyResultV1& result) noexcept
{
	result = {};
	result.struct_size = sizeof(result);
	result.abi_version = SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1;
}

void InitializeAbiHeader(SakuraOutputProviderSnapshotInfoV1& info) noexcept
{
	info = {};
	info.struct_size = sizeof(info);
	info.abi_version = SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1;
}

void InitializeAbiHeader(SakuraOutputProviderSnapshotBufferV1& buffer) noexcept
{
	buffer = {};
	buffer.struct_size = sizeof(buffer);
	buffer.abi_version = SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1;
}

// The advisory selection has three states: unknown, known empty and known
// id. IDs accepted by Rust fit the stable-id contract, so remembering a commit
// never needs a fallible string allocation after the authority has accepted it.
class ActiveChannel final {
public:
	[[nodiscard]] bool Known() const noexcept { return m_length.has_value(); }

	[[nodiscard]] std::optional<std::string_view> Value() const noexcept
	{
		if (!m_length || *m_length == 0) return std::nullopt;
		return std::string_view(m_bytes.data(), *m_length);
	}

	void Forget() noexcept { m_length.reset(); }

	void Remember(const std::optional<std::string_view> id) noexcept
	{
		if (!id) {
			m_length = 0;
		} else if (IsValidOutputStableId(*id)) {
			std::copy(id->begin(), id->end(), m_bytes.begin());
			m_length = id->size();
		} else {
			Forget();
		}
	}

	void AfterCommit(const EOutputChangeKind kind, const std::optional<std::string_view> id) noexcept
	{
		switch (kind) {
		case EOutputChangeKind::ContentAppended:
		case EOutputChangeKind::ContentReplaced:
		case EOutputChangeKind::ContentCleared:
			// Content-only commits never change Rust's selection.
			return;
		case EOutputChangeKind::ChannelShown:
			if (id) {
				Remember(id);
				return;
			}
			break;
		case EOutputChangeKind::ChannelHidden:
		case EOutputChangeKind::ChannelDisposed:
			if (Known() && (!Value() || (id && Value() != id))) return;
			break;
		case EOutputChangeKind::ChannelCreated:
			// Rust selects no channel iff there are none. Only a create
			// from that state has a predictable fallback across generations.
			if (Known() && !Value() && id) {
				Remember(id);
				return;
			}
			break;
		case EOutputChangeKind::OwnerDisposed:
			break;
		}
		// Only Rust can resolve the new fallback. A later listener or
		// snapshot will fetch it if observation becomes necessary.
		Forget();
	}

private:
	std::array<char, kMaximumOutputStableIdBytes> m_bytes{};
	std::optional<std::size_t> m_length{ 0 };
};

} // namespace

struct OutputServiceRustProvider::Control final {
	explicit Control(OutputServiceLimits initialLimits)
		: limits(NormalizeLimits(std::move(initialLimits)))
		, notificationDispatcher(m_modelMutex, m_drainCondition,
			OutputServiceNotificationDispatcher::Limits{
				.maximumSubscriptions = limits.maximumSubscriptions,
				.maximumPendingNotifications = limits.maximumPendingNotifications })
	{
	}

	const OutputServiceLimits limits;

	// Serialize authority transactions, including the commitment of the
	// corresponding local observation. Only that outer lock may be released
	// explicitly for delivery. No foreign call runs inside the model lock.
	[[nodiscard]] std::unique_lock<std::mutex> BeginTransaction()
	{
		return std::unique_lock(m_mutationMutex);
	}

	[[nodiscard]] std::lock_guard<std::mutex> LockModel()
	{
		return std::lock_guard(m_modelMutex);
	}

	[[nodiscard]] bool ObservationMatchesLocked() const noexcept
	{
		return snapshotCache && !snapshotCache->Stopped()
			&& snapshotCache->Revision() == lastRevision
			&& snapshotCache->DroppedNotificationCount() == notificationDispatcher.DroppedNotificationCountLocked();
	}

	[[nodiscard]] bool BeginMutationLocked() noexcept
	{
		// Invalidate before crossing the authority boundary. Only a validated
		// non-commit can restore this particular observation, including when
		// the revision counter is saturated.
		return std::exchange(snapshotCacheValid, false) && ObservationMatchesLocked();
	}

	void InvalidateObservationLocked() noexcept
	{
		snapshotCacheValid = false;
		m_active.Forget();
	}

	[[nodiscard]] OutputServiceSnapshot ObserveSnapshotLocked(OutputServiceSnapshot snapshot) noexcept
	{
		m_active.Remember(snapshot.ActiveChannelId());
		lastRevision = snapshot.Revision();
		return std::move(snapshot).WithDroppedNotifications(notificationDispatcher.DroppedNotificationCountLocked());
	}

	[[nodiscard]] std::shared_ptr<const OutputServiceSnapshot> CacheTerminalSnapshotLocked(
		const std::uint64_t revision) noexcept
	{
		snapshotCacheValid = false;
		terminalSnapshot = { revision, true, notificationDispatcher.DroppedNotificationCountLocked(), {}, {} };
		terminalSnapshotAvailable = true;
		m_active.Remember(std::nullopt);
		lastRevision = revision;
		// The caller releases the old live observation outside the model lock.
		return std::move(snapshotCache);
	}

#if defined(SAKURA_OUTPUT_RUST_PROVIDER_COMPILED)
	[[nodiscard]] OutputOperationResult ApplyPending(
		const PendingRequest& pending, EOutputChangeKind changeKind,
		std::optional<std::string_view> channelId, std::unique_lock<std::mutex>& mutationLock,
		bool previousObservationValid);
#endif

	std::uint64_t token{};
	std::uint64_t lastRevision{ 1 };
	bool authorityStopped{};
	bool pendingDestroy{};
	OutputServiceRustProviderDiagnostics diagnostics{};

private:
	friend class OutputServiceRustProvider;

	std::mutex m_mutationMutex;
	std::mutex m_modelMutex;
	std::condition_variable m_drainCondition;
	OutputServiceNotificationDispatcher notificationDispatcher;
	ActiveChannel m_active;
	std::shared_ptr<const OutputServiceSnapshot> snapshotCache;
	bool snapshotCacheValid{};
	bool terminalSnapshotAvailable{};
	OutputServiceSnapshot terminalSnapshot;
};

namespace {

void SaturatingIncrement(std::uint64_t& value) noexcept
{
	if (value != std::numeric_limits<std::uint64_t>::max()) ++value;
}

template <typename Control>
void RecordBoundaryLocked(
	Control& control,
	const EOutputProviderBoundary boundary,
	std::uint64_t OutputProviderHealthCounters::* const counter,
	const SakuraOutputProviderStatus status) noexcept
{
	SaturatingIncrement(control.diagnostics.counters.ffiCalls);
	if (counter) SaturatingIncrement(control.diagnostics.counters.*counter);
	control.diagnostics.lastBoundary = boundary;
	control.diagnostics.lastFfiStatus = status;
}

template <typename Control, typename Invoke>
[[nodiscard]] SakuraOutputProviderStatus InvokeBoundary(
	Control& control,
	const EOutputProviderBoundary boundary,
	std::uint64_t OutputProviderHealthCounters::* const counter,
	Invoke&& invoke) noexcept
{
	// The native provider exports are callback-free and do not call back into
	// Control. Keep the model lock out of the FFI call; the diagnostic update is a
	// single short critical section after the boundary returns.
	const auto status = invoke();
	{
		const auto lock = control.LockModel();
		RecordBoundaryLocked(control, boundary, counter, status);
	}
	return status;
}

template <typename Control>
void SetFault(
	Control& control,
	const EOutputServiceRustProviderFault fault,
	const EOutputProviderBoundary boundary,
	const SakuraOutputProviderStatus ffiStatus) noexcept
{
	const auto lock = control.LockModel();
	control.diagnostics.availability =
		control.token == 0 || control.authorityStopped ? EOutputServiceRustProviderAvailability::Unavailable
			: EOutputServiceRustProviderAvailability::Available;
	if (!control.authorityStopped) control.diagnostics.state = EOutputServiceRustProviderState::Faulted;
	control.diagnostics.fault = fault;
	control.InvalidateObservationLocked();
	control.diagnostics.lastBoundary = boundary;
	control.diagnostics.failureBoundary = boundary;
	control.diagnostics.lastFfiStatus = ffiStatus;
	SaturatingIncrement(control.diagnostics.counters.boundaryFailures);
}

template <typename Control>
void RecordPublicResultLocked(
	Control& control,
	const OutputOperationResult& result,
	const bool countMutation) noexcept
{
	control.diagnostics.hasLastOperation = true;
	control.diagnostics.lastOperationStatus =
		static_cast<SakuraOutputProviderOperationStatus>(result.status);
	control.diagnostics.lastOperationReason =
		static_cast<SakuraOutputProviderReason>(result.reason);
	control.diagnostics.lastOperationRevision = result.revision;
	// A replay carries the original commit revision and must not make the
	// provider's cached current revision move backwards after later commits.
	if (result.revision > control.lastRevision) control.lastRevision = result.revision;
	if (!countMutation) return;
	switch (result.status) {
	case EOutputOperationStatus::Succeeded:
		SaturatingIncrement(control.diagnostics.counters.acceptedOperations);
		break;
	case EOutputOperationStatus::Replayed:
		SaturatingIncrement(control.diagnostics.counters.replayedOperations);
		break;
	default:
		SaturatingIncrement(control.diagnostics.counters.rejectedOperations);
		break;
	}
}

template <typename Control>
[[nodiscard]] OutputOperationResult ProviderUnavailable(
	Control& control,
	const bool countMutation = false) noexcept
{
	const auto lock = control.LockModel();
	OutputOperationResult result;
	if (control.authorityStopped) {
		result = { EOutputOperationStatus::Stopped, EOutputOperationReason::None, control.lastRevision };
	} else {
		result = { EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidPayload, control.lastRevision };
	}
	RecordPublicResultLocked(control, result, countMutation);
	return result;
}

[[nodiscard]] EOutputProviderBoundaryStatus ToBoundaryStatus(
	const SakuraOutputProviderStatus status) noexcept
{
	switch (status) {
	case SakuraOutputProviderStatus::Ok: return EOutputProviderBoundaryStatus::Ok;
	case SakuraOutputProviderStatus::InvalidArgument: return EOutputProviderBoundaryStatus::InvalidArgument;
	case SakuraOutputProviderStatus::InvalidHandle: return EOutputProviderBoundaryStatus::InvalidHandle;
	case SakuraOutputProviderStatus::Stopped: return EOutputProviderBoundaryStatus::Stopped;
	case SakuraOutputProviderStatus::InsufficientCapacity: return EOutputProviderBoundaryStatus::InsufficientCapacity;
	case SakuraOutputProviderStatus::InternalError: return EOutputProviderBoundaryStatus::InternalError;
	default: return EOutputProviderBoundaryStatus::InternalError;
	}
}

[[nodiscard]] EOutputProviderLifecycle ToProviderLifecycle(
	const EOutputServiceRustProviderState state) noexcept
{
	switch (state) {
	case EOutputServiceRustProviderState::Unavailable: return EOutputProviderLifecycle::Unavailable;
	case EOutputServiceRustProviderState::Ready: return EOutputProviderLifecycle::Ready;
	case EOutputServiceRustProviderState::Faulted: return EOutputProviderLifecycle::Faulted;
	case EOutputServiceRustProviderState::Stopped: return EOutputProviderLifecycle::Stopped;
	default: return EOutputProviderLifecycle::Faulted;
	}
}

[[nodiscard]] EOutputProviderFault ToProviderFault(
	const EOutputServiceRustProviderFault fault) noexcept
{
	switch (fault) {
	case EOutputServiceRustProviderFault::None: return EOutputProviderFault::None;
	case EOutputServiceRustProviderFault::Unavailable: return EOutputProviderFault::Unavailable;
	case EOutputServiceRustProviderFault::AbiFailure: return EOutputProviderFault::AbiContract;
	case EOutputServiceRustProviderFault::FfiFailure: return EOutputProviderFault::Ffi;
	case EOutputServiceRustProviderFault::SnapshotFailure: return EOutputProviderFault::Snapshot;
	case EOutputServiceRustProviderFault::CallbackFailure: return EOutputProviderFault::Callback;
	case EOutputServiceRustProviderFault::DestroyFailure: return EOutputProviderFault::Destroy;
	default: return EOutputProviderFault::Ffi;
	}
}

#if defined(SAKURA_OUTPUT_RUST_PROVIDER_COMPILED)

template <typename Control>
[[nodiscard]] std::optional<OutputServiceSnapshot> ReadSnapshot(
	Control& control)
{
	SakuraOutputProviderSnapshotInfoV1 info{};
	InitializeAbiHeader(info);
	const auto measured = InvokeBoundary(control, EOutputProviderBoundary::SnapshotMeasure,
		nullptr, [&]() noexcept {
			return sakura_output_provider_snapshot_measure_v1(control.token, &info);
		});
	if (measured != SakuraOutputProviderStatus::Ok || !IsValidSnapshotInfo(info)) {
		SetFault(control, measured == SakuraOutputProviderStatus::Ok
			? EOutputServiceRustProviderFault::AbiFailure
			: EOutputServiceRustProviderFault::FfiFailure,
			EOutputProviderBoundary::SnapshotMeasure, measured);
		return std::nullopt;
	}
	if (info.encoded_size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
		SetFault(control, EOutputServiceRustProviderFault::SnapshotFailure,
			EOutputProviderBoundary::SnapshotMeasure, SakuraOutputProviderStatus::InternalError);
		return std::nullopt;
	}
	std::vector<std::uint8_t> bytes(static_cast<std::size_t>(info.encoded_size));
	SakuraOutputProviderSnapshotBufferV1 buffer{};
	InitializeAbiHeader(buffer);
	buffer.data = bytes.empty() ? nullptr : bytes.data();
	buffer.capacity = static_cast<std::uint64_t>(bytes.size());
	buffer.receipt = info.receipt;
	const auto expectedData = buffer.data;
	const auto expectedCapacity = buffer.capacity;
	const auto expectedReceipt = buffer.receipt;
	const auto written = InvokeBoundary(control, EOutputProviderBoundary::SnapshotWrite,
		nullptr, [&]() noexcept {
			return sakura_output_provider_snapshot_write_v1(control.token, &buffer);
		});
	if (written != SakuraOutputProviderStatus::Ok
		|| !IsValidSnapshotBuffer(buffer)
		|| buffer.data != expectedData
		|| buffer.capacity != expectedCapacity
		|| !IsSameSnapshotReceipt(buffer.receipt, expectedReceipt)
		|| buffer.length != info.encoded_size) {
		SetFault(control, written == SakuraOutputProviderStatus::Ok
			? EOutputServiceRustProviderFault::AbiFailure
			: EOutputServiceRustProviderFault::FfiFailure,
			EOutputProviderBoundary::SnapshotWrite, written);
		return std::nullopt;
	}
	if (buffer.length != static_cast<std::uint64_t>(bytes.size())) {
		SetFault(control, EOutputServiceRustProviderFault::SnapshotFailure,
			EOutputProviderBoundary::SnapshotWrite, SakuraOutputProviderStatus::InternalError);
		return std::nullopt;
	}
	auto snapshot = DecodeOutputServiceRustSnapshotV1(bytes);
	if (!snapshot
		|| snapshot->Revision() != info.revision
		|| snapshot->Stopped() != (info.stopped != 0)
		|| snapshot->DroppedNotificationCount() != info.dropped_notification_count
		|| snapshot->Channels().size() != static_cast<std::size_t>(info.channel_count)
		|| snapshot->ActiveChannelId().has_value() != (info.active_channel_present != 0)) {
		SetFault(control, EOutputServiceRustProviderFault::SnapshotFailure,
			EOutputProviderBoundary::SnapshotDecode, SakuraOutputProviderStatus::InternalError);
		return std::nullopt;
	}
	const auto lock = control.LockModel();
	return control.ObserveSnapshotLocked(std::move(*snapshot));
}

template <typename Control>
[[nodiscard]] bool ReadActiveChannel(
	Control& control,
	const std::uint64_t expectedRevision,
	ActiveChannel& selection) noexcept
{
	SakuraOutputProviderActiveChannelV1 active{};
	active.struct_size = sizeof(active);
	active.abi_version = SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1;
	std::array<std::uint8_t, kMaximumOutputStableIdBytes> inlineStorage{};
	active.data = inlineStorage.data();
	active.capacity = static_cast<std::uint64_t>(inlineStorage.size());
	const auto measured = InvokeBoundary(control, EOutputProviderBoundary::ActiveChannelQuery,
		&OutputProviderHealthCounters::activeChannelCalls, [&]() noexcept {
			return sakura_output_provider_active_channel_v1(control.token, &active);
		});
	if (measured != SakuraOutputProviderStatus::Ok) {
		// A valid id must fit this ABI buffer. Never allocate an unchecked
		// length or retry a malformed response after accepting a commit.
		SetFault(control, measured == SakuraOutputProviderStatus::InsufficientCapacity
			? EOutputServiceRustProviderFault::AbiFailure
			: EOutputServiceRustProviderFault::FfiFailure,
			EOutputProviderBoundary::ActiveChannelQuery, measured);
		return false;
	}
	if (!IsValidActiveChannelHeader(active)
		|| active.data != inlineStorage.data()
		|| active.capacity != static_cast<std::uint64_t>(inlineStorage.size())
		|| active.revision != expectedRevision
		|| active.length > static_cast<std::uint64_t>(inlineStorage.size())
		|| (active.present == 0 && active.length != 0)) {
		SetFault(control, EOutputServiceRustProviderFault::AbiFailure,
			EOutputProviderBoundary::ActiveChannelQuery, measured);
		return false;
	}
	if (active.present == 0) {
		selection.Remember(std::nullopt);
	} else {
		selection.Remember(std::string_view(
			reinterpret_cast<const char*>(inlineStorage.data()), static_cast<std::size_t>(active.length)));
		if (!selection.Known()) {
			SetFault(control, EOutputServiceRustProviderFault::AbiFailure,
				EOutputProviderBoundary::ActiveChannelQuery, measured);
			return false;
		}
	}
	return true;
}

} // namespace

OutputOperationResult OutputServiceRustProvider::Control::ApplyPending(
	const PendingRequest& pending,
	const EOutputChangeKind changeKind,
	const std::optional<std::string_view> channelId,
	std::unique_lock<std::mutex>& mutationLock,
	const bool previousObservationValid)
{
	SakuraOutputProviderApplyResultV1 raw{};
	InitializeAbiHeader(raw);
	// Apply is callback-free, but keep the foreign boundary outside the model lock.
	// The complete diagnostic/result update is published in one post-call
	// critical section below.
	const auto ffiStatus = sakura_output_provider_apply_v1(token, &pending.Raw(), &raw);
	const auto operationStatus = static_cast<SakuraOutputProviderOperationStatus>(raw.status);
	if (ffiStatus != SakuraOutputProviderStatus::Ok
		&& !(ffiStatus == SakuraOutputProviderStatus::Stopped
			&& operationStatus == SakuraOutputProviderOperationStatus::Stopped)) {
		{
			const auto lock = LockModel();
			RecordBoundaryLocked(*this, EOutputProviderBoundary::Apply, nullptr, ffiStatus);
		}
		SetFault(*this, EOutputServiceRustProviderFault::FfiFailure,
			EOutputProviderBoundary::Apply, ffiStatus);
		return ProviderUnavailable(*this, true);
	}
	if (!IsValidApplyResult(raw)) {
		{
			const auto lock = LockModel();
			RecordBoundaryLocked(*this, EOutputProviderBoundary::Apply, nullptr, ffiStatus);
		}
		SetFault(*this, ffiStatus == SakuraOutputProviderStatus::Ok
			? EOutputServiceRustProviderFault::AbiFailure
			: EOutputServiceRustProviderFault::FfiFailure,
			EOutputProviderBoundary::Apply, ffiStatus);
		return ProviderUnavailable(*this, true);
	}
	OutputOperationResult result{
		static_cast<EOutputOperationStatus>(raw.status),
		static_cast<EOutputOperationReason>(raw.reason),
		raw.revision,
		raw.callback_drain_deferred != 0 };
	OutputServiceNotificationDispatcher::RetiredListeners retired;
	bool querySelection{};
	bool drain{};
	{
		const auto lock = LockModel();
		RecordBoundaryLocked(*this, EOutputProviderBoundary::Apply, nullptr, ffiStatus);
		RecordPublicResultLocked(*this, result, true);
		if (operationStatus == SakuraOutputProviderOperationStatus::Stopped) {
			authorityStopped = true;
			diagnostics.state = EOutputServiceRustProviderState::Stopped;
			m_active.Remember(std::nullopt);
			retired = notificationDispatcher.StopLocked();
		} else if (operationStatus == SakuraOutputProviderOperationStatus::Succeeded) {
			m_active.AfterCommit(changeKind, channelId);
			if (m_active.Known()) {
				if (notificationDispatcher.HasSubscriptionsLocked()) {
					drain = notificationDispatcher.QueueLocked(
						result.revision, changeKind, channelId, m_active.Value());
				}
			} else {
				querySelection = true;
			}
		} else {
			// A replay, conflict or rejection did not change Rust state. Never
			// revive an older selection invalidated by an intervening commit.
			snapshotCacheValid = previousObservationValid && ObservationMatchesLocked()
				&& !authorityStopped && diagnostics.state == EOutputServiceRustProviderState::Ready;
		}
	}
	if (querySelection) {
		// A subscription may arrive after the commit. Check once more before
		// skipping the query, and keep the FFI call outside the model lock.
		{
			const auto lock = LockModel();
			querySelection = notificationDispatcher.HasSubscriptionsLocked()
				&& diagnostics.state == EOutputServiceRustProviderState::Ready;
		}
		ActiveChannel selection;
		if (querySelection && ReadActiveChannel(*this, result.revision, selection)) {
			const auto lock = LockModel();
			if (diagnostics.state == EOutputServiceRustProviderState::Ready) {
				m_active = selection;
				if (notificationDispatcher.HasSubscriptionsLocked()) {
					drain = notificationDispatcher.QueueLocked(
						result.revision, changeKind, channelId, m_active.Value());
				}
			}
		}
	}
	// QueueLocked owns allocation failures and ReadActiveChannel reports
	// observation faults. Neither can replace the recorded Apply receipt.
	mutationLock.unlock();
	if (drain) notificationDispatcher.Drain();
	retired.reset();
	return result;
}

namespace {

#endif

template <typename Control, typename FillRequest>
[[nodiscard]] OutputOperationResult ExecuteMutation(
	Control& control,
	const EOutputChangeKind changeKind,
	const std::optional<std::string_view> channelId,
	FillRequest&& fillRequest)
{
	// One transaction owns admission, conversion, the authority call and any
	// terminal fault. Do not reacquire the model lock just to count the same entry.
	auto mutationLock = control.BeginTransaction();
	bool ready{};
	bool previousObservationValid{};
	{
		const auto lock = control.LockModel();
		SaturatingIncrement(control.diagnostics.counters.mutationCalls);
		ready = !control.authorityStopped
			&& control.diagnostics.state == EOutputServiceRustProviderState::Ready;
		if (ready) previousObservationValid = control.BeginMutationLocked();
	}
	if (!ready) return ProviderUnavailable(control, true);
#if defined(SAKURA_OUTPUT_RUST_PROVIDER_COMPILED)
	// DTO conversion owns the only allocation before Apply. On failure the
	// transaction still fences the authority and records a single rejection.
	PendingRequest pending;
	if (!CallbackBoundary::Try([&] { fillRequest(pending); })) {
		SetFault(control, EOutputServiceRustProviderFault::FfiFailure,
			EOutputProviderBoundary::Apply, SakuraOutputProviderStatus::InternalError);
		return ProviderUnavailable(control, true);
	}
	return control.ApplyPending(pending, changeKind, channelId, mutationLock, previousObservationValid);
#else
	(void)previousObservationValid;
	(void)changeKind;
	(void)channelId;
	(void)fillRequest;
	return ProviderUnavailable(control, true);
#endif
}

template <typename Control>
void DestroyToken(Control& control, OutputOperationResult& result) noexcept
{
	std::uint64_t token{};
	{
		const auto lock = control.LockModel();
		token = control.token;
		if (token == 0) {
			control.pendingDestroy = false;
			return;
		}
		control.pendingDestroy = true;
	}
#if defined(SAKURA_OUTPUT_RUST_PROVIDER_COMPILED)
	// Keep the ABI's writable token slot private to this serialized call. The
	// control token is also observed under the model lock by health/fault paths, so
	// passing its address directly would race with those observers while Rust
	// consumes the slot on success.
	std::uint64_t destroyToken = token;
	const auto status = sakura_output_provider_destroy_v1(&destroyToken);
	{
		const auto lock = control.LockModel();
		RecordBoundaryLocked(control, EOutputProviderBoundary::Destroy,
			&OutputProviderHealthCounters::destroyCalls, status);
		if (status == SakuraOutputProviderStatus::Ok) {
			control.token = 0;
			control.pendingDestroy = false;
		}
	}
	if (status != SakuraOutputProviderStatus::Ok) {
		SetFault(control, EOutputServiceRustProviderFault::DestroyFailure,
			EOutputProviderBoundary::Destroy, status);
		result = { EOutputOperationStatus::Rejected, EOutputOperationReason::None, result.revision };
	}
#else
	(void)result;
	{
		const auto lock = control.LockModel();
		control.token = 0;
		control.pendingDestroy = false;
	}
#endif
}

} // namespace

OutputServiceRustProvider::OutputServiceRustProvider(OutputServiceLimits limits) noexcept
{
	// The dispatcher and its listener registry are constructed before a
	// native token is acquired. A failed allocation leaves no authority and
	// needs no further allocation to report the construction failure.
	if (!CallbackBoundary::Try([&] {
		m_control = std::make_unique<Control>(std::move(limits));
	})) return;
	auto& control = *m_control;
	control.diagnostics.initializationStage =
		EOutputProviderInitializationStage::ProviderConstruction;
	control.diagnostics.counters.initializationAttempts = 1;
#if defined(SAKURA_OUTPUT_RUST_PROVIDER_COMPILED)
	SakuraOutputProviderLimitsV1 rawLimits{};
	rawLimits.struct_size = sizeof(rawLimits);
	rawLimits.abi_version = SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1;
	rawLimits.maximum_owners = static_cast<std::uint64_t>(control.limits.maximumOwners);
	rawLimits.maximum_channels = static_cast<std::uint64_t>(control.limits.maximumChannels);
	rawLimits.maximum_text_bytes_per_channel = static_cast<std::uint64_t>(control.limits.maximumTextBytesPerChannel);
	rawLimits.maximum_payload_bytes = static_cast<std::uint64_t>(control.limits.maximumPayloadBytes);
	rawLimits.maximum_log_entries_per_channel = static_cast<std::uint64_t>(control.limits.maximumLogEntriesPerChannel);
	rawLimits.maximum_remembered_operations = static_cast<std::uint64_t>(control.limits.maximumRememberedOperations);
	control.diagnostics.initializationStage = EOutputProviderInitializationStage::AbiCreate;
	const auto status = InvokeBoundary(control, EOutputProviderBoundary::Create,
		nullptr, [&]() noexcept {
			return sakura_output_provider_create_v1(&rawLimits, &control.token);
		});
	if (status != SakuraOutputProviderStatus::Ok || control.token == 0) {
		control.token = 0;
		control.diagnostics.availability = EOutputServiceRustProviderAvailability::Unavailable;
		control.diagnostics.state = EOutputServiceRustProviderState::Unavailable;
		control.diagnostics.fault = status == SakuraOutputProviderStatus::Ok
			? EOutputServiceRustProviderFault::AbiFailure
			: EOutputServiceRustProviderFault::Unavailable;
		control.diagnostics.failureBoundary = EOutputProviderBoundary::Create;
		SaturatingIncrement(control.diagnostics.counters.boundaryFailures);
		return;
	}
	control.diagnostics.availability = EOutputServiceRustProviderAvailability::Available;
	control.diagnostics.state = EOutputServiceRustProviderState::Ready;
	control.diagnostics.fault = EOutputServiceRustProviderFault::None;
	control.diagnostics.initializationStage = EOutputProviderInitializationStage::Ready;
#else
	control.diagnostics.availability = EOutputServiceRustProviderAvailability::Unavailable;
	control.diagnostics.state = EOutputServiceRustProviderState::Unavailable;
	control.diagnostics.fault = EOutputServiceRustProviderFault::Unavailable;
	control.diagnostics.lastFfiStatus = SakuraOutputProviderStatus::InternalError;
	control.diagnostics.failureBoundary = EOutputProviderBoundary::Factory;
	SaturatingIncrement(control.diagnostics.counters.boundaryFailures);
#endif
}

OutputServiceRustProvider::~OutputServiceRustProvider()
{
	if (!m_control) return;
	auto result = Stop();
	auto mutationLock = m_control->BeginTransaction();
	DestroyToken(*m_control, result);
}

bool OutputServiceRustProvider::IsAvailable() const noexcept
{
	if (!m_control) return false;
	const auto diagnostics = Diagnostics();
	return diagnostics.availability == EOutputServiceRustProviderAvailability::Available
		&& diagnostics.state == EOutputServiceRustProviderState::Ready;
}

OutputServiceRustProviderDiagnostics OutputServiceRustProvider::Diagnostics() const noexcept
{
	if (!m_control) {
		OutputServiceRustProviderDiagnostics unavailable;
		unavailable.initializationStage = EOutputProviderInitializationStage::ProviderConstruction;
		unavailable.failureBoundary = EOutputProviderBoundary::Factory;
		unavailable.counters.initializationAttempts = 1;
		unavailable.counters.boundaryFailures = 1;
		return unavailable;
	}
	const auto lock = m_control->LockModel();
	auto diagnostics = m_control->diagnostics;
	diagnostics.counters.advisoryDroppedNotifications =
		m_control->notificationDispatcher.DroppedNotificationCountLocked();
	diagnostics.counters.advisoryListenerFailures =
		m_control->notificationDispatcher.ListenerFailureCountLocked();
	return diagnostics;
}

OutputProviderHealthSnapshot OutputServiceRustProvider::Health() const noexcept
{
	OutputProviderHealthSnapshot health;
	health.kind = EOutputProviderKind::Rust;
	health.compiledIn = IsCompiledIn();
	health.abiVersion = IsCompiledIn() ? SAKURA_OUTPUT_PROVIDER_ABI_VERSION_V1 : 0;
	if (!m_control) {
		health.factoryStatus = EOutputProviderFactoryStatus::Unavailable;
		health.lifecycle = EOutputProviderLifecycle::Unavailable;
		health.initializationStage = EOutputProviderInitializationStage::ProviderConstruction;
		health.fault = EOutputProviderFault::Initialization;
		health.failureBoundary = EOutputProviderBoundary::Factory;
		health.counters.initializationAttempts = 1;
		health.counters.boundaryFailures = 1;
		return health;
	}
	const auto lock = m_control->LockModel();
	const auto& diagnostics = m_control->diagnostics;
	health.factoryStatus = diagnostics.initializationStage == EOutputProviderInitializationStage::Ready
		? EOutputProviderFactoryStatus::Created
		: EOutputProviderFactoryStatus::Unavailable;
	health.lifecycle = ToProviderLifecycle(diagnostics.state);
	health.initializationStage = diagnostics.initializationStage;
	health.fault = ToProviderFault(diagnostics.fault);
	health.lastBoundary = diagnostics.lastBoundary;
	health.failureBoundary = diagnostics.failureBoundary;
	health.lastBoundaryStatus = diagnostics.lastBoundary == EOutputProviderBoundary::None
		? EOutputProviderBoundaryStatus::NotCalled
		: ToBoundaryStatus(diagnostics.lastFfiStatus);
	health.available = diagnostics.availability == EOutputServiceRustProviderAvailability::Available
		&& diagnostics.state == EOutputServiceRustProviderState::Ready;
	health.hasLastOperation = diagnostics.hasLastOperation;
	health.lastOperationStatus = static_cast<EOutputOperationStatus>(diagnostics.lastOperationStatus);
	health.lastOperationReason = static_cast<EOutputOperationReason>(diagnostics.lastOperationReason);
	health.lastOperationRevision = diagnostics.lastOperationRevision;
	health.currentRevision = m_control->lastRevision;
	health.counters = diagnostics.counters;
	health.counters.advisoryDroppedNotifications =
		m_control->notificationDispatcher.DroppedNotificationCountLocked();
	health.counters.advisoryListenerFailures =
		m_control->notificationDispatcher.ListenerFailureCountLocked();
	return health;
}

OutputOperationResult OutputServiceRustProvider::CreateChannel(
	const OutputCreateChannelRequest& request)
{
	if (!m_control) return { EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidPayload, 0 };
	return ExecuteMutation(*m_control, EOutputChangeKind::ChannelCreated, request.channelId,
		[&request](PendingRequest& pending) { pending.FillCreate(request); });
}

OutputOperationResult OutputServiceRustProvider::AppendOutput(
	const OutputTextMutationRequest& request)
{
	if (!m_control) return { EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidPayload, 0 };
	return ExecuteMutation(*m_control, EOutputChangeKind::ContentAppended, request.channelId,
		[&request](PendingRequest& pending) { pending.FillText(SAKURA_OUTPUT_PROVIDER_OP_APPEND_OUTPUT, request); });
}

OutputOperationResult OutputServiceRustProvider::ReplaceOutput(
	const OutputTextMutationRequest& request)
{
	if (!m_control) return { EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidPayload, 0 };
	return ExecuteMutation(*m_control, EOutputChangeKind::ContentReplaced, request.channelId,
		[&request](PendingRequest& pending) { pending.FillText(SAKURA_OUTPUT_PROVIDER_OP_REPLACE_OUTPUT, request); });
}

OutputOperationResult OutputServiceRustProvider::AppendLog(
	const OutputLogMutationRequest& request)
{
	if (!m_control) return { EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidPayload, 0 };
	return ExecuteMutation(*m_control, EOutputChangeKind::ContentAppended, request.channelId,
		[&request](PendingRequest& pending) { pending.FillLog(request); });
}

OutputOperationResult OutputServiceRustProvider::Clear(
	const OutputChannelMutationRequest& request)
{
	if (!m_control) return { EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidPayload, 0 };
	return ExecuteMutation(*m_control, EOutputChangeKind::ContentCleared, request.channelId,
		[&request](PendingRequest& pending) { pending.FillChannel(SAKURA_OUTPUT_PROVIDER_OP_CLEAR, request); });
}

OutputOperationResult OutputServiceRustProvider::Show(
	const OutputShowChannelRequest& request)
{
	if (!m_control) return { EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidPayload, 0 };
	return ExecuteMutation(*m_control, EOutputChangeKind::ChannelShown, request.channelId,
		[&request](PendingRequest& pending) { pending.FillShow(request); });
}

OutputOperationResult OutputServiceRustProvider::Hide(
	const OutputChannelMutationRequest& request)
{
	if (!m_control) return { EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidPayload, 0 };
	return ExecuteMutation(*m_control, EOutputChangeKind::ChannelHidden, request.channelId,
		[&request](PendingRequest& pending) { pending.FillChannel(SAKURA_OUTPUT_PROVIDER_OP_HIDE, request); });
}

OutputOperationResult OutputServiceRustProvider::Dispose(
	const OutputChannelMutationRequest& request)
{
	if (!m_control) return { EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidPayload, 0 };
	return ExecuteMutation(*m_control, EOutputChangeKind::ChannelDisposed, request.channelId,
		[&request](PendingRequest& pending) { pending.FillChannel(SAKURA_OUTPUT_PROVIDER_OP_DISPOSE, request); });
}

OutputOperationResult OutputServiceRustProvider::DisposeOwner(
	const OutputDisposeOwnerRequest& request)
{
	if (!m_control) return { EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidPayload, 0 };
	return ExecuteMutation(*m_control, EOutputChangeKind::OwnerDisposed, std::nullopt,
		[&request](PendingRequest& pending) { pending.FillDisposeOwner(request); });
}

OutputOperationResult OutputServiceRustProvider::Stop() noexcept
{
	OutputServiceNotificationDispatcher::RetiredListeners retired;
	if (!m_control) return { EOutputOperationStatus::Succeeded, EOutputOperationReason::None, 0 };
	OutputOperationResult result{ EOutputOperationStatus::Succeeded, EOutputOperationReason::None, 1 };
	{
		auto mutationLock = m_control->BeginTransaction();
		bool alreadyStopped{};
		bool pendingDestroy{};
		{
			const auto lock = m_control->LockModel();
			SaturatingIncrement(m_control->diagnostics.counters.stopCalls);
			alreadyStopped = m_control->authorityStopped;
			pendingDestroy = m_control->pendingDestroy;
			result.revision = m_control->lastRevision;
			if (alreadyStopped && !pendingDestroy) {
				RecordPublicResultLocked(*m_control, result, false);
			} else if (!alreadyStopped) {
				// Invalidate before the fallible terminal ABI transition.
				m_control->snapshotCacheValid = false;
			}
		}

		if (alreadyStopped) {
			if (pendingDestroy) {
				DestroyToken(*m_control, result);
				const auto lock = m_control->LockModel();
				result.revision = m_control->lastRevision;
				RecordPublicResultLocked(*m_control, result, false);
			}
		} else {
#if defined(SAKURA_OUTPUT_RUST_PROVIDER_COMPILED)
			bool publishSuccessfulStopBoundary{};
			if (m_control->token != 0) {
				SakuraOutputProviderApplyResultV1 raw{};
				InitializeAbiHeader(raw);
				const auto status = sakura_output_provider_stop_v1(m_control->token, &raw);
				if (status != SakuraOutputProviderStatus::Ok
					|| !IsValidApplyResult(raw)
					|| raw.status != static_cast<std::uint32_t>(SakuraOutputProviderOperationStatus::Succeeded)) {
					{
						const auto lock = m_control->LockModel();
						RecordBoundaryLocked(*m_control, EOutputProviderBoundary::Stop, nullptr, status);
					}
					SetFault(*m_control, status == SakuraOutputProviderStatus::Ok
						? EOutputServiceRustProviderFault::AbiFailure
						: EOutputServiceRustProviderFault::FfiFailure,
						EOutputProviderBoundary::Stop, status);
					result = ProviderUnavailable(*m_control);
				} else {
					publishSuccessfulStopBoundary = true;
					result = { static_cast<EOutputOperationStatus>(raw.status),
						static_cast<EOutputOperationReason>(raw.reason), raw.revision,
						raw.callback_drain_deferred != 0 };
					// A validated Rust Stop is the terminal transition receipt: Rust
					// clears every channel and active selection before returning it.
					// Synthesize the provider-neutral stopped snapshot from that receipt
					// instead of crossing the two-call snapshot ABI while callbacks may
					// still be borrowing this provider.
				}
			}
#endif
			std::shared_ptr<const OutputServiceSnapshot> previousSnapshot;
			{
				const auto lock = m_control->LockModel();
#if defined(SAKURA_OUTPUT_RUST_PROVIDER_COMPILED)
				if (publishSuccessfulStopBoundary) {
					RecordBoundaryLocked(*m_control, EOutputProviderBoundary::Stop,
						nullptr, SakuraOutputProviderStatus::Ok);
				}
#endif
				if (result.Succeeded()) {
					previousSnapshot = m_control->CacheTerminalSnapshotLocked(result.revision);
				}
				retired = m_control->notificationDispatcher.StopLocked();
				if (result.Succeeded()) {
					m_control->authorityStopped = true;
					m_control->diagnostics.availability =
						EOutputServiceRustProviderAvailability::Unavailable;
					m_control->diagnostics.state = EOutputServiceRustProviderState::Stopped;
				}
			}
			// Retire the potentially large live observation outside the model lock.
			previousSnapshot.reset();
			if (result.Succeeded()) DestroyToken(*m_control, result);
			{
				const auto lock = m_control->LockModel();
				result.revision = m_control->lastRevision;
				RecordPublicResultLocked(*m_control, result, false);
			}
		}
	}
	retired.reset();
	result.callbackDrainDeferred = m_control->notificationDispatcher.WaitForDrain();
	return result;
}

OutputServiceSnapshot OutputServiceRustProvider::Snapshot() const
{
	if (!m_control) return {};
	// Retain admission until a failed decode/allocation is published. A
	// successful read pins the immutable result and releases admission before
	// either retiring the previous observation or copying for the caller.
	std::unique_lock<std::mutex> mutationLock;
	return CallbackBoundary::Invoke([&]() -> OutputServiceSnapshot {
		mutationLock = m_control->BeginTransaction();
		std::shared_ptr<const OutputServiceSnapshot> observation;
		std::shared_ptr<const OutputServiceSnapshot> previousSnapshot;
		{
			const auto lock = m_control->LockModel();
			SaturatingIncrement(m_control->diagnostics.counters.snapshotCalls);
			if (m_control->authorityStopped && m_control->terminalSnapshotAvailable) {
				return m_control->terminalSnapshot;
			}
			if (m_control->token == 0
				|| m_control->diagnostics.state == EOutputServiceRustProviderState::Unavailable
				|| m_control->diagnostics.state == EOutputServiceRustProviderState::Faulted) {
				return {};
			}
			if (m_control->snapshotCacheValid) {
				if (m_control->ObservationMatchesLocked()) {
					observation = m_control->snapshotCache;
				} else {
					m_control->snapshotCacheValid = false;
				}
			}
		}
#if defined(SAKURA_OUTPUT_RUST_PROVIDER_COMPILED)
		if (!observation) {
			auto snapshot = ReadSnapshot(*m_control);
			if (!snapshot) return {};
			observation = std::make_shared<const OutputServiceSnapshot>(std::move(*snapshot));
			const auto lock = m_control->LockModel();
			if (!m_control->authorityStopped
				&& m_control->token != 0
				&& m_control->diagnostics.state == EOutputServiceRustProviderState::Ready
				&& !observation->Stopped()) {
				previousSnapshot = std::exchange(m_control->snapshotCache, observation);
				m_control->snapshotCacheValid = true;
			}
		}
#endif
		mutationLock.unlock();
		previousSnapshot.reset();
		if (!observation) return {};
		return *observation;
	}, [&]() noexcept {
		SetFault(*m_control, EOutputServiceRustProviderFault::SnapshotFailure,
			EOutputProviderBoundary::SnapshotDecode, SakuraOutputProviderStatus::InternalError);
		return OutputServiceSnapshot{};
	});
}

OutputSubscription OutputServiceRustProvider::Observe(
	OutputServiceListener listener)
{
	if (!m_control || !listener) return {};
	try {
		const auto lock = m_control->LockModel();
		if (m_control->diagnostics.state != EOutputServiceRustProviderState::Ready) return {};
	} catch (const std::system_error&) {
		return {};
	}
#if defined(SAKURA_OUTPUT_RUST_PROVIDER_COMPILED)
	return m_control->notificationDispatcher.Observe(std::move(listener));
#else
	return {};
#endif
}

} // namespace workbench::output
