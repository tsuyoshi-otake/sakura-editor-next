/*! @file */
#include <sakura/harnessbridge/HarnessBridgeOperationDispatcher.h>
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

namespace platform::harnessbridge {
namespace {

constexpr std::uint8_t kCodecVersion = 1;
constexpr std::size_t kMaximumCodecBytes = kHarnessBridgeMaximumPayloadBytes;

// Only owned strings and vectors can fail during conversion. Keep storage
// failure local to the codec's existing empty/false/malformed result. The
// dispatcher separately owns failures from the injected runtime.
template<class Convert>
auto WithCodecStorage(Convert convert) noexcept -> decltype(convert())
{
	try {
		return convert();
	} catch (const std::bad_alloc&) {
		return {};
	} catch (const std::length_error&) {
		return {};
	}
}

void AppendU8(std::vector<std::uint8_t>& out, const std::uint8_t value) { out.push_back(value); }
void AppendU16(std::vector<std::uint8_t>& out, const std::uint16_t value)
{
	out.push_back(static_cast<std::uint8_t>(value));
	out.push_back(static_cast<std::uint8_t>(value >> 8));
}
void AppendU32(std::vector<std::uint8_t>& out, const std::uint32_t value)
{
	for (unsigned shift = 0; shift < 32; shift += 8) out.push_back(static_cast<std::uint8_t>(value >> shift));
}
void AppendU64(std::vector<std::uint8_t>& out, const std::uint64_t value)
{
	for (unsigned shift = 0; shift < 64; shift += 8) out.push_back(static_cast<std::uint8_t>(value >> shift));
}
void AppendI32(std::vector<std::uint8_t>& out, const std::int32_t value)
{
	AppendU32(out, static_cast<std::uint32_t>(value));
}
void AppendId(std::vector<std::uint8_t>& out, const HarnessOpaqueId& id)
{
	out.insert(out.end(), id.value.begin(), id.value.end());
}

class Cursor final {
public:
	explicit Cursor(const std::span<const std::uint8_t> bytes) noexcept : m_bytes(bytes) {}
	bool ReadU8(std::uint8_t& value) noexcept
	{
		if (m_offset >= m_bytes.size()) return false;
		value = m_bytes[m_offset++];
		return true;
	}
	bool ReadU16(std::uint16_t& value) noexcept
	{
		if (m_bytes.size() - m_offset < 2) return false;
		value = static_cast<std::uint16_t>(m_bytes[m_offset])
			| static_cast<std::uint16_t>(m_bytes[m_offset + 1] << 8);
		m_offset += 2;
		return true;
	}
	bool ReadU32(std::uint32_t& value) noexcept
	{
		if (m_bytes.size() - m_offset < 4) return false;
		value = static_cast<std::uint32_t>(m_bytes[m_offset])
			| (static_cast<std::uint32_t>(m_bytes[m_offset + 1]) << 8)
			| (static_cast<std::uint32_t>(m_bytes[m_offset + 2]) << 16)
			| (static_cast<std::uint32_t>(m_bytes[m_offset + 3]) << 24);
		m_offset += 4;
		return true;
	}
	bool ReadU64(std::uint64_t& value) noexcept
	{
		if (m_bytes.size() - m_offset < 8) return false;
		value = 0;
		for (unsigned shift = 0; shift < 64; shift += 8) value |= static_cast<std::uint64_t>(m_bytes[m_offset++]) << shift;
		return true;
	}
	bool ReadBytes(std::size_t size, std::span<const std::uint8_t>& value) noexcept
	{
		if (size > m_bytes.size() - m_offset) return false;
		value = m_bytes.subspan(m_offset, size);
		m_offset += size;
		return true;
	}
	[[nodiscard]] bool AtEnd() const noexcept { return m_offset == m_bytes.size(); }

private:
	std::span<const std::uint8_t> m_bytes;
	std::size_t m_offset = 0;
};

bool ValidText(const std::span<const std::uint8_t> bytes, const std::size_t limit) noexcept
{
	return !bytes.empty() && bytes.size() <= limit && std::none_of(bytes.begin(), bytes.end(),
		[](const std::uint8_t value) { return value == 0; }) && IsValidHarnessBridgeUtf8(bytes);
}

bool ReadId(Cursor& cursor, HarnessOpaqueId& id) noexcept
{
	std::span<const std::uint8_t> bytes;
	if (!cursor.ReadBytes(id.value.size(), bytes)) return false;
	std::copy(bytes.begin(), bytes.end(), id.value.begin());
	return id.IsValid();
}

bool ReadOptionalId(Cursor& cursor, HarnessOpaqueId& id) noexcept
{
	std::span<const std::uint8_t> bytes;
	if (!cursor.ReadBytes(id.value.size(), bytes)) return false;
	std::copy(bytes.begin(), bytes.end(), id.value.begin());
	return id.IsValid() || std::all_of(id.value.begin(), id.value.end(), [](const auto byte) { return byte == 0; });
}

bool ReadString(Cursor& cursor, std::string& value, const std::size_t limit)
{
	std::uint16_t size = 0;
	std::span<const std::uint8_t> bytes;
	if (!cursor.ReadU16(size)) return false;
	if (size > limit || !cursor.ReadBytes(size, bytes) || !ValidText(bytes, limit)) return false;
	value.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	return true;
}

bool AppendString(std::vector<std::uint8_t>& out, const std::string& value, const std::size_t limit)
{
	if (!ValidText(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(value.data()), value.size()), limit)
		|| value.size() > (std::numeric_limits<std::uint16_t>::max)()) return false;
	AppendU16(out, static_cast<std::uint16_t>(value.size()));
	out.insert(out.end(), value.begin(), value.end());
	return true;
}

bool ReadBytes32(Cursor& cursor, std::vector<std::uint8_t>& value, const std::size_t limit)
{
	std::uint32_t size = 0;
	std::span<const std::uint8_t> bytes;
	if (!cursor.ReadU32(size) || size > limit || !cursor.ReadBytes(size, bytes)) return false;
	value.assign(bytes.begin(), bytes.end());
	return true;
}

void AppendBytes32(std::vector<std::uint8_t>& out, const std::vector<std::uint8_t>& value)
{
	AppendU32(out, static_cast<std::uint32_t>(value.size()));
	out.insert(out.end(), value.begin(), value.end());
}

bool DecodeEndpointRegistrationImpl(std::span<const std::uint8_t> bytes, HarnessEndpointRegistration& result) noexcept
{
	return WithCodecStorage([&] {
		HarnessEndpointId id;
		std::string name, scope;
		Cursor cursor(bytes);
		std::uint8_t version = 0;
		std::uint32_t grants = 0;
		std::uint32_t maximumQueue = 0;
		if (!cursor.ReadU8(version) || version != kCodecVersion || !ReadId(cursor, id)
			|| !ReadString(cursor, name, kHarnessBridgeMaximumEndpointNameBytes)
			|| !ReadString(cursor, scope, kHarnessBridgeMaximumEndpointScopeBytes)
			|| !cursor.ReadU32(grants) || !cursor.ReadU32(maximumQueue) || !cursor.AtEnd()) return false;
		result = { id, std::move(name), std::move(scope), static_cast<EHarnessGrant>(grants), maximumQueue };
		return true;
	});
}

// The delivery frame includes a broker-owned attempt between the route and
// the body. A sender cannot inject that count or a deadline into a request.
std::optional<HarnessMessage> ReadMessage(Cursor& cursor, std::chrono::steady_clock::time_point deadline,
	std::uint64_t* deliveryAttempt)
{
	HarnessMessageId id, replyTo;
	HarnessRunId run;
	HarnessEndpointId sender, recipient;
	std::uint8_t hops{};
	std::string type;
	std::vector<std::uint8_t> payload;
	if (!ReadId(cursor, id) || !ReadOptionalId(cursor, run)
		|| !ReadId(cursor, sender) || !ReadId(cursor, recipient)
		|| !ReadOptionalId(cursor, replyTo) || !cursor.ReadU8(hops)
		|| (deliveryAttempt && !cursor.ReadU64(*deliveryAttempt))
		|| !ReadString(cursor, type, kHarnessBridgeMaximumMessageTypeBytes)
		|| !ReadBytes32(cursor, payload, kMaximumCodecBytes)) return std::nullopt;
	return HarnessMessage{ id, run, sender, recipient, replyTo, hops, std::move(type), std::move(payload), deadline };
}

bool DecodeMessageImpl(std::span<const std::uint8_t> bytes, std::chrono::steady_clock::time_point deadline,
	HarnessMessage& result) noexcept
{
	return WithCodecStorage([&] {
		Cursor cursor(bytes);
		std::uint8_t version = 0;
		if (!cursor.ReadU8(version) || version != kCodecVersion) return false;
		auto decoded = ReadMessage(cursor, deadline, nullptr);
		if (!decoded || !cursor.AtEnd()) return false;
		result = std::move(*decoded);
		return true;
	});
}

bool DecodeRunPublishImpl(std::span<const std::uint8_t> bytes, bool& begin, HarnessRunResult& result) noexcept
{
	Cursor cursor(bytes);
	std::uint8_t version = 0;
	std::uint8_t action = 0;
	HarnessRunId id;
	std::uint64_t tick{};
	if (!cursor.ReadU8(version) || version != kCodecVersion || !cursor.ReadU8(action)
		|| !ReadId(cursor, id)) return false;
	if (action == 0) {
		if (!cursor.AtEnd()) return false;
		result = { id, result.Status(), result.ExitCode(), result.CompletedAtTick() };
		begin = true;
		return true;
	}
	std::uint8_t status = 0;
	std::uint32_t exitCode = 0;
	if (action != 1 || !cursor.ReadU8(status) || !cursor.ReadU32(exitCode)
		|| !cursor.ReadU64(tick) || !cursor.AtEnd()
		|| status > static_cast<std::uint8_t>(EHarnessRunTerminalStatus::HarnessExited)) return false;
	result = { id, static_cast<EHarnessRunTerminalStatus>(status), static_cast<std::int32_t>(exitCode), tick };
	begin = false;
	return true;
}

std::optional<std::vector<std::uint8_t>> EncodeEndpoints(const std::vector<HarnessEndpointInfo>& endpoints)
{
	if (endpoints.size() > (std::numeric_limits<std::uint16_t>::max)()) return std::nullopt;
	std::vector<std::uint8_t> result{ kCodecVersion };
	AppendU16(result, static_cast<std::uint16_t>(endpoints.size()));
	for (const auto& endpoint : endpoints) {
		AppendId(result, endpoint.endpointId);
		if (!AppendString(result, endpoint.displayName, kHarnessBridgeMaximumEndpointNameBytes)
			|| !AppendString(result, endpoint.scope, kHarnessBridgeMaximumEndpointScopeBytes)) return std::nullopt;
		AppendU32(result, static_cast<std::uint32_t>(endpoint.grants));
		if (result.size() > kMaximumCodecBytes) return std::nullopt;
	}
	return result;
}

std::optional<std::vector<std::uint8_t>> EncodeDeliveries(const std::vector<HarnessMessageDelivery>& deliveries)
{
	if (deliveries.size() > (std::numeric_limits<std::uint16_t>::max)()) return std::nullopt;
	std::vector<std::uint8_t> result{ kCodecVersion };
	AppendU16(result, static_cast<std::uint16_t>(deliveries.size()));
	for (const auto& delivery : deliveries) {
		const auto& message = delivery.Message();
		AppendId(result, message.MessageId());
		AppendId(result, message.RunId());
		AppendId(result, message.Sender());
		AppendId(result, message.Recipient());
		AppendId(result, message.ReplyTo());
		AppendU8(result, message.HopCount());
		AppendU64(result, delivery.DeliveryAttempt());
		if (!AppendString(result, message.Type(), kHarnessBridgeMaximumMessageTypeBytes)) return std::nullopt;
		if (message.Payload().size() > kMaximumCodecBytes) return std::nullopt;
		AppendBytes32(result, message.Payload());
		if (result.size() > kMaximumCodecBytes) return std::nullopt;
	}
	return result;
}

std::optional<std::vector<std::uint8_t>> EncodeRun(const std::optional<HarnessRunResult>& run)
{
	std::vector<std::uint8_t> result{ kCodecVersion, static_cast<std::uint8_t>(run.has_value()) };
	if (run) {
		AppendId(result, run->RunId());
		AppendU8(result, static_cast<std::uint8_t>(run->Status()));
		AppendI32(result, run->ExitCode());
		AppendU64(result, run->CompletedAtTick());
	}
	return result.size() <= kMaximumCodecBytes ? std::optional{ std::move(result) } : std::nullopt;
}

} // namespace

