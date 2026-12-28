/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"
#include "textmate/TextMateTokenizer.h"

#include <algorithm>

#include "textmate/TextMateUtf8.h"

namespace textmate {

namespace {

constexpr int kMaxIncludeExpansionDepth = 64;

//! One match candidate considered at the current position: either a
//! resolved leaf rule (`Match`/`BeginEnd`/`BeginWhile`) reached by expanding
//! `patterns`/`include`, or the current frame's own `end`/`while` pattern.
struct Candidate final {
	const TextMateRule& rule;
	const OnigmoPattern& pattern;
	const bool isBoundary = false;
};

//! Expands `holder->Patterns()` into leaf match candidates, recursively
//! flattening `IncludeOnly` targets (an `include` that resolves to a bare
//! `{ "patterns": [...] }` node, most commonly `$self`/`#name` pointing at
//! another grouping rule). `visitedIncludeOnly` plus `depth` bound the
//! recursion so a self-referential chain of `IncludeOnly` rules (legal, if
//! unusual, TextMate grammar shape) cannot loop forever; hitting the bound
//! silently stops expanding rather than failing the whole tokenize call.
//!
//! The rule itself identifies its grammar. Switching to an external
//! include therefore also switches the arena for all of its nested IDs.
void CollectMatchableRules(
	IExternalGrammarResolver* externalResolver,
	const TextMateRule* holder,
	std::vector<const TextMateRule*>& out,
	int depth,
	std::vector<const TextMateRule*>& visitedIncludeOnly)
{
	if (!holder || depth > kMaxIncludeExpansionDepth) return;

	for (const auto& patternRef : holder->Patterns()) {
		const TextMateRule* resolved = nullptr;
		if (const auto* ruleId = std::get_if<RuleId>(&patternRef)) {
			resolved = holder->Owner().Rule(*ruleId);
		} else if (const auto* include = std::get_if<IncludeReference>(&patternRef)) {
			resolved = ResolveInclude(holder->Owner(), *include, externalResolver);
		}
		if (!resolved) continue;

		if (resolved->kind == ERuleKind::IncludeOnly) {
			if (std::find(visitedIncludeOnly.begin(), visitedIncludeOnly.end(), resolved) != visitedIncludeOnly.end()) {
				continue; // cycle guard
			}
			visitedIncludeOnly.push_back(resolved);
			CollectMatchableRules(externalResolver, resolved, out, depth + 1, visitedIncludeOnly);
			continue;
		}
		out.push_back(resolved);
	}
}

//! Escapes `text` so it can be spliced into a regex pattern as a literal.
//! Mirrors vscode-textmate's own back-reference substitution, which inserts
//! the begin match's captured text as a literal rather than re-interpreting
//! it as a pattern fragment.
std::wstring EscapeForRegexLiteral(std::wstring_view text)
{
	std::wstring result;
	result.reserve(text.size() + 8);
	for (const wchar_t c : text) {
		switch (c) {
		case L'.': case L'^': case L'$': case L'*': case L'+': case L'?':
		case L'(': case L')': case L'[': case L']': case L'{': case L'}':
		case L'|': case L'\\': case L'/':
			result.push_back(L'\\');
			[[fallthrough]];
		default:
			result.push_back(c);
			break;
		}
	}
	return result;
}

[[nodiscard]] bool HasBackReference(std::wstring_view source) noexcept
{
	for (std::size_t i = 0; i + 1 < source.size(); ++i) {
		if (source[i] == L'\\' && source[i + 1] >= L'1' && source[i + 1] <= L'9') return true;
	}
	return false;
}

//! Replaces every `\1`..`\9` in `source` with the literal (regex-escaped)
//! text of the corresponding capture group from `beginMatch`, sliced out of
//! `beginLine` (the same line text the begin match was found in). A
//! back-reference to a group that did not participate, or that does not
//! exist, is left untouched -- vscode-textmate's own behavior is likewise to
//! leave an unresolvable back-reference as literal source text rather than
//! failing the whole pattern.
std::wstring SubstituteBackReferences(std::wstring_view source, std::wstring_view beginLine, const OnigmoMatchResult& beginMatch)
{
	std::wstring result;
	result.reserve(source.size());
	for (std::size_t i = 0; i < source.size(); ++i) {
		if (source[i] == L'\\' && i + 1 < source.size() && source[i + 1] >= L'1' && source[i + 1] <= L'9') {
			const std::size_t groupIndex = static_cast<std::size_t>(source[i + 1] - L'0');
			if (groupIndex < beginMatch.Groups().size() && beginMatch.Groups()[groupIndex].participated) {
				const auto& group = beginMatch.Groups()[groupIndex];
				result += EscapeForRegexLiteral(beginLine.substr(group.utf16Begin, group.utf16End - group.utf16Begin));
			} else {
				result.push_back(source[i]);
				result.push_back(source[i + 1]);
			}
			++i;
			continue;
		}
		result.push_back(source[i]);
	}
	return result;
}

//! Builds the scope path in effect for the innermost frame of `stack`,
//! outermost to innermost. `includeInnermostContentName` distinguishes
//! "inside the frame's content" (true: content between begin and end, where
//! `contentName` applies) from "at the frame's own begin/end/while boundary
//! text" (false: `name` applies but `contentName` does not yet/no longer).
std::vector<std::wstring> BuildScopePath(const RuleStackHandle& stack, bool includeInnermostContentName)
{
	std::vector<const TextMateRuleStackFrame*> frames;
	for (const TextMateRuleStackFrame* frame = stack.get(); frame; frame = frame->parent.get()) {
		frames.push_back(frame);
	}
	std::vector<std::wstring> path;
	path.reserve(frames.size() * 2);
	for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
		const TextMateRuleStackFrame* frame = *it;
		if (!frame->name.empty()) path.push_back(frame->name);
		const bool isInnermost = (it + 1 == frames.rend());
		if (isInnermost && includeInnermostContentName && !frame->contentName.empty()) {
			path.push_back(frame->contentName);
		}
	}
	return path;
}

//! Splits `[rangeBegin, rangeEnd)` into tokens honoring `captures`'
//! per-group scope names, correctly nesting overlapping capture ranges
//! (e.g. group 1 spanning group 2). Captures whose group did not participate,
//! whose `name` is empty, or that declare a nested `patterns` array
//! (`nestedPatternsRuleId`) contribute no extra scope for that sub-range;
//! nested-pattern re-tokenization inside a capture is not implemented (see
//! `TextMateRuleStackFrame`'s file-level documentation and
//! `textmate/CLAUDE.md` "Known gaps") -- the range simply keeps `baseScopePath`.
void EmitCaptureTokens(
	std::size_t visibleLength,
	const std::vector<CaptureRule>& captures,
	const OnigmoMatchResult& match,
	const std::vector<std::wstring>& baseScopePath,
	std::vector<TextMateToken>& outTokens)
{
	const auto& whole = match.WholeMatch();
	const auto rangeBegin = whole.utf16Begin;
	const auto rangeEnd = (std::min)(whole.utf16End, visibleLength);
	if (rangeBegin >= rangeEnd) return;

	// Group extents and scope names already belong to this match and rule.
	// Sort only their indices, keeping the matching name and range together.
	std::vector<std::size_t> participating;
	for (std::size_t index = 0; index < captures.size(); ++index) {
		const auto& capture = captures[index];
		if (capture.groupIndex <= 0) continue; // group 0 == whole match == baseScopePath already
		if (capture.name.empty()) continue;
		if (static_cast<std::size_t>(capture.groupIndex) >= match.Groups().size()) continue;
		const auto& group = match.Groups()[static_cast<std::size_t>(capture.groupIndex)];
		if (!group.participated || group.utf16Begin >= group.utf16End) continue;
		participating.push_back(index);
	}

	if (participating.empty()) {
		outTokens.emplace_back(rangeBegin, rangeEnd, baseScopePath);
		return;
	}

	const auto groupAt = [&](std::size_t index) -> const auto& {
		return match.Groups()[static_cast<std::size_t>(captures[index].groupIndex)];
	};
	std::sort(participating.begin(), participating.end(), [&](std::size_t left, std::size_t right) {
		const auto& a = groupAt(left);
		const auto& b = groupAt(right);
		if (a.utf16Begin != b.utf16Begin) return a.utf16Begin < b.utf16Begin;
		return a.utf16End > b.utf16End; // wider (outer) scope first
	});

	std::vector<std::size_t> boundaries{rangeBegin, rangeEnd};
	boundaries.reserve(2 + 2 * participating.size());
	for (const auto index : participating) {
		const auto& group = groupAt(index);
		boundaries.push_back(std::clamp(group.utf16Begin, rangeBegin, rangeEnd));
		boundaries.push_back(std::clamp(group.utf16End, rangeBegin, rangeEnd));
	}
	std::sort(boundaries.begin(), boundaries.end());
	boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());

