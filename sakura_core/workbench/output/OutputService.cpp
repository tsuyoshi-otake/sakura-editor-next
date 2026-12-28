/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/output/OutputService.h"
#include "workbench/output/OutputServiceNotificationDispatcher.h"

#include <iterator>
#include <numeric>
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <exception>
#include <system_error>
#include <type_traits>
#include <condition_variable>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace workbench::output {
namespace {

constexpr std::size_t kMaximumLabelBytes = 512;
constexpr std::size_t kMaximumMetadataBytes = 512;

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

bool IsValidUtf8(const std::string_view value, const bool permitControls) noexcept
{
	for (std::size_t index = 0; index < value.size();) {
		const auto first = static_cast<unsigned char>(value[index]);
		if (first < 0x80) {
			if ((!permitControls && (first < 0x20 || first == 0x7f)) || first == 0) return false;
			++index;
			continue;
		}
		std::size_t continuationCount{};
		std::uint32_t codePoint{};
		if (first >= 0xc2 && first <= 0xdf) { continuationCount = 1; codePoint = first & 0x1f; }
		else if (first >= 0xe0 && first <= 0xef) { continuationCount = 2; codePoint = first & 0x0f; }
		else if (first >= 0xf0 && first <= 0xf4) { continuationCount = 3; codePoint = first & 0x07; }
		else return false;
		if (index + continuationCount >= value.size()) return false;
		for (std::size_t continuation = 1; continuation <= continuationCount; ++continuation) {
			const auto next = static_cast<unsigned char>(value[index + continuation]);
			if ((next & 0xc0) != 0x80) return false;
			codePoint = (codePoint << 6) | (next & 0x3f);
		}
		const auto minimum = continuationCount == 1 ? 0x80U : continuationCount == 2 ? 0x800U : 0x10000U;
		if (codePoint < minimum || codePoint > 0x10ffff || (codePoint >= 0xd800 && codePoint <= 0xdfff)) return false;
		if (!permitControls && (codePoint >= 0x80 && codePoint <= 0x9f)) return false;
		index += continuationCount + 1;
	}
	return true;
}

bool IsValidBoundedText(const std::string_view value, const std::size_t maximumBytes) noexcept
{
	return value.size() <= maximumBytes && IsValidUtf8(value, true);
}

std::uint64_t CharacterCount(const std::string_view value) noexcept
{
	return static_cast<std::uint64_t>(std::ranges::count_if(value, [](unsigned char valueByte) {
		return (valueByte & 0xc0) != 0x80;
	}));
}

std::size_t LeadingBoundary(const std::string_view value, std::size_t byteCount) noexcept
{
	byteCount = std::min(byteCount, value.size());
	while (byteCount < value.size() && (static_cast<unsigned char>(value[byteCount]) & 0xc0) == 0x80) ++byteCount;
	return byteCount;
}

void KeepSuffix(std::string& value, const std::size_t maximumBytes, std::uint64_t& droppedCharacters)
{
	if (value.size() <= maximumBytes) return;
	const auto removed = LeadingBoundary(value, value.size() - maximumBytes);
	droppedCharacters += CharacterCount(std::string_view(value).substr(0, removed));
	value.erase(0, removed);
}

std::string LogLevelText(const EOutputLogLevel level)
{
	switch (level) {
	case EOutputLogLevel::Trace: return "Trace";
	case EOutputLogLevel::Debug: return "Debug";
	case EOutputLogLevel::Info: return "Info";
	case EOutputLogLevel::Warning: return "Warning";
	case EOutputLogLevel::Error: return "Error";
	}
	return "Info";
}

std::string RenderLogEntry(const OutputLogEntry& entry)
{
	std::string rendered = "[" + LogLevelText(entry.level) + "] ";
	if (entry.source) {
		rendered += *entry.source;
		rendered += ": ";
	}
	rendered += entry.message;
	rendered += '\n';
	return rendered;
}

void AppendToken(std::string& target, const std::string_view value)
{
	target.append(std::to_string(value.size()));
	target.push_back(':');
	target.append(value);
	target.push_back(';');
}

void AppendOwner(std::string& target, const OutputOwner& owner)
{
	AppendToken(target, owner.Id());
	AppendToken(target, std::to_string(owner.Generation()));
}

void AppendOperation(std::string& target, const OutputOperation& operation)
{
	AppendToken(target, operation.operationId);
	AppendToken(target, operation.expectedRevision ? std::to_string(*operation.expectedRevision) : "-");
}

void AppendMetadata(std::string& target, const OutputChannelMetadata& metadata)
{
	AppendToken(target, metadata.languageId.value_or(""));
	AppendToken(target, metadata.source.value_or(""));
}

bool IsValidMetadataValue(const std::optional<std::string>& value) noexcept
{
	return !value || (!value->empty() && value->size() <= kMaximumMetadataBytes && IsValidUtf8(*value, false));
}

bool IsValidMetadata(const OutputChannelMetadata& metadata) noexcept
{
	return IsValidMetadataValue(metadata.languageId) && IsValidMetadataValue(metadata.source);
}

} // namespace

struct OutputService::Impl final {
private:
	friend class OutputService;
	// The immutable registration and the retained content have one lifetime.
	// Content operations update the bounded model and its projection together.
	class Channel final {
	public:
		explicit Channel(const OutputCreateChannelRequest& request)
			: id(request.channelId), label(request.label), owner(request.owner),
			  kind(request.kind), metadata(request.metadata) {}

		const std::string id;
		const std::string label;
		const OutputOwner owner;
		const EOutputChannelKind kind;
		const OutputChannelMetadata metadata;
		void Show(bool preserveFocus) noexcept
		{
			m_visible = true;
			m_lastShowPreservedFocus = preserveFocus;
		}
		void Hide() noexcept { m_visible = false; }
		[[nodiscard]] bool IsVisible() const noexcept { return m_visible; }

		[[nodiscard]] bool ContainsExactly(std::string_view value) const noexcept
		{
			return m_dropped == 0 && m_text == value;
		}

		[[nodiscard]] bool Empty() const noexcept { return ContainsExactly({}) && m_entries.empty(); }

		void Clear() noexcept
		{
			m_text.clear();
			m_entries.clear();
			m_projection.clear();
			m_dropped = 0;
		}

