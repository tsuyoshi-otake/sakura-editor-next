/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "terminal/cli/SakuraTmuxCli.h"

#include <sakura/harnessbridge/HarnessBridgeOperationDispatcher.h>
#include "terminal/tmux/TmuxCommandTypes.h"

#include "terminal/cli/SakuraCliInvocation.h"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

namespace terminal::cli {
namespace {

constexpr std::wstring_view kEndpointName = L"SAKURA_HARNESS_ENDPOINT_V1";
constexpr std::wstring_view kTargetName = L"SAKURA_TERMINAL_TARGET_V1";
constexpr std::wstring_view kCapabilityName = L"SAKURA_HARNESS_CAPABILITY_V1";
constexpr detail::SakuraCliInvocation kInvocation{ "sakura-tmux", 1, 1, 1 };

[[nodiscard]] bool IsRequiredName(const std::wstring_view name, const std::wstring_view expected) noexcept
{
	if (name.size() != expected.size()) return false;
	for (std::size_t i = 0; i < name.size(); ++i) {
		const auto lower = [](wchar_t value) noexcept {
			return value >= L'A' && value <= L'Z' ? static_cast<wchar_t>(value + (L'a' - L'A')) : value;
		};
		if (lower(name[i]) != lower(expected[i])) return false;
	}
	return true;
}

[[nodiscard]] bool IsScalar(const char32_t value) noexcept
{
	return value <= 0x10ffff && !(value >= 0xd800 && value <= 0xdfff);
}

void AppendUtf8(std::string& output, const char32_t value)
{
	if (value <= 0x7f) {
		output.push_back(static_cast<char>(value));
	} else if (value <= 0x7ff) {
		output.push_back(static_cast<char>(0xc0 | (value >> 6)));
		output.push_back(static_cast<char>(0x80 | (value & 0x3f)));
	} else if (value <= 0xffff) {
		output.push_back(static_cast<char>(0xe0 | (value >> 12)));
		output.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
		output.push_back(static_cast<char>(0x80 | (value & 0x3f)));
	} else {
		output.push_back(static_cast<char>(0xf0 | (value >> 18)));
		output.push_back(static_cast<char>(0x80 | ((value >> 12) & 0x3f)));
		output.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
		output.push_back(static_cast<char>(0x80 | (value & 0x3f)));
	}
}

[[nodiscard]] SakuraCliProcessResult DecodeResponse(
	const platform::harnessbridge::HarnessBridgeClientOperationResult& operation)
{
	if (!operation.Payload().empty()) {
		if (auto response = platform::harnessbridge::DecodeHarnessBridgeTmuxResponse(operation.Payload())) {
			auto [output, diagnostic] = std::move(*response).TakeOutput();
			return { response->ExitCode(), std::move(output), std::move(diagnostic) };
		}
	}
	return { 1, {}, operation.Status() == platform::harnessbridge::EHarnessTerminalStatus::Succeeded
		? kInvocation.Diagnostic("protocol-error") : SakuraTmuxStatusDiagnostic(operation.Status()) };
}

} // namespace

std::optional<SakuraTmuxEnvironment> ParseSakuraTmuxEnvironmentBlock(
	const std::span<const wchar_t> environmentBlock) noexcept
{
	if (environmentBlock.empty() || environmentBlock.data() == nullptr
		|| environmentBlock.size() > 256u * 1024u) return std::nullopt;
	std::wstring_view endpoint;
	std::wstring_view target;
	std::wstring_view capability;
	bool terminated = false;
	std::size_t offset = 0;
	while (offset < environmentBlock.size()) {
		const auto begin = offset;
		while (offset < environmentBlock.size() && environmentBlock[offset] != L'\0') ++offset;
		if (offset == environmentBlock.size()) return std::nullopt;
		const std::wstring_view entry(environmentBlock.data() + begin, offset - begin);
		++offset;
		if (entry.empty()) {
			terminated = true;
			break;
		}
		const auto separator = entry.find(L'=');
		if (separator == std::wstring_view::npos || separator == 0) continue;
		const auto name = entry.substr(0, separator);
		const auto value = entry.substr(separator + 1);
		if (IsRequiredName(name, kEndpointName)) {
			if (!endpoint.empty() || !detail::IsSafeEnvironmentValue(value, kSakuraTmuxMaximumEnvironmentWideChars)) return std::nullopt;
			endpoint = value;
		} else if (IsRequiredName(name, kTargetName)) {
			if (!target.empty() || !detail::IsSafeEnvironmentValue(value, kSakuraTmuxMaximumEnvironmentWideChars)) return std::nullopt;
			target = value;
		} else if (IsRequiredName(name, kCapabilityName)) {
			if (!capability.empty() || !detail::IsSafeEnvironmentValue(value, kSakuraTmuxMaximumEnvironmentWideChars)) return std::nullopt;
			capability = value;
		}
	}
	if (!terminated || endpoint.empty() || target.empty() || capability.empty()) return std::nullopt;
	return platform::foundation::CallbackBoundary::Invoke([&]() -> std::optional<SakuraTmuxEnvironment> {
		return SakuraTmuxEnvironment{ std::wstring(endpoint), std::wstring(target), std::wstring(capability) };
	}, []() noexcept { return std::optional<SakuraTmuxEnvironment>{}; });
}

std::optional<std::string> SakuraWideToUtf8(
	const std::wstring_view value, const std::size_t maximumWideChars) noexcept
{
	if (value.size() > maximumWideChars) return std::nullopt;
	return platform::foundation::CallbackBoundary::Invoke([&]() -> std::optional<std::string> {
		std::string result;
		result.reserve(value.size());
		for (std::size_t index = 0; index < value.size(); ++index) {
			char32_t scalar = static_cast<char32_t>(value[index]);
			if constexpr (sizeof(wchar_t) == sizeof(char16_t)) {
				if (scalar >= 0xd800 && scalar <= 0xdbff) {
					if (index + 1 >= value.size()) return std::nullopt;
					const auto low = static_cast<char32_t>(value[index + 1]);
					if (low < 0xdc00 || low > 0xdfff) return std::nullopt;
					scalar = 0x10000 + ((scalar - 0xd800) << 10) + (low - 0xdc00);
					++index;
				}
			}
			if (!IsScalar(scalar)) return std::nullopt;
			AppendUtf8(result, scalar);
		}
		return result;
	}, []() noexcept { return std::optional<std::string>{}; });
}

std::string SakuraTmuxStatusDiagnostic(const platform::harnessbridge::EHarnessTerminalStatus status)
{
	using platform::harnessbridge::EHarnessTerminalStatus;
	switch (status) {
	case EHarnessTerminalStatus::InvalidRequest: return kInvocation.Diagnostic("invalid-usage");
	case EHarnessTerminalStatus::UnsupportedVersion: return kInvocation.Diagnostic("unsupported-version");
	case EHarnessTerminalStatus::UnsupportedCapability: return kInvocation.Diagnostic("bridge-unavailable");
	case EHarnessTerminalStatus::UnsupportedTmuxSurface: return kInvocation.Diagnostic("unsupported-surface");
	case EHarnessTerminalStatus::ProfileMismatch: return kInvocation.Diagnostic("profile-mismatch");
	case EHarnessTerminalStatus::EditorMismatch: return kInvocation.Diagnostic("editor-mismatch");
	case EHarnessTerminalStatus::GenerationMismatch: return kInvocation.Diagnostic("generation-mismatch");
	case EHarnessTerminalStatus::TargetMissing: return kInvocation.Diagnostic("target-missing");
	case EHarnessTerminalStatus::TopologyChanged: return kInvocation.Diagnostic("topology-changed");
	case EHarnessTerminalStatus::NotRunning: return kInvocation.Diagnostic("not-running");
	case EHarnessTerminalStatus::AccessDenied: return kInvocation.Diagnostic("access-denied");
	case EHarnessTerminalStatus::DeadlineExceeded: return kInvocation.Diagnostic("deadline-exceeded");
	case EHarnessTerminalStatus::Cancelled: return kInvocation.Diagnostic("cancelled");
	case EHarnessTerminalStatus::ServerStopping: return kInvocation.Diagnostic("server-stopping");
	case EHarnessTerminalStatus::ResourceExhausted: return kInvocation.Diagnostic("resource-exhausted");
	case EHarnessTerminalStatus::OperationUnknown: return kInvocation.Diagnostic("operation-unknown");
	case EHarnessTerminalStatus::Conflict: return kInvocation.Diagnostic("conflict");
	case EHarnessTerminalStatus::AlreadyTerminal: return kInvocation.Diagnostic("already-terminal");
	case EHarnessTerminalStatus::Ambiguous: return kInvocation.Diagnostic("ambiguous");
	case EHarnessTerminalStatus::ProtocolError: return kInvocation.Diagnostic("protocol-error");
	case EHarnessTerminalStatus::InternalError: return kInvocation.Diagnostic("internal-error");
	case EHarnessTerminalStatus::Succeeded: return {};
	}
	return kInvocation.Diagnostic("internal-error");
}

SakuraCliProcessResult RunSakuraTmuxCli(
	const std::span<const std::wstring_view> arguments,
	const SakuraTmuxEnvironment& environment,
	ISakuraTmuxBridgeClient& bridge,
	const std::chrono::milliseconds timeout) noexcept
{
	return kInvocation.Invoke([&]() -> SakuraCliProcessResult {
		if ((arguments.size() != 0 && arguments.data() == nullptr)
			|| arguments.size() > kSakuraTmuxMaximumArgc) {
			return { 1, {}, kInvocation.Diagnostic("resource-exhausted") };
		}
		if (arguments.size() == 1 && arguments.front() == L"-V") {
			std::string version(terminal::tmux::kTmuxCompatibilityVersion);
			version.push_back('\n');
			return { 0, std::move(version), {} };
		}
		if (arguments.empty()) {
			return { 1, {}, kInvocation.Diagnostic("invalid-usage") };
		}
		if (arguments.front() == L"-V") {
			return { 1, {}, kInvocation.Diagnostic("unsupported-global-option") };
		}
		if (!environment.IsComplete()
			|| !detail::IsSafeEnvironmentValue(environment.Endpoint(), kSakuraTmuxMaximumEnvironmentWideChars)
			|| !detail::IsSafeEnvironmentValue(environment.Target(), kSakuraTmuxMaximumEnvironmentWideChars)
			|| !detail::IsSafeEnvironmentValue(environment.Capability(), kSakuraTmuxMaximumEnvironmentWideChars)) {
			return { 1, {}, kInvocation.Diagnostic("invalid-environment") };
		}
		if (timeout <= std::chrono::milliseconds::zero()) {
			return { 1, {}, kInvocation.Diagnostic("invalid-timeout") };
		}
		std::vector<std::string> narrowArguments;
		narrowArguments.reserve(arguments.size());
		for (const auto argument : arguments) {
			auto narrow = SakuraWideToUtf8(argument);
			if (!narrow) {
				return { 1, {}, kInvocation.Diagnostic("invalid-argument") };
			}
			narrowArguments.push_back(std::move(*narrow));
		}
		const auto payload = platform::harnessbridge::EncodeHarnessBridgeTmuxArgv(narrowArguments);
		if (!payload) {
			return { 1, {}, kInvocation.Diagnostic("resource-exhausted") };
		}
		detail::CliConnectionScope closeGuard(bridge);
		const auto connected = bridge.Connect(environment);
		if (!connected.succeeded) {
			return { 1, {}, SakuraTmuxStatusDiagnostic(connected.status) };
		}
		const auto boundedTimeout = (std::min)(timeout, kSakuraTmuxMaximumOperationTimeout);
		const auto operation = bridge.ExecuteTmux(*payload, boundedTimeout);
		return DecodeResponse(operation);
	});
}

SakuraCliProcessResult RunSakuraTmuxCli(
	const int argc, wchar_t* const* argv, const SakuraTmuxEnvironment& environment,
	ISakuraTmuxBridgeClient& bridge, const std::chrono::milliseconds timeout) noexcept
{
	return kInvocation.WithNativeArguments<kSakuraTmuxMaximumArgc, kSakuraTmuxMaximumArgumentWideChars>(
		argc, argv, [&](std::span<const std::wstring_view> arguments) noexcept {
			return RunSakuraTmuxCli(arguments, environment, bridge, timeout);
		});
}

} // namespace terminal::cli
