/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"
#include "textmate/TextMateGrammarCompiler.h"

#include <algorithm>
#include <cwctype>

namespace textmate {

namespace {

//! Parses one `include` string into its structured form. See
//! `EIncludeKind` for what each shape means.
IncludeReference ParseIncludeString(std::wstring_view include)
{
	if (include == L"$self") return { EIncludeKind::Self, {}, {} };
	if (include == L"$base") return { EIncludeKind::Base, {}, {} };
	if (!include.empty() && include.front() == L'#') {
		return { EIncludeKind::RepositoryEntry, std::wstring(include.substr(1)), {} };
	}
	const auto hash = include.find(L'#');
	return { EIncludeKind::ExternalGrammar, std::wstring(include.substr(0, hash)),
		hash == std::wstring_view::npos ? std::wstring{} : std::wstring(include.substr(hash + 1)) };
}

} // namespace

class TextMateGrammarCompiler::Builder final {
public:
	explicit Builder(Grammar& grammar) : m_grammar(grammar) {}

	// Register the node before compiling its children. Recursive insertions
	// may grow the arena vector but never change a node's address or identity.
	TextMateRule& AllocateRule(ERuleKind kind)
	{
		const auto id = static_cast<RuleId>(m_grammar.m_rules.size());
		auto rule = std::make_unique<TextMateRule>(m_grammar, id, kind);
		return *m_grammar.m_rules.emplace_back(std::move(rule));
	}

	//! Compiles a `captures` / `beginCaptures` / `endCaptures` /
	//! `whileCaptures` object. Keys are decimal capture-group numbers (`"0"` is
	//! the whole match); non-numeric keys are skipped with a diagnostic rather
	//! than aborting, since a stray key should not lose every other capture.
	std::vector<CaptureRule> CompileCaptures(const TextMateGrammarValue* capturesNode)
	{
		std::vector<CaptureRule> result;
		const auto* object = capturesNode ? capturesNode->AsObject() : nullptr;
		if (!object) return result;
		result.reserve(object->size());

		for (const auto& [key, value] : *object) {
			if (key.empty() || !std::all_of(key.begin(), key.end(), [](wchar_t c) { return std::iswdigit(c) != 0; })) {
				m_diagnostics.push_back({L"textmate: capture key is not a non-negative integer: " + key});
				continue;
			}
			const auto group = std::stoi(key);
			const auto* name = value.Find(L"name");
			RuleId nested = kInvalidRuleId;
			if (const auto* patterns = value.Find(L"patterns")) {
				auto& holder = AllocateRule(ERuleKind::IncludeOnly);
				holder.m_patterns = CompilePatternsArray(patterns);
				nested = holder.id;
			}
			result.emplace_back(group, name ? name->AsStringOr(L"") : std::wstring{}, nested);
		}
		return result;
	}

	//! Compiles one `patterns` array into a list of already-resolved rules
	//! (`RuleId`) and deferred `include` references (`IncludeReference`).
	//! `disabled: true`/`1` entries are dropped entirely, matching how
	//! vscode-textmate treats VS Code's grammar-debugging affordance.
	std::vector<PatternRef> CompilePatternsArray(const TextMateGrammarValue* patternsNode)
	{
		std::vector<PatternRef> result;
		const auto* array = patternsNode ? patternsNode->AsArray() : nullptr;
		if (!array) return result;
		result.reserve(array->size());

		for (const auto& element : *array) {
			if (!element.IsObject()) {
				m_diagnostics.push_back({L"textmate: pattern array entry is not an object; skipped"});
				continue;
			}
			if (const auto* disabled = element.Find(L"disabled"); disabled && disabled->AsTruthy(false)) {
				continue;
			}
			if (const auto* include = element.Find(L"include"); include && include->IsString()) {
				result.emplace_back(ParseIncludeString(*include->AsString()));
				continue;
			}
			const RuleId ruleId = CompileRule(element);
			if (ruleId != kInvalidRuleId) {
				result.emplace_back(ruleId);
			}
		}
		return result;
	}