		void Write(std::string_view value, bool replace, std::size_t maximumBytes)
		{
			if (replace) {
				m_text = value;
				m_dropped = 0;
			} else {
				m_text += value;
			}
			KeepSuffix(m_text, maximumBytes, m_dropped);
			m_projection = m_text;
		}

		void AppendLog(const std::vector<OutputLogEntry>& entries, const OutputServiceLimits& channelLimits)
		{
			// End insertion never needs to relocate or assign an immutable entry.
			// Roll back the entire incoming batch if copying an entry fails.
			const auto previousSize = m_entries.size();
			try {
				std::ranges::copy(entries, std::back_inserter(m_entries));
			} catch (const std::exception&) {
				while (m_entries.size() > previousSize) m_entries.pop_back();
				throw;
			}
			while (m_entries.size() > channelLimits.maximumLogEntriesPerChannel) {
				DiscardFirstLogEntry();
			}
			auto bytes = std::accumulate(m_entries.begin(), m_entries.end(), std::size_t{},
				[](std::size_t size, const auto& entry) { return size + RenderLogEntry(entry).size(); });
			while (bytes > channelLimits.maximumTextBytesPerChannel && !m_entries.empty()) {
				bytes -= DiscardFirstLogEntry();
			}
			m_projection.clear();
			m_projection.reserve(bytes);
			for (const auto& entry : m_entries) m_projection += RenderLogEntry(entry);
		}

		void AppendSnapshotTo(std::vector<OutputChannelSnapshot>& destination) const
		{
			// SnapshotLocked reserves the complete vector before materializing
			// channels, so large immutable strings never move through temporaries.
			destination.emplace_back(id, label, owner, kind, metadata, m_visible, m_lastShowPreservedFocus,
				m_dropped, m_text, std::vector<OutputLogEntry>(m_entries.begin(), m_entries.end()), m_projection);
		}

	private:
		std::size_t DiscardFirstLogEntry()
		{
			const auto rendered = RenderLogEntry(m_entries.front());
			SaturatingAdd(m_dropped, CharacterCount(rendered));
			m_entries.pop_front();
			return rendered.size();
		}

		bool m_visible{};
		bool m_lastShowPreservedFocus{};
		std::uint64_t m_dropped{};
		std::string m_text;
		std::deque<OutputLogEntry> m_entries;
		std::string m_projection;
	};
	struct CompletedOperation final {
		const std::string fingerprint;
		const OutputOperationResult result;
	};
	struct OwnerGeneration final {
		std::uint64_t generation{};
		bool disposed{};
	};
	struct AcceptedCommitSubscription final {
		explicit AcceptedCommitSubscription(OutputAcceptedCommitListener callback) noexcept
			: listener(std::move(callback)) {}
		const OutputAcceptedCommitListener listener;
		std::uint64_t nextSequence{ 1 };
		EOutputAcceptedCommitFeedState state{ EOutputAcceptedCommitFeedState::Live };
		bool gapPending{};
		std::uint64_t gapFromSequence{};
		std::uint64_t gapToSequence{};
		bool stopPending{};
		bool sequenceExhausted{};
		bool callbackInFlight{};
	};

	std::mutex mutex;
	const OutputServiceLimits limits;
	std::condition_variable notificationDrained;
	OutputServiceNotificationDispatcher notificationDispatcher;
	std::map<std::string, Channel, std::less<>> channels;
	// Tombstones retain the most recently disposed generation, fencing late work from an old provider.
	std::map<std::string, OwnerGeneration, std::less<>> activeOwnerGenerations;
	std::optional<std::string> activeChannelId;
	std::map<std::string, CompletedOperation, std::less<>> completedOperations;
	std::deque<std::string> completedOperationOrder;
	std::deque<std::shared_ptr<const OutputAcceptedCommit>> acceptedCommitJournal;
	std::map<OutputAcceptedCommitSubscriptionId, std::shared_ptr<AcceptedCommitSubscription>> acceptedCommitSubscriptions;
	std::uint64_t revision{ 1 };
	std::uint64_t acceptedCommitSequence{};
	OutputAcceptedCommitSubscriptionId nextAcceptedCommitSubscriptionId{ 1 };
	bool drainingAcceptedCommits{};
	std::thread::id acceptedCommitDispatchThreadId;
	bool stopped{};
	OutputProviderHealthSnapshot health;

public:
	explicit Impl(OutputServiceLimits initialLimits)
		: limits(NormalizeLimits(std::move(initialLimits)))
		, notificationDispatcher(mutex, notificationDrained,
			OutputServiceNotificationDispatcher::Limits{
				.maximumSubscriptions = limits.maximumSubscriptions,
				.maximumPendingNotifications = limits.maximumPendingNotifications,
			})
	{
		health.kind = EOutputProviderKind::Cpp;
		health.factoryStatus = EOutputProviderFactoryStatus::Created;
		health.lifecycle = EOutputProviderLifecycle::Ready;
		health.initializationStage = EOutputProviderInitializationStage::Ready;
		health.compiledIn = true;
		health.available = true;
		health.counters.initializationAttempts = 1;
		health.currentRevision = revision;
	}

	[[nodiscard]] OutputOperationResult Current(const EOutputOperationStatus status, const EOutputOperationReason reason) const noexcept
	{
		return { status, reason, revision };
	}

	void RecordMutationAttemptLocked() noexcept
	{
		SaturatingIncrement(health.counters.mutationCalls);
	}

	void RecordPublicResultLocked(const OutputOperationResult& result, const bool countMutation) noexcept
	{
		health.hasLastOperation = true;
		health.lastOperationStatus = result.status;
		health.lastOperationReason = result.reason;
		health.lastOperationRevision = result.revision;
		health.currentRevision = revision;
		if (!countMutation) return;
		switch (result.status) {
		case EOutputOperationStatus::Succeeded:
			SaturatingIncrement(health.counters.acceptedOperations);
			break;
		case EOutputOperationStatus::Replayed:
			SaturatingIncrement(health.counters.replayedOperations);
			break;
		default:
			SaturatingIncrement(health.counters.rejectedOperations);
			break;
		}
	}

