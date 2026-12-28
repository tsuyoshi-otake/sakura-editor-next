/*! @file */
#include <sakura/harnessbridge/HarnessBridgeBroker.h>

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <condition_variable>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <new>
#include <stdexcept>

namespace platform::harnessbridge {

namespace {

enum class MessageDedupeState : std::uint8_t {
	Pending,
	Inflight,
	Acknowledged,
	Rejected,
};

} // namespace

class CHarnessBridgeBroker::EndpointState final {
	friend class CHarnessBridgeBroker;
public:
	EndpointState(const HarnessEndpointRegistration& endpoint, const HarnessBridgeTargetDescriptor& target,
		std::size_t limit)
		: registration(endpoint.EndpointId(), endpoint.DisplayName(), endpoint.Scope(), endpoint.Grants(),
			  (std::min)(endpoint.MaximumQueue(), limit)), authority(target) {}

private:
	const HarnessEndpointRegistration registration;
	HarnessBridgeTargetDescriptor authority;
	std::list<HarnessMessageDelivery> queued;
	std::list<HarnessMessageDelivery> inflight;
	std::size_t queuedBytes = 0;
	std::size_t inflightBytes = 0;
};

class CHarnessBridgeBroker::MessageDedupeRecord final {
	friend class CHarnessBridgeBroker;
public:
	MessageDedupeRecord(const HarnessMessage& message, const std::array<std::uint8_t, 32>& digest)
		: sender(message.Sender()), recipient(message.Recipient()), runId(message.RunId()), replyTo(message.ReplyTo()),
		  hopCount(message.HopCount()), type(message.Type()), deadline(message.Deadline()),
		  payloadBytes(message.Payload().size()), payloadDigest(digest) {}

private:
	const HarnessEndpointId sender;
	const HarnessEndpointId recipient;
	const HarnessRunId runId;
	const HarnessMessageId replyTo;
	const std::uint8_t hopCount;
	const std::string type;
	const std::chrono::steady_clock::time_point deadline;
	const std::size_t payloadBytes;
	const std::array<std::uint8_t, 32> payloadDigest;
	MessageDedupeState state = MessageDedupeState::Pending;
};

// The broker keeps terminal results and bounded dedupe history across restarts.
// All queues, wait predicates and lifecycle transitions share one lock.
class CHarnessBridgeBroker::Session final {
	friend class CHarnessBridgeBroker;
	std::mutex mutex;
	std::condition_variable condition;
	EHarnessBrokerState state = EHarnessBrokerState::Stopped;
	std::uint64_t stopRevision = 0;
	std::map<HarnessEndpointId, EndpointState> endpoints;
	std::map<HarnessMessageId, MessageDedupeRecord> messageRecords;
	std::list<HarnessMessageId> dedupeOrder;
	std::map<HarnessRunId, std::optional<HarnessRunResult>> runs;
};

bool HarnessOpaqueId::IsValid() const noexcept
{
	return std::any_of(value.begin(), value.end(), [](auto byte) { return byte != 0; });
}

HarnessBrokerLimits HarnessBrokerLimits::Normalized() const noexcept
{
	constexpr std::size_t minimum = 1;
	return {
		(std::max)(minimum, maximumEndpoints),
		(std::max)(minimum, maximumQueuedMessagesPerEndpoint),
		(std::max)(minimum, maximumInflightMessagesPerEndpoint),
		(std::max)(minimum, maximumMessagePayloadBytes),
		(std::max)(minimum, maximumQueuedMessageBytesPerEndpoint),
		(std::max)(minimum, maximumDedupeRecords),
		(std::min)(maximumHopCount, std::size_t{ 255 }),
		(std::max)(minimum, maximumRuns),
	};
}

void HarnessMessageDelivery::RecordRedelivery() noexcept
{
	if (m_attempt != (std::numeric_limits<std::uint64_t>::max)()) ++m_attempt;
}

CHarnessBridgeBroker::CHarnessBridgeBroker(const HarnessBrokerLimits limits)
	: m_limits(limits.Normalized()), m_session(std::make_unique<Session>())
{
}

CHarnessBridgeBroker::~CHarnessBridgeBroker()
{
	Stop();
}

EHarnessBrokerStatus CHarnessBridgeBroker::Start() noexcept
{
	std::lock_guard lock(m_session->mutex);
	if (m_session->state == EHarnessBrokerState::Running) return EHarnessBrokerStatus::Succeeded;
	if (m_session->state == EHarnessBrokerState::Stopping) return EHarnessBrokerStatus::BrokerStopping;
	m_session->state = EHarnessBrokerState::Running;
	m_session->condition.notify_all();
	return EHarnessBrokerStatus::Accepted;
}

void CHarnessBridgeBroker::Stop() noexcept
{
	{
		std::lock_guard lock(m_session->mutex);
		if (m_session->state == EHarnessBrokerState::Stopped) return;
		m_session->state = EHarnessBrokerState::Stopping;
		for (auto& [id, result] : m_session->runs) {
			(void)id;
			if (!result) result = HarnessRunResult{ id, EHarnessRunTerminalStatus::Cancelled, 0, 0 };
		}
		// Stop rejects the same outstanding deliveries as unregister. Leaving
		// them Pending would exhaust the dedupe budget after a restart.
		for (const auto& entry : m_session->endpoints) RejectEndpointMessagesLocked(entry.second);
		m_session->endpoints.clear();
		++m_session->stopRevision;
		m_session->state = EHarnessBrokerState::Stopped;
	}
	m_session->condition.notify_all();
}

EHarnessBrokerState CHarnessBridgeBroker::State() const noexcept
{
	std::lock_guard lock(m_session->mutex);
	return m_session->state;
}

bool CHarnessBridgeBroker::IsRunningLocked() const noexcept
{
	return m_session->state == EHarnessBrokerState::Running;
}

bool CHarnessBridgeBroker::IsValidText(const std::string_view value, const std::size_t limit) noexcept
{
	if (value.empty() || value.size() > limit) return false;
	if (value.find('\0') != std::string_view::npos) return false;
	return IsValidHarnessBridgeUtf8(std::span<const std::uint8_t>(
		reinterpret_cast<const std::uint8_t*>(value.data()), value.size()));
}

bool CHarnessBridgeBroker::IsValidAuthority(const HarnessBridgeTargetDescriptor& authority) noexcept
{
	const auto editorIsValid = std::any_of(authority.editorId.begin(), authority.editorId.end(),
		[](const std::uint8_t byte) { return byte != 0; });
	return IsValidText(authority.profileId, 256) && authority.profileGeneration != 0
		&& editorIsValid && authority.bridgeEpoch != 0 && authority.runtimeGeneration != 0
		&& authority.instanceGeneration != 0 && authority.sessionId != 0
		&& authority.windowId != 0 && authority.paneId != 0 && authority.instanceId != 0;
}

std::optional<std::array<std::uint8_t, 32>> CHarnessBridgeBroker::ComputePayloadDigest(
	const std::vector<std::uint8_t>& payload) noexcept
{
	BCRYPT_ALG_HANDLE algorithm{};
	BCRYPT_HASH_HANDLE hash{};
	std::vector<std::uint8_t> object;
	std::array<std::uint8_t, 32> digest{};
	DWORD objectBytes{};
	DWORD copied{};
	bool succeeded = BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(
		&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0));
	if (succeeded) {
		succeeded = BCRYPT_SUCCESS(::BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
			reinterpret_cast<PUCHAR>(&objectBytes), sizeof(objectBytes), &copied, 0));
	}
	try {
		if (succeeded) object.resize(objectBytes);
	} catch (const std::bad_alloc&) {
		succeeded = false;
	} catch (const std::length_error&) {
		succeeded = false;
	}
	if (succeeded) {
		succeeded = BCRYPT_SUCCESS(::BCryptCreateHash(algorithm, &hash,
			object.data(), objectBytes, nullptr, 0, 0));
	}
	if (succeeded && !payload.empty()) {
		if (payload.size() > static_cast<std::size_t>((std::numeric_limits<ULONG>::max)())) {
			succeeded = false;
		} else {
			succeeded = BCRYPT_SUCCESS(::BCryptHashData(hash,
				const_cast<PUCHAR>(reinterpret_cast<const UCHAR*>(payload.data())),
				static_cast<ULONG>(payload.size()), 0));
		}
	}
	if (succeeded) {
		succeeded = BCRYPT_SUCCESS(::BCryptFinishHash(
			hash, digest.data(), static_cast<ULONG>(digest.size()), 0));
	}
	if (hash) (void)::BCryptDestroyHash(hash);
	if (algorithm) (void)::BCryptCloseAlgorithmProvider(algorithm, 0);
	return succeeded ? std::optional{ digest } : std::nullopt;
}

