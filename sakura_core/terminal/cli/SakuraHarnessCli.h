/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "terminal/cli/SakuraCliTypes.h"

#include <sakura/harnessbridge/HarnessBridgeClientSession.h>
#include <sakura/harnessbridge/HarnessBridgeOperationDispatcher.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace terminal::cli {

inline constexpr std::size_t kSakuraHarnessMaximumArgc = 256;
inline constexpr std::size_t kSakuraHarnessMaximumArgumentWideChars = 64u * 1024u;
inline constexpr std::size_t kSakuraHarnessMaximumInputBytes = 256u * 1024u;
inline constexpr std::size_t kSakuraHarnessMaximumJsonLineBytes = 512u * 1024u;
inline constexpr std::chrono::milliseconds kSakuraHarnessDefaultOperationTimeout =
	std::chrono::seconds(30);
inline constexpr std::chrono::milliseconds kSakuraHarnessMaximumOperationTimeout =
	std::chrono::seconds(30);
inline constexpr std::chrono::milliseconds kSakuraHarnessMaximumWait =
	std::chrono::minutes(5);

class SakuraHarnessEnvironment final {
public:
	SakuraHarnessEnvironment() = default;
	SakuraHarnessEnvironment(std::wstring endpoint, std::wstring target, std::wstring capability,
		std::optional<platform::harnessbridge::HarnessEndpointId> endpointId) noexcept
		: m_endpoint(std::move(endpoint)), m_target(std::move(target)), m_capability(std::move(capability)),
		  m_endpointId(std::move(endpointId)) {}

	[[nodiscard]] bool IsComplete() const noexcept
	{
		return !m_endpoint.empty() && !m_target.empty() && !m_capability.empty();
	}
	[[nodiscard]] const std::wstring& Endpoint() const noexcept { return m_endpoint; }
	[[nodiscard]] const std::wstring& Target() const noexcept { return m_target; }
	[[nodiscard]] const std::wstring& Capability() const noexcept { return m_capability; }
	// The bridge protocol has no authenticated endpoint-id field. Message
	// operations require the broker identity to be provided separately.
	[[nodiscard]] const auto& EndpointId() const noexcept { return m_endpointId; }

private:
	std::wstring m_endpoint;
	std::wstring m_target;
	std::wstring m_capability;
	std::optional<platform::harnessbridge::HarnessEndpointId> m_endpointId;
};

enum class SakuraHarnessCommandKind : std::uint8_t {
	Version,
	EndpointRegister,
	EndpointList,
	MessageSend,
	MessageReceive,
	MessageAck,
	RunPublish,
	RunWait,
};

class SakuraHarnessParseResult;

//! Only the parser assembles a command. In particular a missing wait differs
//! from a requested zero delay, and grants come only from a validated list.
class SakuraHarnessCommand final {
public:
	static constexpr std::size_t kMaximumMessages = 128;
	[[nodiscard]] SakuraHarnessCommandKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] const auto& EndpointName() const noexcept { return m_endpointName; }
	[[nodiscard]] auto Grants() const noexcept { return m_grants; }
	[[nodiscard]] const auto& Endpoint() const noexcept { return m_endpoint; }
	[[nodiscard]] const auto& LocalEndpoint() const noexcept { return m_localEndpoint; }
	[[nodiscard]] const auto& Message() const noexcept { return m_message; }
	[[nodiscard]] const auto& ReplyTo() const noexcept { return m_replyTo; }
	[[nodiscard]] const auto& Run() const noexcept { return m_run; }
	[[nodiscard]] const auto& MessageType() const noexcept { return m_messageType; }
	[[nodiscard]] auto RequestedWait() const noexcept { return m_wait; }
	[[nodiscard]] auto RunStatus() const noexcept { return m_runStatus; }
	[[nodiscard]] bool PayloadFromStdin() const noexcept { return m_payloadFromStdin; }