	void RememberLocked(std::string operationId, std::string fingerprint, const OutputOperationResult& result)
	{
		if (completedOperations.size() == limits.maximumRememberedOperations) {
			completedOperations.erase(completedOperationOrder.front());
			completedOperationOrder.pop_front();
		}
		completedOperationOrder.push_back(operationId);
		completedOperations.try_emplace(std::move(operationId), std::move(fingerprint), result);
	}

	[[nodiscard]] std::optional<OutputOperationResult> ReplayOrConflictLocked(const OutputOperation& operation,
		const std::string& fingerprint) const
	{
		const auto found = completedOperations.find(operation.operationId);
		if (found == completedOperations.end()) return std::nullopt;
		if (found->second.fingerprint != fingerprint) return Current(EOutputOperationStatus::Conflict, EOutputOperationReason::OperationIdConflict);
		auto result = found->second.result;
		result.status = EOutputOperationStatus::Replayed;
		return result;
	}

	static void SaturatingIncrement(std::uint64_t& value) noexcept
	{
		if (value != std::numeric_limits<std::uint64_t>::max()) ++value;
	}

	static void SaturatingAdd(std::uint64_t& value, const std::uint64_t amount) noexcept
	{
		const auto maximum = std::numeric_limits<std::uint64_t>::max();
		value = amount > maximum - value ? maximum : value + amount;
	}

	[[nodiscard]] bool QueueNotificationLocked(const EOutputChangeKind kind, const std::optional<std::string>& channelId) noexcept
	{
		return notificationDispatcher.QueueLocked(revision, kind, channelId, activeChannelId);
	}

	[[nodiscard]] bool EnsureAcceptedCommitDrainLocked() noexcept
	{
		if (acceptedCommitSubscriptions.empty() || drainingAcceptedCommits) return false;
		drainingAcceptedCommits = true;
		return true;
	}

	void MarkAcceptedCommitGapLocked(const std::uint64_t firstMissingSequence, const std::uint64_t lastMissingSequence) noexcept
	{
		if (firstMissingSequence > lastMissingSequence) return;
		for (const auto& [ignoredId, subscription] : acceptedCommitSubscriptions) {
			(void)ignoredId;
			if (!subscription || subscription->state != EOutputAcceptedCommitFeedState::Live) continue;
			if (subscription->nextSequence > lastMissingSequence) continue;
			const auto effectiveFirst = std::max(subscription->nextSequence, firstMissingSequence);
			if (!subscription->gapPending) {
				subscription->gapPending = true;
				subscription->gapFromSequence = effectiveFirst;
				subscription->gapToSequence = lastMissingSequence;
			} else {
				subscription->gapFromSequence = std::min(subscription->gapFromSequence, effectiveFirst);
				subscription->gapToSequence = std::max(subscription->gapToSequence, lastMissingSequence);
			}
		}
	}

	static void AdvanceSequence(std::uint64_t& sequence) noexcept
	{
		if (sequence != std::numeric_limits<std::uint64_t>::max()) ++sequence;
	}

	[[nodiscard]] std::shared_ptr<const OutputAcceptedCommit> FindAcceptedCommitLocked(const std::uint64_t sequence) const noexcept
	{
		const auto found = std::lower_bound(acceptedCommitJournal.begin(), acceptedCommitJournal.end(), sequence,
			[](const auto& commit, const std::uint64_t value) { return commit->sequence < value; });
		return found != acceptedCommitJournal.end() && (*found)->sequence == sequence ? *found : nullptr;
	}

	void PruneAcceptedCommitJournalLocked() noexcept
	{
		std::uint64_t minimumNextSequence = std::numeric_limits<std::uint64_t>::max();
		bool hasLiveConsumer{};
		for (const auto& [ignoredId, subscription] : acceptedCommitSubscriptions) {
			(void)ignoredId;
			if (!subscription || subscription->state != EOutputAcceptedCommitFeedState::Live || subscription->sequenceExhausted) continue;
			hasLiveConsumer = true;
			minimumNextSequence = std::min(minimumNextSequence, subscription->nextSequence);
		}
		if (!hasLiveConsumer) {
			acceptedCommitJournal.clear();
			return;
		}
		while (!acceptedCommitJournal.empty() && acceptedCommitJournal.front()->sequence < minimumNextSequence) {
			acceptedCommitJournal.pop_front();
		}
	}

	void PublishAcceptedCommitGapLocked(const std::uint64_t firstMissingSequence, const std::uint64_t lastMissingSequence,
		bool& drain) noexcept
	{
		MarkAcceptedCommitGapLocked(firstMissingSequence, lastMissingSequence);
		drain = EnsureAcceptedCommitDrainLocked() || drain;
	}

	template <typename Request>
	void PublishAcceptedCommitLocked(const EOutputAcceptedCommitKind kind, const Request& request,
		const OutputOperationResult& result, bool& drain) noexcept
	{
		const auto maximumSequence = std::numeric_limits<std::uint64_t>::max();
		if (acceptedCommitSequence == maximumSequence) {
			PublishAcceptedCommitGapLocked(maximumSequence, maximumSequence, drain);
			return;
		}
		const auto sequence = acceptedCommitSequence + 1;
		// The bootstrap is future-only, so there is no reason to retain copied
		// requests until a consumer exists.
		if (acceptedCommitSubscriptions.empty()) {
			acceptedCommitSequence = sequence;
			return;
		}
		std::optional<std::uint64_t> evictedSequence;
		if (acceptedCommitJournal.size() >= limits.maximumAcceptedCommitFeedEntries) {
			evictedSequence = acceptedCommitJournal.front()->sequence;
			acceptedCommitJournal.pop_front();
		}
		acceptedCommitSequence = sequence;
		try {
			acceptedCommitJournal.push_back(std::make_shared<const OutputAcceptedCommit>(sequence, kind, request, result));
		} catch (const std::exception&) {
			// The model commit is already accepted. Make every affected live
			// subscriber resnapshot rather than silently losing this sequence.
			const auto firstMissing = evictedSequence.value_or(sequence);
			PublishAcceptedCommitGapLocked(firstMissing, sequence, drain);
			return;
		}
		if (evictedSequence) PublishAcceptedCommitGapLocked(*evictedSequence, *evictedSequence, drain);
		else drain = EnsureAcceptedCommitDrainLocked() || drain;
	}

