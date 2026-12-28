/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

// These tests exercise the real Onigmo regex engine through
// OnigmoPattern::Compile()/Search() (see TextMateTokenizer.cpp), not just
// the JSON/plist-to-Grammar compilation boundary. Direct engine coverage
// lives in OnigmoRegexEngineTest.cpp; this file covers tokenizer state
// that happens to reach the engine.

#include "pch.h"

#include "textmate/TextMateJsonGrammarLoader.h"
#include "textmate/TextMateTokenizer.h"

namespace {

using textmate::GrammarCompileResult;
using textmate::IExternalGrammarResolver;
using textmate::RuleStackHandle;
using textmate::TextMateJsonGrammarLoader;
using textmate::TextMateToken;
using textmate::TextMateTokenizer;

class SingleGrammarResolver final : public IExternalGrammarResolver {
public:
	explicit SingleGrammarResolver(const textmate::Grammar& grammar) noexcept
		: m_grammar(grammar)
	{
	}

	const textmate::Grammar* ResolveGrammar(std::wstring_view scopeName) override
	{
		return scopeName == m_grammar.ScopeName() ? &m_grammar : nullptr;
	}

private:
	const textmate::Grammar& m_grammar;
};

TEST(TextMateTokenizerTest, TokenizeLine_MatchRule_ProducesKeywordTokenAndPlainRemainder)
{
	constexpr std::string_view source = R"JSON(
	{
		"scopeName": "source.demo",
		"patterns": [
			{ "match": "\\bif\\b", "name": "keyword.control.demo" }
		]
	}
	)JSON";
	const GrammarCompileResult compiled = TextMateJsonGrammarLoader::Load(source);
	ASSERT_TRUE(compiled.Succeeded());

	TextMateTokenizer tokenizer(*compiled.grammar);
	RuleStackHandle nextState;
	const auto result = tokenizer.TokenizeLine(L"if (x)", tokenizer.InitialState(), nextState);

	ASSERT_EQ(2u, result.size());

	const TextMateToken& keyword = result[0];
	EXPECT_EQ(0u, keyword.Utf16Start());
	EXPECT_EQ(2u, keyword.Utf16End());
	ASSERT_EQ(1u, keyword.Scopes().size());
	EXPECT_EQ(L"keyword.control.demo", keyword.Scopes()[0]);

	const TextMateToken& remainder = result[1];
	EXPECT_EQ(2u, remainder.Utf16Start());
	EXPECT_EQ(6u, remainder.Utf16End());
	EXPECT_TRUE(remainder.Scopes().empty());

	// The root rule carries no scope name of its own (see
	// TextMateGrammarCompiler::Compile: the compiled root IncludeOnly rule's
	// `name` is never set from the grammar's `scopeName`), so a plain-text
	// span outside any begin/end frame has an empty scope list rather than
	// carrying "source.demo" the way real vscode-textmate would. This is a
	// documented divergence, not a test mistake -- see textmate/CLAUDE.md
	// "Known gaps".
	ASSERT_NE(nullptr, nextState);
	EXPECT_EQ(nullptr, nextState->parent);
}

TEST(TextMateTokenizerTest, NestedCaptureScopesStayWithTheirMatchedRanges)
{
	const auto compiled = TextMateJsonGrammarLoader::Load(R"JSON({
		"scopeName": "source.demo",
		"patterns": [ {
			"match": "((a)b)(c)?",
			"captures": {
				"1": { "name": "outer" },
				"2": { "name": "inner" },
				"3": { "name": "unused" }
			}
		} ]
	})JSON");
	ASSERT_TRUE(compiled.Succeeded());
	TextMateTokenizer tokenizer(*compiled.grammar);
	RuleStackHandle next;
	const auto result = tokenizer.TokenizeLine(L"ab", tokenizer.InitialState(), next);
	ASSERT_EQ(2u, result.size());
	EXPECT_EQ(std::vector<std::wstring>({ L"outer", L"inner" }), result[0].Scopes());
	EXPECT_EQ(std::vector<std::wstring>({ L"outer" }), result[1].Scopes());
	EXPECT_EQ(1u, result[0].Utf16End());
	EXPECT_EQ(1u, result[1].Utf16Start());
}

