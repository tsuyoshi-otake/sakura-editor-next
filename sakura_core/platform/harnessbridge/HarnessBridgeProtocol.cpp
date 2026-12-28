/*! @file */
#include <sakura/harnessbridge/HarnessBridgeProtocol.h>

#include <algorithm>
#include <limits>
#include <cstring>

namespace platform::harnessbridge {
namespace {

template<typename T>
void PutLe(std::vector<std::uint8_t>& out, T value)
{
	for (std::size_t i = 0; i < sizeof(T); ++i) out.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
}

template<typename T>
T GetLe(const std::uint8_t* data) noexcept
{
	T value = 0;
	for (std::size_t i = 0; i < sizeof(T); ++i) value |= static_cast<T>(data[i]) << (i * 8);
	return value;
}

bool IsKnownKind(const std::uint16_t kind) noexcept
{
	switch (static_cast<EHarnessBridgeFrameKind>(kind)) {
	case EHarnessBridgeFrameKind::Hello:
	case EHarnessBridgeFrameKind::Challenge:
	case EHarnessBridgeFrameKind::Authenticate:
	case EHarnessBridgeFrameKind::Ready:
	case EHarnessBridgeFrameKind::OperationRequest:
	case EHarnessBridgeFrameKind::OperationResponse:
	case EHarnessBridgeFrameKind::CancelRequest:
	case EHarnessBridgeFrameKind::CancelAck:
	case EHarnessBridgeFrameKind::MessageEvent:
	case EHarnessBridgeFrameKind::MessageAck:
	case EHarnessBridgeFrameKind::Error:
		return true;
	default:
		return false;
	}
}

bool IsValidFlags(const HarnessBridgeFrameHeader& frameHeader) noexcept
{
	constexpr auto directions = EHarnessBridgeFrameFlags::Request
		| EHarnessBridgeFrameFlags::Response | EHarnessBridgeFrameFlags::Event;
	const auto raw = static_cast<std::uint16_t>(frameHeader.Flags());
	if ((raw & ~static_cast<std::uint16_t>(EHarnessBridgeFrameFlags::Request
		| EHarnessBridgeFrameFlags::Response | EHarnessBridgeFrameFlags::Event
		| EHarnessBridgeFrameFlags::Terminal | EHarnessBridgeFrameFlags::More))) return false;
	const auto direction = frameHeader.Flags() & directions;
	const auto directionRaw = static_cast<std::uint16_t>(direction);
	if (directionRaw == 0 || (directionRaw & (directionRaw - 1)) != 0) return false;
	if (static_cast<std::uint16_t>(frameHeader.Flags() & EHarnessBridgeFrameFlags::Terminal)
		&& static_cast<std::uint16_t>(frameHeader.Flags() & EHarnessBridgeFrameFlags::More)) return false;
	if (static_cast<std::uint16_t>(frameHeader.Flags() & EHarnessBridgeFrameFlags::Terminal)
		&& direction != EHarnessBridgeFrameFlags::Response) return false;
	return true;
}

bool IsSingletonTag(const std::uint16_t tag) noexcept
{
	return tag != 0;
}

std::size_t MaximumFieldBytes(const std::uint16_t tag) noexcept
{
	// Field tag 7 is the binary operation payload; text fields retain 64 KiB.
	return tag == 7
		? kHarnessBridgeMaximumPayloadBytes : kHarnessBridgeMaximumUtf8Bytes;
}

} // namespace

HarnessBridgeEncodeResult EncodeHarnessBridgeFrame(const HarnessBridgeFrame& frame)
{
	if (frame.Header().MajorVersion() != kHarnessBridgeMajorVersion
		|| frame.Header().RequestId() == 0
		|| !IsKnownKind(static_cast<std::uint16_t>(frame.Header().Kind()))
		|| !IsValidFlags(frame.Header())
		|| (frame.Header().BridgeEpoch() == 0 && frame.Header().Kind() != EHarnessBridgeFrameKind::Hello)) {
		return { EHarnessBridgeEncodeOutcome::InvalidHeader, {} };
	}
	if (frame.Payload().size() > kHarnessBridgeMaximumFrameBytes - kHarnessBridgeHeaderBytes) {
		return { EHarnessBridgeEncodeOutcome::PayloadTooLarge, {} };
	}
	std::vector<std::uint8_t> bytes;
	bytes.reserve(kHarnessBridgeLengthPrefixBytes + kHarnessBridgeHeaderBytes + frame.Payload().size());
	PutLe<std::uint32_t>(bytes, static_cast<std::uint32_t>(kHarnessBridgeHeaderBytes + frame.Payload().size()));
	PutLe<std::uint32_t>(bytes, kHarnessBridgeMagic);
	PutLe<std::uint16_t>(bytes, frame.Header().MajorVersion());
	PutLe<std::uint16_t>(bytes, frame.Header().MinorVersion());
	PutLe<std::uint16_t>(bytes, static_cast<std::uint16_t>(frame.Header().Kind()));
	PutLe<std::uint16_t>(bytes, static_cast<std::uint16_t>(frame.Header().Flags()));
	PutLe<std::uint64_t>(bytes, frame.Header().RequestId());
	PutLe<std::uint64_t>(bytes, frame.Header().BridgeEpoch());
	bytes.insert(bytes.end(), frame.Payload().begin(), frame.Payload().end());
	return { EHarnessBridgeEncodeOutcome::Encoded, std::move(bytes) };
}

CHarnessBridgeFrameDecoder::CHarnessBridgeFrameDecoder(const std::size_t maximumFrameBytes) noexcept
	: m_maximumFrameBytes((std::max)(maximumFrameBytes, kHarnessBridgeHeaderBytes))
{
}

HarnessBridgeDecodeResult CHarnessBridgeFrameDecoder::Feed(std::span<const std::uint8_t> bytes)
{
	using Outcome = EHarnessBridgeDecodeOutcome;
	if (m_failed) return { Outcome::MalformedFrame, {} };
	std::vector<HarnessBridgeFrame> frames;
	const auto fail = [&](Outcome reason) {
		m_failed = true;
		m_buffer.clear();
		return HarnessBridgeDecodeResult{ reason, std::move(frames) };
	};
	// Buffer only the frame being decoded. Coalesced input never has to be
	// shifted down after each complete frame. Earlier receipts survive a
	// malformed suffix, and the decoder stays failed until an explicit reset.
	const auto fill = [&](std::size_t required) {
		if (m_buffer.size() >= required) return true;
		if (bytes.empty()) return false;
		const auto part = bytes.first((std::min)(required - m_buffer.size(), bytes.size()));
		m_buffer.insert(m_buffer.end(), part.begin(), part.end());
		bytes = bytes.subspan(part.size());
		return m_buffer.size() == required;
	};
	while (fill(kHarnessBridgeLengthPrefixBytes)) {
		const auto size = GetLe<std::uint32_t>(m_buffer.data());
		if (!size) return fail(Outcome::ZeroLengthFrame);
		if (size < kHarnessBridgeHeaderBytes || size > m_maximumFrameBytes
			|| size > (std::numeric_limits<std::size_t>::max)() - kHarnessBridgeLengthPrefixBytes)
			return fail(Outcome::OversizeFrame);
		if (!fill(kHarnessBridgeLengthPrefixBytes + size)) break;
		const auto* raw = m_buffer.data() + kHarnessBridgeLengthPrefixBytes;
		if (GetLe<std::uint32_t>(raw) != kHarnessBridgeMagic) return fail(Outcome::MalformedFrame);
		const HarnessBridgeFrameHeader header{
			GetLe<std::uint16_t>(raw + 4), GetLe<std::uint16_t>(raw + 6),
			static_cast<EHarnessBridgeFrameKind>(GetLe<std::uint16_t>(raw + 8)),
			static_cast<EHarnessBridgeFrameFlags>(GetLe<std::uint16_t>(raw + 10)),
			GetLe<std::uint64_t>(raw + 12), GetLe<std::uint64_t>(raw + 20),
		};
		if (header.MajorVersion() != kHarnessBridgeMajorVersion) return fail(Outcome::UnsupportedMajorVersion);
		if (!IsKnownKind(static_cast<std::uint16_t>(header.Kind()))) return fail(Outcome::UnknownKind);
		if (static_cast<std::uint16_t>(header.Flags()) & 0xffe0u) return fail(Outcome::UnknownRequiredFlags);
		if (header.RequestId() == 0) return fail(Outcome::InvalidRequestId);
		if (!header.BridgeEpoch() && header.Kind() != EHarnessBridgeFrameKind::Hello) return fail(Outcome::InvalidEpoch);
		if (!IsValidFlags(header)) return fail(Outcome::InvalidDirection);
		frames.emplace_back(header, std::vector<std::uint8_t>(raw + kHarnessBridgeHeaderBytes, raw + size));
		m_buffer.clear();
	}
	const auto outcome = frames.empty() ? Outcome::NeedMoreData : Outcome::Decoded;
	return { outcome, std::move(frames) };
}

void CHarnessBridgeFrameDecoder::Reset() noexcept
{
	m_buffer.clear();
	m_failed = false;
}

std::optional<std::vector<std::uint8_t>> EncodeHarnessBridgeFields(const HarnessBridgeFields& fields)
{
	if (fields.size() > kHarnessBridgeMaximumFieldCount) return std::nullopt;
	std::vector<std::uint8_t> result;
	std::vector<std::uint16_t> tags;
	for (const auto& field : fields) {
		if (!IsSingletonTag(field.Tag()) || field.Value().size() > MaximumFieldBytes(field.Tag())
			|| std::find(tags.begin(), tags.end(), field.Tag()) != tags.end()) return std::nullopt;
		tags.push_back(field.Tag());
		PutLe<std::uint16_t>(result, field.Tag());
		PutLe<std::uint32_t>(result, static_cast<std::uint32_t>(field.Value().size()));
		result.insert(result.end(), field.Value().begin(), field.Value().end());
		if (result.size() > kHarnessBridgeMaximumFrameBytes - kHarnessBridgeHeaderBytes) return std::nullopt;
	}
	return result;
}

HarnessBridgeFieldDecodeResult DecodeHarnessBridgeFields(const std::span<const std::uint8_t> bytes)
{
	using Outcome = EHarnessBridgeFieldDecodeOutcome;
	HarnessBridgeFields fields;
	std::size_t offset = 0;
	while (offset < bytes.size()) {
		if (fields.size() >= kHarnessBridgeMaximumFieldCount) return { Outcome::TooManyFields, std::move(fields) };
		if (bytes.size() - offset < 6) return { Outcome::MalformedField, std::move(fields) };
		const auto tag = GetLe<std::uint16_t>(bytes.data() + offset);
		const auto size = GetLe<std::uint32_t>(bytes.data() + offset + 2);
		offset += 6;
		if (!IsSingletonTag(tag)) return { Outcome::InvalidTag, std::move(fields) };
		if (size > MaximumFieldBytes(tag)) return { Outcome::FieldTooLarge, std::move(fields) };
		if (size > bytes.size() - offset) return { Outcome::MalformedField, std::move(fields) };
		if (std::ranges::any_of(fields, [tag](const auto& field) { return field.Tag() == tag; }))
			return { Outcome::DuplicateTag, std::move(fields) };
		const auto value = bytes.subspan(offset, size);
		fields.emplace_back(tag, std::vector<std::uint8_t>(value.begin(), value.end()));
		offset += size;
	}
	return { Outcome::Decoded, std::move(fields) };
}

bool AddHarnessBridgeBytesField(HarnessBridgeFields& fields, const EHarnessBridgeFieldTag tag,
	const std::span<const std::uint8_t> value)
{
	if (fields.size() >= kHarnessBridgeMaximumFieldCount || value.size() > MaximumFieldBytes(static_cast<std::uint16_t>(tag))
		|| FindHarnessBridgeField(fields, tag)) return false;
	fields.push_back({ static_cast<std::uint16_t>(tag), std::vector<std::uint8_t>(value.begin(), value.end()) });
	return true;
}

bool AddHarnessBridgeUtf8Field(HarnessBridgeFields& fields, const EHarnessBridgeFieldTag tag,
	const std::string_view value)
{
	if (value.size() > kHarnessBridgeMaximumUtf8Bytes || !IsValidHarnessBridgeUtf8(
		std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(value.data()), value.size()))) return false;
	return AddHarnessBridgeBytesField(fields, tag, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(value.data()), value.size()));
}