std::optional<std::vector<std::uint8_t>> EncodeHarnessBridgeEndpointRegistration(
	const HarnessEndpointRegistration& registration)
{
	return WithCodecStorage([&]() -> std::optional<std::vector<std::uint8_t>> {
		if (!registration.EndpointId().IsValid() || registration.DisplayName().empty()
			|| registration.DisplayName().size() > kHarnessBridgeMaximumEndpointNameBytes
			|| registration.Scope().empty() || registration.Scope().size() > kHarnessBridgeMaximumEndpointScopeBytes
			|| registration.Grants() == EHarnessGrant::None
			|| registration.MaximumQueue() == 0
			|| registration.MaximumQueue() > (std::numeric_limits<std::uint32_t>::max)()) return std::nullopt;
		std::vector<std::uint8_t> result{ kHarnessBridgeBrokerCodecVersion };
		AppendId(result, registration.EndpointId());
		if (!AppendString(result, registration.DisplayName(), kHarnessBridgeMaximumEndpointNameBytes)
			|| !AppendString(result, registration.Scope(), kHarnessBridgeMaximumEndpointScopeBytes)) return std::nullopt;
		AppendU32(result, static_cast<std::uint32_t>(registration.Grants()));
		AppendU32(result, static_cast<std::uint32_t>(registration.MaximumQueue()));
		return result.size() <= kMaximumCodecBytes ? std::optional{ std::move(result) } : std::nullopt;
	});
}