private:
	friend SakuraHarnessParseResult ParseSakuraHarnessArguments(std::span<const std::wstring_view>) noexcept;
	static SakuraHarnessParseResult ParseNarrowArguments(std::vector<std::string> arguments);

	SakuraHarnessCommandKind m_kind{ SakuraHarnessCommandKind::Version };
	std::string m_endpointName;
	platform::harnessbridge::EHarnessGrant m_grants{ platform::harnessbridge::EHarnessGrant::None };
	std::optional<platform::harnessbridge::HarnessEndpointId> m_endpoint, m_localEndpoint;
	std::optional<platform::harnessbridge::HarnessMessageId> m_message, m_replyTo;
	std::optional<platform::harnessbridge::HarnessRunId> m_run;
	std::string m_messageType;
	std::optional<std::chrono::milliseconds> m_wait;
	std::optional<platform::harnessbridge::EHarnessRunTerminalStatus> m_runStatus;
	bool m_payloadFromStdin{};
};

enum class SakuraHarnessParseOutcome : std::uint8_t {
	Parsed,
	InvalidUsage,
	Unsupported,
	ResourceExhausted,
};

class SakuraHarnessParseResult final {
public:
	SakuraHarnessParseResult() = default;
	SakuraHarnessParseResult(SakuraHarnessParseOutcome status, SakuraHarnessCommand command) noexcept
		: outcome(status), m_command(std::move(command)) {}

	const SakuraHarnessParseOutcome outcome = SakuraHarnessParseOutcome::InvalidUsage;
	[[nodiscard]] const SakuraHarnessCommand& Command() const noexcept { return m_command; }

private:
	SakuraHarnessCommand m_command;
};

//! Narrow bridge seam used by the pure CLI and by standalone tests.
class ISakuraHarnessBridgeClient {
public:
	virtual ~ISakuraHarnessBridgeClient() = default;
	[[nodiscard]] virtual platform::harnessbridge::HarnessBridgeClientConnectResult Connect(
		const SakuraHarnessEnvironment&) = 0;
	[[nodiscard]] virtual platform::harnessbridge::HarnessBridgeClientOperationResult Execute(
		platform::harnessbridge::EHarnessOperationKind operation,
		std::span<const std::uint8_t> payload, std::chrono::milliseconds timeout) = 0;
	virtual void Close() noexcept = 0;
};

//! Generates opaque IDs for client-side message/request correlation. Production
//! implementations must use a CSPRNG; tests can inject deterministic IDs.
class ISakuraHarnessIdSource {
public:
	virtual ~ISakuraHarnessIdSource() = default;
	[[nodiscard]] virtual std::optional<platform::harnessbridge::HarnessOpaqueId> NextId() noexcept = 0;
};

[[nodiscard]] SakuraHarnessParseResult ParseSakuraHarnessArguments(
	std::span<const std::wstring_view> arguments) noexcept;

[[nodiscard]] std::optional<platform::harnessbridge::HarnessOpaqueId> ParseSakuraHarnessId(
	std::string_view value) noexcept;
[[nodiscard]] std::string FormatSakuraHarnessId(
	const platform::harnessbridge::HarnessOpaqueId& value);

[[nodiscard]] int SakuraHarnessExitCode(
	platform::harnessbridge::EHarnessTerminalStatus status) noexcept;
[[nodiscard]] std::string SakuraHarnessStatusName(
	platform::harnessbridge::EHarnessTerminalStatus status);

//! Executes one structured command. argv excludes argv[0]. stdinPayload is
//! consumed only by commands that explicitly request --payload-stdin.
[[nodiscard]] SakuraCliProcessResult RunSakuraHarnessCli(
	std::span<const std::wstring_view> arguments,
	const SakuraHarnessEnvironment& environment,
	ISakuraHarnessBridgeClient& bridge,
	ISakuraHarnessIdSource& ids,
	std::span<const std::uint8_t> stdinPayload = {},
	std::chrono::milliseconds timeout = kSakuraHarnessDefaultOperationTimeout) noexcept;

[[nodiscard]] SakuraCliProcessResult RunSakuraHarnessCli(
	int argc, wchar_t* const* argv,
	const SakuraHarnessEnvironment& environment,
	ISakuraHarnessBridgeClient& bridge,
	ISakuraHarnessIdSource& ids,
	std::span<const std::uint8_t> stdinPayload = {},
	std::chrono::milliseconds timeout = kSakuraHarnessDefaultOperationTimeout) noexcept;

} // namespace terminal::cli