	for (std::size_t i = 0; i + 1 < boundaries.size(); ++i) {
		const std::size_t p = boundaries[i];
		const std::size_t q = boundaries[i + 1];
		if (p >= q) continue;
		std::vector<std::wstring> path = baseScopePath;
		for (const auto index : participating) {
			const auto& group = groupAt(index);
			if (group.utf16Begin <= p && group.utf16End >= q) path.push_back(captures[index].name);
		}
		outTokens.emplace_back(p, q, std::move(path));
	}
}

} // namespace

TextMateRuleStackFrame::TextMateRuleStackFrame(RuleStackHandle previous, Context context, std::wstring boundary)
	: parent(std::move(previous))
	, owningGrammar(context.grammar.shared_from_this())
	, rule(context.rule)
	, name(context.name)
	, contentName(context.contentName)
	, isWhileRule(context.isWhileRule)
	, endOrWhileSource(std::move(boundary))
	, endOrWhilePattern(endOrWhileSource.empty() ? nullptr : OnigmoPattern::Compile(EncodeUtf8(endOrWhileSource), nullptr))
{
}

RuleStackHandle TextMateTokenizer::InitialState() const
{
	const TextMateRuleStackFrame::Context root{ *m_grammar, *m_grammar->RootRule() };
	return std::make_shared<const TextMateRuleStackFrame>(nullptr, root, std::wstring{});
}

