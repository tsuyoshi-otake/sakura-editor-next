/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "theme/CThemeService.h"

namespace theme {

//! A match owns its colors and pins any raw font style. Selecting another
//! theme can release the original rule set immediately after Resolve returns.
class ScopeColorMatch final {
public:
	ScopeColorMatch() = default;
	explicit ScopeColorMatch(const ThemeTokenColorRule& rule) noexcept
		: m_foreground(rule.Foreground()), m_background(rule.Background()),
		  m_fontStyle(rule.m_fontStyle), m_matched(true) {}

	[[nodiscard]] bool Matched() const noexcept { return m_matched; }
	[[nodiscard]] const std::optional<ThemeColor>& Foreground() const noexcept { return m_foreground; }
	[[nodiscard]] const std::optional<ThemeColor>& Background() const noexcept { return m_background; }
	[[nodiscard]] std::wstring_view FontStyle() const noexcept
	{
		return m_fontStyle ? std::wstring_view(*m_fontStyle) : std::wstring_view{};
	}

private:
	std::optional<ThemeColor> m_foreground;
	std::optional<ThemeColor> m_background;
	std::shared_ptr<const std::wstring> m_fontStyle;
	bool m_matched = false;
};

//! Resolves one TextMate scope path (as produced by a grammar tokenizer, e.g.
//! `textmate::TextMateToken::scopes` — outermost scope first, innermost/most
//! specific scope last) against a theme's `tokenColors` rules, using VS
//! Code's scope-selector specificity ranking: the matching rule whose
//! selector accounts for the most dot-separated scope segments wins, and the
//! later-declared rule wins an exact specificity tie (VS Code applies
//! `tokenColors` in file order, so a later entry is a deliberate override of
//! an earlier, equally-specific one).
//!
//! This resolver has no dependency on `sakura_core/textmate` — it takes a
//! plain `std::vector<std::wstring>` rather than including
//! `TextMateTokenizer.h`, so `theme/` does not gain a compile dependency on
//! `textmate/`. This keeps the dependency direction the caller's choice: an
//! integration layer that already depends on both `textmate::TextMateToken`
//! and `theme::ColorThemeSnapshot` is expected to pass
//! `token.scopes` straight through.
//!
//! Deliberately unimplemented, matching `theme/CLAUDE.md`'s existing
//! "not a full TextMate grammar/scope-selector engine" boundary statement:
//! - The `>` direct-parent-only combinator is not recognized; a selector that
//!   uses it is tokenized as an ordinary (non-matching, since `>` cannot
//!   prefix-match any real scope name) selector segment, so the whole
//!   selector simply never matches — a fail-closed degradation, not a
//!   silent misinterpretation as the (more permissive) descendant
//!   combinator.
//! - The `-` exclusion and `|`/`,`-inside-one-string union/grouping
//!   combinators, and parenthesized groups, are not recognized, for the same
//!   reason and with the same fail-closed degradation.
//! - `fontStyle` is returned as the theme's raw string (e.g. `"italic bold"`)
//!   uninterpreted; turning it into typed flags is the caller's job, exactly
//!   as `theme/CLAUDE.md` already calls out italics as unsupported today.
//!
//! CEditView applies the match after category fallback. Selection and
//! search colors retain precedence over the resolved token.
class TextMateScopeColorResolver final {
public:
	TextMateScopeColorResolver() = delete;

	[[nodiscard]] static ScopeColorMatch Resolve(
		const std::vector<std::wstring>& scopePath, const std::vector<ThemeTokenColorRule>& tokenColors) noexcept;

	//! Exposed for direct unit testing of the specificity ranking in
	//! isolation from a full `ThemeTokenColorRule` list. Returns the selector's
	//! match score (the total number of dot-separated segments across every
	//! selector part that matched) or `std::nullopt` when `selector` does not
	//! match `scopePath` at all.
	[[nodiscard]] static std::optional<int> MatchSelectorForTesting(
		std::wstring_view selector, const std::vector<std::wstring>& scopePath) noexcept;
};

} // namespace theme