bool CHarnessBridgeBroker::MatchesDedupeRecord(
	const MessageDedupeRecord& record, const HarnessMessage& message,
	const std::array<std::uint8_t, 32>& payloadDigest) noexcept
{
	return record.sender == message.Sender() && record.recipient == message.Recipient()
		&& record.runId == message.RunId() && record.replyTo == message.ReplyTo()
		&& record.hopCount == message.HopCount() && record.type == message.Type()
		&& record.deadline == message.Deadline() && record.payloadBytes == message.Payload().size()
		&& record.payloadDigest == payloadDigest;
}

bool CHarnessBridgeBroker::EnqueueLocked(EndpointState& recipient, const HarnessMessage& message,
	const std::array<std::uint8_t, 32>& digest)
{
	auto retire = m_session->dedupeOrder.end();
	if (m_session->messageRecords.size() >= m_limits.maximumDedupeRecords) {
		retire = std::find_if(m_session->dedupeOrder.begin(), m_session->dedupeOrder.end(), [this](const auto& id) {
			const auto record = m_session->messageRecords.find(id);
			return record == m_session->messageRecords.end()
				|| record->second.state == MessageDedupeState::Acknowledged
				|| record->second.state == MessageDedupeState::Rejected;
		});
		if (retire == m_session->dedupeOrder.end()) return false;
	}

	// Allocate the queue and ordering nodes first. If any allocation fails,
	// neither the old dedupe entry nor the recipient's queue has changed.
	std::list<HarnessMessageDelivery> pending;
	pending.push_back({ message, 1 });
	std::list<HarnessMessageId> order{ message.MessageId() };
	if (!m_session->messageRecords.try_emplace(message.MessageId(), message, digest).second) return false;
	if (retire != m_session->dedupeOrder.end()) {
		m_session->messageRecords.erase(*retire);
		m_session->dedupeOrder.erase(retire);
	}
	m_session->dedupeOrder.splice(m_session->dedupeOrder.end(), order);
	recipient.queued.splice(recipient.queued.end(), pending);
	recipient.queuedBytes += message.Payload().size();
	return true;
}