const OnigmoPattern* TextMateTokenizer::GetOrCompileStaticPattern(const TextMateRule* rule)
{
	if (auto it = m_staticPatternCache.find(rule); it != m_staticPatternCache.end()) {
		return it->second.pattern.get();
	}

	const std::wstring* source = nullptr;
	if (rule->kind == ERuleKind::Match) {
		source = &rule->MatchSource();
	} else if (rule->kind == ERuleKind::BeginEnd || rule->kind == ERuleKind::BeginWhile) {
		source = &rule->BeginSource();
	}

	std::unique_ptr<OnigmoPattern> compiled;
	if (source) {
		std::wstring diagnostic;
		compiled = OnigmoPattern::Compile(EncodeUtf8(*source), &diagnostic);
		// A pattern that fails to compile simply never matches (cached as
		// nullptr below); this keeps one malformed rule from aborting
		// tokenization of an otherwise-usable grammar.
	}
	// Always borrow from the cache entry that owns the pattern.
	return m_staticPatternCache.try_emplace(rule, rule->Owner(), std::move(compiled)).first->second.pattern.get();
}

bool Equivalent(const RuleStackHandle& a, const RuleStackHandle& b)
{
	if (a == b) return true; // covers nullptr == nullptr
	const TextMateRuleStackFrame* fa = a.get();
	const TextMateRuleStackFrame* fb = b.get();
	while (fa && fb) {
		if (fa == fb) return true; // shared tail: everything below equal
		if (&fa->rule != &fb->rule
			|| fa->owningGrammar != fb->owningGrammar
			|| fa->isWhileRule != fb->isWhileRule
			|| fa->name != fb->name
			|| fa->contentName != fb->contentName
			|| fa->endOrWhileSource != fb->endOrWhileSource) {
			return false;
		}
		fa = fa->parent.get();
		fb = fb->parent.get();
	}
	return fa == nullptr && fb == nullptr; // equal depth
}

