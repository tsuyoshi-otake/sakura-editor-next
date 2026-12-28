/*! @file
    @brief Bounded in-process broker for structured Harness messages and runs.
*/
#pragma once

#include <sakura/harnessbridge/HarnessBridgeProtocol.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace platform::harnessbridge {

struct HarnessOpaqueId final {
	std::array<std::uint8_t, 16> value{};
	[[nodiscard]] bool IsValid() const noexcept;
	friend bool operator==(const HarnessOpaqueId&, const HarnessOpaqueId&) noexcept = default;
	friend bool operator<(const HarnessOpaqueId& left, const HarnessOpaqueId& right) noexcept
	{
		return left.value < right.value;
	}
};

using HarnessEndpointId = HarnessOpaqueId;
using HarnessMessageId = HarnessOpaqueId;
using HarnessRunId = HarnessOpaqueId;

enum class EHarnessBrokerStatus : std::uint8_t {
	Accepted,
	Duplicate,
	Conflict,
	Succeeded,
	InvalidRequest,
	UnknownEndpoint,
	UnknownMessage,
	UnknownRun,
	AccessDenied,
	ResourceExhausted,
	AlreadyTerminal,
	DeadlineExceeded,
	Cancelled,
	BrokerStopping,
};

enum class EHarnessRunTerminalStatus : std::uint8_t {
	Succeeded,
	Failed,
	Cancelled,
	TimedOut,
	HarnessExited,
};

struct HarnessBrokerLimits final {
	const std::size_t maximumEndpoints = 64;
	const std::size_t maximumQueuedMessagesPerEndpoint = 128;
	const std::size_t maximumInflightMessagesPerEndpoint = 128;
	const std::size_t maximumMessagePayloadBytes = 256u * 1024u;
	const std::size_t maximumQueuedMessageBytesPerEndpoint = 1024u * 1024u;
	const std::size_t maximumDedupeRecords = 4096;
	const std::size_t maximumHopCount = 8;
	const std::size_t maximumRuns = 1024;

	[[nodiscard]] HarnessBrokerLimits Normalized() const noexcept;
};

class HarnessEndpointRegistration final {
public:
	HarnessEndpointRegistration() = default;
	HarnessEndpointRegistration(HarnessEndpointId id, std::string name, std::string scope,
		EHarnessGrant grants, std::size_t capacity = 128) noexcept
		: m_id(id), m_name(std::move(name)), m_scope(std::move(scope)), m_grants(grants), m_capacity(capacity) {}
	[[nodiscard]] const HarnessEndpointId& EndpointId() const noexcept { return m_id; }
	[[nodiscard]] const std::string& DisplayName() const noexcept { return m_name; }
	[[nodiscard]] const std::string& Scope() const noexcept { return m_scope; }
	[[nodiscard]] EHarnessGrant Grants() const noexcept { return m_grants; }
	[[nodiscard]] std::size_t MaximumQueue() const noexcept { return m_capacity; }
private:
	HarnessEndpointId m_id;
	std::string m_name;
	std::string m_scope;
	EHarnessGrant m_grants{ EHarnessGrant::None };
	std::size_t m_capacity{ 128 };
};

struct HarnessEndpointInfo final {
	const HarnessEndpointId endpointId;
	const std::string displayName;
	const std::string scope;
	const EHarnessGrant grants = EHarnessGrant::None;
};

//! One immutable routing and deduplication identity. The deadline belongs to
//! the receiving session and is never read from or encoded into a wire frame.
class HarnessMessage final {
public:
	HarnessMessage() = default;
	HarnessMessage(HarnessMessageId id, HarnessRunId run, HarnessEndpointId sender,
		HarnessEndpointId recipient, HarnessMessageId replyTo, std::uint8_t hops, std::string type,
		std::vector<std::uint8_t> payload, std::chrono::steady_clock::time_point deadline = {}) noexcept
		: m_id(id), m_run(run), m_sender(sender), m_recipient(recipient), m_replyTo(replyTo),
		  m_hops(hops), m_type(std::move(type)), m_payload(std::move(payload)), m_deadline(deadline) {}
	[[nodiscard]] const HarnessMessageId& MessageId() const noexcept { return m_id; }
	[[nodiscard]] const HarnessRunId& RunId() const noexcept { return m_run; }
	[[nodiscard]] const HarnessEndpointId& Sender() const noexcept { return m_sender; }
	[[nodiscard]] const HarnessEndpointId& Recipient() const noexcept { return m_recipient; }
	[[nodiscard]] const HarnessMessageId& ReplyTo() const noexcept { return m_replyTo; }
	[[nodiscard]] std::uint8_t HopCount() const noexcept { return m_hops; }
	[[nodiscard]] const std::string& Type() const noexcept { return m_type; }
	[[nodiscard]] const std::vector<std::uint8_t>& Payload() const noexcept { return m_payload; }
	[[nodiscard]] std::chrono::steady_clock::time_point Deadline() const noexcept { return m_deadline; }
private:
	HarnessMessageId m_id;
	HarnessRunId m_run;
	HarnessEndpointId m_sender;
	HarnessEndpointId m_recipient;
	HarnessMessageId m_replyTo;
	std::uint8_t m_hops{};
	std::string m_type;
	std::vector<std::uint8_t> m_payload;
	std::chrono::steady_clock::time_point m_deadline{};
};

