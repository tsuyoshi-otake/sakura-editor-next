/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"

#include "theme/CColorThemeRegistry.h"

#include <sakura/serialization/JsoncDocument.h>
#include "util/string_ex.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cwctype>
#include <cwchar>
#include <new>
#include <stdexcept>

namespace theme {
namespace {

using JsoncValue = platform::serialization::JsoncValue;
using JsoncObject = JsoncValue::Object;
using JsoncArray = JsoncValue::Array;

constexpr std::size_t kMaximumTokenColorRules = 16'384;
constexpr std::size_t kMaximumSemanticTokenColors = 16'384;

constexpr std::string_view kSakuraDefaultDarkThemeJson = R"json({
	"name": "Sakura Default Dark",
	"type": "dark",
	"colors": {
		"editor.background": "#1E1E1E",
		"editorGutter.background": "#1E1E1E",
		"editorWhitespace.foreground": "#E3E4E229",
		"editorIndentGuide.background1": "#404040",
		"editorLineNumber.foreground": "#858585",
		"editorLineNumber.activeForeground": "#CCCCCC",
		"sideBar.background": "#293134",
		"panel.background": "#252526",
		"sideBarSectionHeader.background": "#2A2D2E",
		"sideBar.border": "#454545",
		"panel.border": "#454545",
		"foreground": "#CCCCCC",
		"sideBar.foreground": "#969696",
		"descriptionForeground": "#989898",
		"disabledForeground": "#757575",
		"focusBorder": "#1F8AD2",
		"button.foreground": "#FFFFFF",
		"titleBar.activeBackground": "#3C3C3C",
		"activityBar.background": "#333333",
		"activityBar.border": "#454545",
		"errorForeground": "#C42B1C",
		"notificationsWarningIcon.foreground": "#CCA700"
	},
	"tokenColors": [
		{ "scope": "comment", "settings": { "foreground": "#6A9955", "fontStyle": "italic" } },
		{ "scope": "string", "settings": { "foreground": "#CE9178" } },
		{ "scope": "constant.numeric", "settings": { "foreground": "#B5CEA8" } },
		{ "scope": ["keyword", "storage"], "settings": { "foreground": "#569CD6", "fontStyle": "bold" } },
		{ "scope": ["entity.name.type", "support.type", "storage.type"], "settings": { "foreground": "#4EC9B0" } },
		{ "scope": ["entity.name.function", "support.function", "meta.function-call"], "settings": { "foreground": "#DCDCAA" } },
		{ "scope": "variable", "settings": { "foreground": "#9CDCFE" } },
		{ "scope": "constant", "settings": { "foreground": "#4FC1FF" } },
		{ "scope": "string.regexp", "settings": { "foreground": "#D16969" } },
		{ "scope": "entity.name.tag", "settings": { "foreground": "#569CD6" } },
		{ "scope": "entity.other.attribute-name", "settings": { "foreground": "#9CDCFE" } },
		{ "scope": "invalid", "settings": { "foreground": "#F44747", "background": "#3F0001" } }
	]
})json";

constexpr std::string_view kSakuraDefaultLightThemeJson = R"json({
	"name": "Sakura Default Light",
	"type": "light",
	"colors": {
		"editor.background": "#FFFFFF",
		"editorGutter.background": "#FFFFFF",
		"editorWhitespace.foreground": "#33333333",
		"editorIndentGuide.background1": "#D3D3D3",
		"editorLineNumber.foreground": "#6E7681",
		"editorLineNumber.activeForeground": "#171184",
		"sideBar.background": "#F8F8F8",
		"panel.background": "#F8F8F8",
		"sideBarSectionHeader.background": "#F8F8F8",
		"sideBar.border": "#E5E5E5",
		"panel.border": "#E5E5E5",
		"foreground": "#3B3B3B",
		"sideBar.foreground": "#3B3B3B",
		"descriptionForeground": "#3B3B3B",
		"disabledForeground": "#61616180",
		"focusBorder": "#005FB8",
		"button.background": "#005FB8",
		"button.foreground": "#FFFFFF",
		"button.hoverBackground": "#0258A8",
		"titleBar.activeBackground": "#F8F8F8",
		"activityBar.background": "#F8F8F8",
		"activityBar.border": "#E5E5E5",
		"errorForeground": "#F85149",
		"notificationsWarningIcon.foreground": "#BF8800",
		"quickInput.background": "#F8F8F8",
		"input.background": "#FFFFFF",
		"input.border": "#CECECE",
		"list.activeSelectionBackground": "#E8E8E8",
		"list.activeSelectionForeground": "#000000",
		"list.hoverBackground": "#F2F2F2",
		"list.focusAndSelectionOutline": "#005FB8"
	},
	"tokenColors": [
		{ "scope": "comment", "settings": { "foreground": "#008000", "fontStyle": "italic" } },
		{ "scope": "string", "settings": { "foreground": "#A31515" } },
		{ "scope": "constant.numeric", "settings": { "foreground": "#098658" } },
		{ "scope": ["keyword", "storage"], "settings": { "foreground": "#0000FF", "fontStyle": "bold" } },
		{ "scope": ["entity.name.type", "support.type", "storage.type"], "settings": { "foreground": "#267F99" } },
		{ "scope": ["entity.name.function", "support.function", "meta.function-call"], "settings": { "foreground": "#795E26" } },
		{ "scope": "variable", "settings": { "foreground": "#001080" } },
		{ "scope": "constant", "settings": { "foreground": "#0070C1" } },
		{ "scope": "string.regexp", "settings": { "foreground": "#811F3F" } },
		{ "scope": "entity.name.tag", "settings": { "foreground": "#800000" } },
		{ "scope": "entity.other.attribute-name", "settings": { "foreground": "#FF0000" } },
		{ "scope": "invalid", "settings": { "foreground": "#CD3131", "background": "#F8F8F8" } }
	]
})json";

