/*! @file
	@brief Strict, bounded Debug Adapter Protocol transport codec.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace debug::dap {

//! The codec has no recovery path from Failed other than Reset.
enum class EDapProtocolCodecState : std::uint8_t {
	ReadingHeader,
	ReadingBody,
	Failed,
	Stopped,
};

//! A terminal error from framing, strict JSON validation, or envelope validation.
enum class EDapProtocolCodecError : std::uint8_t {
	None,
	HeaderTooLarge,
	MalformedHeader,
	DuplicateHeader,
	UnknownHeader,
	InvalidContentLength,
	ContentLengthOverflow,
	BodyTooLarge,
	InvalidUtf8,
	InvalidJson,
	InvalidEnvelope,
	OutputLimitExceeded,
	InvalidMessage,
	EncodedFrameTooLarge,
};

//! Every Feed and Encode call reports one explicit terminal or needs-more result.
enum class EDapProtocolCodecStatus : std::uint8_t {
	NeedsMore,
	Completed,
	Failed,
	Stopped,
};

class DapProtocolCodecResult final {
public:
	DapProtocolCodecResult() noexcept = default;
	[[nodiscard]] static DapProtocolCodecResult Completed(std::size_t count) noexcept
	{
		return { count ? EDapProtocolCodecStatus::Completed : EDapProtocolCodecStatus::NeedsMore,
			EDapProtocolCodecError::None, count };
	}
	[[nodiscard]] static DapProtocolCodecResult Failed(EDapProtocolCodecError error, std::size_t completed = 0) noexcept
	{
		return { EDapProtocolCodecStatus::Failed, error, completed };
	}
	[[nodiscard]] static DapProtocolCodecResult Stopped() noexcept
	{
		return { EDapProtocolCodecStatus::Stopped, EDapProtocolCodecError::None, 0 };
	}
	[[nodiscard]] EDapProtocolCodecStatus Status() const noexcept { return m_status; }
	[[nodiscard]] EDapProtocolCodecError Error() const noexcept { return m_error; }
	[[nodiscard]] std::size_t CompletedMessages() const noexcept { return m_completed; }
	[[nodiscard]] bool Succeeded() const noexcept
	{
		return m_status == EDapProtocolCodecStatus::NeedsMore || m_status == EDapProtocolCodecStatus::Completed;
	}

private:
	DapProtocolCodecResult(EDapProtocolCodecStatus status, EDapProtocolCodecError error, std::size_t completed) noexcept
		: m_status(status), m_error(error), m_completed(completed) {}
	EDapProtocolCodecStatus m_status = EDapProtocolCodecStatus::NeedsMore;
	EDapProtocolCodecError m_error = EDapProtocolCodecError::None;
	std::size_t m_completed = 0;
};

//! A decoded DAP request. argumentsJson is absent when the optional member was absent.
class DapRequest final {
public:
	DapRequest(std::uint64_t seq, std::string command,
		std::optional<std::string> argumentsJson, std::string rawJson = {}) noexcept
		: m_seq(seq)
		, m_command(std::move(command))
		, m_argumentsJson(std::move(argumentsJson))
		, m_rawJson(std::move(rawJson))
	{}

	[[nodiscard]] std::uint64_t Sequence() const noexcept { return m_seq; }
	[[nodiscard]] const std::string& Command() const noexcept { return m_command; }
	[[nodiscard]] const std::optional<std::string>& ArgumentsJson() const noexcept { return m_argumentsJson; }
	[[nodiscard]] const std::string& RawJson() const noexcept { return m_rawJson; }

private:
	std::uint64_t m_seq;
	std::string m_command;
	std::optional<std::string> m_argumentsJson;
	std::string m_rawJson;
};

//! A decoded DAP response. bodyJson is absent when the optional member was absent.
class DapResponse final {
public:
	DapResponse(std::uint64_t seq, std::uint64_t requestSeq, bool success, std::string command,
		std::optional<std::string> message, std::optional<std::string> bodyJson, std::string rawJson = {}) noexcept
		: m_seq(seq)
		, m_requestSeq(requestSeq)
		, m_success(success)
		, m_command(std::move(command))
		, m_message(std::move(message))
		, m_bodyJson(std::move(bodyJson))
		, m_rawJson(std::move(rawJson))
	{}

	[[nodiscard]] std::uint64_t Sequence() const noexcept { return m_seq; }
	[[nodiscard]] std::uint64_t RequestSequence() const noexcept { return m_requestSeq; }
	[[nodiscard]] bool Success() const noexcept { return m_success; }
	[[nodiscard]] const std::string& Command() const noexcept { return m_command; }
	[[nodiscard]] const std::optional<std::string>& Message() const noexcept { return m_message; }
	[[nodiscard]] const std::optional<std::string>& BodyJson() const noexcept { return m_bodyJson; }
	[[nodiscard]] const std::string& RawJson() const noexcept { return m_rawJson; }

private:
	std::uint64_t m_seq;
	std::uint64_t m_requestSeq;
	bool m_success;
	std::string m_command;
	std::optional<std::string> m_message;
	std::optional<std::string> m_bodyJson;
	std::string m_rawJson;
};

//! A decoded DAP event. bodyJson is absent when the optional member was absent.
class DapEvent final {
public:
	DapEvent(std::uint64_t seq, std::string event,
		std::optional<std::string> bodyJson, std::string rawJson = {}) noexcept
		: m_seq(seq)
		, m_event(std::move(event))
		, m_bodyJson(std::move(bodyJson))
		, m_rawJson(std::move(rawJson))
	{}

	[[nodiscard]] std::uint64_t Sequence() const noexcept { return m_seq; }
	[[nodiscard]] const std::string& Name() const noexcept { return m_event; }
	[[nodiscard]] const std::optional<std::string>& BodyJson() const noexcept { return m_bodyJson; }
	[[nodiscard]] const std::string& RawJson() const noexcept { return m_rawJson; }

private:
	std::uint64_t m_seq;
	std::string m_event;
	std::optional<std::string> m_bodyJson;
	std::string m_rawJson;
};

using DapMessage = std::variant<DapRequest, DapResponse, DapEvent>;

//! Resource limits apply before material is retained by the codec.
struct DapProtocolCodecLimits final {
	static constexpr std::size_t kDefaultMaximumHeaderBytes = 8U * 1024U;
	static constexpr std::size_t kDefaultMaximumBodyBytes = 1024U * 1024U;
	static constexpr std::size_t kDefaultMaximumMessagesPerFeed = 64U;
	static constexpr std::size_t kDefaultMaximumJsonDepth = 64U;

	const std::size_t maximumHeaderBytes = kDefaultMaximumHeaderBytes;
	const std::size_t maximumBodyBytes = kDefaultMaximumBodyBytes;
	const std::size_t maximumMessagesPerFeed = kDefaultMaximumMessagesPerFeed;
	const std::size_t maximumJsonDepth = kDefaultMaximumJsonDepth;
};

/*! 
	@brief Incremental DAP Content-Length framing and strict envelope codec.

	The codec accepts arbitrary input chunks and permits more than one complete
	message per chunk. A malformed partial frame transitions it to Failed and is
	discarded; already appended completed messages remain valid. Feed never scans
	for a later header after an error. Call Reset explicitly before feeding a new
	transport stream. Stop similarly discards an incomplete frame and disables
	Feed and Encode until Reset.
*/
class CDapProtocolCodec final {
public:
	explicit CDapProtocolCodec(DapProtocolCodecLimits limits = {}) noexcept;

