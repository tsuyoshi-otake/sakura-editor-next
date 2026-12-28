/*! @file @brief Bounded native syntax highlighting for Markdown fenced code. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <string_view>
#include <vector>

namespace markdown {

//! Semantic token classes consumed by the native Markdown preview renderer.
enum class CodeTokenKind : std::uint8_t {
	Keyword,
	Type,
	Literal,
	Number,
	String,
	Comment,
	Operator,
	Punctuation,
	Preprocessor,
	Tag,
	Attribute,
	Variable,
	Heading,
	Emphasis,
	Code,
	Link,
};

//! Every scan finishes in one explicit terminal state, including malformed input.
enum class CodeHighlightTerminalState : std::uint8_t {
	Completed,
	UnterminatedString,
	UnterminatedComment,
	UnterminatedConstruct,
	TokenLimitReached,
};

//! A half-open span in the unchanged UTF-16 source.
class CodeHighlightToken final {
public:
	constexpr CodeHighlightToken(CodeTokenKind kind, std::size_t start, std::size_t length) noexcept
		: m_kind(kind), m_start(start), m_length(length) {}

	[[nodiscard]] constexpr CodeTokenKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] constexpr std::size_t Start() const noexcept { return m_start; }
	[[nodiscard]] constexpr std::size_t Length() const noexcept { return m_length; }
	[[nodiscard]] constexpr std::size_t End() const noexcept
	{
		const auto maximum = (std::numeric_limits<std::size_t>::max)();
		return m_length > maximum - m_start ? maximum : m_start + m_length;
	}
	[[nodiscard]] constexpr bool operator==(const CodeHighlightToken& other) const noexcept
	{
		return m_kind == other.m_kind && m_start == other.m_start && m_length == other.m_length;
	}

private:
	CodeTokenKind m_kind;
	std::size_t m_start;
	std::size_t m_length;
};

//! Published only after scanning, with ordered non-overlapping tokens.
class CodeHighlightResult final {
public:
	CodeHighlightResult(std::wstring language, std::vector<CodeHighlightToken> tokens,
		CodeHighlightTerminalState state, std::size_t scanned, std::size_t work) noexcept
		: m_language(std::move(language)), m_tokens(std::move(tokens)),
		  m_state(state), m_scanned(scanned), m_work(work) {}

	//! Canonical language name. Unsupported inputs normalize to "plain".
	[[nodiscard]] const std::wstring& Language() const noexcept { return m_language; }
	[[nodiscard]] const std::vector<CodeHighlightToken>& Tokens() const noexcept { return m_tokens; }
	[[nodiscard]] CodeHighlightTerminalState TerminalState() const noexcept { return m_state; }
	//! Number of UTF-16 code units consumed by the state machine.
	[[nodiscard]] std::size_t ScannedLength() const noexcept { return m_scanned; }
	//! Deterministic character probes plus SIMD-skipped code units, for linearity tests.
	[[nodiscard]] std::size_t WorkUnits() const noexcept { return m_work; }

private:
	std::wstring m_language;
	std::vector<CodeHighlightToken> m_tokens;
	CodeHighlightTerminalState m_state;
	std::size_t m_scanned;
	std::size_t m_work;
};

inline constexpr std::size_t kDefaultMaximumCodeHighlightTokens = 16 * 1024;

//! Trims and ASCII-folds a fence language, then maps aliases to a supported name.
[[nodiscard]] std::wstring NormalizeMarkdownCodeLanguage(std::wstring_view language);

//! Highlights without modifying source. Token output is bounded while scanning still
//! reaches the end, so callers can distinguish truncation from malformed input.
[[nodiscard]] CodeHighlightResult HighlightMarkdownCode(
	std::wstring_view language,
	std::wstring_view source,
	std::size_t maximumTokens = kDefaultMaximumCodeHighlightTokens);

} // namespace markdown