// A document and its identity have one lifetime. Keep this table in picker
// order so windows can enable or clear it without building parallel indexes.
struct BuiltinTheme final {
	constexpr BuiltinTheme(std::wstring_view themeId, std::wstring_view themeLabel,
		ColorThemeKind themeKind, std::string_view source) noexcept
		: id(themeId), label(themeLabel), kind(themeKind), document(source) {}

	const std::wstring_view id;
	const std::wstring_view label;
	const ColorThemeKind kind;
	const std::string_view document;
};

constexpr std::array kBuiltinThemes{
	BuiltinTheme{ CColorThemeRegistry::BuiltinThemeId(ThemeMode::Dark),
		L"Sakura Default Dark", ColorThemeKind::Dark, kSakuraDefaultDarkThemeJson },
	BuiltinTheme{ CColorThemeRegistry::BuiltinThemeId(ThemeMode::Light),
		L"Sakura Default Light", ColorThemeKind::Light, kSakuraDefaultLightThemeJson },
};
static_assert(kBuiltinThemes[0].label < kBuiltinThemes[1].label);
static_assert(kBuiltinThemes[0].id != kBuiltinThemes[1].id);

const JsoncValue* Member(const JsoncObject& object, std::wstring_view key) noexcept
{
	const auto found = object.find(key);
	return found == object.end() ? nullptr : &found->second;
}

const JsoncObject* AsObject(const JsoncValue* value) noexcept
{
	return value == nullptr ? nullptr : std::get_if<JsoncObject>(&value->Value());
}

const JsoncArray* AsArray(const JsoncValue* value) noexcept
{
	return value == nullptr ? nullptr : std::get_if<JsoncArray>(&value->Value());
}

const std::wstring* AsString(const JsoncValue* value) noexcept
{
	return value == nullptr ? nullptr : std::get_if<std::wstring>(&value->Value());
}

std::optional<bool> AsBool(const JsoncValue* value) noexcept
{
	if (value == nullptr) return std::nullopt;
	if (const auto* boolean = std::get_if<bool>(&value->Value())) return *boolean;
	return std::nullopt;
}

bool EqualIgnoringCase(std::wstring_view left, std::wstring_view right) noexcept
{
	if (left.size() != right.size()) return false;
	for (std::size_t i = 0; i < left.size(); ++i) {
		if (std::towlower(left[i]) != std::towlower(right[i])) return false;
	}
	return true;
}

std::wstring_view Trim(std::wstring_view value) noexcept
{
	while (!value.empty() && std::iswspace(value.front())) value.remove_prefix(1);
	while (!value.empty() && std::iswspace(value.back())) value.remove_suffix(1);
	return value;
}

std::optional<ColorThemeKind> KindForType(std::wstring_view value) noexcept
{
	if (EqualIgnoringCase(value, L"light")) return ColorThemeKind::Light;
	if (EqualIgnoringCase(value, L"dark")) return ColorThemeKind::Dark;
	if (EqualIgnoringCase(value, L"hc") || EqualIgnoringCase(value, L"high-contrast"))
		return ColorThemeKind::HighContrast;
	if (EqualIgnoringCase(value, L"hc-light") || EqualIgnoringCase(value, L"high-contrast-light"))
		return ColorThemeKind::HighContrastLight;
	return std::nullopt;
}

std::optional<std::vector<std::wstring>> ReadStringList(const JsoncValue* value)
{
	if (const auto* string = AsString(value)) return std::vector<std::wstring>{ *string };
	const auto* array = AsArray(value);
	if (array == nullptr) return std::nullopt;
	std::vector<std::wstring> result;
	result.reserve(array->size());
	for (const auto& item : *array) {
		const auto* string = AsString(&item);
		if (string == nullptr) return std::nullopt;
		result.push_back(*string);
	}
	return result;
}

void ParseTokenColorArray(const JsoncArray& array, std::vector<ThemeTokenColorRule>& output)
{
	for (const auto& item : array) {
		if (output.size() >= kMaximumTokenColorRules) break;
		const auto* object = AsObject(&item);
		if (object == nullptr) continue;
		auto scopes = ReadStringList(Member(*object, L"scope"));
		std::optional<ThemeColor> foreground;
		std::optional<ThemeColor> background;
		std::wstring fontStyle;
		if (const auto* settings = AsObject(Member(*object, L"settings"))) {
			if (const auto* text = AsString(Member(*settings, L"foreground"))) {
				foreground = CColorThemeRegistry::ParseColor(*text);
			}
			if (const auto* text = AsString(Member(*settings, L"background"))) {
				background = CColorThemeRegistry::ParseColor(*text);
			}
			if (const auto* text = AsString(Member(*settings, L"fontStyle"))) fontStyle = *text;
		}
		output.emplace_back(scopes ? std::move(*scopes) : std::vector<std::wstring>{},
			foreground, background, std::move(fontStyle));
	}
}

void ParseSemanticTokenColors(const JsoncObject& object, ColorThemeSnapshot::ColorMap& semanticColors)
{
	for (const auto& [key, value] : object) {
		if (semanticColors.size() >= kMaximumSemanticTokenColors) break;
		if (const auto* string = AsString(&value)) {
			if (const auto color = CColorThemeRegistry::ParseColor(*string)) {
				semanticColors[key] = *color;
			}
			continue;
		}
		if (const auto* objectValue = AsObject(&value)) {
			if (const auto* foreground = AsString(Member(*objectValue, L"foreground"))) {
				if (const auto color = CColorThemeRegistry::ParseColor(*foreground)) {
					semanticColors[key] = *color;
				}
			}
		}
	}
}