void CHarnessBridgeBroker::RejectEndpointMessagesLocked(const EndpointState& endpoint) noexcept
{
	const auto reject = [this](const HarnessMessageDelivery& delivery) {
		const auto record = m_session->messageRecords.find(delivery.Message().MessageId());
		if (record != m_session->messageRecords.end()) record->second.state = MessageDedupeState::Rejected;
	};
	std::for_each(endpoint.queued.begin(), endpoint.queued.end(), reject);
	std::for_each(endpoint.inflight.begin(), endpoint.inflight.end(), reject);
}

HarnessBrokerResult CHarnessBridgeBroker::RegisterEndpoint(const HarnessEndpointRegistration& registration,
	const HarnessBridgeTargetDescriptor& authority)
{
	std::lock_guard lock(m_session->mutex);
	if (!IsRunningLocked()) return { EHarnessBrokerStatus::BrokerStopping };
	if (!IsValidId(registration.EndpointId()) || !IsValidText(registration.DisplayName(), 128)
		|| !IsValidText(registration.Scope(), 256) || registration.Grants() == EHarnessGrant::None
		|| registration.MaximumQueue() == 0 || !IsValidAuthority(authority)) {
		return { EHarnessBrokerStatus::InvalidRequest };
	}
	if (m_session->endpoints.find(registration.EndpointId()) != m_session->endpoints.end()) return { EHarnessBrokerStatus::Duplicate };
	if (m_session->endpoints.size() >= m_limits.maximumEndpoints) return { EHarnessBrokerStatus::ResourceExhausted };
	m_session->endpoints.try_emplace(registration.EndpointId(), registration, authority, m_limits.maximumQueuedMessagesPerEndpoint);
	return { EHarnessBrokerStatus::Accepted };
}

