/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "MarkdownMath.h"

#include <algorithm>
#include <utility>

namespace markdown::math {
namespace {

constexpr int kMaxDepth = 12;
constexpr int kMaxAtoms = 256;

constexpr std::pair<std::wstring_view, std::wstring_view> kSymbols[] = {
	{L"alpha", L"\u03b1"}, {L"beta", L"\u03b2"}, {L"gamma", L"\u03b3"}, {L"delta", L"\u03b4"},
	{L"epsilon", L"\u03f5"}, {L"varepsilon", L"\u03b5"}, {L"zeta", L"\u03b6"}, {L"eta", L"\u03b7"},
	{L"theta", L"\u03b8"}, {L"iota", L"\u03b9"}, {L"kappa", L"\u03ba"}, {L"lambda", L"\u03bb"},
	{L"mu", L"\u03bc"}, {L"nu", L"\u03bd"}, {L"xi", L"\u03be"}, {L"pi", L"\u03c0"},
	{L"rho", L"\u03c1"}, {L"sigma", L"\u03c3"}, {L"tau", L"\u03c4"}, {L"upsilon", L"\u03c5"},
	{L"phi", L"\u03d5"}, {L"varphi", L"\u03c6"}, {L"chi", L"\u03c7"}, {L"psi", L"\u03c8"},
	{L"omega", L"\u03c9"}, {L"Gamma", L"\u0393"}, {L"Delta", L"\u0394"}, {L"Theta", L"\u0398"},
	{L"Lambda", L"\u039b"}, {L"Xi", L"\u039e"}, {L"Pi", L"\u03a0"}, {L"Sigma", L"\u03a3"},
	{L"Phi", L"\u03a6"}, {L"Psi", L"\u03a8"}, {L"Omega", L"\u03a9"},
	{L"pm", L"\u00b1"}, {L"mp", L"\u2213"}, {L"times", L"\u00d7"}, {L"div", L"\u00f7"},
	{L"cdot", L"\u22c5"}, {L"le", L"\u2264"}, {L"leq", L"\u2264"}, {L"ge", L"\u2265"},
	{L"geq", L"\u2265"}, {L"ne", L"\u2260"}, {L"neq", L"\u2260"}, {L"approx", L"\u2248"},
	{L"equiv", L"\u2261"}, {L"infty", L"\u221e"}, {L"sum", L"\u2211"}, {L"int", L"\u222b"},
	{L"prod", L"\u220f"}, {L"partial", L"\u2202"}, {L"nabla", L"\u2207"}, {L"forall", L"\u2200"},
	{L"exists", L"\u2203"}, {L"in", L"\u2208"}, {L"notin", L"\u2209"}, {L"subset", L"\u2282"},
	{L"cup", L"\u222a"}, {L"cap", L"\u2229"}, {L"to", L"\u2192"}, {L"rightarrow", L"\u2192"},
	{L"Rightarrow", L"\u21d2"}, {L"leftarrow", L"\u2190"}, {L"ldots", L"\u2026"}, {L"cdots", L"\u22ef"},
	{L"sin", L"sin"}, {L"cos", L"cos"}, {L"tan", L"tan"}, {L"log", L"log"}, {L"ln", L"ln"},
	{L"exp", L"exp"}, {L"lim", L"lim"}, {L"max", L"max"}, {L"min", L"min"},
	{L",", L"\u2009"}, {L" ", L" "}, {L"quad", L"\u2003"}, {L"qquad", L"\u2003\u2003"},
	{L"{", L"{"}, {L"}", L"}"}, {L"%", L"%"}, {L"_", L"_"}, {L"$", L"$"}, {L"&", L"&"},
};

void Place(Layout& box, Layout child, int x, int y)
{
	box.width = std::max(box.width, x + child.width);
	box.ascent = std::max(box.ascent, child.ascent - y);
	box.descent = std::max(box.descent, child.descent + y);
	for (auto& glyph : child.glyphs) {
		glyph.x += x;
		glyph.baseline += y;
		box.glyphs.push_back(std::move(glyph));
	}
	for (const auto& line : child.strokes)
		box.strokes.push_back({ line.x1 + x, line.y1 + y, line.x2 + x, line.y2 + y });
}

class Formula final {
public:
	Formula(std::wstring_view text, const Measure& measure) : m_text(text), m_measure(measure) {}

	std::optional<Layout> Sequence(int font, int depth)
	{
		if (depth > kMaxDepth) return {};
		Layout result;
		while (Skip() && m_text.front() != L'}') {
			auto base = Atom(font, depth);
			if (!base) return {};
			const auto x = base->width;
			const auto above = std::max(1, base->ascent / 2);
			const auto below = std::max(1, base->descent);
			bool hasLower = false, hasUpper = false;
			while (Skip() && (m_text.front() == L'_' || m_text.front() == L'^')) {
				const bool upper = m_text.front() == L'^';
				if (std::exchange(upper ? hasUpper : hasLower, true)) return {};
				m_text.remove_prefix(1);
				auto script = Atom(Smaller(font), depth + 1);
				if (!script) return {};
				const auto offset = upper ? -above - script->descent : below + script->ascent / 2;
				Place(*base, std::move(*script), x, offset);
			}
			Place(result, std::move(*base), result.width, 0);
		}
		if (result.glyphs.empty() || (!depth && !m_text.empty())) return {};
		return result;
	}

private:
	static int Smaller(int font) { return std::min(font + 1, static_cast<int>(kFontSizes.size()) - 1); }
	bool Skip()
	{
		while (!m_text.empty() && std::wstring_view(L" \n\r\t").find(m_text.front()) != m_text.npos)
			m_text.remove_prefix(1);
		return !m_text.empty();
	}