	//! Appends only fully decoded messages. Invalid partial input is never appended.
	[[nodiscard]] DapProtocolCodecResult Feed(std::string_view bytes, std::vector<DapMessage>& completedMessages);

	//! Strictly validates and canonically frames a typed DAP envelope.
	[[nodiscard]] DapProtocolCodecResult Encode(const DapMessage& message, std::string& frame) const;

	//! Stops the codec and discards any incomplete header or body.
	void Stop() noexcept;

	//! Restores ReadingHeader and clears any failure, stop state, and partial input.
	void Reset() noexcept;

	[[nodiscard]] EDapProtocolCodecState GetState() const noexcept { return m_state; }
	[[nodiscard]] EDapProtocolCodecError GetError() const noexcept { return m_error; }
	[[nodiscard]] const DapProtocolCodecLimits& GetLimits() const noexcept { return m_limits; }

private:
	[[nodiscard]] bool FinishHeader();
	[[nodiscard]] bool FinishBody(std::vector<DapMessage>& completedMessages);
	void Fail(EDapProtocolCodecError error) noexcept;
	void ClearPartialInput() noexcept;

	DapProtocolCodecLimits m_limits;
	EDapProtocolCodecState m_state = EDapProtocolCodecState::ReadingHeader;
	EDapProtocolCodecError m_error = EDapProtocolCodecError::None;
	std::string m_header;
	std::size_t m_expectedBodyBytes = 0;
	std::string m_body;
};

} // namespace debug::dap
