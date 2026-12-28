/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace textmate {

//! Index into `the grammar arena`. Rules form a graph (repository entries can
//! reference each other, including cyclically), so they are addressed by a
//! stable small integer rather than owned by value, matching vscode-textmate's
//! own numeric `ruleId` scheme.
using RuleId = std::int32_t;
inline constexpr RuleId kInvalidRuleId = -1;

//! How an unresolved `include` value names its target. Resolution happens at
//! tokenize time (see `TextMateGrammarCompiler.h`), not at compile time, so a
//! forward reference to a repository entry declared later in the same
//! document — or a cyclic pair of repository entries — both work.
enum class EIncludeKind : std::uint8_t {
	//! `#name`: a member of the (root-level) `repository` object.
	RepositoryEntry,
	//! `$self`: the grammar's own top-level `patterns`.
	Self,
	//! `$base`: the top-level patterns of whichever grammar is actually being
	//! tokenized. Sakura NEXT does not yet support one grammar being injected
	//! as a base for another (VS Code's language-injection graph), so `$base`
	//! currently resolves identically to `$self`; this is a documented
	//! divergence, not silent wrong behavior; see `textmate/CLAUDE.md`.
	Base,
	//! `source.foo` or `source.foo#name`: a rule in a *different* grammar,
	//! addressed by scope name. Resolved through the injected
	//! `IExternalGrammarResolver`; see `TextMateGrammarCompiler.h`.
	ExternalGrammar,
};

struct IncludeReference final {
	const EIncludeKind kind = EIncludeKind::Self;
	//! For `RepositoryEntry`: the name after `#`.
	//! For `ExternalGrammar`: the scope name before an optional `#`.
	const std::wstring primaryName;
	//! For `ExternalGrammar` only: the name after `#`, when present.
	const std::wstring secondaryName;
};

//! One element of a `patterns` array (or of `include`, which is a single
//! implicit pattern). Either a rule that has already been compiled in this
//! document (`RuleId`), or a reference that must be resolved later.
using PatternRef = std::variant<RuleId, IncludeReference>;

//! One entry of a `captures` / `beginCaptures` / `endCaptures` /
//! `whileCaptures` map, keyed by capture-group number (0 = whole match).
struct CaptureRule final {
	const int groupIndex = 0;
	const std::wstring name;
	//! Set when the capture itself has a nested `patterns` array (recursive
	//! tokenization of the captured substring). `kInvalidRuleId` when the
	//! capture is a plain `{ "name": "..." }` entry.
	const RuleId nestedPatternsRuleId = kInvalidRuleId;
};

enum class ERuleKind : std::uint8_t {
	//! A leaf `match` rule: matches a single regex, applies `name` to the
	//! whole match, and applies `captures` to the numbered sub-groups.
	Match,
	//! A `begin`/`end` pair. `name` applies to the whole begin..end span;
	//! `contentName` applies to the span strictly between begin and end.
	//! `patterns` tokenizes the content between begin and end.
	BeginEnd,
	//! A `begin`/`while` pair. Like `BeginEnd`, except every content line
	//! must additionally match `while` to remain inside the rule; the first
	//! line that fails to match `while` ends the rule *before* that line is
	//! otherwise tokenized by it.
	BeginWhile,
	//! A rule that exists only to hold a `patterns` array: the synthetic root
	//! rule for a grammar's top-level `patterns`, or any encountered
	//! `{ "patterns": [...] }` object that has neither `match` nor `begin`.
	IncludeOnly,
};

class Grammar;

//! One compiled TextMate rule. Uncompiled regex *source* strings are kept
//! here rather than compiled `OnigmoPattern` objects: `end`/`while` sources
//! can contain back-references (`\1`..`\9`) into the `begin` match of the
//! specific instance that pushed them, so the same rule compiles a different
//! `end`/`while` regex on every push when `endHasBackReferences` is true (see
//! `TextMateTokenizer.cpp`). Regex compilation is therefore owned by the
//! tokenizer's per-line matching, not by this static model.
class TextMateRule final {
public:
	TextMateRule(const Grammar& owner, RuleId index, ERuleKind type) noexcept
		: id(index), kind(type), m_owner(owner) {}
	const RuleId id;
	const ERuleKind kind;
	[[nodiscard]] const Grammar& Owner() const noexcept { return m_owner; }
	[[nodiscard]] const auto& Name() const noexcept { return m_name; }
	[[nodiscard]] const auto& ContentName() const noexcept { return m_contentName; }
	[[nodiscard]] const auto& MatchSource() const noexcept { return m_matchSource; }
	[[nodiscard]] const auto& Captures() const noexcept { return m_captures; }
	[[nodiscard]] const auto& BeginSource() const noexcept { return m_beginSource; }
	[[nodiscard]] const auto& BeginCaptures() const noexcept { return m_beginCaptures; }
	[[nodiscard]] const auto& EndSource() const noexcept { return m_endSource; }
	[[nodiscard]] const auto& EndCaptures() const noexcept { return m_endCaptures; }
	[[nodiscard]] const auto& WhileSource() const noexcept { return m_whileSource; }
	[[nodiscard]] const auto& WhileCaptures() const noexcept { return m_whileCaptures; }
	[[nodiscard]] bool AppliesEndLast() const noexcept { return m_applyEndPatternLast; }
	[[nodiscard]] const auto& Patterns() const noexcept { return m_patterns; }

private:
	friend class TextMateGrammarCompiler;
	const Grammar& m_owner;
	//! Scope pushed for the rule's own extent (whole match, or begin..end).
	std::wstring m_name;
	//! `BeginEnd`/`BeginWhile` only: scope pushed strictly inside the span.
	std::wstring m_contentName;

	//! `Match` only.
	std::wstring m_matchSource;
	std::vector<CaptureRule> m_captures;

	//! `BeginEnd`/`BeginWhile` only.
	std::wstring m_beginSource;
	std::vector<CaptureRule> m_beginCaptures;
	//! `BeginEnd` only.
	std::wstring m_endSource;
	std::vector<CaptureRule> m_endCaptures;
	//! `BeginWhile` only.
	std::wstring m_whileSource;
	std::vector<CaptureRule> m_whileCaptures;
	//! When true (vscode-textmate's default is false), the rule's own `end`
	//! pattern is evaluated *after* nested `patterns` rather than before, so a
	//! pattern that would also match at the end position wins over closing
	//! the rule.
	bool m_applyEndPatternLast = false;

	//! `IncludeOnly`/`BeginEnd`/`BeginWhile`: nested pattern list. Empty for
	//! `Match` and for a `BeginEnd`/`BeginWhile` rule with no explicit
	//! `patterns` (the span's content then tokenizes as plain text).
	std::vector<PatternRef> m_patterns;

	//! Skipped `disabled: true`/`disabled: 1` sources compile to no rule at
	//! all rather than to a "disabled" flag, matching how vscode-textmate
	//! treats VS Code's grammar debugging affordance.
};

//! One grammar document, compiled from either JSON or plist source through
//! `TextMateGrammarCompiler`. Immutable once built; tokenization (see
//! `TextMateTokenizer.h`) only reads it.
class Grammar final : public std::enable_shared_from_this<Grammar> {
public:
	Grammar() = default;
	// Rules point back to this arena. A published document has a stable
	// address and can be shared by its resolver and active tokenizers.
	Grammar(const Grammar&) = delete;
	Grammar& operator=(const Grammar&) = delete;

	[[nodiscard]] const auto& ScopeName() const noexcept { return m_scopeName; }
	[[nodiscard]] const auto& FileTypes() const noexcept { return m_fileTypes; }
	[[nodiscard]] const auto& FirstLineMatchSource() const noexcept { return m_firstLineMatchSource; }
	[[nodiscard]] const TextMateRule* RootRule() const noexcept { return Rule(m_rootRuleId); }
	[[nodiscard]] const TextMateRule* NamedRule(const std::wstring& name) const
	{
		const auto entry = m_repository.find(name);
		return entry == m_repository.end() ? nullptr : Rule(entry->second);
	}
	[[nodiscard]] const TextMateRule* Rule(RuleId id) const noexcept
	{
		if (id < 0 || static_cast<std::size_t>(id) >= m_rules.size()) return nullptr;
		return m_rules[static_cast<std::size_t>(id)].get();
	}

private:
	friend class TextMateGrammarCompiler;
	std::wstring m_scopeName;
	std::vector<std::wstring> m_fileTypes;
	//! Present only when the source declared `firstLineMatch`; VS Code uses
	//! it to guess a grammar for an extensionless file. Sakura NEXT does not
	//! yet call into this (language *selection* is a separate, pre-existing
	//! subsystem — see `sakura_core/types/`); the field is retained so a
	//! future integration does not need to re-parse the source.
	std::optional<std::wstring> m_firstLineMatchSource;

	//! Rule arena. `RuleId` is an index into this vector; `rules[i]->id == i`
	//! always holds.
	std::vector<std::unique_ptr<TextMateRule>> m_rules;
	//! Synthetic `IncludeOnly` rule holding the document's top-level
	//! `patterns`; `$self` and `$base` (see `EIncludeKind::Base`) both
	//! resolve here.
	RuleId m_rootRuleId = kInvalidRuleId;
	//! Root-level `repository` members only. A `repository` object nested
	//! inside a `begin`/`end`/`patterns` rule (legal but rare in real-world
	//! grammars) is intentionally not merged in; see `textmate/CLAUDE.md`
	//! "Known gaps".
	std::unordered_map<std::wstring, RuleId> m_repository;
};

} // namespace textmate