std::unique_ptr<ColorThemeSnapshot> LoadEmbeddedThemeDocument(
	const BuiltinTheme& selected, std::wstring& diagnostic)
{
	const auto parsed = platform::serialization::CJsoncDocument::Parse(selected.document);
	if (!parsed.Succeeded()) {
		diagnostic = L"embedded color theme JSONC parse failed";
		if (parsed.Diagnostic()) diagnostic += L": " + u8stowcs(parsed.Diagnostic()->Message());
		return {};
	}
	const auto* object = AsObject(parsed.Document());
	if (!object) {
		diagnostic = L"embedded color theme document must be a JSON object";
		return {};
	}
	if (Member(*object, L"include") || Member(*object, L"extends")) {
		diagnostic = L"embedded color theme inheritance is unsupported";
		return {};
	}

	auto kind = selected.kind;
	if (const auto* type = AsString(Member(*object, L"type"))) {
		kind = KindForType(*type).value_or(kind);
	}
	ColorThemeSnapshot::ColorMap colors;
	if (const auto* entries = AsObject(Member(*object, L"colors"))) {
		for (const auto& [key, value] : *entries) {
			if (const auto* text = AsString(&value)) {
				if (const auto color = CColorThemeRegistry::ParseColor(*text)) colors.emplace(key, *color);
			}
		}
	}
	std::vector<ThemeTokenColorRule> tokens;
	if (const auto* tokenColors = Member(*object, L"tokenColors")) {
		const auto* array = AsArray(tokenColors);
		if (!array) {
			diagnostic = L"bundled color theme tokenColors must be an array";
			return {};
		}
		ParseTokenColorArray(*array, tokens);
	}
	ColorThemeSnapshot::ColorMap semanticColors;
	if (const auto* semantic = AsObject(Member(*object, L"semanticTokenColors"))) {
		ParseSemanticTokenColors(*semantic, semanticColors);
	}
	const bool enableSemantic = AsBool(Member(*object, L"semanticHighlighting")).value_or(false);
	return std::make_unique<ColorThemeSnapshot>(selected.id, selected.label, kind,
		std::move(colors), std::move(tokens), std::move(semanticColors), enableSemantic);
}

//! Reproduces VS Code's `lighten(color, factor)` / `darken(color, factor)`, which
//! move the HSL lightness by `l * factor` and leave hue/saturation alone. A
//! positive factor lightens, a negative one darkens. Alpha is dropped because
//! every derived role here is already composited to an opaque GDI color.
ThemeColor AdjustLightness(ThemeColor color, double factor) noexcept
{
	const double red = color.Red() / 255.0;
	const double green = color.Green() / 255.0;
	const double blue = color.Blue() / 255.0;
	const double maximum = std::max({ red, green, blue });
	const double minimum = std::min({ red, green, blue });
	double hue = 0.0;
	double saturation = 0.0;
	const double lightness = (maximum + minimum) / 2.0;
	const double chroma = maximum - minimum;
	if (chroma > 0.0) {
		saturation = lightness > 0.5 ? chroma / (2.0 - maximum - minimum) : chroma / (maximum + minimum);
		if (maximum == red) hue = (green - blue) / chroma + (green < blue ? 6.0 : 0.0);
		else if (maximum == green) hue = (blue - red) / chroma + 2.0;
		else hue = (red - green) / chroma + 4.0;
		hue /= 6.0;
	}
	const double adjusted = std::clamp(lightness + lightness * factor, 0.0, 1.0);
	const auto channel = [](double p, double q, double t) noexcept {
		if (t < 0.0) t += 1.0;
		if (t > 1.0) t -= 1.0;
		if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
		if (t < 1.0 / 2.0) return q;
		if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
		return p;
	};
	const auto quantize = [](double value) noexcept {
		return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0, 1.0) * 255.0));
	};
	if (saturation <= 0.0) {
		const std::uint8_t gray = quantize(adjusted);
		return { gray, gray, gray, 0xFF };
	}
	const double q = adjusted < 0.5 ? adjusted * (1.0 + saturation)
		: adjusted + saturation - adjusted * saturation;
	const double p = 2.0 * adjusted - q;
	return { quantize(channel(p, q, hue + 1.0 / 3.0)), quantize(channel(p, q, hue)),
		quantize(channel(p, q, hue - 1.0 / 3.0)), 0xFF };
}

} // namespace