bool DecodeHarnessBridgeEndpointRegistration(
	const std::span<const std::uint8_t> bytes, HarnessEndpointRegistration& registration) noexcept
{
	return DecodeEndpointRegistrationImpl(bytes, registration);
}

std::optional<std::vector<std::uint8_t>> EncodeHarnessBridgeMessage(const HarnessMessage& message)
{
	return WithCodecStorage([&]() -> std::optional<std::vector<std::uint8_t>> {
		if (!message.MessageId().IsValid() || !message.Sender().IsValid() || !message.Recipient().IsValid()
			|| (!message.RunId().IsValid() && !std::all_of(message.RunId().value.begin(), message.RunId().value.end(),
				[](const auto byte) { return byte == 0; }))
			|| (!message.ReplyTo().IsValid() && !std::all_of(message.ReplyTo().value.begin(), message.ReplyTo().value.end(),
				[](const auto byte) { return byte == 0; }))
			|| message.Type().empty() || message.Type().size() > kHarnessBridgeMaximumMessageTypeBytes
			|| message.Payload().size() > kMaximumCodecBytes
			|| message.Payload().size() > (std::numeric_limits<std::uint32_t>::max)()) return std::nullopt;
		std::vector<std::uint8_t> result{ kHarnessBridgeBrokerCodecVersion };
		AppendId(result, message.MessageId());
		AppendId(result, message.RunId());
		AppendId(result, message.Sender());
		AppendId(result, message.Recipient());
		AppendId(result, message.ReplyTo());
		AppendU8(result, message.HopCount());
		if (!AppendString(result, message.Type(), kHarnessBridgeMaximumMessageTypeBytes)) return std::nullopt;
		AppendBytes32(result, message.Payload());
		return result.size() <= kMaximumCodecBytes ? std::optional{ std::move(result) } : std::nullopt;
	});
}