HarnessBrokerResult CHarnessBridgeBroker::UnregisterEndpoint(const HarnessEndpointId& endpoint,
	const HarnessBridgeTargetDescriptor& authority)
{
	std::lock_guard lock(m_session->mutex);
	if (!IsRunningLocked()) return { EHarnessBrokerStatus::BrokerStopping };
	const auto it = m_session->endpoints.find(endpoint);
	if (it == m_session->endpoints.end()) return { EHarnessBrokerStatus::UnknownEndpoint };
	if (!IsValidAuthority(authority) || it->second.authority != authority) {
		return { EHarnessBrokerStatus::AccessDenied };
	}
	RejectEndpointMessagesLocked(it->second);
	m_session->endpoints.erase(it);
	return { EHarnessBrokerStatus::Succeeded };
}

std::vector<HarnessEndpointInfo> CHarnessBridgeBroker::ListEndpoints() const
{
	std::lock_guard lock(m_session->mutex);
	std::vector<HarnessEndpointInfo> result;
	result.reserve(m_session->endpoints.size());
	for (const auto& [id, state] : m_session->endpoints) {
		(void)id;
		result.push_back({ state.registration.EndpointId(), state.registration.DisplayName(),
			state.registration.Scope(), state.registration.Grants() });
	}
	return result;
}

HarnessBrokerResult CHarnessBridgeBroker::SendEndpointMessage(const HarnessMessage& message,
	const HarnessBridgeTargetDescriptor& authority)
{
	std::lock_guard lock(m_session->mutex);
	if (!IsRunningLocked()) return { EHarnessBrokerStatus::BrokerStopping };
	if (!IsValidId(message.MessageId()) || !IsValidId(message.Sender()) || !IsValidId(message.Recipient())
		|| !IsValidText(message.Type(), 128) || message.Payload().size() > m_limits.maximumMessagePayloadBytes
		|| message.HopCount() > m_limits.maximumHopCount) return { EHarnessBrokerStatus::InvalidRequest };
	if (message.Deadline() != std::chrono::steady_clock::time_point{} && message.Deadline() <= std::chrono::steady_clock::now()) {
		return { EHarnessBrokerStatus::DeadlineExceeded };
	}
	const auto payloadDigest = ComputePayloadDigest(message.Payload());
	if (!payloadDigest) return { EHarnessBrokerStatus::ResourceExhausted };
	const auto sender = m_session->endpoints.find(message.Sender());
	const auto recipient = m_session->endpoints.find(message.Recipient());
	if (sender == m_session->endpoints.end() || recipient == m_session->endpoints.end()) return { EHarnessBrokerStatus::UnknownEndpoint };
	if (!IsValidAuthority(authority) || sender->second.authority != authority) {
		return { EHarnessBrokerStatus::AccessDenied };
	}
	if (!HasGrant(sender->second.registration.Grants(), EHarnessGrant::Message)
		|| !HasGrant(recipient->second.registration.Grants(), EHarnessGrant::Message)) return { EHarnessBrokerStatus::AccessDenied };
	const auto existing = m_session->messageRecords.find(message.MessageId());
	if (existing != m_session->messageRecords.end()) {
		return { MatchesDedupeRecord(existing->second, message, *payloadDigest)
			? EHarnessBrokerStatus::Duplicate : EHarnessBrokerStatus::Conflict };
	}
	if (recipient->second.queued.size() >= recipient->second.registration.MaximumQueue()
		|| message.Payload().size() > m_limits.maximumQueuedMessageBytesPerEndpoint
		|| recipient->second.queuedBytes > m_limits.maximumQueuedMessageBytesPerEndpoint - message.Payload().size()) return { EHarnessBrokerStatus::ResourceExhausted };
	if (!EnqueueLocked(recipient->second, message, *payloadDigest)) return { EHarnessBrokerStatus::ResourceExhausted };
	m_session->condition.notify_all();
	return { EHarnessBrokerStatus::Accepted };
}