std::optional<ThemeColor> CColorThemeRegistry::ParseColor(std::wstring_view value) noexcept
{
	const auto text = Trim(value);
	if (EqualIgnoringCase(text, L"transparent")) return ThemeColor{ 0, 0, 0, 0 };
	if (text.size() >= 2 && text.front() == L'#') {
		const auto nibble = [](wchar_t character) -> int {
			if (character >= L'0' && character <= L'9') return character - L'0';
			if (character >= L'a' && character <= L'f') return character - L'a' + 10;
			if (character >= L'A' && character <= L'F') return character - L'A' + 10;
			return -1;
		};
		const auto byte = [&nibble](wchar_t high, wchar_t low) -> int {
			const int left = nibble(high);
			const int right = nibble(low);
			return left < 0 || right < 0 ? -1 : left * 16 + right;
		};
		if (text.size() == 4 || text.size() == 5) {
			const int red = nibble(text[1]);
			const int green = nibble(text[2]);
			const int blue = nibble(text[3]);
			const int alpha = text.size() == 5 ? nibble(text[4]) : 15;
			if (red < 0 || green < 0 || blue < 0 || alpha < 0) return std::nullopt;
			return ThemeColor{ static_cast<std::uint8_t>(red * 17),
				static_cast<std::uint8_t>(green * 17), static_cast<std::uint8_t>(blue * 17),
				static_cast<std::uint8_t>(alpha * 17) };
		}
		if (text.size() == 7 || text.size() == 9) {
			const int red = byte(text[1], text[2]);
			const int green = byte(text[3], text[4]);
			const int blue = byte(text[5], text[6]);
			const int alpha = text.size() == 9 ? byte(text[7], text[8]) : 255;
			if (red < 0 || green < 0 || blue < 0 || alpha < 0) return std::nullopt;
			return ThemeColor{ static_cast<std::uint8_t>(red), static_cast<std::uint8_t>(green),
				static_cast<std::uint8_t>(blue), static_cast<std::uint8_t>(alpha) };
		}
	}

	// Only the CRT numeric grammar needs a terminated copy. A caller can
	// supply a view into a larger JSON string, including a nonzero offset.
	if (!text.starts_with(L"rgb(") && !text.starts_with(L"rgba(")) return std::nullopt;
	try {
		const std::wstring numeric(text);
		unsigned int red = 0;
		unsigned int green = 0;
		unsigned int blue = 0;
		float alpha = 1.0F;
		if (::swscanf_s(numeric.c_str(), L"rgb(%u,%u,%u)", &red, &green, &blue) == 3
			|| ::swscanf_s(numeric.c_str(), L"rgb(%u, %u, %u)", &red, &green, &blue) == 3) {
			if (red > 255 || green > 255 || blue > 255) return std::nullopt;
			return ThemeColor{ static_cast<std::uint8_t>(red), static_cast<std::uint8_t>(green),
				static_cast<std::uint8_t>(blue), 0xFF };
		}
		if (::swscanf_s(numeric.c_str(), L"rgba(%u,%u,%u,%f)", &red, &green, &blue, &alpha) == 4
			|| ::swscanf_s(numeric.c_str(), L"rgba(%u, %u, %u, %f)", &red, &green, &blue, &alpha) == 4) {
			if (red > 255 || green > 255 || blue > 255 || !std::isfinite(alpha)
				|| alpha < 0.0F || alpha > 1.0F) return std::nullopt;
			return ThemeColor{ static_cast<std::uint8_t>(red), static_cast<std::uint8_t>(green),
				static_cast<std::uint8_t>(blue), static_cast<std::uint8_t>(std::lround(alpha * 255.0F)) };
		}
	}
	catch (const std::bad_alloc&) { return std::nullopt; }
	catch (const std::length_error&) { return std::nullopt; }
	return std::nullopt;
}

ThemeMode CColorThemeRegistry::ModeForKind(ColorThemeKind kind) noexcept
{
	return kind == ColorThemeKind::Light || kind == ColorThemeKind::HighContrastLight
		? ThemeMode::Light : ThemeMode::Dark;
}