	void StopAcceptedCommitSubscriptionsLocked(bool& drain) noexcept
	{
		for (const auto& [ignoredId, subscription] : acceptedCommitSubscriptions) {
			(void)ignoredId;
			if (!subscription || subscription->state != EOutputAcceptedCommitFeedState::Live) continue;
			// Stop is ordered after every already accepted commit. A subscriber
			// with a pending gap still receives that stronger terminal instead.
			subscription->stopPending = true;
		}
		drain = EnsureAcceptedCommitDrainLocked() || drain;
	}

	[[nodiscard]] bool WaitForNotificationDrain() noexcept
	{
		std::unique_lock lock(mutex);
		if (notificationDispatcher.IsDispatchThreadLocked()
			|| (drainingAcceptedCommits && acceptedCommitDispatchThreadId == std::this_thread::get_id())) return true;
		try {
			notificationDrained.wait(lock, [this] {
				return !notificationDispatcher.IsDrainingLocked() && !drainingAcceptedCommits;
			});
		}
		catch (const std::system_error&) {
			return notificationDispatcher.IsDrainingLocked() || drainingAcceptedCommits;
		}
		return false;
	}

	void DrainNotifications() noexcept
	{
		notificationDispatcher.Drain();
	}


	void SelectFallbackLocked()
	{
		if (activeChannelId && channels.contains(*activeChannelId)) return;
		const auto visible = std::find_if(channels.begin(), channels.end(), [](const auto& value) { return value.second.IsVisible(); });
		if (visible != channels.end()) {
			activeChannelId = visible->first;
		} else if (!channels.empty()) {
			activeChannelId = channels.begin()->first;
		} else {
			activeChannelId.reset();
		}
	}

	void DrainAcceptedCommits() noexcept
	{
		{
			std::lock_guard lock(mutex);
			if (!drainingAcceptedCommits || acceptedCommitDispatchThreadId != std::thread::id{}) return;
			acceptedCommitDispatchThreadId = std::this_thread::get_id();
		}
		for (;;) {
			std::shared_ptr<AcceptedCommitSubscription> subscription;
			OutputAcceptedCommitSubscriptionId subscriptionId{};
			std::optional<OutputAcceptedCommitEvent> event;
			{
				std::unique_lock lock(mutex);
				for (const auto& [id, candidate] : acceptedCommitSubscriptions) {
					if (!candidate || candidate->callbackInFlight) continue;
					if (candidate->state == EOutputAcceptedCommitFeedState::Gap) continue;
					const auto publishGap = [&]() noexcept {
						event.emplace(OutputAcceptedCommitEvent::Gap(candidate->gapFromSequence, candidate->gapToSequence));
						candidate->gapPending = false;
						candidate->state = EOutputAcceptedCommitFeedState::Gap;
					};
					if (candidate->state == EOutputAcceptedCommitFeedState::Stopped) {
						event.emplace(OutputAcceptedCommitEvent::Stopped(acceptedCommitSequence));
					} else if (candidate->gapPending && candidate->nextSequence >= candidate->gapFromSequence) {
						// Earlier retained commits drain before the first missing sequence.
						publishGap();
					} else if (candidate->gapPending || (!candidate->sequenceExhausted
						&& candidate->nextSequence <= acceptedCommitSequence)) {
						auto commit = FindAcceptedCommitLocked(candidate->nextSequence);
						if (commit) {
							event.emplace(OutputAcceptedCommitEvent::Live(std::move(commit)));
							if (candidate->nextSequence == std::numeric_limits<std::uint64_t>::max()) {
								candidate->sequenceExhausted = true;
							} else {
								AdvanceSequence(candidate->nextSequence);
							}
						} else {
							candidate->gapFromSequence = candidate->nextSequence;
							candidate->gapToSequence = std::max(candidate->gapToSequence, acceptedCommitSequence);
							publishGap();
						}
					} else if (candidate->stopPending) {
						candidate->state = EOutputAcceptedCommitFeedState::Stopped;
						candidate->stopPending = false;
						event.emplace(OutputAcceptedCommitEvent::Stopped(acceptedCommitSequence));
					} else {
						continue;
					}
					candidate->callbackInFlight = true;
					subscriptionId = id;
					subscription = candidate;
					break;
				}
				if (!event) {
					// Never allocate a second map at the noexcept stop boundary.
					// A capture can unsubscribe another entry while being retired.
					while (stopped && !acceptedCommitSubscriptions.empty()) {
						{
							auto retired = acceptedCommitSubscriptions.extract(acceptedCommitSubscriptions.begin());
							lock.unlock();
						}
						lock.lock();
					}
					drainingAcceptedCommits = false;
					acceptedCommitDispatchThreadId = {};
					notificationDrained.notify_all();
					return;
				}
			}
			const auto terminalEvent = event->state != EOutputAcceptedCommitFeedState::Live;
			// One retained subscription owns the whole callback lifetime,
			// including a concurrent disconnect or a reentrant Stop.
			(void)platform::foundation::CallbackBoundary::Try([&] { subscription->listener(*event); });
			{
				std::lock_guard lock(mutex);
				if (subscription) {
					subscription->callbackInFlight = false;
					const auto found = acceptedCommitSubscriptions.find(subscriptionId);
					if (terminalEvent && found != acceptedCommitSubscriptions.end() && found->second == subscription) {
						acceptedCommitSubscriptions.erase(found);
					}
				}
				PruneAcceptedCommitJournalLocked();
			}
		}
	}

	[[nodiscard]] OutputServiceSnapshot SnapshotLocked() const
	{
		std::vector<OutputChannelSnapshot> result;
		result.reserve(channels.size());
		for (const auto& item : channels) item.second.AppendSnapshotTo(result);
		return { revision, stopped, notificationDispatcher.DroppedNotificationCountLocked(), activeChannelId, std::move(result) };
	}

