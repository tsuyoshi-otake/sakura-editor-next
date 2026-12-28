/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace platform::controlipc {

//! A control IPC frame is little-endian and begins with this 32-bit byte count.
//! The count covers the fixed header and payload, but not the count itself.
inline constexpr std::size_t kControlIpcLengthPrefixBytes = 4;
inline constexpr std::size_t kControlIpcHeaderBytes = 28;
inline constexpr std::size_t kControlIpcMaximumFrameBytes = 1024 * 1024;
inline constexpr std::size_t kControlIpcMaximumFieldCount = 1024;
inline constexpr std::size_t kControlIpcMaximumUtf8FieldBytes = 64 * 1024;
inline constexpr std::uint32_t kControlIpcMagic = 0x50494353; // "SCIP" on the wire.
inline constexpr std::uint16_t kControlIpcMajorVersion = 1;
inline constexpr std::uint16_t kControlIpcMinorVersion = 0;

enum class EControlIpcKind : std::uint16_t {
	Hello = 1,
	HelloAck = 2,
	StorageSnapshotRequest = 3,
	StorageSnapshotResponse = 4,
	StorageApplyRequest = 5,
	StorageApplyResponse = 6,
	CancelRequest = 7,
	CancelAck = 8,
	Error = 9,
	SecretGetRequest = 10,
	SecretGetResponse = 11,
	SecretApplyRequest = 12,
	SecretApplyResponse = 13,
	SecretCapabilityIssueRequest = 14,
	SecretCapabilityIssueResponse = 15,
	SecretCapabilityRevokeSessionRequest = 16,
	SecretCapabilityRevokeSessionResponse = 17,
	//! Versioned, control-owned user-data profile command envelope.
	ProfileRequest = 18,
	ProfileResponse = 19,
	//! Additive SENP payload-v1 envelope; requires the same successful Hello.
	SenpRequest = 20,
	SenpResponse = 21,
	//! One-shot Project handoff after an authenticated Hello.
	ProjectLaunchRequest = 22,
	ProjectLaunchResponse = 23,
};

enum class EControlIpcFlags : std::uint16_t {
	None = 0,
	Request = 1 << 0,
	Response = 1 << 1,
	Terminal = 1 << 2,
};

[[nodiscard]] constexpr EControlIpcFlags operator|(EControlIpcFlags left, EControlIpcFlags right) noexcept
{
	return static_cast<EControlIpcFlags>(static_cast<std::uint16_t>(left) | static_cast<std::uint16_t>(right));
}

[[nodiscard]] constexpr bool HasFlag(EControlIpcFlags value, EControlIpcFlags flag) noexcept
{
	return (static_cast<std::uint16_t>(value) & static_cast<std::uint16_t>(flag)) != 0;
}

//! Terminal statuses are part of the public protocol rather than transport errors.
enum class EControlIpcTerminalStatus : std::uint16_t {
	Succeeded = 0,
	InvalidRequest = 1,
	UnsupportedVersion = 2,
	ProfileMismatch = 3,
	GenerationMismatch = 4,
	DeadlineExceeded = 5,
	Cancelled = 6,
	ServerStopping = 7,
	AccessDenied = 8,
	ResourceExhausted = 9,
	InternalError = 10,
	ProtocolError = 11,
};

enum class EControlIpcDecodeOutcome : std::uint8_t {
	NeedMoreData,
	Decoded,
	ZeroLengthFrame,
	OversizeFrame,
	MalformedFrame,
	UnsupportedMajorVersion,
	UnknownKind,
	UnknownRequiredFlags,
	InvalidFlags,
	InvalidRequestId,
	InvalidGeneration,
};

enum class EControlIpcEncodeOutcome : std::uint8_t {
	Encoded,
	PayloadTooLarge,
	UnknownKind,
	UnknownRequiredFlags,
	InvalidFlags,
	InvalidRequestId,
	InvalidGeneration,
};

enum class EControlIpcFieldDecodeOutcome : std::uint8_t {
	Decoded,
	MalformedField,
	TooManyFields,
	FieldTooLarge,
	InvalidTag,
	InvalidUtf8,
	DuplicateField,
	MissingField,
};

/*! 
	@brief Header fields that every RPC request and response carries.

	`requestId` is nonzero for all currently defined kinds. `generation` is the
	control-process generation returned by the handshake; an initial `Hello`
	request alone uses generation zero. Later messages use it to prevent a client
	from applying a reply produced by a previous authority instance.
*/
class ControlIpcHeader final {
public:
	ControlIpcHeader() : ControlIpcHeader(kControlIpcMajorVersion) {}
	explicit ControlIpcHeader(std::uint16_t majorVersion)
		: ControlIpcHeader(majorVersion, kControlIpcMinorVersion) {}
	ControlIpcHeader(std::uint16_t majorVersion,
		std::uint16_t minorVersion, EControlIpcKind kind = EControlIpcKind::Hello,
		EControlIpcFlags flags = EControlIpcFlags::Request, std::uint64_t requestId = 0,
		std::uint64_t generation = 0)
		: m_majorVersion(majorVersion), m_minorVersion(minorVersion), m_kind(kind), m_flags(flags),
		  m_requestId(requestId), m_generation(generation) {}

	[[nodiscard]] std::uint16_t MajorVersion() const noexcept { return m_majorVersion; }
	[[nodiscard]] std::uint16_t MinorVersion() const noexcept { return m_minorVersion; }
	[[nodiscard]] EControlIpcKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] EControlIpcFlags Flags() const noexcept { return m_flags; }
	[[nodiscard]] std::uint64_t RequestId() const noexcept { return m_requestId; }
	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }

private:
	std::uint16_t m_majorVersion;
	std::uint16_t m_minorVersion;
	EControlIpcKind m_kind;
	EControlIpcFlags m_flags;
	std::uint64_t m_requestId;
	std::uint64_t m_generation;
};

class ControlIpcFrame final {
public:
	ControlIpcFrame() : ControlIpcFrame(ControlIpcHeader{}) {}
	explicit ControlIpcFrame(ControlIpcHeader header) : ControlIpcFrame(header, {}) {}
	ControlIpcFrame(ControlIpcHeader header, std::vector<std::uint8_t> payload)
		: m_header(std::move(header)), m_payload(std::move(payload)) {}

	[[nodiscard]] const ControlIpcHeader& Header() const noexcept { return m_header; }
	[[nodiscard]] const std::vector<std::uint8_t>& Payload() const noexcept { return m_payload; }

	//! Bind a prepared response to its request without copying the payload.
	[[nodiscard]] ControlIpcFrame ForRequest(std::uint64_t requestId) && noexcept
	{
		return { { m_header.MajorVersion(), m_header.MinorVersion(), m_header.Kind(), m_header.Flags(),
			requestId, m_header.Generation() }, std::move(m_payload) };
	}

private:
	ControlIpcHeader m_header;
	std::vector<std::uint8_t> m_payload;
};

//! Result of feeding bytes into CControlIpcFrameDecoder. The outcome and the
//! frames decoded so far are kept private: the decoder is the only writer
//! (it accumulates frames one at a time and settles the outcome once at the
//! end of a Feed() call), and every other caller only ever reads them back.
class ControlIpcDecodeResult {
public:
	ControlIpcDecodeResult() = default;

	[[nodiscard]] EControlIpcDecodeOutcome Outcome() const noexcept { return m_outcome; }
	[[nodiscard]] const std::vector<ControlIpcFrame>& Frames() const noexcept { return m_frames; }

	//! Moves the decoded frames out for a caller that owns the result outright
	//! (e.g. a single-shot receive that only needs the batch once).
	[[nodiscard]] std::vector<ControlIpcFrame> TakeFrames() { return std::move(m_frames); }

private:
	friend class CControlIpcFrameDecoder;
	void SetOutcome(EControlIpcDecodeOutcome outcome) noexcept { m_outcome = outcome; }
	void AppendFrame(ControlIpcFrame frame) { m_frames.push_back(std::move(frame)); }

	EControlIpcDecodeOutcome m_outcome = EControlIpcDecodeOutcome::NeedMoreData;
	std::vector<ControlIpcFrame> m_frames;
};

class ControlIpcEncodeResult final {
public:
	ControlIpcEncodeResult() : ControlIpcEncodeResult(EControlIpcEncodeOutcome::Encoded) {}
	explicit ControlIpcEncodeResult(EControlIpcEncodeOutcome outcome)
		: ControlIpcEncodeResult(outcome, {}) {}
	ControlIpcEncodeResult(EControlIpcEncodeOutcome outcome,
		std::vector<std::uint8_t> bytes)
		: m_outcome(outcome), m_bytes(std::move(bytes)) {}

	[[nodiscard]] EControlIpcEncodeOutcome Outcome() const noexcept { return m_outcome; }
	[[nodiscard]] const std::vector<std::uint8_t>& Bytes() const noexcept { return m_bytes; }
	[[nodiscard]] std::vector<std::uint8_t> TakeBytes() && noexcept { return std::move(m_bytes); }

private:
	EControlIpcEncodeOutcome m_outcome;
	std::vector<std::uint8_t> m_bytes;
};

//! Bounded TLV field used by the P0 payloads. The value is binary unless a
//! caller explicitly uses AddUtf8Field()/GetUtf8Field().
class ControlIpcField final {
public:
	ControlIpcField() : ControlIpcField(0) {}
	explicit ControlIpcField(std::uint16_t tag) : ControlIpcField(tag, {}) {}
	ControlIpcField(std::uint16_t tag, std::vector<std::uint8_t> value)
		: m_tag(tag), m_value(std::move(value)) {}

	[[nodiscard]] std::uint16_t Tag() const noexcept { return m_tag; }
	[[nodiscard]] const std::vector<std::uint8_t>& Value() const noexcept { return m_value; }

private:
	std::uint16_t m_tag;
	std::vector<std::uint8_t> m_value;
};

using ControlIpcFields = std::vector<ControlIpcField>;