HarnessBrokerResult CHarnessBridgeBroker::ReceiveMessages(const HarnessEndpointId& recipient,
	const std::size_t maximumMessages, const std::chrono::steady_clock::time_point deadline,
	const HarnessBridgeTargetDescriptor& authority)
{
	std::unique_lock lock(m_session->mutex);
	if (!IsRunningLocked()) return { EHarnessBrokerStatus::BrokerStopping };
	if (!IsValidId(recipient) || maximumMessages == 0) return { EHarnessBrokerStatus::InvalidRequest };
	const auto end = (deadline == std::chrono::steady_clock::time_point{}) ? std::chrono::steady_clock::now() : deadline;
	const auto revision = m_session->stopRevision;
	const auto ready = [&] {
		const auto it = m_session->endpoints.find(recipient);
		return revision != m_session->stopRevision || m_session->state != EHarnessBrokerState::Running || (it != m_session->endpoints.end()
			&& (!it->second.inflight.empty() || !it->second.queued.empty()));
	};
	if (!ready() && deadline != std::chrono::steady_clock::time_point{} && !m_session->condition.wait_until(lock, end, ready)) {
		return { EHarnessBrokerStatus::DeadlineExceeded };
	}
	if (!IsRunningLocked() || revision != m_session->stopRevision) return { EHarnessBrokerStatus::BrokerStopping };
	const auto it = m_session->endpoints.find(recipient);
	if (it == m_session->endpoints.end()) return { EHarnessBrokerStatus::UnknownEndpoint };
	if (!IsValidAuthority(authority) || it->second.authority != authority) {
		return { EHarnessBrokerStatus::AccessDenied };
	}
	if (!HasGrant(it->second.registration.Grants(), EHarnessGrant::Message)) return { EHarnessBrokerStatus::AccessDenied };
	auto& endpoint = it->second;
	const auto repeated = (std::min)(maximumMessages, endpoint.inflight.size());
	const auto remaining = maximumMessages - repeated;
	const auto available = m_limits.maximumInflightMessagesPerEndpoint - endpoint.inflight.size();
	const auto count = (std::min)({ remaining, available, endpoint.queued.size() });
	std::size_t incomingBytes = 0;
	auto after = endpoint.queued.begin();
	for (std::size_t index = 0; index < count; ++index, ++after) {
		const auto bytes = after->Message().Payload().size();
		if (incomingBytes > m_limits.maximumQueuedMessageBytesPerEndpoint - bytes) {
			return { EHarnessBrokerStatus::ResourceExhausted };
		}
		incomingBytes += bytes;
	}
	if (endpoint.inflightBytes > m_limits.maximumQueuedMessageBytesPerEndpoint - incomingBytes) {
		return { EHarnessBrokerStatus::ResourceExhausted };
	}

	// Construct the entire response before committing delivery attempts. The
	// subsequent list transfer keeps order and cannot lose a message to a
	// failed allocation between removing it and recording it as in flight.
	std::vector<HarnessMessageDelivery> deliveries;
	deliveries.reserve(repeated + count);
	std::copy_n(endpoint.inflight.begin(), repeated, std::back_inserter(deliveries));
	std::copy(endpoint.queued.begin(), after, std::back_inserter(deliveries));
	auto previous = endpoint.inflight.begin();
	for (std::size_t index = 0; index < repeated; ++index, ++previous) {
		previous->RecordRedelivery();
		deliveries[index].RecordRedelivery();
	}
	for (auto next = endpoint.queued.begin(); next != after; ++next) {
		const auto record = m_session->messageRecords.find(next->Message().MessageId());
		if (record != m_session->messageRecords.end()) record->second.state = MessageDedupeState::Inflight;
	}
	endpoint.inflight.splice(endpoint.inflight.end(), endpoint.queued, endpoint.queued.begin(), after);
	endpoint.queuedBytes -= incomingBytes;
	endpoint.inflightBytes += incomingBytes;
	return { EHarnessBrokerStatus::Succeeded, std::move(deliveries), {} };
}