ThemePalette CColorThemeRegistry::ProjectPalette(
	ColorThemeKind kind, const std::map<std::wstring, ThemeColor, std::less<>>& colors) noexcept
{
	ThemePalette palette = CThemeService::PaletteFor(ModeForKind(kind));
	// Transparent lookup keeps even the longest workbench token allocation-free.
	const auto first = [&colors](ThemeColor fallback, std::initializer_list<std::wstring_view> names) {
		for (const auto name : names) {
			const auto found = colors.find(name);
			if (found != colors.end()) return CompositeThemeColor(found->second, fallback);
		}
		return fallback;
	};
	const auto firstOverWithFallback = [&colors](ThemeColor background, ThemeColor fallback,
		std::initializer_list<std::wstring_view> names) {
		for (const auto name : names) {
			const auto found = colors.find(name);
			if (found != colors.end()) return CompositeThemeColor(found->second, background);
		}
		return fallback;
	};
	const auto firstRaw = [&colors](ThemeColor fallback,
		std::initializer_list<std::wstring_view> names) {
		for (const auto name : names) {
			const auto found = colors.find(name);
			if (found != colors.end()) return found->second;
		}
		return fallback;
	};
	palette.Resolve(ColorRole::Canvas) = first(palette.Color(ColorRole::Canvas), { L"editor.background", L"editorGroup.emptyBackground" });
	palette.Resolve(ColorRole::EditorGutterBackground) = first(palette.Color(ColorRole::Canvas), { L"editorGutter.background" });
	palette.Resolve(ColorRole::EditorLineNumberForeground) = firstOverWithFallback(palette.Color(ColorRole::EditorGutterBackground),
		palette.Color(ColorRole::EditorLineNumberForeground), { L"editorLineNumber.foreground" });
	palette.Resolve(ColorRole::EditorLineNumberActiveForeground) = firstOverWithFallback(palette.Color(ColorRole::EditorGutterBackground),
		palette.Color(ColorRole::EditorLineNumberActiveForeground), { L"editorLineNumber.activeForeground" });
	// The diff washes are translucent by definition, and upstream composites them
	// over the editor background rather than over the gutter, so `canvas` is the base.
	palette.Resolve(ColorRole::DiffInsertedLineBackground) = firstOverWithFallback(palette.Color(ColorRole::Canvas),
		palette.Color(ColorRole::DiffInsertedLineBackground), { L"diffEditor.insertedLineBackground" });
	palette.Resolve(ColorRole::DiffRemovedLineBackground) = firstOverWithFallback(palette.Color(ColorRole::Canvas),
		palette.Color(ColorRole::DiffRemovedLineBackground), { L"diffEditor.removedLineBackground" });
	palette.Resolve(ColorRole::DiffDiagonalFill) = firstOverWithFallback(palette.Color(ColorRole::Canvas),
		palette.Color(ColorRole::DiffDiagonalFill), { L"diffEditor.diagonalFill" });
	// Side Bar and Panel are separate VS Code Parts. `sideBar` serves both
	// physical side-bar hosts; `bottomPanel` is the Panel surface and the
	// fallback base for the Panel-only Terminal ViewContainer.
	palette.Resolve(ColorRole::SideBar) = first(palette.Color(ColorRole::SideBar), { L"sideBar.background" });
	palette.Resolve(ColorRole::Panel) = first(palette.Color(ColorRole::Panel), { L"panel.background", L"editorGroupHeader.tabsBackground" });
	palette.Resolve(ColorRole::BottomPanel) = first(palette.Color(ColorRole::BottomPanel), { L"panel.background", L"editorGroupHeader.tabsBackground" });
	palette.Resolve(ColorRole::TerminalBackground) = first(palette.Color(ColorRole::BottomPanel), { L"terminal.background" });
	palette.Resolve(ColorRole::Raised) = first(palette.Color(ColorRole::Raised), { L"list.hoverBackground", L"sideBarSectionHeader.background",
		L"editorWidget.background", L"quickInput.background" });
	// `activityBar.border` is a fallback when a theme omits `sideBar.border`;
	// the Activity Bar paints this shared Part-edge color on its right edge.
	palette.Resolve(ColorRole::Border) = first(palette.Color(ColorRole::Border), { L"sideBar.border", L"activityBar.border", L"panel.border",
		L"contrastBorder", L"editorGroup.border", L"editorWidget.border" });
	palette.Resolve(ColorRole::PrimaryText) = first(palette.Color(ColorRole::PrimaryText), { L"foreground", L"editor.foreground", L"sideBar.foreground",
		L"panel.foreground" });
	palette.Resolve(ColorRole::SecondaryText) = first(palette.Color(ColorRole::SecondaryText), { L"sideBar.foreground", L"panelTitle.inactiveForeground",
		L"activityBar.inactiveForeground" });
	palette.Resolve(ColorRole::DescriptionText) = first(palette.Color(ColorRole::Canvas), { L"descriptionForeground" });
	palette.Resolve(ColorRole::DisabledText) = first(palette.Color(ColorRole::Canvas), { L"disabledForeground" });
	palette.Resolve(ColorRole::Accent) = first(palette.Color(ColorRole::Accent), { L"focusBorder", L"textLink.foreground", L"button.background",
		L"activityBarBadge.background" });
	palette.Resolve(ColorRole::HighlightText) = first(palette.Color(ColorRole::HighlightText), { L"button.foreground", L"list.activeSelectionForeground" });
	palette.Resolve(ColorRole::TitleBar) = first(palette.Color(ColorRole::TitleBar), { L"titleBar.activeBackground", L"titleBar.inactiveBackground" });
	palette.Resolve(ColorRole::ActivityBar) = first(palette.Color(ColorRole::ActivityBar), { L"activityBar.background" });
	palette.Resolve(ColorRole::Danger) = first(palette.Color(ColorRole::Danger), { L"errorForeground", L"editorError.foreground", L"errorLens.foreground" });
	palette.Resolve(ColorRole::Warning) = first(palette.Color(ColorRole::Warning), { L"notificationsWarningIcon.foreground", L"editorWarning.foreground",
		L"problemsWarningIcon.foreground" });
	// The button role is its own token, not a synonym for `accent`: upstream's
	// `media/updateTitleBarEntry.css` paints the actionable title-bar Update button
	// with `--vscode-button-background`/`--vscode-button-foreground` and hovers it
	// with `--vscode-button-hoverBackground`. `accent` may already have consumed
	// `button.background` as its third fallback candidate above, which is a
	// deliberately different question (what does focus look like) from this one.
	palette.Resolve(ColorRole::ButtonBackground) = first(palette.Color(ColorRole::ButtonBackground), { L"button.background" });
	palette.Resolve(ColorRole::ButtonForeground) = first(palette.Color(ColorRole::ButtonForeground), { L"button.foreground" });
	// A theme that sets only `button.background` gets a hover derived from the
	// resolved background rather than the compiled default, so the two colors can
	// never come from different themes. Upstream registers exactly this derivation:
	// `lighten(button.background, 0.2)` for dark and `darken(..., 0.2)` for light.
	// The Activity Bar badge is a third distinct role alongside `accent` and the
	// button roles; see the note on ColorRole::ActivityBarBadgeBackground.
	palette.Resolve(ColorRole::ActivityBarBadgeBackground) = first(palette.Color(ColorRole::ActivityBarBadgeBackground),
		{ L"activityBarBadge.background" });
	palette.Resolve(ColorRole::ActivityBarBadgeForeground) = first(palette.Color(ColorRole::ActivityBarBadgeForeground),
		{ L"activityBarBadge.foreground" });
	// Quick Input owns a single-line input and a list. Keep these roles explicit
	// instead of deriving them from the broad panel/accent colors so the native
	// overlay can follow VS Code's low-contrast Light Modern treatment.
	palette.Resolve(ColorRole::QuickInputBackground) = first(palette.Color(ColorRole::QuickInputBackground), { L"quickInput.background" });
	palette.Resolve(ColorRole::InputBackground) = first(palette.Color(ColorRole::InputBackground), { L"input.background" });
	palette.Resolve(ColorRole::InputBorder) = first(palette.Color(ColorRole::InputBorder), { L"input.border" });
	palette.Resolve(ColorRole::ListActiveSelectionBackground) = first(palette.Color(ColorRole::ListActiveSelectionBackground),
		{ L"list.activeSelectionBackground" });
	palette.Resolve(ColorRole::ListActiveSelectionForeground) = first(palette.Color(ColorRole::ListActiveSelectionForeground),
		{ L"list.activeSelectionForeground" });
	palette.Resolve(ColorRole::ListHoverBackground) = first(palette.Color(ColorRole::ListHoverBackground), { L"list.hoverBackground" });
	palette.Resolve(ColorRole::ListFocusAndSelectionOutline) = first(palette.Color(ColorRole::ListFocusAndSelectionOutline),
		{ L"list.focusAndSelectionOutline" });
	// Upstream registers `list.dropBetweenBackground` as `iconForeground`.
	palette.Resolve(ColorRole::ListDropBetweenBackground) = first(palette.Color(ColorRole::ListDropBetweenBackground),
		{ L"list.dropBetweenBackground", L"icon.foreground" });
	// `list.dropBackground` registers per-kind defaults upstream and Dark
	// Modern's theme JSON overrides it with #383B3D, so the token itself is
	// projected with no second fallback key.
	palette.Resolve(ColorRole::ListDropBackground) = first(palette.Color(ColorRole::ListDropBackground),
		{ L"list.dropBackground" });
	// `terminal.dropBackground` defaults to `editorGroup.dropBackground`
	// upstream, and the drop overlay is a translucent window, so the raw
	// color keeps its alpha like the minimapSlider roles.
	palette.Resolve(ColorRole::TerminalDropBackground) = firstRaw(palette.Color(ColorRole::TerminalDropBackground),
		{ L"terminal.dropBackground", L"editorGroup.dropBackground" });
	// Unlike ordinary GDI roles, scrollbar colors remain translucent until a
	// concrete Editor/Side Bar/Panel/Quick Input surface is known. VS Code uses
	// the same slider tokens over all of those backgrounds.
	palette.Resolve(ColorRole::ScrollbarBackground) = firstRaw(palette.Color(ColorRole::ScrollbarBackground),
		{ L"scrollbar.background" });
	palette.Resolve(ColorRole::ScrollbarSliderBackground) = firstRaw(palette.Color(ColorRole::ScrollbarSliderBackground),
		{ L"scrollbarSlider.background" });
	palette.Resolve(ColorRole::ScrollbarSliderHoverBackground) = firstRaw(palette.Color(ColorRole::ScrollbarSliderHoverBackground),
		{ L"scrollbarSlider.hoverBackground" });
	palette.Resolve(ColorRole::ScrollbarSliderActiveBackground) = firstRaw(palette.Color(ColorRole::ScrollbarSliderActiveBackground),
		{ L"scrollbarSlider.activeBackground" });
	palette.Resolve(ColorRole::EditorWhitespaceForeground) = firstRaw(palette.Color(ColorRole::EditorWhitespaceForeground),
		{ L"editorWhitespace.foreground" });
	palette.Resolve(ColorRole::EditorIndentGuideBackground) = firstRaw(palette.Color(ColorRole::EditorIndentGuideBackground),
		{ L"editorIndentGuide.background1", L"editorIndentGuide.background" });
	palette.Resolve(ColorRole::MinimapBackground) = first(palette.Color(ColorRole::Canvas), { L"minimap.background" });
	palette.Resolve(ColorRole::MinimapForegroundOpacity) = firstRaw(palette.Color(ColorRole::MinimapForegroundOpacity),
		{ L"minimap.foregroundOpacity" });
	const auto halfAlpha = [](ThemeColor color) noexcept {
		return color.WithAlpha(static_cast<std::uint8_t>(color.Alpha() / 2));
	};
	palette.Resolve(ColorRole::MinimapSliderBackground) = firstRaw(halfAlpha(palette.Color(ColorRole::ScrollbarSliderBackground)),
		{ L"minimapSlider.background" });
	palette.Resolve(ColorRole::MinimapSliderHoverBackground) = firstRaw(
		halfAlpha(palette.Color(ColorRole::ScrollbarSliderHoverBackground)),
		{ L"minimapSlider.hoverBackground" });
	palette.Resolve(ColorRole::MinimapSliderActiveBackground) = firstRaw(
		halfAlpha(palette.Color(ColorRole::ScrollbarSliderActiveBackground)),
		{ L"minimapSlider.activeBackground" });
	// The Search view's match highlight is the editor's own find-match role, which
	// is what upstream's `searchResult` rendering reuses.
	palette.Resolve(ColorRole::SearchMatchHighlightBackground) = firstOverWithFallback(palette.Color(ColorRole::SideBar),
		palette.Color(ColorRole::SearchMatchHighlightBackground), { L"editor.findMatchHighlightBackground" });
	// The `gitDecoration.*` keys are contributed by the Git extension, so a theme
	// that names one is overriding that extension's own default rather than a
	// workbench role, and there is no second key to fall back to.
	palette.Resolve(ColorRole::GitAddedResourceForeground) = first(palette.Color(ColorRole::GitAddedResourceForeground),
		{ L"gitDecoration.addedResourceForeground" });
	palette.Resolve(ColorRole::GitModifiedResourceForeground) = first(palette.Color(ColorRole::GitModifiedResourceForeground),
		{ L"gitDecoration.modifiedResourceForeground" });
	palette.Resolve(ColorRole::GitDeletedResourceForeground) = first(palette.Color(ColorRole::GitDeletedResourceForeground),
		{ L"gitDecoration.deletedResourceForeground" });
	palette.Resolve(ColorRole::GitRenamedResourceForeground) = first(palette.Color(ColorRole::GitRenamedResourceForeground),
		{ L"gitDecoration.renamedResourceForeground" });
	palette.Resolve(ColorRole::GitStageModifiedResourceForeground) = first(palette.Color(ColorRole::GitStageModifiedResourceForeground),
		{ L"gitDecoration.stageModifiedResourceForeground" });
	palette.Resolve(ColorRole::GitStageDeletedResourceForeground) = first(palette.Color(ColorRole::GitStageDeletedResourceForeground),
		{ L"gitDecoration.stageDeletedResourceForeground" });
	palette.Resolve(ColorRole::GitUntrackedResourceForeground) = first(palette.Color(ColorRole::GitUntrackedResourceForeground),
		{ L"gitDecoration.untrackedResourceForeground" });
	palette.Resolve(ColorRole::GitIgnoredResourceForeground) = first(palette.Color(ColorRole::GitIgnoredResourceForeground),
		{ L"gitDecoration.ignoredResourceForeground" });
	palette.Resolve(ColorRole::GitConflictingResourceForeground) = first(palette.Color(ColorRole::GitConflictingResourceForeground),
		{ L"gitDecoration.conflictingResourceForeground" });
	palette.Resolve(ColorRole::GitSubmoduleResourceForeground) = first(palette.Color(ColorRole::GitSubmoduleResourceForeground),
		{ L"gitDecoration.submoduleResourceForeground" });
	palette.Resolve(ColorRole::ButtonHoverBackground) = firstOverWithFallback(palette.Color(ColorRole::Canvas),
		AdjustLightness(palette.Color(ColorRole::ButtonBackground),
			ModeForKind(kind) == ThemeMode::Dark ? 0.2 : -0.2),
		{ L"button.hoverBackground" });
	return palette;
}