bool DecodeHarnessBridgeMessage(
	const std::span<const std::uint8_t> bytes, HarnessMessage& message) noexcept
{
	return DecodeMessageImpl(bytes, message.Deadline(), message);
}

std::optional<std::vector<std::uint8_t>> EncodeHarnessBridgeReceiveRequest(
	const HarnessEndpointId& endpoint, const std::size_t maximumMessages)
{
	if (!endpoint.IsValid() || maximumMessages == 0
		|| maximumMessages > (std::numeric_limits<std::uint16_t>::max)()) return std::nullopt;
	std::vector<std::uint8_t> result{ kHarnessBridgeBrokerCodecVersion };
	AppendId(result, endpoint);
	AppendU16(result, static_cast<std::uint16_t>(maximumMessages));
	return result;
}

bool DecodeHarnessBridgeReceiveRequest(
	const std::span<const std::uint8_t> bytes, HarnessEndpointId& endpoint,
	std::uint16_t& maximumMessages) noexcept
{
	Cursor cursor(bytes);
	std::uint8_t version = 0;
	HarnessEndpointId recipient;
	std::uint16_t count = 0;
	if (!cursor.ReadU8(version) || version != kHarnessBridgeBrokerCodecVersion
		|| !ReadId(cursor, recipient) || !cursor.ReadU16(count)
		|| count == 0 || !cursor.AtEnd()) return false;
	endpoint = recipient;
	maximumMessages = count;
	return true;
}

std::optional<std::vector<std::uint8_t>> EncodeHarnessBridgeAcknowledgeRequest(
	const HarnessEndpointId& endpoint, const HarnessMessageId& message)
{
	if (!endpoint.IsValid() || !message.IsValid()) return std::nullopt;
	std::vector<std::uint8_t> result{ kHarnessBridgeBrokerCodecVersion };
	AppendId(result, endpoint);
	AppendId(result, message);
	return result;
}

bool DecodeHarnessBridgeAcknowledgeRequest(
	const std::span<const std::uint8_t> bytes, HarnessEndpointId& endpoint,
	HarnessMessageId& message) noexcept
{
	Cursor cursor(bytes);
	std::uint8_t version = 0;
	HarnessEndpointId recipient;
	HarnessMessageId acknowledged;
	if (!cursor.ReadU8(version) || version != kHarnessBridgeBrokerCodecVersion
		|| !ReadId(cursor, recipient) || !ReadId(cursor, acknowledged) || !cursor.AtEnd()) return false;
	endpoint = recipient;
	message = acknowledged;
	return true;
}

std::optional<std::vector<std::uint8_t>> EncodeHarnessBridgeRunPublish(
	const bool begin, const HarnessRunResult& result)
{
	if (!result.RunId().IsValid()) return std::nullopt;
	if (!begin && static_cast<std::uint8_t>(result.Status())
		> static_cast<std::uint8_t>(EHarnessRunTerminalStatus::HarnessExited)) return std::nullopt;
	std::vector<std::uint8_t> bytes{ kHarnessBridgeBrokerCodecVersion, static_cast<std::uint8_t>(begin ? 0 : 1) };
	AppendId(bytes, result.RunId());
	if (!begin) {
		AppendU8(bytes, static_cast<std::uint8_t>(result.Status()));
		AppendI32(bytes, result.ExitCode());
		AppendU64(bytes, result.CompletedAtTick());
	}
	return bytes;
}

bool DecodeHarnessBridgeRunPublish(
	const std::span<const std::uint8_t> bytes, bool& begin, HarnessRunResult& result) noexcept
{
	return DecodeRunPublishImpl(bytes, begin, result);
}

std::optional<std::vector<std::uint8_t>> EncodeHarnessBridgeRunRequest(const HarnessRunId& run)
{
	if (!run.IsValid()) return std::nullopt;
	std::vector<std::uint8_t> result{ kHarnessBridgeBrokerCodecVersion };
	AppendId(result, run);
	return result;
}

bool DecodeHarnessBridgeRunRequest(
	const std::span<const std::uint8_t> bytes, HarnessRunId& run) noexcept
{
	Cursor cursor(bytes);
	std::uint8_t version = 0;
	HarnessRunId decoded;
	if (!cursor.ReadU8(version) || version != kHarnessBridgeBrokerCodecVersion
		|| !ReadId(cursor, decoded) || !cursor.AtEnd()) return false;
	run = decoded;
	return true;
}

std::optional<std::vector<std::uint8_t>> EncodeHarnessBridgeEndpointList(
	const std::vector<HarnessEndpointInfo>& endpoints)
{
	return EncodeEndpoints(endpoints);
}