	std::optional<Layout> Symbol(std::wstring_view text, int font)
	{
		const auto bounds = m_measure(text, font);
		if (bounds.width <= 0 || bounds.width > 65536 || bounds.ascent <= 0 || bounds.ascent > 4096
			|| bounds.descent < 0 || bounds.descent > 4096) return {};
		Layout result;
		static_cast<Metrics&>(result) = bounds;
		result.glyphs.push_back({ std::wstring(text), font, 0, 0 });
		return result;
	}

	std::optional<Layout> Atom(int font, int depth)
	{
		if (depth > kMaxDepth || ++m_atoms > kMaxAtoms || !Skip()) return {};
		const auto ch = m_text.front();
		if (ch == L'{') {
			m_text.remove_prefix(1);
			auto group = Sequence(font, depth + 1);
			if (!group || m_text.empty() || m_text.front() != L'}') return {};
			m_text.remove_prefix(1);
			return group;
		}
		if (ch != L'\\') {
			if (std::wstring_view(L"}_^$%&#~").find(ch) != m_text.npos || ch < 32) return {};
			std::size_t length = 1;
			if (ch >= 0xd800 && ch <= 0xdfff) {
				if (ch > 0xdbff || m_text.size() < 2 || m_text[1] < 0xdc00 || m_text[1] > 0xdfff) return {};
				length = 2;
			}
			const auto text = m_text.substr(0, length);
			m_text.remove_prefix(length);
			return Symbol(ch == L'-' ? std::wstring_view(L"\u2212") : text, font);
		}
		m_text.remove_prefix(1);
		if (m_text.empty()) return {};
		const auto end = m_text.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ");
		const auto name = m_text.substr(0, end ? end : 1);
		m_text.remove_prefix(name.size());
		if (name == L"text" || name == L"mathrm" || name == L"operatorname") {
			if (!Skip() || m_text.front() != L'{') return {};
			const auto close = m_text.find_first_of(L"{}\\\r\n", 1);
			if (close == m_text.npos || m_text[close] != L'}' || close < 2) return {};
			const auto text = m_text.substr(1, close - 1);
			m_text.remove_prefix(close + 1);
			return Symbol(text, font);
		}
		if (name == L"frac" || name == L"dfrac" || name == L"tfrac") {
			const int size = name == L"dfrac" ? font : Smaller(font);
			auto top = Atom(size, depth + 1);
			if (!top) return {};
			auto bottom = Atom(size, depth + 1);
			if (!bottom) return {};
			Layout fraction;
			const int gap = std::max(1, (top->ascent + top->descent) / 8);
			const int y = -2 * gap;
			const int width = std::max(top->width, bottom->width) + 4 * gap;
			fraction.width = width;
			fraction.strokes.push_back({ gap, y, width - gap, y });
			const int tx = (width - top->width) / 2, ty = y - gap - top->descent;
			const int bx = (width - bottom->width) / 2, by = y + gap + bottom->ascent;
			Place(fraction, std::move(*top), tx, ty);
			Place(fraction, std::move(*bottom), bx, by);
			return fraction;
		}
		if (name == L"sqrt" || name == L"overline") {
			if (name == L"sqrt" && Skip() && m_text.front() == L'[') return {};
			auto body = Atom(font, depth + 1);
			if (!body) return {};
			const int gap = std::max(1, (body->ascent + body->descent) / 10);
			const int lead = name == L"sqrt" ? 5 * gap : 0;
			Layout result;
			const int y = -body->ascent - gap;
			if (lead) {
				result.strokes.push_back({ 0, -gap, gap, -2 * gap });
				result.strokes.push_back({ gap, -2 * gap, 3 * gap, body->descent });
				result.strokes.push_back({ 3 * gap, body->descent, lead, y });
			}
			result.strokes.push_back({ lead, y, lead + body->width + gap, y });
			result.ascent = gap - y;
			Place(result, std::move(*body), lead + gap, 0);
			result.width += gap;
			return result;
		}
		for (const auto& [command, symbol] : kSymbols) {
			if (name == command) return Symbol(symbol, font);
		}
		return {};
	}

	std::wstring_view m_text;
	const Measure& m_measure;
	int m_atoms{};
};

} // namespace

std::optional<Layout> Typeset(std::wstring_view expression, bool display, const Measure& measure)
{
	if (!measure || expression.empty() || expression.size() > kMaximumExpression) return {};
	return Formula(expression, measure).Sequence(display ? 0 : 1, 0);
}

} // namespace markdown::math