	template <typename Request, typename Fingerprint, typename Mutate>
	OutputOperationResult Apply(const Request& request, Fingerprint makeFingerprint, Mutate mutate)
	{
		bool drain{};
		bool acceptedCommitDrain{};
		OutputOperationResult result;
		{
			std::lock_guard lock(mutex);
			RecordMutationAttemptLocked();
			if (stopped) {
				result = Current(EOutputOperationStatus::Stopped, EOutputOperationReason::None);
			} else if (!IsValidOutputOperationId(request.operation.operationId)) {
				result = Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidOperationId);
			} else {
				const auto fingerprint = makeFingerprint(request);
				if (const auto replay = ReplayOrConflictLocked(request.operation, fingerprint)) {
					result = *replay;
				} else if (request.operation.expectedRevision && *request.operation.expectedRevision != revision) {
					result = Current(EOutputOperationStatus::StaleRevision, EOutputOperationReason::ExpectedRevisionMismatch);
				} else {
					result = mutate(*this, fingerprint, drain, acceptedCommitDrain);
				}
			}
			RecordPublicResultLocked(result, true);
		}
		if (drain) DrainNotifications();
		if (acceptedCommitDrain) DrainAcceptedCommits();
		return result;
	}

	OutputOperationResult ValidateOwnedChannel(const OutputOwner& owner, const std::string& channelId,
		const EOutputChannelKind expectedKind, Channel*& channel)
	{
		if (!owner.IsValid()) return Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidOwner);
		if (!IsValidOutputStableId(channelId)) return Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidChannelId);
		const auto found = channels.find(channelId);
		if (found == channels.end()) return Current(EOutputOperationStatus::NotApplicable, EOutputOperationReason::ChannelNotFound);
		if (found->second.owner != owner) return Current(EOutputOperationStatus::Conflict, EOutputOperationReason::OwnerGenerationConflict);
		if (found->second.kind != expectedKind) return Current(EOutputOperationStatus::Rejected, EOutputOperationReason::ChannelKindMismatch);
		channel = &found->second;
		return Current(EOutputOperationStatus::Succeeded, EOutputOperationReason::None);
	}

	template <typename Request>
	[[nodiscard]] OutputOperationResult FinalizeAcceptedCommitLocked(const EOutputAcceptedCommitKind kind, const Request& request,
		const std::string& fingerprint, const EOutputChangeKind changeKind, const std::optional<std::string>& channelId,
		bool& notificationDrain, bool& acceptedCommitDrain)
	{
		++revision;
		const auto result = Current(EOutputOperationStatus::Succeeded, EOutputOperationReason::None);
		RememberLocked(request.operation.operationId, fingerprint, result);
		PublishAcceptedCommitLocked(kind, request, result, acceptedCommitDrain);
		notificationDrain = QueueNotificationLocked(changeKind, channelId);
		return result;
	}
};

bool OutputOwner::IsValid() const noexcept
{
	return m_generation != 0 && IsValidOutputStableId(m_id);
}

OutputService::OutputService(OutputServiceLimits limits)
	: m_impl(std::make_unique<Impl>(std::move(limits)))
{
}

OutputService::~OutputService()
{
	(void)Stop();
}

bool IsValidOutputStableId(const std::string_view value) noexcept
{
	if (value.empty() || value.size() > kMaximumOutputStableIdBytes || !IsValidUtf8(value, false)) return false;
	return std::none_of(value.begin(), value.end(), [](const unsigned char character) {
		return character <= 0x20 || character == 0x7f;
	});
}

bool IsValidOutputOperationId(const std::string_view value) noexcept
{
	return IsValidOutputStableId(value);
}

namespace {

template <typename Channel>
bool IsOwnedChannel(const Channel& channel, const OutputOwner& owner) noexcept
{
	return channel.owner == owner;
}

std::string CreateFingerprint(const OutputCreateChannelRequest& request)
{
	std::string fingerprint("create;");
	AppendOperation(fingerprint, request.operation); AppendOwner(fingerprint, request.owner); AppendToken(fingerprint, request.channelId);
	AppendToken(fingerprint, request.label); AppendToken(fingerprint, std::to_string(static_cast<unsigned>(request.kind))); AppendMetadata(fingerprint, request.metadata);
	return fingerprint;
}

std::string TextFingerprint(const char* verb, const OutputTextMutationRequest& request)
{
	std::string fingerprint(verb); fingerprint.push_back(';'); AppendOperation(fingerprint, request.operation); AppendOwner(fingerprint, request.owner);
	AppendToken(fingerprint, request.channelId); AppendToken(fingerprint, request.text); return fingerprint;
}

std::string ChannelFingerprint(const char* verb, const OutputChannelMutationRequest& request)
{
	std::string fingerprint(verb); fingerprint.push_back(';'); AppendOperation(fingerprint, request.operation); AppendOwner(fingerprint, request.owner);
	AppendToken(fingerprint, request.channelId); return fingerprint;
}

} // namespace

OutputOperationResult OutputService::CreateChannel(const OutputCreateChannelRequest& request)
{
	return m_impl->Apply(request, CreateFingerprint, [&](Impl& impl, const std::string& fingerprint, bool& drain, bool& acceptedCommitDrain) {
		if (!request.owner.IsValid()) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidOwner);
		if (!IsValidOutputStableId(request.channelId)) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidChannelId);
		if (request.label.empty() || request.label.size() > kMaximumLabelBytes || !IsValidUtf8(request.label, false)) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidLabel);
		if (!IsValidMetadata(request.metadata)) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidMetadata);
		const auto existingGeneration = impl.activeOwnerGenerations.find(request.owner.Id());
		if (existingGeneration == impl.activeOwnerGenerations.end()
			&& impl.activeOwnerGenerations.size() >= impl.limits.maximumOwners) {
			return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::OwnerLimitExceeded);
		}
		bool adoptsNewGeneration = false;
		std::size_t replacedOwnerChannels = 0;
		if (existingGeneration != impl.activeOwnerGenerations.end()) {
			if (request.owner.Generation() < existingGeneration->second.generation
				|| (request.owner.Generation() == existingGeneration->second.generation && existingGeneration->second.disposed)) {
				return impl.Current(EOutputOperationStatus::Conflict, EOutputOperationReason::OwnerGenerationConflict);
			}
			adoptsNewGeneration = request.owner.Generation() > existingGeneration->second.generation;
			if (adoptsNewGeneration) {
				replacedOwnerChannels = static_cast<std::size_t>(std::count_if(
					impl.channels.begin(), impl.channels.end(), [&request](const auto& entry) {
						return entry.second.owner.Id() == request.owner.Id();
					}));
			}
		}
		const auto existingChannel = impl.channels.find(request.channelId);
		if (existingChannel != impl.channels.end()
			&& !(adoptsNewGeneration && existingChannel->second.owner.Id() == request.owner.Id())) {
			return impl.Current(EOutputOperationStatus::Conflict, EOutputOperationReason::InvalidChannelId);
		}
		if (impl.channels.size() - replacedOwnerChannels >= impl.limits.maximumChannels) {
			return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::ChannelLimitExceeded);
		}
		if (impl.revision == std::numeric_limits<std::uint64_t>::max()) return impl.Current(EOutputOperationStatus::RevisionExhausted, EOutputOperationReason::None);
		if (adoptsNewGeneration) {
			for (auto channel = impl.channels.begin(); channel != impl.channels.end();) {
				if (channel->second.owner.Id() == request.owner.Id()) channel = impl.channels.erase(channel);
				else ++channel;
			}
			impl.activeChannelId.reset();
			impl.SelectFallbackLocked();
		}
		impl.activeOwnerGenerations.insert_or_assign(request.owner.Id(), Impl::OwnerGeneration{ .generation = request.owner.Generation() });
		impl.channels.try_emplace(request.channelId, request);
		impl.SelectFallbackLocked();
		return impl.FinalizeAcceptedCommitLocked(EOutputAcceptedCommitKind::CreateChannel, request, fingerprint,
			EOutputChangeKind::ChannelCreated, request.channelId, drain, acceptedCommitDrain);
	});
}