bool DecodeHarnessBridgeEndpointList(
	const std::span<const std::uint8_t> bytes, std::vector<HarnessEndpointInfo>& endpoints) noexcept
{
	return WithCodecStorage([&] {
		if (bytes.size() > kMaximumCodecBytes) return false;
		Cursor cursor(bytes);
		std::uint8_t version = 0;
		std::uint16_t count = 0;
		if (!cursor.ReadU8(version) || version != kHarnessBridgeBrokerCodecVersion || !cursor.ReadU16(count)) return false;
		std::vector<HarnessEndpointInfo> decoded;
		// An ID, two nonempty length-prefixed strings and the grants.
		constexpr auto minimumBytes = HarnessOpaqueId{}.value.size() + 2 * (2 + 1) + 4;
		if (count > bytes.size() / minimumBytes) return false;
		decoded.reserve(count);
		for (std::uint16_t index = 0; index < count; ++index) {
			HarnessEndpointId id;
			std::string name, scope;
			if (!ReadId(cursor, id)
				|| !ReadString(cursor, name, kHarnessBridgeMaximumEndpointNameBytes)
				|| !ReadString(cursor, scope, kHarnessBridgeMaximumEndpointScopeBytes)) return false;
			std::uint32_t grants = 0;
			if (!cursor.ReadU32(grants)) return false;
			decoded.emplace_back(id, std::move(name), std::move(scope), static_cast<EHarnessGrant>(grants));
		}
		if (!cursor.AtEnd()) return false;
		endpoints = std::move(decoded);
		return true;
	});
}

std::optional<std::vector<std::uint8_t>> EncodeHarnessBridgeDeliveries(
	const std::vector<HarnessMessageDelivery>& deliveries)
{
	return EncodeDeliveries(deliveries);
}

bool DecodeHarnessBridgeDeliveries(
	const std::span<const std::uint8_t> bytes, std::vector<HarnessMessageDelivery>& deliveries) noexcept
{
	return WithCodecStorage([&] {
		if (bytes.size() > kMaximumCodecBytes) return false;
		Cursor cursor(bytes);
		std::uint8_t version = 0;
		std::uint16_t count = 0;
		if (!cursor.ReadU8(version) || version != kHarnessBridgeBrokerCodecVersion || !cursor.ReadU16(count)) return false;
		std::vector<HarnessMessageDelivery> decoded;
		// Five IDs, hop count, delivery attempt, nonempty type and payload length.
		constexpr auto minimumBytes = 5 * HarnessOpaqueId{}.value.size() + 1 + 8 + (2 + 1) + 4;
		if (count > bytes.size() / minimumBytes) return false;
		decoded.reserve(count);
		for (std::uint16_t index = 0; index < count; ++index) {
			std::uint64_t attempt{};
			auto message = ReadMessage(cursor, {}, &attempt);
			if (!message) return false;
			decoded.emplace_back(std::move(*message), attempt);
		}
		if (!cursor.AtEnd()) return false;
		deliveries = std::move(decoded);
		return true;
	});
}

std::optional<std::vector<std::uint8_t>> EncodeHarnessBridgeRun(
	const std::optional<HarnessRunResult>& run)
{
	return EncodeRun(run);
}

bool DecodeHarnessBridgeRun(
	const std::span<const std::uint8_t> bytes, std::optional<HarnessRunResult>& run) noexcept
{
	if (bytes.size() > kMaximumCodecBytes) return false;
	Cursor cursor(bytes);
	std::uint8_t version = 0;
	std::uint8_t present = 0;
	if (!cursor.ReadU8(version) || version != kHarnessBridgeBrokerCodecVersion || !cursor.ReadU8(present)
		|| present > 1) return false;
	if (present == 0) {
		if (!cursor.AtEnd()) return false;
		run.reset();
		return true;
	}
	HarnessRunId id;
	std::uint64_t tick{};
	std::uint8_t status = 0;
	std::uint32_t exitCode = 0;
	if (!ReadId(cursor, id) || !cursor.ReadU8(status) || status > static_cast<std::uint8_t>(EHarnessRunTerminalStatus::HarnessExited)
		|| !cursor.ReadU32(exitCode) || !cursor.ReadU64(tick) || !cursor.AtEnd()) return false;
	run.emplace(id, static_cast<EHarnessRunTerminalStatus>(status), static_cast<std::int32_t>(exitCode), tick);
	return true;
}

std::optional<std::vector<std::uint8_t>> EncodeHarnessBridgeTmuxArgv(const std::vector<std::string>& argv)
{
	return WithCodecStorage([&]() -> std::optional<std::vector<std::uint8_t>> {
		if (argv.empty() || argv.size() > kHarnessBridgeMaximumTmuxArgc) return std::nullopt;
		std::vector<std::uint8_t> result{ kCodecVersion };
		AppendU16(result, static_cast<std::uint16_t>(argv.size()));
		for (const auto& argument : argv) {
			if (!AppendString(result, argument, kHarnessBridgeMaximumTmuxArgBytes)) return std::nullopt;
			if (result.size() > kMaximumCodecBytes) return std::nullopt;
		}
		return result;
	});
}

