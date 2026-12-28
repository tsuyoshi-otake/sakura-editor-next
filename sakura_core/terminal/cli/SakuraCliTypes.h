/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <string>
#include <string_view>
#include <utility>

namespace terminal::cli {

//! Complete process-facing result. Output is kept as UTF-8 without a BOM.
class SakuraCliProcessResult final {
public:
	SakuraCliProcessResult() noexcept = default;
	SakuraCliProcessResult(int exitCode, std::string stdoutText, std::string stderrText) noexcept
		: m_exitCode(exitCode), m_stdoutText(std::move(stdoutText)), m_stderrText(std::move(stderrText)) {}

	[[nodiscard]] bool Succeeded() const noexcept { return m_exitCode == 0; }
	[[nodiscard]] int ExitCode() const noexcept { return m_exitCode; }
	[[nodiscard]] const std::string& StdoutText() const noexcept { return m_stdoutText; }
	[[nodiscard]] const std::string& StderrText() const noexcept { return m_stderrText; }

private:
	int m_exitCode{ 1 };
	std::string m_stdoutText;
	std::string m_stderrText;
};

//! Sink used by the thin OS entry point. Implementations must write bytes as-is.
class ISakuraCliOutput {
public:
	virtual ~ISakuraCliOutput() = default;
	[[nodiscard]] virtual bool WriteStdout(std::string_view bytes) noexcept = 0;
	[[nodiscard]] virtual bool WriteStderr(std::string_view bytes) noexcept = 0;
};

[[nodiscard]] inline bool WriteSakuraCliResult(
	const SakuraCliProcessResult& result, ISakuraCliOutput& output) noexcept
{
	if (!result.StdoutText().empty() && !output.WriteStdout(result.StdoutText())) return false;
	if (!result.StderrText().empty() && !output.WriteStderr(result.StderrText())) return false;
	return true;
}

} // namespace terminal::cli
