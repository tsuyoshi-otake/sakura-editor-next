/*! @file
	@brief `$(icon-id)` を描画方法へ解決する単一の窓口

	ワークベンチのラベルで使う `$(icon-id)` 記法を、組み込み codicon と
	フォールバックのベクターへ一貫して解決する。

	このヘッダーは純粋に保つ。同梱フォントの所有者（CCodiconFont）は include せず、
	登録済みの書体名を引数で受け取るだけにする。書体名が空なら同梱フォントは
	使えないという意味で、取り込み済みベクター（CodiconsActivityIcons.h）へ落ちる。
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/IconMetrics.h"
#include "workbench/icons/CodiconGlyphTable.h"
#include "workbench/icons/CodiconsActivityIcons.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace workbench::icons {

class SFontIcon final {
public:
	SFontIcon(std::wstring_view name, wchar_t glyph) : m_faceName(name), m_glyph(glyph) {}
	[[nodiscard]] std::wstring_view FaceName() const noexcept { return m_faceName; }
	[[nodiscard]] std::wstring_view Glyph() const noexcept { return { &m_glyph, 1 }; }

private:
	std::wstring m_faceName;
	wchar_t m_glyph;
};

//! A resolved icon is either one glyph in an owned face or one bundled vector.
class SResolvedThemeIcon final {
public:
	SResolvedThemeIcon(std::wstring_view name, wchar_t glyph)
		: m_icon(std::in_place_type<SFontIcon>, name, glyph) {}
	explicit SResolvedThemeIcon(codicons::Icon builtin) noexcept : m_icon(builtin) {}
	[[nodiscard]] const SFontIcon* Font() const noexcept { return std::get_if<SFontIcon>(&m_icon); }
	[[nodiscard]] codicons::Icon Builtin() const { return std::get<codicons::Icon>(m_icon); }

private:
	std::variant<SFontIcon, codicons::Icon> m_icon;
};

/*!
	@brief 組み込み codicon の名前を、取り込み済みのベクターアイコンへ写す

	同梱 codicon.ttf が登録できなかったときだけ通る縮退経路である。通常は
	CodiconGlyphTable.h の 746 名がフォントのグリフとして解決されるので、ここへは
	来ない。未取り込みの名前は代替の点（RecordSmall）へ落ちる。リテラルの
	"$(name)" を漏らすよりは安定した代替マーカーのほうがよい、という既存の方針を
	そのまま引き継ぐ。
*/
[[nodiscard]] inline codicons::Icon BuiltinCodiconFor(std::wstring_view name) noexcept
{
	using Icon = codicons::Icon;
	if (name == L"git-branch") return Icon::GitBranch;
	if (name == L"source-control") return Icon::SourceControl;
	if (name == L"account") return Icon::Account;
	if (name == L"gear" || name == L"settings") return Icon::Gear;
	if (name == L"target") return Icon::Target;
	if (name == L"newline") return Icon::Newline;
	if (name == L"code") return Icon::Code;
	if (name == L"file-binary") return Icon::FileBinary;
	if (name == L"record-small" || name == L"circle-filled") return Icon::RecordSmall;
	if (name == L"insert") return Icon::Insert;
	if (name == L"zoom-in") return Icon::ZoomIn;
	if (name == L"file") return Icon::File;
	if (name == L"open-preview") return Icon::OpenPreview;
	if (name == L"chevron-down") return Icon::ChevronDown;
	if (name == L"chevron-right") return Icon::ChevronRight;
	if (name == L"warning") return Icon::Warning;
	if (name == L"error") return Icon::Error;
	if (name == L"info") return Icon::Info;
	if (name == L"close") return Icon::Close;
	if (name == L"close-all") return Icon::CloseAll;
	if (name == L"loading") return Icon::Loading;
	return Icon::RecordSmall;
}

/*!
	@brief `$(icon-id)` の id を描画方法へ解決する

	@param builtinFontFaceName 登録済みの同梱 codicon.ttf の書体名
	       （workbench::icons::CCodiconFont::Instance().FaceName()）。空を渡すと
	       組み込みアイコンは取り込み済みベクターへ落ちる。

	@note レジストリ検索は文字列を確保し得るので noexcept にはできない。
*/
[[nodiscard]] inline SResolvedThemeIcon ResolveThemeIcon(
	std::wstring_view iconId,
	std::wstring_view builtinFontFaceName = {})
{
	// 実 VS Code と同じく、組み込みアイコンは codicon.ttf の 1 グリフとして描く。
	// 取り込み済みベクターの有無で名前ごとに描き方が変わってはならない。
	if (!builtinFontFaceName.empty()) {
		if (const auto glyph = FindCodiconGlyph(iconId); glyph.has_value()) {
			return { builtinFontFaceName, *glyph };
		}
	}
	return SResolvedThemeIcon(BuiltinCodiconFor(iconId));
}