std::vector<TextMateToken> TextMateTokenizer::TokenizeLine(std::wstring_view line, const RuleStackHandle& previousState, RuleStackHandle& outNextState)
{
	std::vector<TextMateToken> result;
	RuleStackHandle stack = previousState ? previousState : InitialState();
	// TextMate grammars match a final LF, including on the last logical
	// line. Let end rules consume or look past it, keeping the line cache
	// and all paint offsets in the document's original UTF-16 coordinates.
	const std::size_t lineLength = line.size();
	std::wstring subject;
	subject.reserve(lineLength + 1);
	subject.append(line).push_back(L'\n');
	const Utf8LineBuffer encoded = EncodeLineForSearch(subject);
	std::size_t pos = 0;

	// `while` conditions are evaluated exactly once, at the start of the
	// line, from outermost to innermost frame; the first failure pops that
	// frame and everything nested inside it.
	{
		std::vector<const TextMateRuleStackFrame*> outermostToInnermost;
		for (const TextMateRuleStackFrame* frame = stack.get(); frame; frame = frame->parent.get()) {
			outermostToInnermost.push_back(frame);
		}
		std::reverse(outermostToInnermost.begin(), outermostToInnermost.end());

		for (const TextMateRuleStackFrame* frame : outermostToInnermost) {
			if (!frame->isWhileRule) continue;
			// `stack` may already have been truncated by an earlier failure
			// in this same loop; skip frames no longer present.
			bool stillPresent = false;
			for (const TextMateRuleStackFrame* f = stack.get(); f; f = f->parent.get()) {
				if (f == frame) { stillPresent = true; break; }
			}
			if (!stillPresent) continue;

			if (!frame->endOrWhilePattern) {
				// No usable while pattern (compile failure at push time):
				// treat as an immediate failure, same as a non-match.
				stack = frame->parent;
				continue;
			}
			auto matched = frame->endOrWhilePattern->Search(encoded, pos);
			if (!matched || matched->WholeMatch().utf16Begin != pos) {
				// Not anchored at the current position: treated as failure,
				// matching the common convention that `while` patterns are
				// written to apply right where the previous line left off.
				stack = frame->parent;
				continue;
			}
			const auto& whole = matched->WholeMatch();
			std::vector<std::wstring> boundaryScope = BuildScopePath(stack, false);
			EmitCaptureTokens(lineLength, frame->rule.WhileCaptures(), *matched, boundaryScope, result);
			pos = whole.utf16End;
		}
	}

	std::size_t iterations = 0;
	const std::size_t maxIterations = (std::max<std::size_t>)(static_cast<std::size_t>(2000), lineLength * 20 + 100);

	while (pos <= subject.size()) {
		if (++iterations > maxIterations) {
			// Pathological-grammar guard (e.g. a chain of zero-width
			// `IncludeOnly`/begin expansions): stop making progress
			// guarantees and flush the remainder as plain text rather than
			// hang the caller.
			if (pos < lineLength) {
				result.emplace_back(pos, lineLength, BuildScopePath(stack, true));
			}
			break;
		}

		const std::size_t positionAtLoopStart = pos;
		const TextMateRuleStackFrame* framePointerAtLoopStart = stack.get();
		const TextMateRule* frameRule = &stack->rule;

		std::vector<Candidate> candidates;
		// A `while` frame's boundary pattern is intentionally excluded here:
		// `while` is only ever checked once, at the start of the line (the
		// block above), never as a per-position candidate the way `end` is.
		const bool hasBoundary = stack->endOrWhilePattern != nullptr && !stack->isWhileRule;
		if (hasBoundary && !frameRule->AppliesEndLast()) {
			candidates.push_back({ *frameRule, *stack->endOrWhilePattern, true });
		}
		{
			std::vector<const TextMateRule*> leafRules;
			std::vector<const TextMateRule*> visited;
			CollectMatchableRules(m_externalResolver, frameRule, leafRules, 0, visited);
			for (const auto& leaf : leafRules) {
				if (const auto* pattern = GetOrCompileStaticPattern(leaf)) {
					candidates.push_back({ *leaf, *pattern });
				}
			}
		}
		if (hasBoundary && frameRule->AppliesEndLast()) {
			candidates.push_back({ *frameRule, *stack->endOrWhilePattern, true });
		}

		const Candidate* best = nullptr;
		std::optional<OnigmoMatchResult> bestMatch;
		for (const auto& candidate : candidates) {
			auto matched = candidate.pattern.Search(encoded, pos);
			if (!matched) continue;
			if (!best || matched->WholeMatch().utf16Begin < bestMatch->WholeMatch().utf16Begin) {
				best = &candidate;
				bestMatch.emplace(std::move(*matched));
			}
		}

		if (!best) {
			// Nothing matches anywhere in the rest of the line: the whole
			// remainder is plain text under the current scope.
			if (pos < lineLength) {
				result.emplace_back(pos, lineLength, BuildScopePath(stack, true));
			}
			break;
		}

		const auto& whole = bestMatch->WholeMatch();
		const auto gapEnd = (std::min)(whole.utf16Begin, lineLength);
		if (pos < gapEnd) {
			result.emplace_back(pos, gapEnd, BuildScopePath(stack, true));
		}

		if (best->isBoundary) {
			// Frame's own `end` closes it (a `while` frame's boundary is
			// never a same-line candidate; see the `hasBoundary` comment
			// above, so reaching here always means an `end` pattern).
			std::vector<std::wstring> boundaryScope = BuildScopePath(stack, false);
			EmitCaptureTokens(lineLength, frameRule->EndCaptures(), *bestMatch, boundaryScope, result);
			stack = stack->parent;
			pos = whole.utf16End;
		} else if (best->rule.kind == ERuleKind::Match) {
			std::vector<std::wstring> baseScope = BuildScopePath(stack, true);
			if (!best->rule.Name().empty()) baseScope.push_back(best->rule.Name());
			EmitCaptureTokens(lineLength, best->rule.Captures(), *bestMatch, baseScope, result);
			pos = whole.utf16End;
		} else {
			// BeginEnd / BeginWhile: emit the begin-match tokens, then push a
			// new frame whose end/while pattern is compiled fresh for this
			// specific instance (back-references resolved against this
			// match's captures).
			std::vector<std::wstring> baseScope = BuildScopePath(stack, true);
			if (!best->rule.Name().empty()) baseScope.push_back(best->rule.Name());
			EmitCaptureTokens(lineLength, best->rule.BeginCaptures(), *bestMatch, baseScope, result);

			const auto& rule = best->rule;
			const bool isWhile = rule.kind == ERuleKind::BeginWhile;
			const auto& source = isWhile ? rule.WhileSource() : rule.EndSource();
			auto boundary = HasBackReference(source) ? SubstituteBackReferences(source, subject, *bestMatch) : source;
			const TextMateRuleStackFrame::Context context{
				rule.Owner(), rule, rule.Name(), rule.ContentName(), isWhile,
			};
			stack = std::make_shared<const TextMateRuleStackFrame>(stack, context, std::move(boundary));
			pos = whole.utf16End;
		}

		if (pos == positionAtLoopStart && stack.get() == framePointerAtLoopStart) {
			// Neither the position nor the frame changed: a zero-width
			// `Match` (or a zero-width boundary match that somehow left the
			// same frame pointer, which should not normally happen) would
			// otherwise match identically forever. A zero-width `begin`
			// push/`end` pop is deliberately exempt -- the stack pointer
			// differs there -- so legitimate lookahead-only begin/end rules
			// keep working; `maxIterations` above remains the backstop for
			// a pathological push/pop cycle that never consumes text.
			if (pos == subject.size()) break;
			// ByteOffsetOf rounds an interior UTF-16 offset forward to the
			// next scalar. A fallback token must keep surrogate pairs intact.
			const auto next = encoded.Utf16OffsetOf(encoded.ByteOffsetOf(pos + 1));
			if (pos < lineLength) {
				result.emplace_back(pos, next, BuildScopePath(stack, true));
			}
			pos = next;
		}
	}

	outNextState = stack;
	return result;
}

} // namespace textmate