namespace {

bool ScopeStartsWith(std::wstring_view scope, std::wstring_view prefix) noexcept
{
	return scope.size() >= prefix.size() && EqualIgnoringCase(scope.substr(0, prefix.size()), prefix)
		&& (scope.size() == prefix.size() || scope[prefix.size()] == L'.');
}

bool ScopeMatches(std::wstring_view scope, ThemeSyntaxTokenKind kind) noexcept
{
	switch (kind) {
	case ThemeSyntaxTokenKind::Comment:
		return ScopeStartsWith(scope, L"comment");
	case ThemeSyntaxTokenKind::String:
		return ScopeStartsWith(scope, L"string") && !ScopeStartsWith(scope, L"string.regexp");
	case ThemeSyntaxTokenKind::Number:
		return ScopeStartsWith(scope, L"constant.numeric") || ScopeStartsWith(scope, L"number");
	case ThemeSyntaxTokenKind::Keyword:
		return ScopeStartsWith(scope, L"keyword") || ScopeStartsWith(scope, L"storage");
	case ThemeSyntaxTokenKind::Type:
		return ScopeStartsWith(scope, L"entity.name.type") || ScopeStartsWith(scope, L"support.type")
			|| ScopeStartsWith(scope, L"storage.type") || ScopeStartsWith(scope, L"entity.name.class")
			|| ScopeStartsWith(scope, L"entity.name.enum") || ScopeStartsWith(scope, L"type");
	case ThemeSyntaxTokenKind::Function:
		return ScopeStartsWith(scope, L"entity.name.function") || ScopeStartsWith(scope, L"support.function")
			|| ScopeStartsWith(scope, L"meta.function-call") || ScopeStartsWith(scope, L"function");
	case ThemeSyntaxTokenKind::Variable:
		return ScopeStartsWith(scope, L"variable") || ScopeStartsWith(scope, L"entity.name.variable")
			|| ScopeStartsWith(scope, L"parameter") || ScopeStartsWith(scope, L"property");
	case ThemeSyntaxTokenKind::Constant:
		return ScopeStartsWith(scope, L"constant") || ScopeStartsWith(scope, L"support.constant")
			|| ScopeStartsWith(scope, L"language.constant");
	case ThemeSyntaxTokenKind::Regexp:
		return ScopeStartsWith(scope, L"string.regexp") || ScopeStartsWith(scope, L"constant.regexp")
			|| ScopeStartsWith(scope, L"regexp");
	case ThemeSyntaxTokenKind::Tag:
		return ScopeStartsWith(scope, L"entity.name.tag") || ScopeStartsWith(scope, L"meta.tag")
			|| ScopeStartsWith(scope, L"tag");
	case ThemeSyntaxTokenKind::Attribute:
		return ScopeStartsWith(scope, L"entity.other.attribute-name")
			|| ScopeStartsWith(scope, L"entity.name.tag.attribute") || ScopeStartsWith(scope, L"attribute");
	case ThemeSyntaxTokenKind::Invalid:
		return ScopeStartsWith(scope, L"invalid");
	}
	return false;
}

bool RuleMatches(const ThemeTokenColorRule& rule, ThemeSyntaxTokenKind kind) noexcept
{
	return std::ranges::any_of(rule.Scopes(), [kind](std::wstring_view scope) {
		std::size_t start = 0;
		for (std::size_t i = 0; i < scope.size(); ++i) {
			if (std::iswspace(scope[i]) || scope[i] == L',') {
				if (i != start && ScopeMatches(scope.substr(start, i - start), kind)) return true;
				start = i + 1;
			}
		}
		return start != scope.size() && ScopeMatches(scope.substr(start), kind);
	});
}

std::optional<ThemeSyntaxTokenKind> SemanticKind(std::wstring_view key) noexcept
{
	const auto base = key.substr(0, key.find(L'.'));
	const auto matches = [base](std::wstring_view name) { return EqualIgnoringCase(base, name); };
	if (matches(L"comment")) return ThemeSyntaxTokenKind::Comment;
	if (matches(L"string")) return ThemeSyntaxTokenKind::String;
	if (matches(L"number")) return ThemeSyntaxTokenKind::Number;
	if (matches(L"keyword")) return ThemeSyntaxTokenKind::Keyword;
	if (matches(L"class") || matches(L"interface") || matches(L"type") || matches(L"enum")
		|| matches(L"namespace") || matches(L"typeparameter")) return ThemeSyntaxTokenKind::Type;
	if (matches(L"function") || matches(L"method")) return ThemeSyntaxTokenKind::Function;
	if (matches(L"variable") || matches(L"parameter") || matches(L"property") || matches(L"field")) {
		return ThemeSyntaxTokenKind::Variable;
	}
	if (matches(L"constant") || matches(L"enummember")) return ThemeSyntaxTokenKind::Constant;
	if (matches(L"regexp")) return ThemeSyntaxTokenKind::Regexp;
	return std::nullopt;
}

} // namespace