	//! Compiles one grammar rule object (a `patterns` element, or a
	//! `repository` member) into the arena. Returns `kInvalidRuleId` only for
	//! a `disabled` node, matching `CompilePatternsArray`'s contract; a
	//! `repository` entry that is `disabled` therefore also never gets a name
	//! in `Grammar::NamedRule`.
	RuleId CompileRule(const TextMateGrammarValue& node)
	{
		if (const auto* disabled = node.Find(L"disabled"); disabled && disabled->AsTruthy(false)) {
			return kInvalidRuleId;
		}

		const auto* matchNode = node.Find(L"match");
		const auto* beginNode = node.Find(L"begin");
		const auto* whileNode = node.Find(L"while");
		const auto* capturesNode = node.Find(L"captures");
		const auto* beginCapturesNode = node.Find(L"beginCaptures");
		const auto* endCapturesNode = node.Find(L"endCaptures");
		const auto* whileCapturesNode = node.Find(L"whileCaptures");

		if (matchNode && matchNode->IsString()) {
			auto& rule = AllocateRule(ERuleKind::Match);
			rule.m_name = NameOf(node);
			rule.m_matchSource = *matchNode->AsString();
			rule.m_captures = CompileCaptures(capturesNode);
			return rule.id;
		}

		if (beginNode && beginNode->IsString()) {
			const bool isWhile = whileNode && whileNode->IsString();
			auto& rule = AllocateRule(isWhile ? ERuleKind::BeginWhile : ERuleKind::BeginEnd);
			rule.m_name = NameOf(node);
			if (const auto* contentName = node.Find(L"contentName"); contentName) {
				rule.m_contentName = contentName->AsStringOr(L"");
			}
			rule.m_beginSource = *beginNode->AsString();
			//! `captures` is documented TextMate-grammar shorthand for
			//! supplying the same capture map to both sides of a begin/end (or
			//! begin/while) pair; an explicit `beginCaptures`/`endCaptures`/
			//! `whileCaptures` always takes precedence over it when present.
			rule.m_beginCaptures = CompileCaptures(beginCapturesNode ? beginCapturesNode : capturesNode);
			if (isWhile) {
				rule.m_whileSource = *whileNode->AsString();
				rule.m_whileCaptures = CompileCaptures(whileCapturesNode ? whileCapturesNode : capturesNode);
			} else if (const auto* endNode = node.Find(L"end"); endNode && endNode->IsString()) {
				rule.m_endSource = *endNode->AsString();
				rule.m_endCaptures = CompileCaptures(endCapturesNode ? endCapturesNode : capturesNode);
			} else {
				m_diagnostics.push_back({L"textmate: 'begin' present without 'end' or 'while'; treated as an unterminated rule that never matches its close"});
			}
			rule.m_applyEndPatternLast = [&] {
				const auto* value = node.Find(L"applyEndPatternLast");
				return value ? value->AsTruthy(false) : false;
			}();
			rule.m_patterns = CompilePatternsArray(node.Find(L"patterns"));
			return rule.id;
		}

		// Neither `match` nor `begin`: an include-only holder (the common case
		// is `{ "patterns": [...] }`, e.g. an unnamed grouping element).
		auto& rule = AllocateRule(ERuleKind::IncludeOnly);
		rule.m_name = NameOf(node);
		rule.m_patterns = CompilePatternsArray(node.Find(L"patterns"));
		return rule.id;
	}

	[[nodiscard]] std::vector<GrammarCompileDiagnostic>& Diagnostics() noexcept { return m_diagnostics; }

private:
	static std::wstring NameOf(const TextMateGrammarValue& node)
	{
		const auto* name = node.Find(L"name");
		return name ? name->AsStringOr(L"") : std::wstring();
	}

	Grammar& m_grammar;
	std::vector<GrammarCompileDiagnostic> m_diagnostics;
};

const TextMateRule* ResolveInclude(const Grammar& grammar, const IncludeReference& reference, IExternalGrammarResolver* externalResolver)
{
	switch (reference.kind) {
	case EIncludeKind::Self:
	case EIncludeKind::Base:
		// `$base` does not yet resolve to an injecting grammar (see
		// `EIncludeKind::Base`'s declaration comment); it falls back to
		// `$self` rather than failing, since that is the correct answer
		// whenever this grammar was not reached through an injection.
		return grammar.RootRule();

	case EIncludeKind::RepositoryEntry: {
		return grammar.NamedRule(reference.primaryName);
	}

	case EIncludeKind::ExternalGrammar: {
		if (!externalResolver) return nullptr;
		const Grammar* externalGrammar = externalResolver->ResolveGrammar(reference.primaryName);
		if (!externalGrammar) return nullptr;
		return reference.secondaryName.empty() ? externalGrammar->RootRule() : externalGrammar->NamedRule(reference.secondaryName);
	}
	}
	return nullptr;
}

GrammarCompileResult TextMateGrammarCompiler::Compile(const TextMateGrammarValue& root)
{
	const auto* scopeName = root.Find(L"scopeName");
	if (!scopeName || !scopeName->IsString() || scopeName->AsString()->empty()) {
		return GrammarCompileResult::Failure(L"textmate: grammar document has no non-empty 'scopeName'; compilation aborted");
	}

	auto grammar = std::make_shared<Grammar>();
	grammar->m_scopeName = *scopeName->AsString();

	if (const auto* fileTypes = root.Find(L"fileTypes"); fileTypes && fileTypes->IsArray()) {
		for (const auto& entry : *fileTypes->AsArray()) {
			if (const auto* text = entry.AsString()) {
				grammar->m_fileTypes.push_back(*text);
			}
		}
	}

	if (const auto* firstLineMatch = root.Find(L"firstLineMatch"); firstLineMatch && firstLineMatch->IsString()) {
		grammar->m_firstLineMatchSource = *firstLineMatch->AsString();
	}

	Builder compiler(*grammar);

	//! Only root-level `repository` members are indexed; a `repository`
	//! nested inside a `begin`/`end`/`patterns` rule is a legal but rare
	//! TextMate shape that this compiler does not merge in. See
	//! `Grammar::NamedRule`'s declaration comment and `textmate/CLAUDE.md`
	//! "Known gaps".
	if (const auto* repositoryNode = root.Find(L"repository"); repositoryNode && repositoryNode->IsObject()) {
		for (const auto& [name, value] : *repositoryNode->AsObject()) {
			const RuleId ruleId = compiler.CompileRule(value);
			if (ruleId != kInvalidRuleId) {
				grammar->m_repository[name] = ruleId;
			}
		}
	}

	auto& entry = compiler.AllocateRule(ERuleKind::IncludeOnly);
	grammar->m_rootRuleId = entry.id;
	entry.m_patterns = compiler.CompilePatternsArray(root.Find(L"patterns"));
	return { std::move(grammar), std::move(compiler.Diagnostics()) };
}

} // namespace textmate
