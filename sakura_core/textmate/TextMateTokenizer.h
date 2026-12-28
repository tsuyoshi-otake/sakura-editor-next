/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "textmate/OnigmoRegexEngine.h"
#include "textmate/TextMateGrammarCompiler.h"
#include "textmate/TextMateGrammarModel.h"

namespace textmate {

//! One rule pushed on the tokenizer's rule stack: a `BeginEnd`/`BeginWhile`
//! instance currently "open" (its `begin`/`while` matched, its `end`/`while`
//! has not yet closed it), or the synthetic root frame. Frames are linked
//! into a persistent (structurally shared) stack via `parent`, exactly like
//! vscode-textmate's own `StackElement`: carrying the innermost
//! `RuleStackHandle` forward to the next line *is* "carrying the end-of-line
//! rule stack forward", the core contract of a line-based TextMate
//! tokenizer.
//!
//! `endOrWhilePattern` is compiled once, at push time, from `rule`'s
//! `endSource`/`whileSource` with `\1`..`\9` back-references substituted
//! using the specific `begin` match's captured text (see
//! `SubstituteBackReferences` in `TextMateTokenizer.cpp`). This is why it
//! lives on the frame instead of being cached per-`TextMateRule` the way
//! `match`/`begin` patterns are: two instances of the same rule pushed with
//! different begin-captures (e.g. two differently-quoted heredocs) compile
//! two different end patterns.
struct TextMateRuleStackFrame final {
	// Read the resolved names at push time. A frame copies these values,
	// keeps the compiled grammar alive and owns its substituted boundary.
	struct Context final {
		const Grammar& grammar;
		const TextMateRule& rule;
		const std::wstring_view name{};
		const std::wstring_view contentName{};
		const bool isWhileRule = false;
	};
	TextMateRuleStackFrame(std::shared_ptr<const TextMateRuleStackFrame> previous,
		Context context, std::wstring boundary);

	const std::shared_ptr<const TextMateRuleStackFrame> parent;
	const std::shared_ptr<const Grammar> owningGrammar;
	const TextMateRule& rule;
	const std::wstring name;
	const std::wstring contentName;
	const bool isWhileRule;
	//! Keep the substituted source for structural equality. Two instances
	//! of a heredoc rule may differ only in their actual closing delimiter.
	const std::wstring endOrWhileSource;
	//! Null for a root frame or if the boundary failed to compile. The
	//! enclosing while condition or end of the document can still close it.
	const std::unique_ptr<const OnigmoPattern> endOrWhilePattern;
};

using RuleStackHandle = std::shared_ptr<const TextMateRuleStackFrame>;

//! Structural equality of two rule stacks, in the spirit of vscode-textmate's
//! `StateStackImpl.equals`: pointer-equal fast path, then frame-by-frame
//! comparison of `rule`, `owningGrammar`, `name`, `contentName`, `isWhileRule`
//! and `endOrWhileSource`, walking `parent` chains iteratively (no recursion;
//! stacks can be arbitrarily deep). Two stacks are equivalent iff they
//! tokenize every following line identically.
[[nodiscard]] bool Equivalent(const RuleStackHandle& a, const RuleStackHandle& b);

//! One contiguous, non-empty run of a tokenized line sharing one scope path.
//! `scopes` is ordered outermost to innermost, matching
//! `vscode-textmate`'s `IToken.scopes` (e.g. `["source.js", "string.quoted.double.js"]`).
class TextMateToken final {
public:
	TextMateToken(std::size_t begin, std::size_t end, std::vector<std::wstring> scopes) noexcept
		: m_begin(begin), m_end(end), m_scopes(std::move(scopes)) {}

	[[nodiscard]] std::size_t Utf16Start() const noexcept { return m_begin; }
	[[nodiscard]] std::size_t Utf16End() const noexcept { return m_end; }
	[[nodiscard]] bool Contains(std::size_t offset) const noexcept { return m_begin <= offset && offset < m_end; }
	[[nodiscard]] const auto& Scopes() const noexcept { return m_scopes; }

private:
	std::size_t m_begin;
	std::size_t m_end;
	std::vector<std::wstring> m_scopes;
};

//! Tokenizes one `Grammar`'s worth of document lines, carrying a
//! `RuleStackHandle` across calls the way a real editor buffer would carry
//! it across lines: call `TokenizeLine` once per line, in order, top to
//! bottom, passing the previous call's `outNextState` back in as
//! `previousState` for the next. Re-tokenizing from a different starting
//! line requires either starting over from `InitialState()` or reusing a
//! `RuleStackHandle` captured after some earlier line -- there is no
//! "resynchronize mid-document" support here. TextMateLineCache owns
//! incremental retokenization and convergence across edits.
//!
//! Not thread-safe: `match`/`begin` pattern compilation is cached lazily
//! per-rule on first use (`m_staticPatternCache`), so concurrent calls into
//! the same `TextMateTokenizer` instance race on that cache. Use one
//! instance per thread, or serialize calls, same as the rest of
//! `sakura_core`'s per-document services.
class TextMateTokenizer final {
public:
	//! The compiler publishes a shared grammar. Keep it independently of
	//! the load result, which callers may discard before the next line.
	explicit TextMateTokenizer(const Grammar& grammar, IExternalGrammarResolver* externalResolver = nullptr)
		: m_grammar(grammar.shared_from_this()), m_externalResolver(externalResolver)
	{
	}

	//! The state to pass as `previousState` for the first line of a document.
	[[nodiscard]] RuleStackHandle InitialState() const;

	//! Tokenizes `line` (a single line's text, with no line-ending
	//! characters -- matching how the rest of `sakura_core` already splits
	//! lines). Grammar matching sees a final LF. Returned tokens span only
	//! the supplied text. `previousState` must be either `InitialState()` or a state
	//! this tokenizer previously returned; passing a null handle is
	//! equivalent to `InitialState()`. This operation can populate the
	//! tokenizer's static-pattern cache, including invalid-pattern entries.
	[[nodiscard]] std::vector<TextMateToken> TokenizeLine(std::wstring_view line, const RuleStackHandle& previousState, RuleStackHandle& outNextState);

private:
	struct CachedPattern final {
		CachedPattern(const Grammar& grammar, std::unique_ptr<OnigmoPattern> compiled)
			: owner(grammar.shared_from_this()), pattern(std::move(compiled)) {}
		// A borrowed external grammar can disappear after TokenizeLine.
		// Retain the owner for as long as its rule address is a cache key.
		const std::shared_ptr<const Grammar> owner;
		const std::unique_ptr<const OnigmoPattern> pattern;
	};

	const OnigmoPattern* GetOrCompileStaticPattern(const TextMateRule* rule);

	std::shared_ptr<const Grammar> m_grammar;
	IExternalGrammarResolver* m_externalResolver = nullptr;
	//! Lazily-compiled `match`/`begin` patterns, keyed by rule identity. These
	//! never contain back-references to another rule's captures, so (unlike
	//! `end`/`while`) one compiled pattern per rule is correct for every use.
	std::unordered_map<const TextMateRule*, CachedPattern> m_staticPatternCache;
};

} // namespace textmate
