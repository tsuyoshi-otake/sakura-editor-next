/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace workbench::output {

inline constexpr std::size_t kMaximumOutputStableIdBytes = 160;

//! Provider-neutral validation for owner/channel identifiers.
[[nodiscard]] bool IsValidOutputStableId(std::string_view value) noexcept;
//! Provider-neutral validation for mutation operation identifiers.
[[nodiscard]] bool IsValidOutputOperationId(std::string_view value) noexcept;

//! Explicit owner generations prevent a reloaded extension from mutating an older channel.
class OutputOwner final {
public:
	OutputOwner() = default;
	OutputOwner(std::string id, std::uint64_t generation) noexcept
		: m_id(std::move(id)), m_generation(generation) {}
	[[nodiscard]] const std::string& Id() const noexcept { return m_id; }
	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] bool IsValid() const noexcept;
	[[nodiscard]] bool operator==(const OutputOwner& other) const noexcept
	{
		return m_generation == other.m_generation && m_id == other.m_id;
	}
private:
	std::string m_id;
	std::uint64_t m_generation{};
};

enum class EOutputChannelKind : std::uint8_t {
	Output,
	Log,
};

enum class EOutputLogLevel : std::uint8_t {
	Trace,
	Debug,
	Info,
	Warning,
	Error,
};

//! Optional metadata is descriptive only; it never introduces a filesystem or editor dependency.
struct OutputChannelMetadata {
	const std::optional<std::string> languageId{};
	const std::optional<std::string> source{};
	[[nodiscard]] bool operator==(const OutputChannelMetadata& other) const noexcept
	{
		return languageId == other.languageId && source == other.source;
	}
};

struct OutputLogEntry {
	const EOutputLogLevel level{ EOutputLogLevel::Info };
	const std::string message{};
	const std::optional<std::string> source{};
	[[nodiscard]] bool operator==(const OutputLogEntry& other) const noexcept
	{
		return level == other.level && message == other.message && source == other.source;
	}
};

struct OutputOperation {
	const std::string operationId{};
	const std::optional<std::uint64_t> expectedRevision{};
};

struct OutputCreateChannelRequest {
	const OutputOperation operation{};
	const OutputOwner owner{};
	const std::string channelId{};
	const std::string label{};
	const EOutputChannelKind kind{ EOutputChannelKind::Output };
	const OutputChannelMetadata metadata{};
};

struct OutputTextMutationRequest {
	const OutputOperation operation{};
	const OutputOwner owner{};
	const std::string channelId{};
	const std::string text{};
};

struct OutputLogMutationRequest {
	const OutputOperation operation{};
	const OutputOwner owner{};
	const std::string channelId{};
	const std::vector<OutputLogEntry> entries{};
};

struct OutputChannelMutationRequest {
	const OutputOperation operation{};
	const OutputOwner owner{};
	const std::string channelId{};
};

struct OutputShowChannelRequest {
	const OutputOperation operation{};
	const OutputOwner owner{};
	const std::string channelId{};
	//! A projection adapter uses this value to avoid stealing native input focus.
	const bool preserveFocus{};
};

struct OutputDisposeOwnerRequest {
	const OutputOperation operation{};
	const OutputOwner owner{};
};

enum class EOutputOperationStatus : std::uint8_t {
	Succeeded,
	Replayed,
	NotApplicable,
	Rejected,
	Conflict,
	StaleRevision,
	RevisionExhausted,
	Stopped,
};

enum class EOutputOperationReason : std::uint8_t {
	None,
	InvalidOperationId,
	InvalidOwner,
	InvalidChannelId,
	InvalidLabel,
	InvalidMetadata,
	InvalidPayload,
	PayloadLimitExceeded,
	//! Owner-generation fences are lifetime-bounded and never evicted before Stop().
	OwnerLimitExceeded,
	ChannelLimitExceeded,
	TextLimitExceeded,
	LogEntryLimitExceeded,
	ChannelNotFound,
	OwnerGenerationConflict,
	ChannelKindMismatch,
	OperationIdConflict,
	ExpectedRevisionMismatch,
};

struct OutputOperationResult {
	EOutputOperationStatus status{ EOutputOperationStatus::Rejected };
	EOutputOperationReason reason{ EOutputOperationReason::None };
	std::uint64_t revision{};
	bool callbackDrainDeferred{};

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EOutputOperationStatus::Succeeded || status == EOutputOperationStatus::Replayed;
	}
};