OutputOperationResult OutputService::AppendOutput(const OutputTextMutationRequest& request)
{
	return m_impl->Apply(request, [](const auto& value) { return TextFingerprint("append-output", value); }, [&](Impl& impl, const std::string& fingerprint, bool& drain, bool& acceptedCommitDrain) {
		if (!IsValidBoundedText(request.text, impl.limits.maximumPayloadBytes)) return impl.Current(EOutputOperationStatus::Rejected, request.text.size() > impl.limits.maximumPayloadBytes ? EOutputOperationReason::PayloadLimitExceeded : EOutputOperationReason::InvalidPayload);
		Impl::Channel* channel{}; const auto valid = impl.ValidateOwnedChannel(request.owner, request.channelId, EOutputChannelKind::Output, channel); if (!valid.Succeeded()) return valid;
		if (request.text.empty()) return impl.Current(EOutputOperationStatus::NotApplicable, EOutputOperationReason::None);
		if (impl.revision == std::numeric_limits<std::uint64_t>::max()) return impl.Current(EOutputOperationStatus::RevisionExhausted, EOutputOperationReason::None);
		channel->Write(request.text, false, impl.limits.maximumTextBytesPerChannel);
		return impl.FinalizeAcceptedCommitLocked(EOutputAcceptedCommitKind::AppendOutput, request, fingerprint,
			EOutputChangeKind::ContentAppended, request.channelId, drain, acceptedCommitDrain);
	});
}

OutputOperationResult OutputService::ReplaceOutput(const OutputTextMutationRequest& request)
{
	return m_impl->Apply(request, [](const auto& value) { return TextFingerprint("replace-output", value); }, [&](Impl& impl, const std::string& fingerprint, bool& drain, bool& acceptedCommitDrain) {
		if (!IsValidBoundedText(request.text, impl.limits.maximumPayloadBytes)) return impl.Current(EOutputOperationStatus::Rejected, request.text.size() > impl.limits.maximumPayloadBytes ? EOutputOperationReason::PayloadLimitExceeded : EOutputOperationReason::InvalidPayload);
		Impl::Channel* channel{}; const auto valid = impl.ValidateOwnedChannel(request.owner, request.channelId, EOutputChannelKind::Output, channel); if (!valid.Succeeded()) return valid;
		if (channel->ContainsExactly(request.text)) return impl.Current(EOutputOperationStatus::NotApplicable, EOutputOperationReason::None);
		if (impl.revision == std::numeric_limits<std::uint64_t>::max()) return impl.Current(EOutputOperationStatus::RevisionExhausted, EOutputOperationReason::None);
		channel->Write(request.text, true, impl.limits.maximumTextBytesPerChannel);
		return impl.FinalizeAcceptedCommitLocked(EOutputAcceptedCommitKind::ReplaceOutput, request, fingerprint,
			EOutputChangeKind::ContentReplaced, request.channelId, drain, acceptedCommitDrain);
	});
}

OutputOperationResult OutputService::AppendLog(const OutputLogMutationRequest& request)
{
	return m_impl->Apply(request, [](const auto& value) {
		std::string fingerprint("append-log;"); AppendOperation(fingerprint, value.operation); AppendOwner(fingerprint, value.owner); AppendToken(fingerprint, value.channelId); for (const auto& entry : value.entries) { AppendToken(fingerprint, std::to_string(static_cast<unsigned>(entry.level))); AppendToken(fingerprint, entry.message); AppendToken(fingerprint, entry.source.value_or("")); } return fingerprint;
	}, [&](Impl& impl, const std::string& fingerprint, bool& drain, bool& acceptedCommitDrain) {
		if (request.entries.empty()) return impl.Current(EOutputOperationStatus::NotApplicable, EOutputOperationReason::None);
		if (request.entries.size() > impl.limits.maximumLogEntriesPerChannel) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::LogEntryLimitExceeded);
		std::size_t payloadBytes{};
		for (const auto& entry : request.entries) {
			payloadBytes += entry.message.size() + (entry.source ? entry.source->size() : 0);
			if (!IsValidBoundedText(entry.message, impl.limits.maximumPayloadBytes) || entry.message.empty() || !IsValidMetadataValue(entry.source)) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidPayload);
			if (payloadBytes > impl.limits.maximumPayloadBytes) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::PayloadLimitExceeded);
		}
		Impl::Channel* channel{}; const auto valid = impl.ValidateOwnedChannel(request.owner, request.channelId, EOutputChannelKind::Log, channel); if (!valid.Succeeded()) return valid;
		if (impl.revision == std::numeric_limits<std::uint64_t>::max()) return impl.Current(EOutputOperationStatus::RevisionExhausted, EOutputOperationReason::None);
		channel->AppendLog(request.entries, impl.limits);
		return impl.FinalizeAcceptedCommitLocked(EOutputAcceptedCommitKind::AppendLog, request, fingerprint,
			EOutputChangeKind::ContentAppended, request.channelId, drain, acceptedCommitDrain);
	});
}