TEST(TextMateTokenizerTest, InvalidStaticPatternDoesNotHideALaterMatchOnRepeatedLines)
{
	const auto compiled = TextMateJsonGrammarLoader::Load(R"JSON({
		"scopeName": "source.demo",
		"patterns": [
			{ "match": "(", "name": "invalid.demo" },
			{ "match": "ok", "name": "valid.demo" }
		]
	})JSON");
	ASSERT_TRUE(compiled.Succeeded());
	TextMateTokenizer tokenizer(*compiled.grammar);
	auto state = tokenizer.InitialState();
	for (int line = 0; line < 2; ++line) {
		RuleStackHandle next;
		const auto result = tokenizer.TokenizeLine(L"ok", state, next);
		ASSERT_EQ(1u, result.size());
		EXPECT_EQ(std::vector<std::wstring>({ L"valid.demo" }), result.front().Scopes());
		EXPECT_TRUE(textmate::Equivalent(state, next));
		state = std::move(next);
	}
}

// Exercises begin/end state carried forward across two TokenizeLine() calls
// via RuleStackHandle, plus beginCaptures/endCaptures group-1 scoping (group
// 0, the whole match, is intentionally never re-emitted as its own capture
// scope -- see EmitCaptureTokens's early "group 0 == whole match" skip).
TEST(TextMateTokenizerTest, RetainedStackKeepsItsCompiledGrammarAfterTokenizerDestruction)
{
	std::weak_ptr<const textmate::Grammar> arena;
	RuleStackHandle state;
	{
		const auto compiled = TextMateJsonGrammarLoader::Load(
			R"json({"scopeName":"source.retained","patterns":[{"name":"string.demo","begin":"<","end":">"}]})json");
		ASSERT_TRUE(compiled.Succeeded());
		arena = compiled.grammar;
		TextMateTokenizer tokenizer(*compiled.grammar);
		const auto tokens = tokenizer.TokenizeLine(L"<abc", {}, state);
		ASSERT_FALSE(tokens.empty());
		EXPECT_TRUE(tokens.front().Contains(0));
		EXPECT_FALSE(tokens.front().Contains(tokens.front().Utf16End()));
	}
	ASSERT_FALSE(arena.expired());
	ASSERT_TRUE(state);
	EXPECT_EQ(L"string.demo", state->rule.Name());
	state.reset();
	EXPECT_TRUE(arena.expired());
}

TEST(TextMateTokenizerTest, TokenizeLine_BeginEndRule_CarriesStackAcrossLines)
{
	constexpr std::string_view source = R"JSON(
	{
		"scopeName": "source.demo",
		"patterns": [
			{
				"begin": "(\")",
				"end": "(\")",
				"name": "string.quoted.double.demo",
				"beginCaptures": { "1": { "name": "punctuation.definition.string.begin.demo" } },
				"endCaptures": { "1": { "name": "punctuation.definition.string.end.demo" } }
			}
		]
	}
	)JSON";
	const GrammarCompileResult compiled = TextMateJsonGrammarLoader::Load(source);
	ASSERT_TRUE(compiled.Succeeded());

	TextMateTokenizer tokenizer(*compiled.grammar);

	RuleStackHandle afterLine1;
	const auto line1 = tokenizer.TokenizeLine(L"\"abc", tokenizer.InitialState(), afterLine1);

	ASSERT_EQ(2u, line1.size());
	EXPECT_EQ(0u, line1[0].Utf16Start());
	EXPECT_EQ(1u, line1[0].Utf16End());
	ASSERT_EQ(2u, line1[0].Scopes().size());
	EXPECT_EQ(L"string.quoted.double.demo", line1[0].Scopes()[0]);
	EXPECT_EQ(L"punctuation.definition.string.begin.demo", line1[0].Scopes()[1]);

	EXPECT_EQ(1u, line1[1].Utf16Start());
	EXPECT_EQ(4u, line1[1].Utf16End());
	ASSERT_EQ(1u, line1[1].Scopes().size());
	EXPECT_EQ(L"string.quoted.double.demo", line1[1].Scopes()[0]);

	// The stack handed back after line 1 must still be inside the string
	// frame (not popped back to root): the closing quote never appeared.
	ASSERT_NE(nullptr, afterLine1);
	ASSERT_NE(nullptr, afterLine1->parent);
	EXPECT_EQ(nullptr, afterLine1->parent->parent);
	EXPECT_EQ(L"string.quoted.double.demo", afterLine1->name);

	RuleStackHandle afterLine2;
	const auto line2 = tokenizer.TokenizeLine(L"end\"", afterLine1, afterLine2);

	ASSERT_EQ(2u, line2.size());
	EXPECT_EQ(0u, line2[0].Utf16Start());
	EXPECT_EQ(3u, line2[0].Utf16End());
	ASSERT_EQ(1u, line2[0].Scopes().size());
	EXPECT_EQ(L"string.quoted.double.demo", line2[0].Scopes()[0]);

	EXPECT_EQ(3u, line2[1].Utf16Start());
	EXPECT_EQ(4u, line2[1].Utf16End());
	ASSERT_EQ(2u, line2[1].Scopes().size());
	EXPECT_EQ(L"string.quoted.double.demo", line2[1].Scopes()[0]);
	EXPECT_EQ(L"punctuation.definition.string.end.demo", line2[1].Scopes()[1]);

	// The end match closed the frame: state after line 2 is back at root.
	ASSERT_NE(nullptr, afterLine2);
	EXPECT_EQ(nullptr, afterLine2->parent);
}