void ThemeSyntaxPalette::Overlay(ThemeSyntaxTokenKind kind, const ThemeTokenColorRule& rule) noexcept
{
	auto& style = m_styles[Index(kind)];
	if (const auto color = rule.Foreground()) style.m_foreground = *color;
	if (const auto color = rule.Background()) style.m_background = *color;
	if (!rule.FontStyle().empty()) {
		const auto containsStyle = [text = rule.FontStyle()](std::wstring_view name) {
			return std::search(text.begin(), text.end(), name.begin(), name.end(),
				[](wchar_t left, wchar_t right) { return std::towlower(left) == std::towlower(right); }) != text.end();
		};
		style.m_bold = containsStyle(L"bold");
		style.m_underline = containsStyle(L"underline");
	}
}

ThemeSyntaxPalette CColorThemeRegistry::ProjectSyntaxPalette(
	const std::vector<ThemeTokenColorRule>& tokenColors,
	const std::map<std::wstring, ThemeColor, std::less<>>& semanticTokenColors,
	bool semanticHighlighting) noexcept
{
	ThemeSyntaxPalette palette;
	for (const auto& rule : tokenColors) {
		// TextMate's full selector precedence needs a grammar scope tree. In the
		// native renderer the safe approximation is the published rule order:
		// later matching rules replace earlier projected properties.
		for (std::size_t index = 0; index < palette.m_styles.size(); ++index) {
			const auto kind = static_cast<ThemeSyntaxTokenKind>(index);
			if (RuleMatches(rule, kind)) palette.Overlay(kind, rule);
		}
	}
	if (semanticHighlighting) {
		for (const auto& [key, color] : semanticTokenColors) {
			if (const auto kind = SemanticKind(key)) palette.SetSemanticForeground(*kind, color);
		}
	}
	return palette;
}