//! Snapshot data is immutable by value. `text` is populated only for Output channels and `logEntries` only for Log channels.
struct OutputChannelSnapshot {
	const std::string channelId{};
	const std::string label{};
	const OutputOwner owner{};
	const EOutputChannelKind kind{ EOutputChannelKind::Output };
	const OutputChannelMetadata metadata{};
	const bool visible{};
	const bool lastShowPreservedFocus{};
	const std::uint64_t droppedCharacterCount{};
	const std::string text{};
	const std::vector<OutputLogEntry> logEntries{};
	//! A bounded deterministic rendering for a native Output view. It does not replace structured log entries.
	const std::string projectedText{};
};

//! A channel and its rendered text come from the same observation. Changing
//! the selected channel or revision requires a new observation from the provider.
class OutputServiceSnapshot final {
public:
	OutputServiceSnapshot() = default;
	OutputServiceSnapshot(std::uint64_t revision, bool stopped, std::uint64_t dropped,
		std::optional<std::string> active, std::vector<OutputChannelSnapshot> channels) noexcept
		: m_revision(revision), m_stopped(stopped), m_dropped(dropped),
		  m_active(std::move(active)), m_channels(std::move(channels)) {}

	OutputServiceSnapshot(OutputServiceSnapshot&&) noexcept = default;
	OutputServiceSnapshot(const OutputServiceSnapshot&) = default;
	OutputServiceSnapshot& operator=(OutputServiceSnapshot&&) noexcept = default;
	OutputServiceSnapshot& operator=(const OutputServiceSnapshot& other)
	{
		if (this != &other) *this = OutputServiceSnapshot(other);
		return *this;
	}

	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] bool Stopped() const noexcept { return m_stopped; }
	[[nodiscard]] std::uint64_t DroppedNotificationCount() const noexcept { return m_dropped; }
	[[nodiscard]] const std::optional<std::string>& ActiveChannelId() const noexcept { return m_active; }
	[[nodiscard]] const std::vector<OutputChannelSnapshot>& Channels() const noexcept { return m_channels; }
	[[nodiscard]] const OutputChannelSnapshot* Find(std::string_view id) const noexcept
	{
		const auto found = std::ranges::find(m_channels, id, &OutputChannelSnapshot::channelId);
		return found == m_channels.end() ? nullptr : &*found;
	}
	[[nodiscard]] const OutputChannelSnapshot* Active() const noexcept { return m_active ? Find(*m_active) : nullptr; }

	//! The host dispatcher, which owns the listener queue, supplies its own
	//! dropped count after the backend observation has passed validation.
	[[nodiscard]] OutputServiceSnapshot WithDroppedNotifications(std::uint64_t dropped) && noexcept
	{
		return { m_revision, m_stopped, dropped, std::move(m_active), std::move(m_channels) };
	}

private:
	std::uint64_t m_revision{};
	bool m_stopped{};
	std::uint64_t m_dropped{};
	std::optional<std::string> m_active;
	std::vector<OutputChannelSnapshot> m_channels;
};

//! The accepted-commit feed has its own sequence space, independent of model revisions.
struct OutputAcceptedCommitCursor final {
	const std::uint64_t sequence{};

	[[nodiscard]] constexpr bool operator==(const OutputAcceptedCommitCursor& other) const noexcept
	{
		return sequence == other.sequence;
	}
	[[nodiscard]] constexpr bool ImmediatelyFollows(OutputAcceptedCommitCursor previous) const noexcept
	{
		return previous.sequence != (std::numeric_limits<std::uint64_t>::max)() && sequence == previous.sequence + 1;
	}
};

enum class EOutputAcceptedCommitFeedState : std::uint8_t {
	Live,
	Gap,
	Stopped,
};

enum class EOutputAcceptedCommitKind : std::uint8_t {
	CreateChannel,
	AppendOutput,
	ReplaceOutput,
	AppendLog,
	Clear,
	Show,
	Hide,
	Dispose,
	DisposeOwner,
};

//! Request data is copied into the feed; the kind disambiguates shared request DTOs such as text mutations.
using OutputAcceptedCommitData = std::variant<
	OutputCreateChannelRequest,
	OutputTextMutationRequest,
	OutputLogMutationRequest,
	OutputChannelMutationRequest,
	OutputShowChannelRequest,
	OutputDisposeOwnerRequest>;

//! One fresh successful mutation, with no borrow into the service or caller-owned request.
struct OutputAcceptedCommit final {
	template <class Request>
	OutputAcceptedCommit(std::uint64_t next, EOutputAcceptedCommitKind action, const Request& request,
		OutputOperationResult accepted)
		: sequence(next), kind(action), data(request), result(accepted), postCommitRevision(accepted.revision) {}