//! Literal text and icon runs cannot accidentally share a rendering mode.
class SLabelRun final {
public:
	explicit SLabelRun(std::wstring literal) : m_content(std::move(literal)) {}
	SLabelRun(SResolvedThemeIcon icon, std::wstring_view modifier)
		: m_content(std::move(icon)), m_modifier(modifier) {}

	[[nodiscard]] bool IsIcon() const noexcept { return std::holds_alternative<SResolvedThemeIcon>(m_content); }
	[[nodiscard]] const SResolvedThemeIcon& Icon() const { return std::get<SResolvedThemeIcon>(m_content); }
	[[nodiscard]] const std::wstring& Text() const { return std::get<std::wstring>(m_content); }
	[[nodiscard]] std::wstring_view Modifier() const noexcept { return m_modifier; }

private:
	std::variant<std::wstring, SResolvedThemeIcon> m_content;
	std::wstring m_modifier;
};

//! VS Code の `ThemeIcon.iconNameExpression`（`[A-Za-z0-9-]+`）。
[[nodiscard]] inline constexpr bool IsIconNameChar(wchar_t ch) noexcept
{
	return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z')
		|| (ch >= L'0' && ch <= L'9') || ch == L'-';
}

//! VS Code の `ThemeIcon.iconModifierExpression`（`~[A-Za-z]+`）の本体部。
[[nodiscard]] inline constexpr bool IsIconModifierChar(wchar_t ch) noexcept
{
	return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z');
}

/*!
	@brief ラベル中の `$(name)` をすべてインライン断片へ分解する

	実 VS Code の `vs/base/browser/ui/iconLabel/iconLabels.ts` の
	`renderLabelWithIcons` と同じ規則をそのまま写す。

	- 正規表現は `(\\)?\$\(([A-Za-z0-9-]+(?:~[A-Za-z]+)?)\)`。
	- 直前の `\` はエスケープで、`$(name)` をリテラル文字として出す。
	- 名前が上の字種に合わないものはアイコンではなく、ただの文字として残る。
	- 一致は**位置そのまま**で、前後のテキストと交互に並ぶ。先頭 1 個だけを
	  特別扱いしてはならない。

	@note modifier（`~spin` 等）はアイコン id から切り離して別に返す。id 解決には
	      使わないが、呼び出し側がアニメーションの有無を判断できるようにする。
*/
[[nodiscard]] inline std::vector<SLabelRun> ParseLabelWithIcons(
	std::wstring_view label,
	std::wstring_view builtinFontFaceName = {})
{
	std::vector<SLabelRun> runs;
	std::wstring literal;
	const auto flushLiteral = [&runs, &literal]() {
		if (literal.empty()) return;
		runs.emplace_back(std::move(literal));
		literal.clear();
	};

	std::size_t cursor = 0;
	while (cursor < label.size()) {
		const bool escaped = label[cursor] == L'\\'
			&& cursor + 2 < label.size() && label[cursor + 1] == L'$' && label[cursor + 2] == L'(';
		const std::size_t tokenStart = escaped ? cursor + 1 : cursor;
		if (label[tokenStart] != L'$' || tokenStart + 1 >= label.size() || label[tokenStart + 1] != L'(') {
			literal.push_back(label[cursor]);
			++cursor;
			continue;
		}

		std::size_t scan = tokenStart + 2;
		const std::size_t nameStart = scan;
		while (scan < label.size() && IsIconNameChar(label[scan])) ++scan;
		const std::wstring_view name = label.substr(nameStart, scan - nameStart);
		std::wstring_view modifier;
		if (!name.empty() && scan < label.size() && label[scan] == L'~') {
			const std::size_t modifierStart = scan + 1;
			std::size_t modifierScan = modifierStart;
			while (modifierScan < label.size() && IsIconModifierChar(label[modifierScan])) ++modifierScan;
			if (modifierScan > modifierStart) {
				modifier = label.substr(modifierStart, modifierScan - modifierStart);
				scan = modifierScan;
			}
		}
		if (name.empty() || scan >= label.size() || label[scan] != L')') {
			// 一致しないものは記法ではない。1 文字だけ進めて素のテキストへ落とす。
			literal.push_back(label[cursor]);
			++cursor;
			continue;
		}

		if (escaped) {
			literal.append(label.substr(tokenStart, scan + 1 - tokenStart));
		} else {
			flushLiteral();
			runs.emplace_back(ResolveThemeIcon(name, builtinFontFaceName), modifier);
		}
		cursor = scan + 1;
	}
	flushLiteral();
	return runs;
}

} // namespace workbench::icons