OutputOperationResult OutputService::Clear(const OutputChannelMutationRequest& request)
{
	return m_impl->Apply(request, [](const auto& value) { return ChannelFingerprint("clear", value); }, [&](Impl& impl, const std::string& fingerprint, bool& drain, bool& acceptedCommitDrain) {
		if (!request.owner.IsValid()) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidOwner);
		if (!IsValidOutputStableId(request.channelId)) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidChannelId);
		const auto found = impl.channels.find(request.channelId); if (found == impl.channels.end()) return impl.Current(EOutputOperationStatus::NotApplicable, EOutputOperationReason::ChannelNotFound); if (!IsOwnedChannel(found->second, request.owner)) return impl.Current(EOutputOperationStatus::Conflict, EOutputOperationReason::OwnerGenerationConflict);
		auto& channel = found->second; if (channel.Empty()) return impl.Current(EOutputOperationStatus::NotApplicable, EOutputOperationReason::None);
		if (impl.revision == std::numeric_limits<std::uint64_t>::max()) return impl.Current(EOutputOperationStatus::RevisionExhausted, EOutputOperationReason::None);
		channel.Clear();
		return impl.FinalizeAcceptedCommitLocked(EOutputAcceptedCommitKind::Clear, request, fingerprint,
			EOutputChangeKind::ContentCleared, request.channelId, drain, acceptedCommitDrain);
	});
}

OutputOperationResult OutputService::Show(const OutputShowChannelRequest& request)
{
	return m_impl->Apply(request, [](const auto& value) { std::string fingerprint("show;"); AppendOperation(fingerprint, value.operation); AppendOwner(fingerprint, value.owner); AppendToken(fingerprint, value.channelId); AppendToken(fingerprint, value.preserveFocus ? "1" : "0"); return fingerprint; }, [&](Impl& impl, const std::string& fingerprint, bool& drain, bool& acceptedCommitDrain) {
		if (!request.owner.IsValid()) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidOwner); if (!IsValidOutputStableId(request.channelId)) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidChannelId);
		const auto found = impl.channels.find(request.channelId); if (found == impl.channels.end()) return impl.Current(EOutputOperationStatus::NotApplicable, EOutputOperationReason::ChannelNotFound); if (!IsOwnedChannel(found->second, request.owner)) return impl.Current(EOutputOperationStatus::Conflict, EOutputOperationReason::OwnerGenerationConflict);
		if (impl.revision == std::numeric_limits<std::uint64_t>::max()) return impl.Current(EOutputOperationStatus::RevisionExhausted, EOutputOperationReason::None);
		found->second.Show(request.preserveFocus);
		impl.activeChannelId = request.channelId;
		return impl.FinalizeAcceptedCommitLocked(EOutputAcceptedCommitKind::Show, request, fingerprint,
			EOutputChangeKind::ChannelShown, request.channelId, drain, acceptedCommitDrain);
	});
}

OutputOperationResult OutputService::Hide(const OutputChannelMutationRequest& request)
{
	return m_impl->Apply(request, [](const auto& value) { return ChannelFingerprint("hide", value); }, [&](Impl& impl, const std::string& fingerprint, bool& drain, bool& acceptedCommitDrain) {
		if (!request.owner.IsValid()) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidOwner); if (!IsValidOutputStableId(request.channelId)) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidChannelId);
		const auto found = impl.channels.find(request.channelId); if (found == impl.channels.end()) return impl.Current(EOutputOperationStatus::NotApplicable, EOutputOperationReason::ChannelNotFound); if (!IsOwnedChannel(found->second, request.owner)) return impl.Current(EOutputOperationStatus::Conflict, EOutputOperationReason::OwnerGenerationConflict);
		if (!found->second.IsVisible()) return impl.Current(EOutputOperationStatus::NotApplicable, EOutputOperationReason::None); if (impl.revision == std::numeric_limits<std::uint64_t>::max()) return impl.Current(EOutputOperationStatus::RevisionExhausted, EOutputOperationReason::None);
		found->second.Hide();
		if (impl.activeChannelId && *impl.activeChannelId == request.channelId) { impl.activeChannelId.reset(); impl.SelectFallbackLocked(); }
		return impl.FinalizeAcceptedCommitLocked(EOutputAcceptedCommitKind::Hide, request, fingerprint,
			EOutputChangeKind::ChannelHidden, request.channelId, drain, acceptedCommitDrain);
	});
}

OutputOperationResult OutputService::Dispose(const OutputChannelMutationRequest& request)
{
	return m_impl->Apply(request, [](const auto& value) { return ChannelFingerprint("dispose", value); }, [&](Impl& impl, const std::string& fingerprint, bool& drain, bool& acceptedCommitDrain) {
		if (!request.owner.IsValid()) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidOwner); if (!IsValidOutputStableId(request.channelId)) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidChannelId);
		const auto found = impl.channels.find(request.channelId); if (found == impl.channels.end()) return impl.Current(EOutputOperationStatus::NotApplicable, EOutputOperationReason::ChannelNotFound); if (!IsOwnedChannel(found->second, request.owner)) return impl.Current(EOutputOperationStatus::Conflict, EOutputOperationReason::OwnerGenerationConflict); if (impl.revision == std::numeric_limits<std::uint64_t>::max()) return impl.Current(EOutputOperationStatus::RevisionExhausted, EOutputOperationReason::None);
		impl.channels.erase(found); if (impl.activeChannelId && *impl.activeChannelId == request.channelId) { impl.activeChannelId.reset(); impl.SelectFallbackLocked(); }
		return impl.FinalizeAcceptedCommitLocked(EOutputAcceptedCommitKind::Dispose, request, fingerprint,
			EOutputChangeKind::ChannelDisposed, request.channelId, drain, acceptedCommitDrain);
	});
}