class ControlIpcFieldDecodeResult final {
public:
	ControlIpcFieldDecodeResult() : ControlIpcFieldDecodeResult(EControlIpcFieldDecodeOutcome::Decoded) {}
	explicit ControlIpcFieldDecodeResult(EControlIpcFieldDecodeOutcome outcome)
		: ControlIpcFieldDecodeResult(outcome, {}) {}
	ControlIpcFieldDecodeResult(EControlIpcFieldDecodeOutcome outcome,
		ControlIpcFields fields)
		: m_outcome(outcome), m_fields(std::move(fields)) {}

	[[nodiscard]] EControlIpcFieldDecodeOutcome Outcome() const noexcept { return m_outcome; }
	[[nodiscard]] const ControlIpcFields& Fields() const noexcept { return m_fields; }
	[[nodiscard]] ControlIpcFields TakeFields() && noexcept { return std::move(m_fields); }

private:
	EControlIpcFieldDecodeOutcome m_outcome;
	ControlIpcFields m_fields;
};

//! Tags shared by the initial request/reply set. Unknown tags are preserved so
//! a newer minor version can add optional fields without changing the frame.
enum class EControlIpcFieldTag : std::uint16_t {
	TerminalStatus = 1,
	Diagnostic = 2,
	ProfileId = 3,
	KnownGeneration = 4,
	ExpectedRevision = 5,
	OperationId = 6,
	CancelRequestId = 7,
	StorageSnapshot = 8,
	StorageMutation = 9,
	//! Private bounded ControlProfileRpc request/response record.
	ProfilePayload = 19,
	//! Private bounded ControlSenpRpc request/response record. Additive: a peer
	//! that does not know this tag rejects the frame instead of misreading it.
	SenpPayload = 20,
	//! Exactly one versioned ControlProjectLaunchRpc record.
	ProjectLaunchPayload = 21,
};

class ControlIpcError final {
public:
	ControlIpcError() : ControlIpcError(EControlIpcTerminalStatus::InternalError) {}
	explicit ControlIpcError(EControlIpcTerminalStatus status) : ControlIpcError(status, {}) {}
	ControlIpcError(EControlIpcTerminalStatus status,
		std::string diagnostic)
		: m_status(status), m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] EControlIpcTerminalStatus Status() const noexcept { return m_status; }
	[[nodiscard]] const std::string& Diagnostic() const noexcept { return m_diagnostic; }

private:
	EControlIpcTerminalStatus m_status;
	std::string m_diagnostic;
};

//! Serializes one complete frame. It validates metadata before allocating the
//! output buffer and never emits a partial frame.
[[nodiscard]] ControlIpcEncodeResult EncodeControlIpcFrame(const ControlIpcFrame& frame);

//! Serializes bounded TLV fields as: u16 tag, u32 value length, value bytes.
[[nodiscard]] std::optional<std::vector<std::uint8_t>> EncodeControlIpcFields(
	const ControlIpcFields& fields);
[[nodiscard]] ControlIpcFieldDecodeResult DecodeControlIpcFields(std::span<const std::uint8_t> bytes);

[[nodiscard]] bool AddUtf8Field(ControlIpcFields& fields, EControlIpcFieldTag tag,
	std::string_view value);
[[nodiscard]] std::optional<std::string> GetUtf8Field(const ControlIpcFields& fields,
	EControlIpcFieldTag tag, EControlIpcFieldDecodeOutcome* failure = nullptr);

[[nodiscard]] std::optional<std::vector<std::uint8_t>> EncodeControlIpcError(
	const ControlIpcError& error);
[[nodiscard]] std::optional<ControlIpcError> DecodeControlIpcError(
	std::span<const std::uint8_t> payload, EControlIpcFieldDecodeOutcome* failure = nullptr);

/*! 
	@brief Incremental decoder for a byte-stream named pipe.

	The decoder validates the prefix before it allocates a frame buffer. A
	protocol failure is sticky until Reset(), which makes the terminal condition
	visible to the pipe owner rather than attempting to resynchronize hostile
	input by guessing frame boundaries.
*/
class CControlIpcFrameDecoder final {
public:
	explicit CControlIpcFrameDecoder(std::size_t maximumFrameBytes = kControlIpcMaximumFrameBytes) noexcept;

	[[nodiscard]] ControlIpcDecodeResult Feed(std::span<const std::uint8_t> bytes);
	void Reset() noexcept;
	[[nodiscard]] bool IsFailed() const noexcept;
	[[nodiscard]] EControlIpcDecodeOutcome GetFailure() const noexcept;

private:
	[[nodiscard]] EControlIpcDecodeOutcome DecodeCompleteFrame(ControlIpcFrame& output) noexcept;
	void Fail(EControlIpcDecodeOutcome outcome) noexcept;

	std::size_t m_maximumFrameBytes;
	std::array<std::uint8_t, kControlIpcLengthPrefixBytes> m_lengthPrefix{};
	std::size_t m_lengthPrefixUsed = 0;
	std::size_t m_expectedFrameBytes = 0;
	std::vector<std::uint8_t> m_frameBytes;
	EControlIpcDecodeOutcome m_failure = EControlIpcDecodeOutcome::NeedMoreData;
};

} // namespace platform::controlipc