	const std::uint64_t sequence;
	const EOutputAcceptedCommitKind kind;
	const OutputAcceptedCommitData data;
	const OutputOperationResult result;
	const std::uint64_t postCommitRevision;
};

//! The journal owns one immutable copy per sequence. Each event pins it until
//! its consumer releases the event, even after pruning or a reentrant Stop.
class OutputAcceptedCommitEvent final {
public:
	[[nodiscard]] static OutputAcceptedCommitEvent Live(std::shared_ptr<const OutputAcceptedCommit> accepted) noexcept
	{
		const auto sequence = accepted->sequence;
		return { EOutputAcceptedCommitFeedState::Live, std::move(accepted), sequence, 0, 0 };
	}
	[[nodiscard]] static OutputAcceptedCommitEvent Gap(std::uint64_t first, std::uint64_t last) noexcept
	{
		return { EOutputAcceptedCommitFeedState::Gap, {}, last, first, last };
	}
	[[nodiscard]] static OutputAcceptedCommitEvent Stopped(std::uint64_t last) noexcept
	{
		return { EOutputAcceptedCommitFeedState::Stopped, {}, last, 0, 0 };
	}

	const EOutputAcceptedCommitFeedState state;
	const std::shared_ptr<const OutputAcceptedCommit> commit;
	const OutputAcceptedCommitCursor cursor;
	const std::uint64_t missingFromSequence;
	const std::uint64_t missingToSequence;

private:
	OutputAcceptedCommitEvent(EOutputAcceptedCommitFeedState phase, std::shared_ptr<const OutputAcceptedCommit> accepted,
		std::uint64_t sequence, std::uint64_t first, std::uint64_t last) noexcept
		: state(phase), commit(std::move(accepted)), cursor{ sequence },
		  missingFromSequence(first), missingToSequence(last) {}
};

using OutputAcceptedCommitSubscriptionId = std::uint64_t;
using OutputAcceptedCommitListener = std::function<void(const OutputAcceptedCommitEvent&)>;

//! Snapshot and accepted-feed bootstrap are captured and subscribed under one model lock.
class OutputAcceptedCommitBootstrap final {
public:
	OutputAcceptedCommitBootstrap(OutputServiceSnapshot snapshot, OutputAcceptedCommitCursor start,
		OutputAcceptedCommitSubscriptionId id) noexcept
		: cursor(start), subscriptionId(id), m_snapshot(std::move(snapshot)) {}

	[[nodiscard]] const OutputServiceSnapshot& Snapshot() const noexcept { return m_snapshot; }
	const OutputAcceptedCommitCursor cursor;
	const EOutputAcceptedCommitFeedState state{ EOutputAcceptedCommitFeedState::Live };
	const OutputAcceptedCommitSubscriptionId subscriptionId;

private:
	OutputServiceSnapshot m_snapshot;
};

enum class EOutputChangeKind : std::uint8_t {
	ChannelCreated,
	ContentAppended,
	ContentReplaced,
	ContentCleared,
	ChannelShown,
	ChannelHidden,
	ChannelDisposed,
	OwnerDisposed,
};

class OutputServiceChange final {
public:
	OutputServiceChange(std::uint64_t committedRevision, EOutputChangeKind cause,
		std::optional<std::string_view> channel, std::optional<std::string_view> active)
		: revision(committedRevision), kind(cause), m_channelId(channel), m_activeChannelId(active) {}

	const std::uint64_t revision;
	const EOutputChangeKind kind;
	[[nodiscard]] const std::optional<std::string>& ChannelId() const noexcept { return m_channelId; }
	[[nodiscard]] const std::optional<std::string>& ActiveChannelId() const noexcept { return m_activeChannelId; }

private:
	std::optional<std::string> m_channelId;
	std::optional<std::string> m_activeChannelId;
};

using OutputServiceSubscriptionId = std::uint64_t;
using OutputServiceListener = std::function<void(const OutputServiceChange&)>;

//! Limits are deliberately public so adapters can enforce a smaller resource budget for constrained hosts.
struct OutputServiceLimits {
	std::size_t maximumOwners{ 128 };
	std::size_t maximumChannels{ 128 };
	std::size_t maximumTextBytesPerChannel{ 1U << 20 };
	std::size_t maximumPayloadBytes{ 64U << 10 };
	std::size_t maximumLogEntriesPerChannel{ 4'096 };
	std::size_t maximumSubscriptions{ 256 };
	std::size_t maximumRememberedOperations{ 512 };
	std::size_t maximumPendingNotifications{ 512 };
	std::size_t maximumAcceptedCommitFeedEntries{ 512 };
};

} // namespace workbench::output