OutputOperationResult OutputService::DisposeOwner(const OutputDisposeOwnerRequest& request)
{
	return m_impl->Apply(request, [](const auto& value) { std::string fingerprint("dispose-owner;"); AppendOperation(fingerprint, value.operation); AppendOwner(fingerprint, value.owner); return fingerprint; }, [&](Impl& impl, const std::string& fingerprint, bool& drain, bool& acceptedCommitDrain) {
		if (!request.owner.IsValid()) return impl.Current(EOutputOperationStatus::Rejected, EOutputOperationReason::InvalidOwner); const auto active = impl.activeOwnerGenerations.find(request.owner.Id()); if (active == impl.activeOwnerGenerations.end() || active->second.disposed) return impl.Current(EOutputOperationStatus::NotApplicable, EOutputOperationReason::ChannelNotFound); if (active->second.generation != request.owner.Generation()) return impl.Current(EOutputOperationStatus::Conflict, EOutputOperationReason::OwnerGenerationConflict); if (impl.revision == std::numeric_limits<std::uint64_t>::max()) return impl.Current(EOutputOperationStatus::RevisionExhausted, EOutputOperationReason::None);
		for (auto iterator = impl.channels.begin(); iterator != impl.channels.end();) { if (iterator->second.owner == request.owner) iterator = impl.channels.erase(iterator); else ++iterator; }
		active->second.disposed = true; impl.activeChannelId.reset(); impl.SelectFallbackLocked();
		return impl.FinalizeAcceptedCommitLocked(EOutputAcceptedCommitKind::DisposeOwner, request, fingerprint,
			EOutputChangeKind::OwnerDisposed, std::nullopt, drain, acceptedCommitDrain);
	});
}

OutputOperationResult OutputService::Stop() noexcept
{
	OutputServiceNotificationDispatcher::RetiredListeners retired;
	OutputOperationResult result;
	bool acceptedCommitDrain{};
	{
		std::lock_guard lock(m_impl->mutex);
		Impl::SaturatingIncrement(m_impl->health.counters.stopCalls);
		if (m_impl->stopped) {
			result = m_impl->Current(EOutputOperationStatus::Succeeded, EOutputOperationReason::None);
		} else {
			m_impl->channels.clear();
			m_impl->activeOwnerGenerations.clear();
			m_impl->activeChannelId.reset();
			m_impl->completedOperations.clear();
			m_impl->completedOperationOrder.clear();
			retired = m_impl->notificationDispatcher.StopLocked();
			m_impl->StopAcceptedCommitSubscriptionsLocked(acceptedCommitDrain);
			m_impl->stopped = true;
			// At the terminal counter value we cannot publish another revision, but Stop still must close the service.
			if (m_impl->revision != std::numeric_limits<std::uint64_t>::max()) ++m_impl->revision;
			result = m_impl->Current(EOutputOperationStatus::Succeeded, EOutputOperationReason::None);
		}
		m_impl->RecordPublicResultLocked(result, false);
	}
	retired.reset();
	if (acceptedCommitDrain) m_impl->DrainAcceptedCommits();
	result.callbackDrainDeferred = m_impl->WaitForNotificationDrain();
	return result;
}

OutputProviderHealthSnapshot OutputService::Health() const noexcept
{
	std::lock_guard lock(m_impl->mutex);
	auto health = m_impl->health;
	health.lifecycle = m_impl->stopped
		? EOutputProviderLifecycle::Stopped
		: EOutputProviderLifecycle::Ready;
	health.available = !m_impl->stopped;
	health.currentRevision = m_impl->revision;
	health.counters.advisoryDroppedNotifications =
		m_impl->notificationDispatcher.DroppedNotificationCountLocked();
	health.counters.advisoryListenerFailures =
		m_impl->notificationDispatcher.ListenerFailureCountLocked();
	return health;
}

OutputServiceSnapshot OutputService::Snapshot() const
{
	std::lock_guard lock(m_impl->mutex);
	Impl::SaturatingIncrement(m_impl->health.counters.snapshotCalls);
	m_impl->health.currentRevision = m_impl->revision;
	return m_impl->SnapshotLocked();
}

OutputSubscription OutputService::Observe(OutputServiceListener listener)
{
	return m_impl->notificationDispatcher.Observe(std::move(listener));
}

std::optional<OutputAcceptedCommitBootstrap> OutputService::SubscribeAcceptedCommits(OutputAcceptedCommitListener listener)
{
	if (!listener) return std::nullopt;
	std::shared_ptr<Impl::AcceptedCommitSubscription> subscription;
	try {
		subscription = std::make_shared<Impl::AcceptedCommitSubscription>(std::move(listener));
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped || m_impl->acceptedCommitSubscriptions.size() >= m_impl->limits.maximumSubscriptions
			|| m_impl->nextAcceptedCommitSubscriptionId == 0) return std::nullopt;
		const auto subscriptionId = m_impl->nextAcceptedCommitSubscriptionId++;
		const auto cursor = OutputAcceptedCommitCursor{ .sequence = m_impl->acceptedCommitSequence };
		// Prepare the fallible snapshot before publishing the registration.
		// Once admitted, the receipt must be transferable without a copy.
		static_assert(std::is_nothrow_move_constructible_v<OutputAcceptedCommitBootstrap>);
		auto snapshot = m_impl->SnapshotLocked();
		subscription->nextSequence = cursor.sequence;
		if (subscription->nextSequence == std::numeric_limits<std::uint64_t>::max()) subscription->sequenceExhausted = true;
		else Impl::AdvanceSequence(subscription->nextSequence);
		m_impl->acceptedCommitSubscriptions.emplace(subscriptionId, subscription);
		m_impl->PruneAcceptedCommitJournalLocked();
		return OutputAcceptedCommitBootstrap{ std::move(snapshot), cursor, subscriptionId };
	} catch (const std::exception&) {
		return std::nullopt;
	}
}

void OutputService::UnsubscribeAcceptedCommits(const OutputAcceptedCommitSubscriptionId subscriptionId) noexcept
{
	// Release a disconnected listener only after the journal is consistent
	// and unlocked. Capture destructors may inspect the service.
	decltype(m_impl->acceptedCommitSubscriptions)::node_type retired;
	std::lock_guard lock(m_impl->mutex);
	retired = m_impl->acceptedCommitSubscriptions.extract(subscriptionId);
	m_impl->PruneAcceptedCommitJournalLocked();
}

} // namespace workbench::output