class HarnessMessageDelivery final {
public:
	explicit HarnessMessageDelivery(HarnessMessage message) noexcept
		: HarnessMessageDelivery(std::move(message), 1) {}
	HarnessMessageDelivery(HarnessMessage message, std::uint64_t attempt) noexcept
		: m_message(std::move(message)), m_attempt(attempt) {}
	[[nodiscard]] const HarnessMessage& Message() const noexcept { return m_message; }
	[[nodiscard]] std::uint64_t DeliveryAttempt() const noexcept { return m_attempt; }
private:
	friend class CHarnessBridgeBroker;
	//! Only a committed redelivery can increase this counter.
	void RecordRedelivery() noexcept;
	HarnessMessage m_message;
	std::uint64_t m_attempt;
};

class HarnessRunResult final {
public:
	HarnessRunResult() = default;
	HarnessRunResult(HarnessRunId id, EHarnessRunTerminalStatus status, std::int32_t code = 0,
		std::uint64_t tick = 0) noexcept : m_id(id), m_status(status), m_exitCode(code), m_tick(tick) {}
	[[nodiscard]] const HarnessRunId& RunId() const noexcept { return m_id; }
	[[nodiscard]] EHarnessRunTerminalStatus Status() const noexcept { return m_status; }
	[[nodiscard]] std::int32_t ExitCode() const noexcept { return m_exitCode; }
	[[nodiscard]] std::uint64_t CompletedAtTick() const noexcept { return m_tick; }
private:
	HarnessRunId m_id;
	EHarnessRunTerminalStatus m_status{ EHarnessRunTerminalStatus::Failed };
	std::int32_t m_exitCode{};
	std::uint64_t m_tick{};
};

struct HarnessBrokerResult final {
	const EHarnessBrokerStatus status = EHarnessBrokerStatus::InvalidRequest;
	const std::vector<HarnessMessageDelivery> messages;
	const std::optional<HarnessRunResult> run;

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EHarnessBrokerStatus::Accepted || status == EHarnessBrokerStatus::Succeeded;
	}
};

enum class EHarnessBrokerState : std::uint8_t {
	Stopped,
	Running,
	Stopping,
};

//! Thread-safe bounded broker. It never logs or stores diagnostic copies of payload data.
class CHarnessBridgeBroker final {
public:
	explicit CHarnessBridgeBroker(HarnessBrokerLimits limits = {});
	~CHarnessBridgeBroker();
	CHarnessBridgeBroker(const CHarnessBridgeBroker&) = delete;
	CHarnessBridgeBroker& operator=(const CHarnessBridgeBroker&) = delete;

	[[nodiscard]] EHarnessBrokerStatus Start() noexcept;
	void Stop() noexcept;
	[[nodiscard]] EHarnessBrokerState State() const noexcept;

	[[nodiscard]] HarnessBrokerResult RegisterEndpoint(const HarnessEndpointRegistration& registration,
		const HarnessBridgeTargetDescriptor& authority);
	[[nodiscard]] HarnessBrokerResult UnregisterEndpoint(const HarnessEndpointId& endpoint,
		const HarnessBridgeTargetDescriptor& authority);
	[[nodiscard]] std::vector<HarnessEndpointInfo> ListEndpoints() const;

	[[nodiscard]] HarnessBrokerResult SendEndpointMessage(const HarnessMessage& message,
		const HarnessBridgeTargetDescriptor& authority);
	[[nodiscard]] HarnessBrokerResult ReceiveMessages(const HarnessEndpointId& recipient,
		std::size_t maximumMessages,
		std::chrono::steady_clock::time_point deadline,
		const HarnessBridgeTargetDescriptor& authority);
	[[nodiscard]] HarnessBrokerResult AcknowledgeMessage(const HarnessEndpointId& recipient,
		const HarnessMessageId& messageId,
		const HarnessBridgeTargetDescriptor& authority);

	//! Publishes one and only one terminal result for a run ID.
	[[nodiscard]] HarnessBrokerResult BeginRun(const HarnessRunId& run);
	[[nodiscard]] HarnessBrokerResult PublishRunResult(const HarnessRunResult& result);
	[[nodiscard]] HarnessBrokerResult WaitRun(const HarnessRunId& run,
		std::chrono::steady_clock::time_point deadline) const;

private:
	class EndpointState;
	class MessageDedupeRecord;
	class Session;

	[[nodiscard]] bool IsRunningLocked() const noexcept;
	[[nodiscard]] static bool IsValidText(std::string_view value, std::size_t limit) noexcept;
	[[nodiscard]] static bool IsValidAuthority(const HarnessBridgeTargetDescriptor& authority) noexcept;
	[[nodiscard]] static bool IsValidId(const HarnessOpaqueId& id) noexcept { return id.IsValid(); }
	[[nodiscard]] static std::optional<std::array<std::uint8_t, 32>> ComputePayloadDigest(
		const std::vector<std::uint8_t>& payload) noexcept;
	[[nodiscard]] static bool MatchesDedupeRecord(
		const MessageDedupeRecord& record, const HarnessMessage& message,
		const std::array<std::uint8_t, 32>& payloadDigest) noexcept;
	[[nodiscard]] bool EnqueueLocked(EndpointState& recipient, const HarnessMessage& message,
		const std::array<std::uint8_t, 32>& digest);
	void RejectEndpointMessagesLocked(const EndpointState& endpoint) noexcept;

	const HarnessBrokerLimits m_limits;
	const std::unique_ptr<Session> m_session;
};

} // namespace platform::harnessbridge