TEST(TextMateTokenizerTest, TokenizeLine_ExternalBeginEndFrameResolvesNestedRulesInOwningGrammar)
{
	constexpr std::string_view homeSource = R"JSON(
	{
		"scopeName": "source.home",
		"patterns": [{ "include": "source.external" }]
	}
	)JSON";
	constexpr std::string_view externalSource = R"JSON(
	{
		"scopeName": "source.external",
		"patterns": [{
			"begin": "<",
			"end": ">",
			"name": "meta.embedded.external",
			"patterns": [{ "include": "#digits" }]
		}],
		"repository": {
			"digits": { "match": "\\d+", "name": "constant.numeric.external" }
		}
	}
	)JSON";
	const GrammarCompileResult home = TextMateJsonGrammarLoader::Load(homeSource);
	const GrammarCompileResult external = TextMateJsonGrammarLoader::Load(externalSource);
	ASSERT_TRUE(home.Succeeded());
	ASSERT_TRUE(external.Succeeded());

	SingleGrammarResolver resolver(*external.grammar);
	TextMateTokenizer tokenizer(*home.grammar, &resolver);
	RuleStackHandle afterOpen;
	const auto open = tokenizer.TokenizeLine(L"<", tokenizer.InitialState(), afterOpen);
	ASSERT_EQ(1u, open.size());
	ASSERT_NE(nullptr, afterOpen->parent);
	EXPECT_EQ(external.grammar, afterOpen->owningGrammar);

	RuleStackHandle afterClose;
	const auto content = tokenizer.TokenizeLine(L"123>", afterOpen, afterClose);
	ASSERT_EQ(2u, content.size());
	ASSERT_EQ(2u, content[0].Scopes().size());
	EXPECT_EQ(L"meta.embedded.external", content[0].Scopes()[0]);
	EXPECT_EQ(L"constant.numeric.external", content[0].Scopes()[1]);
	ASSERT_NE(nullptr, afterClose);
	EXPECT_EQ(nullptr, afterClose->parent);
}