HarnessBridgePayloadDecodeResult DecodeHarnessBridgeTmuxArgv(const std::span<const std::uint8_t> bytes)
{
	return WithCodecStorage([&]() -> HarnessBridgePayloadDecodeResult {
		using Outcome = EHarnessBridgePayloadDecodeOutcome;
		if (bytes.size() > kMaximumCodecBytes) return {};
		Cursor cursor(bytes);
		std::uint8_t version = 0;
		std::uint16_t count = 0;
		if (!cursor.ReadU8(version)) return {};
		if (version != kCodecVersion) return { Outcome::UnsupportedVersion, {} };
		if (!cursor.ReadU16(count)) return {};
		if (count == 0 || count > kHarnessBridgeMaximumTmuxArgc) return { Outcome::TooManyArguments, {} };
		std::vector<std::string> arguments;
		arguments.reserve(count);
		for (std::uint16_t index = 0; index < count; ++index) {
			std::string argument;
			if (!ReadString(cursor, argument, kHarnessBridgeMaximumTmuxArgBytes))
				return { Outcome::FieldTooLarge, std::move(arguments) };
			arguments.push_back(std::move(argument));
		}
		return { cursor.AtEnd() ? Outcome::Decoded : Outcome::TrailingBytes, std::move(arguments) };
	});
}

std::optional<std::vector<std::uint8_t>> EncodeHarnessBridgeTmuxResponse(
	const HarnessBridgeTmuxResponse& response)
{
	return WithCodecStorage([&]() -> std::optional<std::vector<std::uint8_t>> {
		const auto valid = [](const std::string& value) {
			return ValidText(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(value.data()), value.size()),
				kMaximumCodecBytes);
		};
		if ((!response.StdoutText().empty() && !valid(response.StdoutText()))
			|| (!response.StderrText().empty() && !valid(response.StderrText()))
			|| response.StdoutText().size() > kMaximumCodecBytes || response.StderrText().size() > kMaximumCodecBytes) return std::nullopt;
		std::vector<std::uint8_t> result{ kCodecVersion };
		AppendI32(result, response.ExitCode());
		AppendU32(result, static_cast<std::uint32_t>(response.StdoutText().size()));
		result.insert(result.end(), response.StdoutText().begin(), response.StdoutText().end());
		AppendU32(result, static_cast<std::uint32_t>(response.StderrText().size()));
		result.insert(result.end(), response.StderrText().begin(), response.StderrText().end());
		return result.size() <= kMaximumCodecBytes ? std::optional{ std::move(result) } : std::nullopt;
	});
}

std::optional<HarnessBridgeTmuxResponse> DecodeHarnessBridgeTmuxResponse(
	const std::span<const std::uint8_t> bytes)
{
	return WithCodecStorage([&]() -> std::optional<HarnessBridgeTmuxResponse> {
		Cursor cursor(bytes);
		std::uint8_t version = 0;
		std::uint32_t exitCode = 0;
		if (!cursor.ReadU8(version) || version != kCodecVersion || !cursor.ReadU32(exitCode)) return std::nullopt;
		const auto readStream = [&](std::string& text) {
			std::vector<std::uint8_t> data;
			if (!ReadBytes32(cursor, data, kMaximumCodecBytes)) return false;
			if (data.empty()) return true;
			if (!ValidText(data, kMaximumCodecBytes)) return false;
			text.assign(reinterpret_cast<const char*>(data.data()), data.size());
			return true;
		};
		std::string output, diagnostic;
		if (!readStream(output) || !readStream(diagnostic) || !cursor.AtEnd()) return std::nullopt;
		return std::optional<HarnessBridgeTmuxResponse>(std::in_place,
			static_cast<std::int32_t>(exitCode), std::move(output), std::move(diagnostic));
	});
}

namespace {
HarnessBridgeOperationDispatcherOptions EffectiveOptions(const HarnessBridgeOperationDispatcherOptions& requested)
{
	const auto maximum = requested.maximumResponseBytes == 0
		? kHarnessBridgeMaximumPayloadBytes : (std::min)(requested.maximumResponseBytes, kHarnessBridgeMaximumPayloadBytes);
	const auto& limits = requested.tmuxLimits;
	return { maximum, requested.tmuxProfile, { limits.maximumWait, limits.maximumInputBytes,
		(std::min)(limits.maximumOutputBytes, maximum), limits.formatLimits } };
}
} // namespace

CHarnessBridgeOperationDispatcher::CHarnessBridgeOperationDispatcher(
	CHarnessBridgeBroker* broker, terminal::tmux::ITmuxRuntimePort* tmuxRuntime,
	const HarnessBridgeOperationDispatcherOptions& options)
	: m_broker(broker), m_tmuxRuntime(tmuxRuntime), m_options(EffectiveOptions(options))
{
}