ColorThemeSnapshot::ColorThemeSnapshot(std::wstring_view id, std::wstring_view label,
	ColorThemeKind kind, ColorMap&& entries, std::vector<ThemeTokenColorRule>&& tokens,
	ColorMap&& semanticColors, bool enableSemantic)
	: info(id, label, kind)
	, colors(std::move(entries))
	, semanticTokenColors(std::move(semanticColors))
	, semanticHighlighting(enableSemantic)
	, palette(CColorThemeRegistry::ProjectPalette(kind, colors))
	, syntaxPalette(CColorThemeRegistry::ProjectSyntaxPalette(tokens, semanticTokenColors, enableSemantic))
	, m_tokenColors(std::move(tokens))
{
}

std::wstring_view ColorThemeLoadResult::Diagnostic() const & noexcept
{
	if (Succeeded()) return {};
	if (!m_diagnostic.empty()) return m_diagnostic;
	// A failed allocation must not require allocating another error string.
	return L"color theme loading failed unexpectedly";
}

bool CColorThemeRegistry::RegisterBuiltinThemes() noexcept
{
	m_registered = true;
	return true;
}

void CColorThemeRegistry::Clear() noexcept
{
	m_registered = false;
}

std::vector<ColorThemeInfo> CColorThemeRegistry::Themes() const
{
	std::vector<ColorThemeInfo> result;
	if (!m_registered) return result;
	result.reserve(kBuiltinThemes.size());
	// Construct the picker's immutable strings in place, in registration order.
	std::ranges::for_each(kBuiltinThemes, [&result](const BuiltinTheme& builtin) {
		result.emplace_back(builtin.id, builtin.label, builtin.kind);
	});
	return result;
}

ColorThemeLoadResult CColorThemeRegistry::Load(std::wstring_view idOrLabel) const noexcept
{
	auto selected = kBuiltinThemes.end();
	if (m_registered) {
		selected = std::ranges::find(kBuiltinThemes, idOrLabel, &BuiltinTheme::id);
		if (selected == kBuiltinThemes.end()) {
			selected = std::ranges::find_if(kBuiltinThemes, [idOrLabel](const BuiltinTheme& theme) {
				return EqualIgnoringCase(theme.label, idOrLabel);
			});
		}
	}

	try {
		ColorThemeLoadResult result;
		if (selected == kBuiltinThemes.end()) {
			result.m_diagnostic = L"color theme was not found: ";
			result.m_diagnostic.append(idOrLabel);
		} else {
			result.m_theme = LoadEmbeddedThemeDocument(*selected, result.m_diagnostic);
		}
		return result;
	}
	catch (const std::bad_alloc&) { return {}; }
	catch (const std::length_error&) { return {}; }
	catch (const std::invalid_argument&) { return {}; } // Invalid UTF-8 diagnostic.
}

ColorThemeLoadResult CColorThemeRegistry::LoadConfigured(
	std::wstring_view selected, ThemeMode saved) const noexcept
{
	const auto fallback = BuiltinThemeId(saved);
	if (!selected.empty() && selected != fallback) {
		auto requested = Load(selected);
		if (requested.Succeeded()) return requested;
	}
	return Load(fallback);
}

} // namespace theme