HarnessBrokerResult CHarnessBridgeBroker::AcknowledgeMessage(const HarnessEndpointId& recipient,
	const HarnessMessageId& messageId, const HarnessBridgeTargetDescriptor& authority)
{
	std::lock_guard lock(m_session->mutex);
	if (!IsRunningLocked()) return { EHarnessBrokerStatus::BrokerStopping };
	const auto endpoint = m_session->endpoints.find(recipient);
	if (endpoint == m_session->endpoints.end()) return { EHarnessBrokerStatus::UnknownEndpoint };
	if (!IsValidAuthority(authority) || endpoint->second.authority != authority) {
		return { EHarnessBrokerStatus::AccessDenied };
	}
	if (!HasGrant(endpoint->second.registration.Grants(), EHarnessGrant::Message)) return { EHarnessBrokerStatus::AccessDenied };
	const auto record = m_session->messageRecords.find(messageId);
	if (record != m_session->messageRecords.end() && record->second.recipient != recipient) {
		return { EHarnessBrokerStatus::AccessDenied };
	}
	if (record != m_session->messageRecords.end() && record->second.state == MessageDedupeState::Acknowledged) {
		return { EHarnessBrokerStatus::Succeeded };
	}
	auto& pending = endpoint->second.inflight;
	const auto inflight = std::find_if(pending.begin(), pending.end(), [&](const auto& delivery) {
		return delivery.Message().MessageId() == messageId;
	});
	if (inflight == pending.end()) return { EHarnessBrokerStatus::UnknownMessage };
	endpoint->second.inflightBytes -= inflight->Message().Payload().size();
	pending.erase(inflight);
	if (record != m_session->messageRecords.end()) record->second.state = MessageDedupeState::Acknowledged;
	return { EHarnessBrokerStatus::Succeeded };
}

HarnessBrokerResult CHarnessBridgeBroker::PublishRunResult(const HarnessRunResult& result)
{
	std::lock_guard lock(m_session->mutex);
	if (!IsRunningLocked()) return { EHarnessBrokerStatus::BrokerStopping };
	if (!IsValidId(result.RunId())) return { EHarnessBrokerStatus::InvalidRequest };
	const auto existing = m_session->runs.find(result.RunId());
	if (existing != m_session->runs.end() && existing->second) return { EHarnessBrokerStatus::AlreadyTerminal };
	if (existing == m_session->runs.end() && m_session->runs.size() >= m_limits.maximumRuns) return { EHarnessBrokerStatus::ResourceExhausted };
	if (existing == m_session->runs.end()) m_session->runs.emplace(result.RunId(), result);
	else existing->second = result;
	m_session->condition.notify_all();
	return { EHarnessBrokerStatus::Accepted, {}, result };
}

HarnessBrokerResult CHarnessBridgeBroker::BeginRun(const HarnessRunId& run)
{
	std::lock_guard lock(m_session->mutex);
	if (!IsRunningLocked()) return { EHarnessBrokerStatus::BrokerStopping };
	if (!IsValidId(run)) return { EHarnessBrokerStatus::InvalidRequest };
	if (m_session->runs.find(run) != m_session->runs.end()) return { EHarnessBrokerStatus::Duplicate };
	if (m_session->runs.size() >= m_limits.maximumRuns) return { EHarnessBrokerStatus::ResourceExhausted };
	m_session->runs.emplace(run, std::nullopt);
	return { EHarnessBrokerStatus::Accepted };
}

HarnessBrokerResult CHarnessBridgeBroker::WaitRun(const HarnessRunId& run,
	const std::chrono::steady_clock::time_point deadline) const
{
	std::unique_lock lock(m_session->mutex);
	if (!IsValidId(run)) return { EHarnessBrokerStatus::InvalidRequest };
	const auto revision = m_session->stopRevision;
	const auto ready = [&] {
		const auto it = m_session->runs.find(run);
		return (it != m_session->runs.end() && it->second.has_value())
			|| revision != m_session->stopRevision || m_session->state != EHarnessBrokerState::Running;
	};
	if (!ready()) {
		if (deadline == std::chrono::steady_clock::time_point{} || !m_session->condition.wait_until(lock, deadline, ready)) {
			return { EHarnessBrokerStatus::DeadlineExceeded };
		}
	}
	const auto it = m_session->runs.find(run);
	if (it == m_session->runs.end() || !it->second) {
		return { revision == m_session->stopRevision && IsRunningLocked()
			? EHarnessBrokerStatus::UnknownRun : EHarnessBrokerStatus::BrokerStopping };
	}
	return { EHarnessBrokerStatus::Succeeded, {}, it->second };
}

} // namespace platform::harnessbridge