HarnessBridgeOperationResponseDto CHarnessBridgeOperationDispatcher::Dispatch(
	const HarnessBridgeSessionContext&, const HarnessBridgeOperationRequestDto& request)
{
	// Admission precedes validation and dispatch. A concurrent Cancel is
	// observed after the injected runtime has quiesced, as before.
	const auto generation = m_cancelGeneration.load();
	if (request.payload.size() > kHarnessBridgeMaximumPayloadBytes
		|| (request.deadline != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= request.deadline)) {
		return { request.payload.size() > kHarnessBridgeMaximumPayloadBytes
			? EHarnessTerminalStatus::ResourceExhausted : EHarnessTerminalStatus::DeadlineExceeded, {} };
	}
	auto result = foundation::CallbackBoundary::Invoke([&]() -> HarnessBridgeOperationResponseDto {
		switch (request.operation) {
		case EHarnessOperationKind::ExecuteTmux: return DispatchTmux(request);
		case EHarnessOperationKind::RegisterEndpoint:
		case EHarnessOperationKind::ListEndpoints:
		case EHarnessOperationKind::SendEndpointMessage:
		case EHarnessOperationKind::ReceiveMessages:
		case EHarnessOperationKind::AcknowledgeMessage:
		case EHarnessOperationKind::PublishRun:
		case EHarnessOperationKind::WaitRun: return DispatchBroker(request.target, request);
		default: return { EHarnessTerminalStatus::OperationUnknown, {} };
		}
	}, []() noexcept {
		return HarnessBridgeOperationResponseDto{ EHarnessTerminalStatus::InternalError, {} };
	});
	// A throwing runtime has quiesced too. Finalize the same admission under
	// the cancellation/deadline policy before exposing any response bytes.
	if (m_cancelGeneration.load() != generation) return { EHarnessTerminalStatus::Cancelled, {} };
	if (request.deadline != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= request.deadline) {
		return { EHarnessTerminalStatus::DeadlineExceeded, {} };
	}
	return result;
}

void CHarnessBridgeOperationDispatcher::Cancel(std::uint64_t) noexcept
{
	m_cancelGeneration.fetch_add(1);
}

HarnessBridgeOperationResponseDto CHarnessBridgeOperationDispatcher::DispatchTmux(
	const HarnessBridgeOperationRequestDto& request)
{
	if (m_tmuxRuntime == nullptr) return { EHarnessTerminalStatus::UnsupportedCapability, {} };
	const auto decoded = DecodeHarnessBridgeTmuxArgv(request.payload);
	if (decoded.outcome != EHarnessBridgePayloadDecodeOutcome::Decoded) return { EHarnessTerminalStatus::InvalidRequest, {} };
	const auto& limits = m_options.tmuxLimits;
	auto wait = limits.maximumWait;
	if (request.deadline != std::chrono::steady_clock::time_point{}) {
		const auto remaining = std::chrono::duration_cast<std::chrono::seconds>(
			request.deadline - std::chrono::steady_clock::now());
		wait = (std::min)(wait, (std::max)(std::chrono::seconds::zero(), remaining));
	}
	// request.target is the pane the authenticated session proved the client
	// runs in (job membership), so it is tmux's $TMUX_PANE for this command.
	const terminal::tmux::TmuxCallerContext caller{ terminal::TerminalPaneId{ request.target.paneId } };
	const terminal::tmux::TmuxDispatcherLimits tmuxLimits{
		wait, limits.maximumInputBytes, limits.maximumOutputBytes, limits.formatLimits };
	const auto response = terminal::tmux::TmuxCli::Run(decoded.argv, *m_tmuxRuntime,
		m_options.tmuxProfile, tmuxLimits, caller);
	HarnessBridgeTmuxResponse encodedResponse{ response.ExitCode(), response.StdoutText(), response.StderrText() };
	const auto payload = EncodeHarnessBridgeTmuxResponse(encodedResponse);
	if (!payload) return { EHarnessTerminalStatus::ResourceExhausted, {} };
	if (payload->size() > m_options.maximumResponseBytes) return { EHarnessTerminalStatus::ResourceExhausted, {} };
	return { response.Succeeded() ? EHarnessTerminalStatus::Succeeded : MapTmuxFailure(response.StderrText()), *payload };
}