const HarnessBridgeField* FindHarnessBridgeField(const HarnessBridgeFields& fields, const EHarnessBridgeFieldTag tag) noexcept
{
	const auto numericTag = static_cast<std::uint16_t>(tag);
	const auto it = std::find_if(fields.begin(), fields.end(), [numericTag](const auto& field) { return field.Tag() == numericTag; });
	return it == fields.end() ? nullptr : &*it;
}

std::optional<std::string> GetHarnessBridgeUtf8Field(const HarnessBridgeFields& fields,
	const EHarnessBridgeFieldTag tag, EHarnessBridgeFieldDecodeOutcome* failure)
{
	if (failure) *failure = EHarnessBridgeFieldDecodeOutcome::Decoded;
	const auto* field = FindHarnessBridgeField(fields, tag);
	if (!field) return std::nullopt;
	if (field->Value().size() > kHarnessBridgeMaximumUtf8Bytes || !IsValidHarnessBridgeUtf8(field->Value())) {
		if (failure) *failure = EHarnessBridgeFieldDecodeOutcome::InvalidUtf8;
		return std::nullopt;
	}
	return std::string(field->Value().begin(), field->Value().end());
}

bool IsValidHarnessBridgeUtf8(const std::span<const std::uint8_t> bytes) noexcept
{
	std::size_t i = 0;
	while (i < bytes.size()) {
		const auto first = bytes[i++];
		if (first == 0) return false;
		std::size_t continuation = 0;
		std::uint32_t codepoint = 0;
		if (first <= 0x7f) continue;
		if (first >= 0xc2 && first <= 0xdf) { continuation = 1; codepoint = first & 0x1f; }
		else if (first >= 0xe0 && first <= 0xef) { continuation = 2; codepoint = first & 0x0f; }
		else if (first >= 0xf0 && first <= 0xf4) { continuation = 3; codepoint = first & 0x07; }
		else return false;
		for (std::size_t j = 0; j < continuation; ++j) {
			if (i == bytes.size() || (bytes[i] & 0xc0) != 0x80) return false;
			codepoint = (codepoint << 6) | (bytes[i++] & 0x3f);
		}
		if ((continuation == 2 && codepoint < 0x800) || (continuation == 3 && codepoint < 0x10000)
			|| codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff)) return false;
	}
	return true;
}

} // namespace platform::harnessbridge
