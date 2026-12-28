/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "terminal/tmux/TmuxCli.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <utility>

namespace terminal::tmux {
namespace {

[[nodiscard]] std::string Diagnostic(std::string_view code)
{
	std::string value = "sakura-tmux: ";
	value.append(code.data(), code.size());
	value.push_back('\n');
	return value;
}

[[nodiscard]] std::string ParseDiagnostic(TmuxParseCode code, std::string_view supplied)
{
	if (!supplied.empty()) return Diagnostic(supplied);
	return Diagnostic(code == TmuxParseCode::UnsupportedSurface ? "unsupported-surface" : "invalid-usage");
}

[[nodiscard]] std::string ResultDiagnostic(TmuxCommandResultCode code, std::string_view supplied)
{
	if (!supplied.empty()) return Diagnostic(supplied);
	switch (code) {
	case TmuxCommandResultCode::InvalidUsage: return Diagnostic("invalid-usage");
	case TmuxCommandResultCode::UnsupportedSurface: return Diagnostic("unsupported-surface");
	case TmuxCommandResultCode::TargetMissing: return Diagnostic("target-missing");
	case TmuxCommandResultCode::TopologyChanged: return Diagnostic("topology-changed");
	case TmuxCommandResultCode::Denied: return Diagnostic("access-denied");
	case TmuxCommandResultCode::Unavailable: return Diagnostic("runtime-unavailable");
	case TmuxCommandResultCode::ResourceExhausted: return Diagnostic("resource-exhausted");
	case TmuxCommandResultCode::DeadlineExceeded: return Diagnostic("deadline-exceeded");
	case TmuxCommandResultCode::Ambiguous: return Diagnostic("ambiguous");
	case TmuxCommandResultCode::InternalError: return Diagnostic("internal-error");
	case TmuxCommandResultCode::Succeeded: break;
	}
	return Diagnostic("internal-error");
}

[[nodiscard]] TmuxCliResponse InternalError() noexcept
{
	// A diagnostic allocation can itself fail. Keep a failing exit status
	// without allocating again or committing partial output.
	return platform::foundation::CallbackBoundary::Invoke([] {
		return TmuxCliResponse{ 1, {}, Diagnostic("internal-error") };
	}, []() noexcept { return TmuxCliResponse{}; });
}

} // namespace

TmuxCliResponse TmuxCli::Run(const std::vector<std::string>& argv, ITmuxRuntimePort& runtime,
	const TmuxCompatibilityProfile& profile, TmuxDispatcherLimits limits, const TmuxCallerContext caller) noexcept
{
	return platform::foundation::CallbackBoundary::Invoke([&]() -> TmuxCliResponse {
		TmuxCommand command;
		const auto parse = TmuxArgumentParser::Parse(argv, command);
		if (parse.code != TmuxParseCode::Succeeded) return FromParse(parse);
		return FromDispatch(TmuxCommandDispatcher(runtime, profile, std::move(limits), caller).Dispatch(command));
	}, InternalError);
}

TmuxCliResponse TmuxCli::FromParse(const TmuxParseResult& parse) noexcept
{
	return platform::foundation::CallbackBoundary::Invoke([&] {
		return TmuxCliResponse{ 1, {}, ParseDiagnostic(parse.code, parse.diagnosticCode) };
	}, InternalError);
}

TmuxCliResponse TmuxCli::FromDispatch(TmuxCommandResult dispatch) noexcept
{
	return platform::foundation::CallbackBoundary::Invoke([&] {
		if (dispatch.Succeeded()) return TmuxCliResponse{ 0, std::move(dispatch).TakeStdout(), {} };
		return TmuxCliResponse{ 1, {}, ResultDiagnostic(dispatch.code, dispatch.diagnosticCode) };
	}, InternalError);
}

} // namespace terminal::tmux