HarnessBridgeOperationResponseDto CHarnessBridgeOperationDispatcher::DispatchBroker(
	const HarnessBridgeTargetDescriptor& authority,
	const HarnessBridgeOperationRequestDto& request)
{
	if (m_broker == nullptr || m_broker->State() != EHarnessBrokerState::Running) return { EHarnessTerminalStatus::ServerStopping, {} };
	switch (request.operation) {
	case EHarnessOperationKind::RegisterEndpoint: {
		HarnessEndpointRegistration registration;
		if (!DecodeEndpointRegistrationImpl(request.payload, registration)) return { EHarnessTerminalStatus::InvalidRequest, {} };
		return BrokerFailure(m_broker->RegisterEndpoint(registration, authority).status);
	}
	case EHarnessOperationKind::ListEndpoints: {
		if (!request.payload.empty()) return { EHarnessTerminalStatus::InvalidRequest, {} };
		const auto payload = EncodeEndpoints(m_broker->ListEndpoints());
		return payload ? HarnessBridgeOperationResponseDto{ EHarnessTerminalStatus::Succeeded, *payload }
			: HarnessBridgeOperationResponseDto{ EHarnessTerminalStatus::ResourceExhausted, {} };
	}
	case EHarnessOperationKind::SendEndpointMessage: {
		HarnessMessage message;
		if (!DecodeMessageImpl(request.payload, request.deadline, message)) return { EHarnessTerminalStatus::InvalidRequest, {} };
		return BrokerFailure(m_broker->SendEndpointMessage(message, authority).status);
	}
	case EHarnessOperationKind::ReceiveMessages: {
		std::uint16_t maximum = 0;
		HarnessEndpointId endpoint;
		if (!DecodeHarnessBridgeReceiveRequest(request.payload, endpoint, maximum)) {
			return { EHarnessTerminalStatus::InvalidRequest, {} };
		}
		const auto result = m_broker->ReceiveMessages(endpoint, maximum, request.deadline, authority);
		if (result.status == EHarnessBrokerStatus::Succeeded) {
			const auto payload = EncodeDeliveries(result.messages);
			return payload ? HarnessBridgeOperationResponseDto{ EHarnessTerminalStatus::Succeeded, *payload }
				: HarnessBridgeOperationResponseDto{ EHarnessTerminalStatus::ResourceExhausted, {} };
		}
		return BrokerFailure(result.status);
	}
	case EHarnessOperationKind::AcknowledgeMessage: {
		HarnessEndpointId endpoint;
		HarnessMessageId message;
		if (!DecodeHarnessBridgeAcknowledgeRequest(request.payload, endpoint, message)) {
			return { EHarnessTerminalStatus::InvalidRequest, {} };
		}
		return BrokerFailure(m_broker->AcknowledgeMessage(endpoint, message, authority).status);
	}
	case EHarnessOperationKind::PublishRun: {
		bool begin = false;
		HarnessRunResult run;
		if (!DecodeRunPublishImpl(request.payload, begin, run)) return { EHarnessTerminalStatus::InvalidRequest, {} };
		return BrokerFailure(begin ? m_broker->BeginRun(run.RunId()).status : m_broker->PublishRunResult(run).status);
	}
	case EHarnessOperationKind::WaitRun: {
		HarnessRunId run;
		if (!DecodeHarnessBridgeRunRequest(request.payload, run)) return { EHarnessTerminalStatus::InvalidRequest, {} };
		const auto result = m_broker->WaitRun(run, request.deadline);
		if (result.status == EHarnessBrokerStatus::Succeeded) {
			const auto payload = EncodeRun(result.run);
			return payload ? HarnessBridgeOperationResponseDto{ EHarnessTerminalStatus::Succeeded, *payload }
				: HarnessBridgeOperationResponseDto{ EHarnessTerminalStatus::ResourceExhausted, {} };
		}
		return BrokerFailure(result.status);
	}
	default:
		return { EHarnessTerminalStatus::OperationUnknown, {} };
	}
}

HarnessBridgeOperationResponseDto CHarnessBridgeOperationDispatcher::BrokerFailure(const EHarnessBrokerStatus status) noexcept
{
	return { MapBrokerStatus(status), {} };
}

EHarnessTerminalStatus CHarnessBridgeOperationDispatcher::MapTmuxFailure(const std::string_view diagnostic) noexcept
{
	if (diagnostic.find("invalid-usage") != std::string_view::npos) return EHarnessTerminalStatus::InvalidRequest;
	if (diagnostic.find("unsupported") != std::string_view::npos) return EHarnessTerminalStatus::UnsupportedTmuxSurface;
	if (diagnostic.find("target-missing") != std::string_view::npos) return EHarnessTerminalStatus::TargetMissing;
	if (diagnostic.find("topology-changed") != std::string_view::npos) return EHarnessTerminalStatus::TopologyChanged;
	if (diagnostic.find("deadline-exceeded") != std::string_view::npos) return EHarnessTerminalStatus::DeadlineExceeded;
	if (diagnostic.find("resource-exhausted") != std::string_view::npos) return EHarnessTerminalStatus::ResourceExhausted;
	if (diagnostic.find("access-denied") != std::string_view::npos) return EHarnessTerminalStatus::AccessDenied;
	if (diagnostic.find("ambiguous") != std::string_view::npos) return EHarnessTerminalStatus::Ambiguous;
	return EHarnessTerminalStatus::InternalError;
}

EHarnessTerminalStatus CHarnessBridgeOperationDispatcher::MapBrokerStatus(const EHarnessBrokerStatus status) noexcept
{
	switch (status) {
	case EHarnessBrokerStatus::Accepted:
	case EHarnessBrokerStatus::Succeeded: return EHarnessTerminalStatus::Succeeded;
	case EHarnessBrokerStatus::InvalidRequest: return EHarnessTerminalStatus::InvalidRequest;
	case EHarnessBrokerStatus::UnknownEndpoint: return EHarnessTerminalStatus::TargetMissing;
	case EHarnessBrokerStatus::UnknownMessage:
	case EHarnessBrokerStatus::UnknownRun: return EHarnessTerminalStatus::OperationUnknown;
	case EHarnessBrokerStatus::AccessDenied: return EHarnessTerminalStatus::AccessDenied;
	case EHarnessBrokerStatus::ResourceExhausted: return EHarnessTerminalStatus::ResourceExhausted;
	case EHarnessBrokerStatus::AlreadyTerminal: return EHarnessTerminalStatus::AlreadyTerminal;
	case EHarnessBrokerStatus::DeadlineExceeded: return EHarnessTerminalStatus::DeadlineExceeded;
	case EHarnessBrokerStatus::Cancelled: return EHarnessTerminalStatus::Cancelled;
	case EHarnessBrokerStatus::BrokerStopping: return EHarnessTerminalStatus::ServerStopping;
	case EHarnessBrokerStatus::Duplicate:
	case EHarnessBrokerStatus::Conflict: return EHarnessTerminalStatus::Conflict;
	}
	return EHarnessTerminalStatus::InternalError;
}

} // namespace platform::harnessbridge