TEST(TextMateTokenizerTest, LineCommentEndsBeforeVirtualLineFeedAndPreservesEscapedContinuation)
{
	const auto compiled = TextMateJsonGrammarLoader::Load(R"JSON({
		"scopeName": "source.demo",
		"patterns": [
			{ "begin": "//", "end": "(?<!\\\\)(?=\\n)", "name": "comment.line" },
			{ "match": "\"[^\"]*\"", "name": "string.quoted" }
		]
	})JSON");
	ASSERT_TRUE(compiled.Succeeded());
	TextMateTokenizer tokenizer(*compiled.grammar);
	const auto root = tokenizer.InitialState();
	RuleStackHandle afterComment;
	const auto comment = tokenizer.TokenizeLine(L"// hello", root, afterComment);
	ASSERT_FALSE(comment.empty());
	EXPECT_EQ(8u, comment.back().Utf16End());
	EXPECT_TRUE(textmate::Equivalent(root, afterComment));

	RuleStackHandle afterString;
	const auto code = tokenizer.TokenizeLine(L"\"value\"", afterComment, afterString);
	ASSERT_EQ(1u, code.size());
	ASSERT_EQ(1u, code.front().Scopes().size());
	EXPECT_EQ(L"string.quoted", code.front().Scopes().front());
	EXPECT_EQ(7u, code.front().Utf16End());

	RuleStackHandle continued;
	const auto first = tokenizer.TokenizeLine(L"// keep \\", afterString, continued);
	ASSERT_FALSE(first.empty());
	EXPECT_FALSE(textmate::Equivalent(root, continued));
	RuleStackHandle end;
	const auto second = tokenizer.TokenizeLine(L"more", continued, end);
	ASSERT_EQ(1u, second.size());
	ASSERT_EQ(1u, second.front().Scopes().size());
	EXPECT_EQ(L"comment.line", second.front().Scopes().front());
	EXPECT_TRUE(textmate::Equivalent(root, end));
}

TEST(TextMateTokenizerTest, EndAfterNewlineAndCaptureCrossingItStayWithinVisibleUtf16Range)
{
	const auto compiled = TextMateJsonGrammarLoader::Load(R"JSON({
		"scopeName": "source.demo",
		"patterns": [
			{ "begin": "///", "end": "(?<=\\n)", "name": "comment.documentation" },
			{ "match": "(x\\n)", "captures": { "1": { "name": "text.capture" } } }
		]
	})JSON");
	ASSERT_TRUE(compiled.Succeeded());
	TextMateTokenizer tokenizer(*compiled.grammar);
	const auto root = tokenizer.InitialState();
	RuleStackHandle afterComment;
	const auto comment = tokenizer.TokenizeLine(L"/// docs", root, afterComment);
	ASSERT_FALSE(comment.empty());
	EXPECT_EQ(8u, comment.back().Utf16End());
	EXPECT_TRUE(textmate::Equivalent(root, afterComment));

	RuleStackHandle next;
	const auto code = tokenizer.TokenizeLine(L"\U0001F642x", afterComment, next);
	ASSERT_EQ(2u, code.size());
	EXPECT_EQ(2u, code.back().Utf16Start());
	EXPECT_EQ(3u, code.back().Utf16End());
	ASSERT_EQ(1u, code.back().Scopes().size());
	EXPECT_EQ(L"text.capture", code.back().Scopes().front());
	RuleStackHandle afterBlank;
	EXPECT_TRUE(tokenizer.TokenizeLine(L"", next, afterBlank).empty());
	EXPECT_TRUE(textmate::Equivalent(root, afterBlank));
}

TEST(TextMateTokenizerTest, ZeroWidthProgressNeverSplitsASupplementaryCharacter)
{
	const auto compiled = TextMateJsonGrammarLoader::Load(R"JSON({
		"scopeName": "source.demo",
		"patterns": [
			{ "match": "(k\\n)", "captures": { "1": { "name": "keyword.last" } } },
			{ "match": "(?=.)", "name": "zero" }
		]
	})JSON");
	ASSERT_TRUE(compiled.Succeeded());
	TextMateTokenizer tokenizer(*compiled.grammar);
	const auto root = tokenizer.InitialState();
	RuleStackHandle next;
	const auto tokens = tokenizer.TokenizeLine(L"\U0001F642k", root, next);
	ASSERT_FALSE(tokens.empty());
	EXPECT_EQ(0u, tokens.front().Utf16Start());
	EXPECT_EQ(2u, tokens.front().Utf16End());
	EXPECT_TRUE(tokens.front().Scopes().empty());
	ASSERT_EQ(2u, tokens.size());
	EXPECT_EQ(2u, tokens.back().Utf16Start());
	EXPECT_EQ(3u, tokens.back().Utf16End());
	ASSERT_EQ(1u, tokens.back().Scopes().size());
	EXPECT_EQ(L"keyword.last", tokens.back().Scopes().front());
	EXPECT_TRUE(textmate::Equivalent(root, next));
}

} // namespace
