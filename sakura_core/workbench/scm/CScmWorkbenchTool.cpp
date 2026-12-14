/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "workbench/scm/CScmWorkbenchTool.h"

#include "remote/development/RemoteDevelopment.h"
#include "remote/identity/RemoteIdentity.h"
#include "workbench/commands/ApiCommandArguments.h"
#include "workbench/scm/GitCommandRunner.h"
#include "workbench/scm/GitHistoryModel.h"
#include "workbench/scm/GitInitCloneCommands.h"
#include "workbench/scm/GitScmMenus.h"
#include "workbench/scm/GitScmPublisher.h"
#include "workbench/scm/GitStatusRefresh.h"
#include "workbench/scm/ScmViewStackLayout.h"
#include "workbench/GitTroubleshootingGuide.h"
#include "workbench/viewcontainer/ViewPaneChrome.h"

#include "theme/CThemeService.h"
#include "workbench/IconMetrics.h"
#include "workbench/ViewsWelcomeMetrics.h"
#include "workbench/icons/CCodiconFont.h"
#include "workbench/icons/CSetiFont.h"
#include "workbench/icons/CodiconGlyphTable.h"
#include "workbench/icons/CodiconsActivityIcons.h"
#include "workbench/icons/LabelRunPainter.h"
#include "workbench/icons/SetiFileIcon.h"
#include "workbench/icons/SetiIconPainter.h"
#include "workbench/icons/ThemeIconResolver.h"
#include "workbench/controls/CInputBoxGeometry.h"
#include "workbench/controls/COverlayScrollbar.h"
#include "workbench/controls/ListBoxOverlayScrolling.h"
#include "workbench/rendering/CGdiBackBuffer.h"
#include "workbench/rendering/LatestOnlyMailbox.h"
#include "workbench/WorkerRetirementService.h"

#include <CommCtrl.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <wrl/client.h>
#include <algorithm>
#include <ranges>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace workbench::scm {
namespace {

constexpr wchar_t kWindowClass[] = L"SakuraNativeScmTool";
constexpr UINT kResultMessage = WM_APP + 0x5a1;
constexpr UINT_PTR kRefreshTimer = 0x5a2;
	constexpr UINT kRefreshMilliseconds = 5000;

//! Current VS Code stacks independent Repositories, Changes, and Graph Views
//! inside the Source Control ViewContainer.  This native host draws matching
//! section headers inside its single SCM HWND.
constexpr int kScmViewHeaderHeightDip = viewcontainer::kViewPaneHeaderDip;
//! One repository row, matching upstream's `ListDelegate.getHeight` for the
//! `repository` template.
constexpr int kRepositoryRowHeightDip = viewcontainer::kViewPaneRowDip;
//! The row's own left/right inset, shared with all View headers so their labels
//! and their content line up.
constexpr int kRowInsetDip = viewcontainer::kViewPaneRowInsetDip;
//! `.scm-provider > .icon`, which is `$(repo)` for a provider with no `iconPath`.
constexpr int kRepositoryIconDip = viewcontainer::kViewPaneIconDip;
constexpr int kRepositoryIconGapDip = 6;
constexpr int kRepositoryActionInsetDip = 3;
//! Padding inside one toolbar button, on each side of its rendered label.
constexpr int kActionInsetDip = 6;
//! `scm.inputMinLineCount` and `scm.inputMaxLineCount` at upstream's registered
//! defaults and upstream's registered bounds. The effective values arrive from
//! the configuration service through `SetInputLineCountRange`; these are what a
//! window with no runtime to read settings from falls back to.
constexpr int kScmInputMinLineCountDefault = 1;
constexpr int kScmInputMaxLineCountDefault = 10;
constexpr int kScmInputLineCountLowerBound = 1;
constexpr int kScmInputLineCountUpperBound = 50;
//! Upstream's `InputRenderer.getHeight` is the widget's content height plus ten
//! pixels, which is this margin above the box and the same margin below it.
constexpr int kInputOuterMarginDip = 5;

//! The gap between the Commit button's label and the dropdown half, and the
//! dropdown half's own width. Upstream's `.monaco-button-dropdown` is a 1px
//! separator plus a `$(chevron-down)` box; this is that box at 100%.
constexpr int kActionButtonDropdownDip = 22;
//! The commit box's child-control id. The list predates it and keeps 1.
constexpr int kInputControlId = 2;
constexpr int kWelcomeDetailsControlId = 3;
//! The empty-state welcome content is upstream's `viewsWelcome`, the same
//! contribution the Explorer renders, so its inset, its 300-DIP action column
//! and its button box all come from workbench/ViewsWelcomeMetrics.h. Measuring
//! the button height from the running font here is what let these two Views
//! disagree about how tall the same upstream button is.
//! The deliberately non-interactive Graph body reserved under its View header.
//! It is large enough to communicate the unsupported boundary without stealing
//! the change-list's normal scrolling area.
constexpr int kGraphPlaceholderHeightDip = 48;
//! The Graph body's own starting height, and the smallest either section may be
//! squeezed to by a sash drag.  Upstream's pane sashes have the same two facts.
constexpr int kGraphDefaultBodyHeightDip = 180;
constexpr int kGraphMinimumBodyHeightDip = 44;
constexpr int kChangesMinimumBodyHeightDip = 66;
//! `.monaco-sash` is 4px, centred on the boundary it drags.
constexpr int kSashHeightDip = viewcontainer::kViewPaneSashDip;
//! One history row, upstream's `HistoryItemRenderer` height.
constexpr int kGraphRowHeightDip = viewcontainer::kViewPaneRowDip;
//! Horizontal distance between two swimlanes, and the commit circle's radius.
constexpr int kGraphLaneWidthDip = 11;
constexpr int kGraphCircleRadiusDip = 4;
//! Upstream's `CIRCLE_STROKE_WIDTH`, which is also the radius of the hole it
//! punches in the HEAD node.
constexpr int kGraphCircleStrokeWidthDip = 2;
constexpr int kGraphControlId = 4;
//!
//! @brief The five swimlane colours, in `BuildScmHistoryGraph`'s own index order.
//!
//! These are the registered defaults of upstream's `scmGraph.foreground1`..`5`.
//! They are literals here because the theme palette publishes no graph tokens
//! yet; when it does, they must come from it rather than being re-tuned here.
//!
constexpr std::array<theme::ThemeColor, kScmGraphColorCount> kGraphLaneColors = {
	theme::ThemeColor{ 0xFF, 0xB0, 0x00 }, { 0xDC, 0x26, 0x7F }, { 0x99, 0x4F, 0x00 },
	{ 0x40, 0xB0, 0xA6 }, { 0xB6, 0x6D, 0xFF },
};

double RelativeLuminance(theme::ThemeColor color)
{
	static const auto channelLuminance = [] {
		std::array<double, 256> values{};
		for (std::size_t index = 0; index < values.size(); ++index) {
			const double channel = static_cast<double>(index) / 255.0;
			values[index] = channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
		}
		return values;
	}();
	return 0.2126 * channelLuminance[color.red] + 0.7152 * channelLuminance[color.green]
		+ 0.0722 * channelLuminance[color.blue];
}

//! Keep the theme hue wherever it already has sufficient contrast. When the
//! painted surface obscures a lane or status, blend the minimum number of
//! 1/8 steps toward the more legible end of the luminance scale.
theme::ThemeColor ReadableScmColor(theme::ThemeColor ink, theme::ThemeColor surface, double minimumRatio)
{
	const double surfaceLuminance = RelativeLuminance(surface) + 0.05;
	const bool preferBlack = surfaceLuminance * surfaceLuminance >= 0.05 * 1.05;
	const theme::ThemeColor target = preferBlack ? theme::ThemeColor{} : theme::ThemeColor{ 255, 255, 255 };
	for (int alpha = 255; alpha > 0; alpha -= 32) {
		ink.alpha = static_cast<std::uint8_t>(alpha);
		const auto candidate = theme::CompositeThemeColor(ink, target);
		const double luminance = RelativeLuminance(candidate) + 0.05;
		if (std::max(luminance, surfaceLuminance) >= minimumRatio * std::min(luminance, surfaceLuminance)) {
			return candidate;
		}
	}
	return target;
}

COLORREF ScmDescriptionColor(const theme::ThemePalette& palette, theme::ThemeColor surface, bool selected)
{
	auto ink = selected ? palette.listActiveSelectionForeground : palette.descriptionText;
	if (selected || ink == palette.primaryText) {
		ink.alpha = 0xB3;
		ink = theme::CompositeThemeColor(ink, surface);
	}
	return ReadableScmColor(ink, surface, 4.5).ToColorRef();
}

void PaintScmBadge(HDC dc, const RECT& bounds, COLORREF color)
{
	const auto brush = ::CreateSolidBrush(color);
	if (!brush) return;
	const auto oldBrush = ::SelectObject(dc, brush);
	const auto oldPen = ::SelectObject(dc, ::GetStockObject(NULL_PEN));
	const LONG diameter = bounds.bottom - bounds.top;
	::RoundRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom, diameter, diameter);
	::SelectObject(dc, oldPen);
	::SelectObject(dc, oldBrush);
	::DeleteObject(brush);
}

//! The graph's circles and badges use the same Direct2D target for antialiased
//! edges while GDI still owns the text and graph paths.
class GraphShapePainter final {
public:
	[[nodiscard]] bool PaintNode(HDC dc, const RECT& clip, LONG circleX, LONG middle,
		int outerRadius, int strokeWidth, int innerRadius, int innerMergeRadius,
		int headInnerStrokeWidth, bool isHead, bool isMerge, COLORREF circleColor,
		COLORREF background) noexcept
	{
		if (dc == nullptr || clip.right <= clip.left || clip.bottom <= clip.top) return false;
		if (!EnsureTarget()) return false;
		const int saved = ::SaveDC(dc);
		if (saved == 0) return false;
		bool drawn = false;
		// The lane paths were issued through GDI immediately before this call.
		// Flush them before Direct2D composites the antialiased node over them.
		::GdiFlush();
		if (SUCCEEDED(m_target->BindDC(dc, &clip))) {
			m_target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
			Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> fill;
			Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> stroke;
			if (SUCCEEDED(m_target->CreateSolidColorBrush(ToColor(circleColor), &fill))
				&& SUCCEEDED(m_target->CreateSolidColorBrush(ToColor(background), &stroke))) {
				m_target->BeginDraw();
				// BindDC makes the sub-rectangle's top-left the render target's local
				// origin. Keep the target row-sized so EndDraw cannot copy an internal
				// bitmap over neighbouring rows.
				const auto center = D2D1::Point2F(
					static_cast<float>(circleX - clip.left),
					static_cast<float>(middle - clip.top));
				const auto drawEllipse = [&](int radius, ID2D1Brush* brush) {
					const auto ellipse = D2D1::Ellipse(center, static_cast<float>(radius), static_cast<float>(radius));
					m_target->FillEllipse(ellipse, brush);
					m_target->DrawEllipse(ellipse, stroke.Get(), static_cast<float>(strokeWidth));
				};
				if (isHead) {
					drawEllipse(outerRadius, fill.Get());
					// The HEAD node is an outlined ring. Its inner SVG circle has a
					// background fill and a stroke as wide as the normal node radius.
					const auto inner = D2D1::Ellipse(center, static_cast<float>(innerRadius),
						static_cast<float>(innerRadius));
					m_target->FillEllipse(inner, stroke.Get());
					m_target->DrawEllipse(inner, stroke.Get(), static_cast<float>(headInnerStrokeWidth));
				} else if (isMerge) {
					drawEllipse(outerRadius, fill.Get());
					// VS Code's multi-parent node has a second coloured circle inside
					// the background outline of the outer circle.
					const auto inner = D2D1::Ellipse(center, static_cast<float>(innerMergeRadius),
						static_cast<float>(innerMergeRadius));
					m_target->FillEllipse(inner, fill.Get());
					m_target->DrawEllipse(inner, stroke.Get(), static_cast<float>(strokeWidth));
				} else {
					drawEllipse(outerRadius, fill.Get());
				}
				const HRESULT result = m_target->EndDraw();
				if (result == D2DERR_RECREATE_TARGET) m_target.Reset();
				drawn = SUCCEEDED(result);
			}
		}
		::RestoreDC(dc, saved);
		return drawn;
	}
	[[nodiscard]] bool PaintBadge(HDC dc, const RECT& clip, COLORREF color) noexcept
	{
		if (dc == nullptr || ::IsRectEmpty(&clip) || !EnsureTarget()) return false;
		const int saved = ::SaveDC(dc);
		if (saved == 0) return false;
		::GdiFlush();
		HRESULT result = m_target->BindDC(dc, &clip);
		Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> fill;
		if (SUCCEEDED(result)) result = m_target->CreateSolidColorBrush(ToColor(color), &fill);
		if (SUCCEEDED(result)) {
			const auto width = static_cast<float>(clip.right - clip.left);
			const auto height = static_cast<float>(clip.bottom - clip.top);
			const float radius = std::min(width, height) / 2.0F;
			const auto badge = D2D1::RoundedRect(D2D1::RectF(0.0F, 0.0F, width, height), radius, radius);
			m_target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
			m_target->BeginDraw();
			m_target->FillRoundedRectangle(badge, fill.Get());
			result = m_target->EndDraw();
		}
		if (result == D2DERR_RECREATE_TARGET) m_target.Reset();
		::RestoreDC(dc, saved);
		return SUCCEEDED(result);
	}

private:
	static D2D1_COLOR_F ToColor(COLORREF color) noexcept
	{
		return D2D1::ColorF(
			static_cast<float>(GetRValue(color)) / 255.0F,
			static_cast<float>(GetGValue(color)) / 255.0F,
			static_cast<float>(GetBValue(color)) / 255.0F, 1.0F);
	}

	[[nodiscard]] bool EnsureTarget() noexcept
	{
		if (!m_factory) {
			if (FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
				m_factory.GetAddressOf()))) return false;
		}
		if (m_target) return true;
		const auto properties = D2D1::RenderTargetProperties(
			D2D1_RENDER_TARGET_TYPE_DEFAULT,
			D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
			96.0F, 96.0F);
		return SUCCEEDED(m_factory->CreateDCRenderTarget(&properties, m_target.GetAddressOf()));
	}

	Microsoft::WRL::ComPtr<ID2D1Factory> m_factory;
	Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> m_target;
};

//!
//! @brief `scm.providerCountBadge`'s documented default, `hidden`.
//!
//! Upstream toggles `hide-provider-counts` / `auto-provider-counts` on the tree
//! container from that setting, and `scm.css` reads them:
//! `.scm-view.hide-provider-counts .scm-provider > .count` and
//! `.scm-view.auto-provider-counts .scm-provider > .count[data-count="0"]` are
//! both `display: none`. With the default, a real VS Code shows **no** count on
//! this row at any value, so neither does this band. The count itself is still
//! computed exactly as upstream computes it, so reading the setting is all that
//! `auto` and `visible` would need.
//!
enum class EProviderCountBadgePolicy { Hidden, Auto, Visible };
constexpr EProviderCountBadgePolicy kProviderCountBadgePolicy = EProviderCountBadgePolicy::Hidden;

//! Upstream's two CSS rules, evaluated against a resolved count.
[[nodiscard]] constexpr bool ShowsProviderCountBadge(std::int64_t count) noexcept
{
	switch (kProviderCountBadgePolicy) {
	case EProviderCountBadgePolicy::Hidden: return false;
	case EProviderCountBadgePolicy::Auto: return count != 0;
	case EProviderCountBadgePolicy::Visible: return true;
	}
	return false;
}

//! この band は自前のフォントキャッシュを持たない。ステータスバーと違って
//! `renderLabelWithIcons` を描くのは行の再構築時だけなので、都度生成で足りる。
const icons::SLabelRunFontProvider& GlyphFonts()
{
	static const icons::SLabelRunFontProvider provider = icons::OwnedGlyphFontProvider();
	return provider;
}

//! The Codicon the built-in Git extension gives a history-item ref: a branch
//! and the HEAD it points at are `$(git-branch)`, a remote-tracking branch is
//! `$(cloud)`, and a tag is `$(tag)`.
[[nodiscard]] std::wstring GraphRefIcon(EGitHistoryRefKind kind)
{
	switch (kind) {
	case EGitHistoryRefKind::RemoteBranch: return L"$(cloud)";
	case EGitHistoryRefKind::Tag: return L"$(tag)";
	case EGitHistoryRefKind::Head:
	case EGitHistoryRefKind::LocalBranch:
	default: return L"$(git-branch)";
	}
}

std::vector<icons::SLabelRun> ParseRuns(std::wstring_view label)
{
	// No contributed-icon registry here: the built-in Git provider's own titles
	// only ever name codicons, and passing a registry this tool does not own
	// would let another extension's `$(name)` change what Git renders.
	return icons::ParseLabelWithIcons(label, icons::CCodiconFont::Instance().FaceName());
}

//! `$(discard)` -> `discard`. A contribution declares its icon in the `$(name)`
//! form, while `DrawScmIcon` names the codicon directly.
std::wstring StripCodiconWrapper(std::wstring_view icon)
{
	if (icon.starts_with(L"$(") && icon.ends_with(L")")) {
		return std::wstring(icon.substr(2, icon.size() - 3));
	}
	return std::wstring(icon);
}

void DrawScmIcon(HDC dc, std::wstring_view name, const RECT& rect, COLORREF color)
{
	if (dc == nullptr || rect.right <= rect.left || rect.bottom <= rect.top) return;
	const auto icon = icons::ResolveThemeIcon(name, icons::CCodiconFont::Instance().FaceName());
	if (icon.font && !icon.fontIcon.glyph.empty()) {
		const HFONT glyphFont = icons::CreateLabelRunGlyphFont(icon.fontIcon.faceName,
			std::max(1, static_cast<int>(rect.bottom - rect.top)));
		if (glyphFont != nullptr) {
			const HGDIOBJ previous = ::SelectObject(dc, glyphFont);
			const int previousBackgroundMode = ::SetBkMode(dc, TRANSPARENT);
			const COLORREF previousTextColor = ::SetTextColor(dc, color);
			RECT glyph = rect;
			::DrawTextW(dc, icon.fontIcon.glyph.c_str(), static_cast<int>(icon.fontIcon.glyph.size()),
				&glyph, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP | DT_NOPREFIX);
			::SetTextColor(dc, previousTextColor);
			::SetBkMode(dc, previousBackgroundMode);
			::SelectObject(dc, previous);
			::DeleteObject(glyphFont);
		}
	} else {
		icons::codicons::Draw(dc, icons::IconRect{ rect.left, rect.top, rect.right, rect.bottom }, icon.builtin, color);
	}
}

/*!
	@brief Draws a resource row's file icon the way the Explorer draws one

	A Source Control resource row carries the same file icon as the same file in
	the Explorer, because upstream resolves both through the active file icon
	theme rather than per view. The bundled `vs-seti` theme is what VS Code
	selects by default; when seti.ttf failed to register, its code points mean
	nothing in another face, so the row falls back to the plain `file` codicon.
*/
void DrawScmFileIcon(HDC dc, std::wstring_view path, const RECT& rect, COLORREF fallbackColor)
{
	const std::size_t separator = path.find_last_of(L"\\/");
	const std::wstring_view fileName =
		separator == std::wstring_view::npos ? path : path.substr(separator + 1);
	if (icons::CSetiFont::Instance().IsAvailable()) {
		const auto icon = icons::seti::ResolveSetiFileIcon(fileName, false,
			theme::CThemeService::IsActiveColorThemeLightKind()
				? icons::seti::EIconVariant::Light
				: icons::seti::EIconVariant::Dark);
		if (!icon) return;
		icons::seti::DrawSetiIcon(dc, rect, icon->character,
			icon->color == icons::seti::kInheritColor
				? fallbackColor
				: icons::seti::ColorRefFromThemeRgb(icon->color));
		return;
	}
	DrawScmIcon(dc, L"file", rect, fallbackColor);
}

//! Which element of the repository row a region belongs to.
enum class EBandSegment : std::uint8_t {
	//! `.icon` plus `IconLabel`, which upstream renders with `supportIcons: false`.
	Name,
	//! One `StatusBarAction` of the row's toolbar.
	Action,
	//! The toolbar's `...`, which opens `scm/title`'s secondary actions.
	Overflow,
};

//! One hoverable region of the repository row.
struct BandSegment final {
	EBandSegment kind{ EBandSegment::Name };
	RECT rect{};
	int horizontalPadding{};
	//! Rendered label runs. Only an action has them: the name is not parsed for
	//! `$(name)`, exactly as upstream's `supportIcons: false` label is not.
	std::vector<icons::SLabelRun> runs;
	//! Empty for the name segment, which carries a title but runs nothing.
	std::string command;
	std::string argumentsJson;
	std::wstring tooltip;
};

//! One action in the Source Control empty-state welcome content. Git commands
//! retain their owner-drawn hit regions; the guide action is backed by a real
//! keyboard-focusable BUTTON at the same rectangle.
struct WelcomeSegment final {
	RECT rect{};
	std::wstring label;
	std::string command;
	std::string argumentsJson;
	EGitScmWelcomeActionKind kind{ EGitScmWelcomeActionKind::Command };
};

//! What the repository row renders, copied out of the published provider so the
//! row, like the list, can only ever show state the service already holds.
struct BandModel final {
	bool visible{};
	//! `RepositoryRenderer`'s label, which is `provider.name`.
	std::wstring name;
	//! `${provider.label}: ${getUriLabel(provider.rootUri)}`, the row's title.
	std::wstring title;
	//! The count badge's text. Empty when the badge is hidden.
	std::wstring count;
	//! `provider.statusBarCommands`, which upstream turns into the row's toolbar.
	std::vector<ScmCommand> commands;

	//! Keep short connection states with the name and wrap longer feedback
	//! below it. The full title includes either kind of notice.
	void DescribeRemote(const std::wstring& notice, bool wrap)
	{
		if (wrap) m_detail = notice;
		else name = notice + L" - " + name;
		title += L" (" + notice + L")";
	}

	[[nodiscard]] const std::wstring& Detail() const noexcept { return m_detail; }
	[[nodiscard]] bool operator==(const BandModel&) const = default;
private:
	std::wstring m_detail;
};

//! What the commit box renders, copied out of the published provider exactly as
//! the repository row is, so the box can never show state the service does not
//! hold. `accept` is upstream's `SourceControl.acceptInputCommand`, which the
//! Git extension sets to `git.commit`.
struct InputModel final {
	bool visible{};
	bool enabled{ true };
	std::wstring placeholder;
	std::wstring value;
	std::optional<ScmCommand> accept;

	[[nodiscard]] bool operator==(const InputModel&) const = default;
};

using LinuxAction = remote::RemoteGitAction;

struct RemoteCommand {
	std::string_view id;
	LinuxAction action{};
	bool reverse{};
};

constexpr RemoteCommand kLinuxGitCommands[] = {
	{ "sakura.remote.enableGit", LinuxAction::Authorize },
	{ "git.stage", LinuxAction::Stage },
	{ "git.unstage", LinuxAction::Unstage },
	{ "git.diff.stageHunk", LinuxAction::ApplyPatch },
	{ "git.unstageChange", LinuxAction::ApplyPatch, true },
	{ "git.commitStaged", LinuxAction::Commit },
	{ "sakura.remote.gitHistory", LinuxAction::History },
	{ "git.fetch", LinuxAction::Fetch },
	{ "git.pull", LinuxAction::Pull },
	{ "git.pullRebase", LinuxAction::PullRebase },
	{ "git.sync", LinuxAction::Sync },
	{ "git.syncRebase", LinuxAction::SyncRebase },
	{ "git.push", LinuxAction::Push },
	{ "sakura.remote.gitBranches", LinuxAction::Branches },
	{ "git.checkout", LinuxAction::Checkout },
	{ "git.branch", LinuxAction::CreateBranch },
	{ "sakura.remote.gitStashes", LinuxAction::StashList },
	{ "git.stash", LinuxAction::StashPush },
	{ "git.stashApply", LinuxAction::StashApply },
	{ "git.stashPop", LinuxAction::StashPop },
	{ "sakura.remote.gitSubmodules", LinuxAction::Submodules },
	{ "sakura.remote.gitWorktrees", LinuxAction::Worktrees },
};

bool NeedsResource(LinuxAction action)
{
	return action == LinuxAction::Stage || action == LinuxAction::Unstage || action == LinuxAction::ApplyPatch;
}

//! A fresh object per connection identity, even if a new service starts at
//! the same numeric epoch. Nested dialogs and late callbacks hold this fence.
struct RemoteGitView {
	remote::RemoteSessionSnapshot connection;
	RemoteGitViewActions actions;
	std::shared_ptr<remote::RemoteGitRequest> pending;
	std::wstring message;
	std::wstring commit;
	bool retired{};
	bool nativeStatus{};
	bool needsRefresh{};
	bool submitted{};
	bool uncertain{};
};

bool Synchronizes(LinuxAction action)
{
	return action == LinuxAction::Sync || action == LinuxAction::SyncRebase;
}

bool Pulls(LinuxAction action)
{
	return action == LinuxAction::Pull || action == LinuxAction::PullRebase || Synchronizes(action);
}

bool ChangesWorkingTree(LinuxAction action)
{
	return Pulls(action) || action == LinuxAction::Checkout || action == LinuxAction::CreateBranch
		|| action == LinuxAction::StashPush || action == LinuxAction::StashApply || action == LinuxAction::StashPop;
}

bool DisplaysGitOutput(LinuxAction action)
{
	return action == LinuxAction::History || action == LinuxAction::Branches || action == LinuxAction::StashList
		|| action == LinuxAction::Submodules || action == LinuxAction::Worktrees;
}

// Git's hunk headings always start in column zero. A line in the hunk body
// starts with a context, add, remove or no-newline marker. Keep every byte of
// the selected header and body, including a missing final line terminator.
struct RemoteHunks {
	std::wstring_view patch;
	std::vector<std::size_t> starts;

	explicit RemoteHunks(std::wstring_view value) : patch(value)
	{
		if (!patch.starts_with(L"diff --git ") || patch.find(L"\ndiff --git ") != patch.npos) return;
		for (auto pos = patch.find(L"\n@@ "); pos != patch.npos; pos = patch.find(L"\n@@ ", pos + 1)) {
			starts.push_back(pos + 1);
		}
	}
	std::wstring_view Hunk(std::size_t i) const
	{
		const auto end = i + 1 < starts.size() ? starts[i + 1] : patch.size();
		return patch.substr(starts[i], end - starts[i]);
	}
	std::wstring Numbered() const
	{
		std::wstring text;
		for (std::size_t i = 0; i < starts.size(); ++i) {
			text += L"[" + std::to_wstring(i + 1) + L"] ";
			text += Hunk(i);
		}
		return text;
	}
};

std::optional<int> RemoteNumber(std::wstring_view value, int maximum)
{
	if (value.empty() || value.size() > 6) return std::nullopt;
	int index{};
	for (const auto ch : value) {
		if (ch < L'0' || ch > L'9') return std::nullopt;
		index = index * 10 + (ch - L'0');
		if (index > maximum) return std::nullopt;
	}
	return index;
}

struct WorkerResult {
	std::uint64_t generation{};
	//! Valid only when `execution` is `Succeeded`; failed status reads leave this
	//! default-constructed so the last published repository snapshot can remain.
	GitScmState state;
	//! Why the refresh ended. An empty change list means "clean" only when this
	//! says the command actually succeeded; otherwise it means "unknown".
	EGitExecutionStatus execution{ EGitExecutionStatus::InvalidRequest };
	//! git's own failure text, kept so a later surface can show a reason instead
	//! of an empty list. UTF-8, already bounded by the runner.
	std::string failureReason;
	//! The Graph's own page of history.  `historyRead` separates "this repository
	//! has no commits" from "the history could not be read", exactly as `execution`
	//! separates a clean worktree from an unknown one.
	std::vector<GitHistoryItem> history;
	bool historyRead{};
};
struct Gate {
	std::mutex mutex;
	HWND window{};
	bool alive{};
	//! Depth-one result mailbox. A slow UI never makes periodic refresh results
	//! accumulate: the worker replaces an unpublished result with the newest one.
	workbench::rendering::LatestOnlyMailbox<std::unique_ptr<WorkerResult>> results;
	//! Exactly one payload-free wakeup may be queued for `results`. The HWND owns
	//! the take; no pointer crosses the Win32 message boundary.
};
struct SharedState {
	std::mutex mutex;
	std::wstring root;
	bool remoteSelected{};
	//! Guarded by `mutex` together with `root`, so a worker cannot observe a new
	//! root paired with the previous generation (or the inverse).
	std::uint64_t generation{ 1 };
	//! Guarded by `mutex` so the worker snapshots it together with root and
	//! generation; a null `service` inside is the explicit "log nothing" state.
	GitOutputSink outputSink;
	std::shared_ptr<Gate> gate = std::make_shared<Gate>();
	HANDLE stop = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	HANDLE wake = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);

	~SharedState()
	{
		if (stop != nullptr) ::CloseHandle(stop);
		if (wake != nullptr) ::CloseHandle(wake);
	}
};

bool EnsureClass(HINSTANCE instance)
{
	WNDCLASSEXW wc{};
	wc.cbSize = sizeof(wc);
	wc.hInstance = instance;
	wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	wc.lpfnWndProc = CScmWorkbenchTool::WindowProc;
	wc.lpszClassName = kWindowClass;
	return ::RegisterClassExW(&wc) != 0 || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

//! The built-in Git provider's owner. VS Code's own extension id, because a
//! consumer looking for the Git provider must find this one and not a parallel
//! identity we invented. Generation 1: the tool publishes for the process's
//! lifetime and never re-registers under a new generation.
const ScmOwner& BuiltinGitOwner()
{
	static const ScmOwner owner{ std::string(kGitProviderId), 1 };
	return owner;
}

std::wstring ToWide(std::string_view utf8)
{
	if (utf8.empty()) return {};
	const int length = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
	if (length <= 0) return {};
	std::wstring wide(static_cast<std::size_t>(length), L'\0');
	::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), length);
	return wide;
}

//! The inverse, for the one value that travels back out of the view: the typed
//! commit message the publisher owns.
std::string ToUtf8(std::wstring_view text)
{
	if (text.empty()) return {};
	const int length = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
		nullptr, 0, nullptr, nullptr);
	if (length <= 0) return {};
	std::string utf8(static_cast<std::size_t>(length), '\0');
	::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
		utf8.data(), length, nullptr, nullptr);
	return utf8;
}

//! Show a resource the way upstream does: relative to the repository root, since
//! the root is the provider's own label and repeating it on every row would only
//! push the part that differs off the right edge.
std::wstring RelativeDisplayPath(std::wstring_view root, const std::wstring& absolute)
{
	if (root.empty() || absolute.size() <= root.size()) return absolute;
	auto prefix = std::wstring(root);
	if (prefix.back() != L'\\') prefix += L'\\';
	if (absolute.size() <= prefix.size()) return absolute;
	if (::CompareStringOrdinal(absolute.c_str(), static_cast<int>(prefix.size()),
		prefix.c_str(), static_cast<int>(prefix.size()), TRUE) != CSTR_EQUAL) {
		return absolute;
	}
	return absolute.substr(prefix.size());
}

void PostResult(const std::shared_ptr<SharedState>& shared, std::unique_ptr<WorkerResult> result)
{
	const auto gate = shared->gate;
	std::lock_guard lock(gate->mutex);
	if (!gate->alive || gate->window == nullptr) return;
	const auto publication = gate->results.Publish(std::move(result));
	if (!publication.wakeRequired) return;
	if (!::PostMessageW(gate->window, kResultMessage, 0, 0)) {
		gate->results.CancelWakeAndDiscard();
	}
}

void WorkerMain(std::shared_ptr<SharedState> shared)
{
	HANDLE waits[] = { shared->stop, shared->wake };
	for (;;) {
		const DWORD wait = ::WaitForMultipleObjects(2, waits, FALSE, kRefreshMilliseconds);
		if (wait == WAIT_OBJECT_0) return;
		if (wait != WAIT_OBJECT_0 + 1 && wait != WAIT_TIMEOUT) return;
		std::wstring root;
		std::uint64_t generation = 0;
		GitOutputSink outputSink;
		{
			std::lock_guard lock(shared->mutex);
			if (shared->remoteSelected) continue;
			root = shared->root;
			generation = shared->generation;
			outputSink = shared->outputSink;
		}
		if (root.empty()) {
			// No repository command can run without a root. On an explicit wake,
			// resolve the Git executable through the runner's own boundary without
			// launching it. The periodic timer does no PATH work in this state.
			if (wait != WAIT_OBJECT_0 + 1) continue;
			auto result = std::make_unique<WorkerResult>();
			result->generation = generation;
			result->execution = GitExecutableResolvable()
				? EGitExecutionStatus::InvalidRequest : EGitExecutionStatus::GitUnavailable;
			PostResult(shared, std::move(result));
			continue;
		}
		const auto refresh = RunGitStatusRefresh(root, shared->stop, outputSink, GitRunner(RunGit));
		if (refresh.cancelled) return;
		auto result = std::make_unique<WorkerResult>();
		result->generation = generation;
		result->execution = refresh.execution;
		result->failureReason = std::move(refresh.failureReason);
		result->state = std::move(refresh.state);
		result->historyRead = refresh.historyRead;
		result->history = std::move(refresh.history);
		PostResult(shared, std::move(result));
	}
}

//! One rendered line. A group header and a resource are the same row type so the
//! list keeps the published order; only a resource carries a command or a path.
struct ScmRow final {
	bool header{};
	//! Full display path remains the native list label. The painted file name
	//! and parent description are separate so truncation cannot hide the name.
	std::wstring label;
	std::wstring filename;
	std::wstring directory;
	std::wstring windowsPath;
	std::wstring remotePath;
	bool untracked{};
	//! Stable resource identity from SourceControlResourceState. A path is not
	//! sufficient here because another SCM provider can expose a non-file URI.
	std::wstring resourceUri;
	std::wstring tooltip;
	std::string groupKey;
	wchar_t statusLetter{};
	decorations::EFileDecorationColor statusColor{ decorations::EFileDecorationColor::None };
	std::size_t resourceCount{};
	bool faded{};
	bool strikeThrough{};
	std::optional<ScmCommand> command;
	//! Which built-in Git group this row belongs to, header rows included. Empty
	//! for a provider we did not publish, whose rows Git's menus must not claim.
	std::optional<EGitResourceGroup> group;
	//! What a resource-scoped command operates on. Empty on a header row, and on
	//! a resource row published by another provider.
	std::optional<GitStageResource> operand;
	[[nodiscard]] bool operator==(const ScmRow&) const = default;
};

//! One inline action drawn on a group header row: upstream's
//! `scm/resourceGroup/context` `inline` group, which it renders as an
//! always-visible action bar rather than as context-menu-only entries.
struct GroupRowAction final {
	RECT rect{};
	//! The bare codicon name, with `$(` and `)` already stripped.
	std::wstring icon;
	std::string command;
	std::wstring tooltip;
};

//! The one list selection that can survive a provider refresh. It names a row
//! by provider group and URI, rather than its transient list index.
struct ScmRowSelection final {
	bool header{};
	std::string groupKey;
	std::wstring resourceUri;
};

//! Upstream's own SCMTreeFilter condition, verbatim:
//! `resources.length > 0 || !hideWhenEmpty`. Reproducing the condition rather
//! than guessing is what makes an empty repository look the way stock VS Code
//! looks instead of showing headers upstream would have hidden.
bool IsVisibleGroup(const ScmResourceGroupState& group) noexcept
{
	return !group.resources.empty() || !group.hideWhenEmpty;
}

} // namespace

struct CScmWorkbenchTool::Impl {
	std::shared_ptr<SharedState> shared = std::make_shared<SharedState>();
	std::thread worker;
	std::optional<workbench::WorkerRetirementService::Reservation> workerRetirement;
	HWND window{};
	HWND list{};
	//! Persistent composition targets. Each owner-drawn surface publishes a
	//! completed image with one blit instead of exposing background/text phases.
	workbench::rendering::CGdiBackBuffer windowBuffer;
	workbench::rendering::CGdiBackBuffer listBuffer;
	workbench::rendering::CGdiBackBuffer graphBuffer;
	workbench::rendering::CGdiBackBuffer inputBuffer;
	//! Optional physical-Part bridge for the retained Changes list. The bridge
	//! owns only CPU staging and an asynchronous sink; it never owns the HWND.
	ScmNativeSurfacePayloadAdapter nativeSurface;
	//! The VS Code-style overlay scrollbar shared with the Explorer view. The
	//! list keeps its WS_VSCROLL scroll state; the overlay hides the platform bar
	//! and draws the themed one over the same rows.
	controls::COverlayScrollbar listScrollbar;
	//! The commit message box. Upstream renders the SCM input directly under the
	//! repository row and above the resource groups, and so does this.
	HWND input{};
	InputModel inputModel;
	//! Rendered lines the box is currently sized for, already clamped to
	//! `scm.inputMinLineCount` / `scm.inputMaxLineCount`.
	int inputLineCount{ kScmInputMinLineCountDefault };
	//! Effective `scm.inputMinLineCount` / `scm.inputMaxLineCount`.
	int inputMinLineCount{ kScmInputMinLineCountDefault };
	int inputMaxLineCount{ kScmInputMaxLineCountDefault };
	//! One rendered line's height at the current font and DPI.
	int inputLineHeight{};
	//! The authoritative EDIT formatting rectangle established by LayoutInput.
	//! Placeholder composition must not query EM_GETRECT during WM_PAINT: the
	//! native EDIT can publish its internal rectangle a frame after WM_SIZE.
	RECT inputFormattingRect{};
	//! Set while the tool itself writes the box, so the resulting `EN_CHANGE` is
	//! not mistaken for the user typing and published back as a new value.
	bool updatingInput{};
	unsigned int dpi{ 96 };
	std::wstring root;
	GitScmState state;
	//! The last refresh's terminal state, kept separate from `state` so an empty
	//! change list is never mistaken for a clean worktree after a failed refresh.
	EGitExecutionStatus execution{ EGitExecutionStatus::InvalidRequest };
	std::string failureReason;
	theme::ThemePalette palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	theme::CThemeFont font;
	FileActivationCallback activateFile;
	StatusBarCommandsCallback statusBarCommands;
	FileDecorationsCallback fileDecorations;
	//! The decorations of the last render, kept so a late consumer sees them too.
	std::vector<GitResourceDecoration> publishedDecorations;
	CommandCallback runCommand;
	remote::RemoteDevelopment* remoteSource{};
	std::shared_ptr<RemoteGitView> remoteView;
	std::function<void(remote::RemoteGitDiff)> openPatch;
	std::function<void(std::wstring)> openUntracked;
	remote::RemoteConnectionOptions remoteOptions;
	std::uint64_t remoteEpoch{};
	std::uint64_t sourceGeneration{};
	remote::RemoteDevelopment::Id statusRequest{};
	remote::RemoteDevelopment::Id diffRequest{};
	bool partialStatus{};
	std::wstring remoteIssue;
	std::wstring diffIssue;
	TextResolver text;
	PublicationTextResolver publicationText;
	//! Borrowed, never owned. Null until the runtime hands its service over, and
	//! the tool must keep working without one.
	SourceControlService* service{};
	//! Owns the built-in Git provider handle for as long as this tool lives.
	std::unique_ptr<GitScmPublisher> publisher;
	//! The Git Output channel's sink, mirrored into `shared` so the refresh
	//! worker logs through the same channel as the UI commands without taking
	//! the UI thread's pointer.
	GitOutputSink outputSink;
	//! Upstream's Git extension creates its Output channel at activation, before
	//! any command runs. This provider starts when the publisher handle exists,
	//! so channel creation lives beside it rather than inside the first
	//! invocation that happens to log.
	void EnsureGitChannel() const
	{
		if (!publisher || outputSink.service == nullptr) return;
		(void)EnsureGitOutputChannel(*outputSink.service, outputSink.owner, outputSink.createOperationId);
	}
	//! What the list actually renders. Derived from published provider state, so
	//! the view never reads `state` directly and cannot disagree with the service.
	std::vector<ScmRow> rows;
	std::unordered_set<std::string> collapsedGroups;
	int listHoverIndex{ -1 };
	//! Where the pointer last was inside the change list, in its client
	//! coordinates. A group row's inline action highlights from this rather than
	//! from a second hit-test pass during paint.
	POINT listPointer{};
	int listPointerDownIndex{ -1 };
	bool trackingListMouse{};
	//! Resources published by every provider, group headers included.
	std::size_t resourceCount{};
	//! Providers currently published. This is upstream's `gitOpenRepositoryCount`
	//! and is read from the published snapshot, never from `state.repository`,
	//! so the command gate and the rendered view can never disagree.
	std::size_t openRepositoryCount{};
	//! The repository row. Upstream renders it only when more than one repository
	//! is visible or `scm.alwaysShowRepositories` is set; see this directory's
	//! CLAUDE.md for why that setting is hard-coded on here.
	BandModel band;
	int bandDetailHeight{};
	//! `workbench.scm.history` has no provider snapshot yet.  Its typed status
	//! makes the visible Graph frame an explicit unsupported boundary, not a
	//! partial Git-history implementation.
	ScmGraphPresentation graphPresentation;
	//! The Graph's own owner-drawn list and overlay scrollbar. It is a separate
	//! control from the change list because the two are separate upstream Views
	//! with separate scroll positions.
	HWND graphList{};
	controls::COverlayScrollbar graphScrollbar;
	GraphShapePainter graphShapePainter;
	std::vector<GitHistoryItem> history;
	//! `toISCMHistoryItemViewModelArray`'s output, one entry per `history` entry.
	std::vector<ScmGraphRow> graphRows;
	//! The Graph body's height in DIP, so a sash drag survives a DPI change. The
	//! layout model clamps it against the Changes body's own minimum.
	int graphBodyDip{ kGraphDefaultBodyHeightDip };
	//! Upstream's collapsible panes. A collapsed section keeps its header.
	bool repositoriesCollapsed{};
	bool changesCollapsed{};
	bool graphCollapsed{};
	bool draggingSash{};
	//! Layout is performed as one transaction while the sash moves. Child
	//! windows must not synchronously repaint after each MoveWindow call, or the
	//! old and new stack geometry becomes visible as alternating blank frames.
	bool deferChildRepaint{};
	//! Set only when a visible list actually received WM_SETREDRAW(FALSE). A
	//! hidden window must never receive the matching TRUE: DefWindowProc would
	//! add WS_VISIBLE and resurrect a page its ViewContainer deliberately hid.
	bool listRedrawDeferred{};
	bool graphRedrawDeferred{};
	//! Where the drag started, and the height it started from, so the drag is
	//! absolute against its own origin rather than accumulating rounding error.
	int sashDragOriginY{};
	int sashDragOriginDip{};
	std::vector<BandSegment> bandSegments;
	std::vector<GitMenuItem> bandOverflowActions;
	RECT bandCountRect{};
	HWND tooltip{};
	//! Held for as long as the tooltip may read the pointer we hand it back.
	std::wstring tooltipText;
	//! Highest tool id added to `tooltip`, so a rebuild removes exactly its own.
	std::size_t tooltipToolCount{};
	//! `bandSegments` index plus one, or zero when the pointer is over none.
	std::size_t hoveredSegment{};
	//! Left edge of the Graph header's toolbar, or zero when it has none.
	LONG graphHeaderActionsLeft{};
	bool trackingMouse{};
	bool active{};
	bool closed{};
	//! Explicit workspace kind projected by the composition root. It is kept
	//! separately from the provider snapshot because a workspace can have zero
	//! folders or folders without repositories.
	EGitScmWelcomeWorkspaceState welcomeWorkspaceState{EGitScmWelcomeWorkspaceState::Empty};
	//! What the Source Control empty state currently shows. Recomputed from the
	//! explicit workspace kind and `openRepositoryCount` every
	//! `PublishAndRender()`, never read directly from `GitScmState` — the same
	//! "derive, don't duplicate" rule `band` and `inputModel` already follow.
	GitScmWelcomeModel welcomeModel;
	//! `ISCMProvider.actionButton`: the Commit split button upstream renders
	//! directly under the commit box. Nothing when the provider contributes none,
	//! which is upstream's own "no button" state rather than a disabled one.
	std::optional<GitActionButton> actionButton;
	RECT actionButtonPrimaryRect{};
	RECT actionButtonDropdownRect{};
	//! 0 none, 1 the primary half, 2 the dropdown half.
	int hoveredActionButtonPart{};
	std::vector<WelcomeSegment> welcomeSegments;
	RECT welcomeMessageRect{};
	//! `welcomeSegments` index plus one, or zero when the pointer is over none.
	std::size_t hoveredWelcomeSegment{};
	//! A native button gives the missing-Git guide action Tab/Enter/Space and an
	//! accessible label while preserving the existing ViewWelcome geometry.
	HWND welcomeDetailsButton{};
	bool welcomeDetailsHovered{};
	std::wstring welcomeDetailsText;

	void Start() {
		if (worker.joinable()) return;
		auto retirement = workbench::WorkerRetirementService::Instance().TryReserve();
		if (!retirement) return;
		worker = std::thread(WorkerMain, shared);
		workerRetirement.emplace(std::move(*retirement));
	}
	void NotifyWindow(HWND target, bool alive) {
		std::lock_guard lock(shared->gate->mutex);
		shared->gate->window = target;
		shared->gate->alive = alive;
		if (alive) shared->gate->results.Open();
		else shared->gate->results.Close();
	}
	std::unique_ptr<WorkerResult> TakeLatest() {
		std::lock_guard lock(shared->gate->mutex);
		auto value = shared->gate->results.Take();
		return value ? std::move(*value) : nullptr;
	}
	std::wstring RemoteText(std::string_view key, std::wstring_view fallback) const
	{
		if (publicationText) {
			auto resolved = publicationText(key, {});
			if (!resolved.empty()) return resolved;
		}
		return std::wstring(fallback);
	}
	std::wstring_view RemoteDetail() const noexcept
	{
		if (remoteView && remoteView->pending) return {};
		if (!remoteIssue.empty()) return remoteIssue;
		if (remoteView && remoteView->uncertain) return remoteView->message;
		if (!diffIssue.empty()) return diffIssue;
		if (remoteView) return remoteView->message;
		return {};
	}
	std::wstring RemoteNotice() const
	{
		if (remoteView && remoteView->pending) return RemoteText("GitRemoteBusy", L"Running Linux Git...");
		if (const auto detail = RemoteDetail(); !detail.empty()) return std::wstring(detail);
		if (!remoteEpoch) return RemoteText("GitRemoteConnecting", L"Remote folder unavailable");
		if (statusRequest) return RemoteText("GitRemoteLoading", L"Reading remote Git status...");
		if (partialStatus) return RemoteText("GitRemoteTruncated", L"Partial Git status");
		if (remoteView && remoteSource->GitAuthorized()) return RemoteText("GitRemoteNative", L"Linux Git");
		return RemoteText("GitRemoteReadOnly", L"Read-only");
	}
	std::wstring RemoteFailure(std::wstring_view code) const
	{
		if (code == L"outcome_unknown") return RemoteText("GitRemoteUnknown", L"Git outcome unknown. Check the repository before retrying.");
		if (code == L"git_autostash_conflict") return RemoteText("GitAutoStashConflict", L"Resolve the conflicts and inspect git stash list on Linux.");
		if (code == L"git_autostash_version") return RemoteText("GitAutoStashRequiresGit", L"Automatic stash requires Git 2.27 or later.");
		if (code == L"git_sync_push_failed") return RemoteText("GitRemoteSyncPushFailed", L"Pull completed but push failed. Check git status and the upstream on Linux.");
		if (code == L"git_rebase_conflict") return RemoteText("GitRemoteRebaseConflict", L"Check git status on Linux. Resolve or abort the rebase before retrying.");
		if (code == L"no_upstream") return RemoteText("GitRemoteTracking", L"Configure an upstream for the current Linux branch and refresh.");
		if (code == L"stale_version" || code == L"conflict") return RemoteText("GitRemoteConflict", L"Check the branch, upstream and changes on Linux before refreshing.");
		if (code == L"git_unavailable") return RemoteText("GitRemoteMissing", L"Git is unavailable on Linux.");
		if (code == L"git_authentication") return RemoteText("GitRemoteAuthentication", L"Check Git credentials on Linux. Interactive prompts are unavailable.");
		if (code == L"git_signing") return RemoteText("GitRemoteSigning", L"Check the signing key and agent on Linux.");
		if (code == L"git_hook") return RemoteText("GitRemoteHook", L"A Linux Git hook failed.");
		if (code == L"not_repository") return RemoteText("GitRemoteNoRepository", L"No Git repository in this Linux folder.");
		if (code == L"trust_required") return RemoteText("GitRemoteNeeded", L"Enable Linux Git to use repository actions.");
		if (code == L"unsupported") return RemoteText("GitRemoteUnsupported", L"This action is unavailable for remote repositories.");
		if (code == L"invalid_params") return RemoteText("GitRemoteInvalid", L"Check the input and try again.");
		if (code == L"busy") return RemoteText("GitRemoteBusy", L"Running Linux Git...");
		return RemoteText("GitRemoteFailed", L"Linux Git failed. Check the repository and Git configuration.");
	}
	bool RemoteBusy() const noexcept
	{
		return remoteSource && ((remoteView && remoteView->pending) || remoteSource->GitBusy());
	}
	bool HasStagedChanges() const noexcept
	{
		return std::any_of(state.changes.begin(), state.changes.end(), [](const GitChange& change) {
			return !change.conflicted && !change.untracked && change.indexStatus != L'.' && change.indexStatus != L' ';
		});
	}
	bool RemoteRepository() const noexcept
	{
		return remoteView && remoteEpoch && remoteSource && state.repository && openRepositoryCount && !closed;
	}
	std::wstring RemoteActionLabel(LinuxAction action, bool reverse = false) const
	{
		switch (action) {
		case LinuxAction::Authorize: return RemoteText("GitRemoteAuthorize", L"Enable Linux Git...");
		case LinuxAction::Stage: return ResolveViewTitle(EScmTextKey::GitStageChanges, L"Stage Changes");
		case LinuxAction::Unstage: return ResolveViewTitle(EScmTextKey::GitUnstageChanges, L"Unstage Changes");
		case LinuxAction::ApplyPatch: return reverse ? RemoteText("GitRemoteUnstageHunk", L"Unstage Hunk...")
			: RemoteText("GitRemoteStageHunk", L"Stage Hunk...");
		case LinuxAction::Commit: return RemoteText("GitRemoteStagedOnly", L"Commit staged changes only");
		case LinuxAction::History: return RemoteText("GitRemoteHistory", L"Show Commit History");
		case LinuxAction::Fetch: return ResolveViewTitle(EScmTextKey::GitFetchToolbar, L"Fetch");
		case LinuxAction::Pull: return ResolveViewTitle(EScmTextKey::GitPullToolbar, L"Pull");
		case LinuxAction::PullRebase: return RemoteText("GitRemotePullRebase", L"Pull (Rebase)");
		case LinuxAction::Sync: return RemoteText("GitRemoteSync", L"Sync Changes");
		case LinuxAction::SyncRebase: return RemoteText("GitRemoteSyncRebase", L"Sync Changes (Rebase)");
		case LinuxAction::Push: return ResolveViewTitle(EScmTextKey::GitPushToolbar, L"Push");
		case LinuxAction::Branches: return RemoteText("GitRemoteBranches", L"List Branches");
		case LinuxAction::Checkout: return ResolveViewTitle(EScmTextKey::GitCheckoutToolbar, L"Checkout...");
		case LinuxAction::CreateBranch: return RemoteText("GitRemoteCreateBranch", L"Create Branch...");
		case LinuxAction::StashList: return RemoteText("GitRemoteStashList", L"List Stashes");
		case LinuxAction::StashPush: return RemoteText("GitRemoteStash", L"Stash...");
		case LinuxAction::StashApply: return RemoteText("GitRemoteStashApply", L"Apply Stash...");
		case LinuxAction::StashPop: return RemoteText("GitRemoteStashPop", L"Pop Stash...");
		case LinuxAction::Submodules: return RemoteText("GitRemoteSubmodules", L"Show Submodule Status");
		case LinuxAction::Worktrees: return RemoteText("GitRemoteWorktrees", L"List Worktrees");
		}
		return {};
	}

	void RemoteMessage(std::wstring message)
	{
		if (remoteView) {
			diffIssue.clear();
			remoteView->pending.reset();
			remoteView->submitted = false;
			remoteView->message = std::move(message);
		}
		else diffIssue = std::move(message);
		PublishAndRender(false);
	}

	void FinishRemoteCommand(const std::shared_ptr<RemoteGitView>& view,
		const std::shared_ptr<remote::RemoteGitRequest>& request, remote::RemoteGitResult result)
	{
		if (view->retired || view->pending != request) return;
		const auto action = request->action;
		const bool output = DisplaysGitOutput(action);
		const auto& scope = view->connection.options;
		if (result.Succeeded() && (result.epoch != request->epoch || result.action != action ||
			result.scope.kind != scope.kind || result.scope.target != scope.target || result.scope.workspace != scope.workspace)) {
			result.errorCode = output || action == LinuxAction::Authorize ? L"stale_session" : L"outcome_unknown";
		}
		if (!result.Succeeded()) {
			// Even a nonzero Git exit can follow a partially applied operation.
			if (!output && action != LinuxAction::Authorize) view->needsRefresh = true;
			if (result.OutcomeUnknown()) view->uncertain = true;
			RemoteMessage(RemoteFailure(result.errorCode));
			// A pull can change files even when a restore or push fails.
			if (!view->retired && Pulls(action) && view->actions.changed) view->actions.changed();
			return;
		}
		if (output) {
			const auto title = RemoteActionLabel(action);
			if (result.text.empty()) result.text = RemoteText("GitRemoteEmpty", L"No entries.");
			if (view->actions.showText) view->actions.showText(title, result.text);
			if (!view->retired) RemoteMessage({});
			return;
		}
		if (action == LinuxAction::Commit && view->commit == request->text) view->commit.clear();
		view->nativeStatus = false;
		view->needsRefresh = true;
		RemoteMessage(action == LinuxAction::Authorize ? std::wstring{} :
			RemoteText("GitRemoteComplete", L"Git command completed."));
		if (view->retired) return;
		if (ChangesWorkingTree(action) && view->actions.changed) view->actions.changed();
		if (!view->retired) RequestRemoteStatus(true);
	}

	void SubmitRemoteCommand(const std::shared_ptr<RemoteGitView>& view,
		const std::shared_ptr<remote::RemoteGitRequest>& request, std::wstring detail = {})
	{
		if (view->retired || view->pending != request) return;
		const auto action = request->action;
		if (!DisplaysGitOutput(action)) {
			const auto title = RemoteActionLabel(action, request->reverse);
			const auto uri = remote::RemoteFileUri(view->connection.options, request->path);
			if (!uri) return RemoteMessage(RemoteFailure(L"invalid_params"));
			auto prompt = action == LinuxAction::Authorize
				? RemoteText("GitRemoteTrust", L"Allow Linux Git for this connection? Repository configuration, hooks and credential helpers can run.")
				: action == LinuxAction::Push
					? RemoteText("GitRemotePushWarning", L"Push commits to the configured remote? This sends data outside this workspace.")
					: RemoteText("GitRemoteConfirm", L"Run this Linux Git operation? It may change files and run configured hooks.");
			if (Synchronizes(action)) prompt = RemoteText("GitRemoteSyncWarning",
				L"Pull, then push outgoing commits to the upstream? This can change files, run hooks and send data outside this workspace.");
			prompt += L"\n\n" + uri->ToString();
			if (!state.branch.empty()) prompt += L"\n" + state.branch;
			if (const auto& pull = request->pull) {
				prompt += L" \u2194 " + pull->upstream;
				prompt += pull->autoStash ? L"\ngit.autoStash = true" : L"\ngit.autoStash = false";
				if (pull->autoStash) prompt += L"\n" + RemoteText("GitRemoteAutoStash",
					L"Temporarily stash tracked changes and reapply them after pulling.");
			}
			if (!detail.empty()) prompt += L"\n\n" + detail;
			const bool allowed = view->actions.confirm ? view->actions.confirm(title, prompt)
				: ::MessageBoxW(window, prompt.c_str(), title.c_str(), MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
			if (view->retired || view->pending != request) return;
			if (!allowed) return RemoteMessage({});
			if (ChangesWorkingTree(action)) {
				const bool canChange = view->actions.allowMutation && view->actions.allowMutation();
				if (view->retired || view->pending != request) return;
				if (!canChange) return RemoteMessage(RemoteText("GitRemoteBlocked", L"Close the remote editor and finish pending operations first."));
			}
			if (const auto& pull = request->pull) {
				const auto setting = view->actions.autoStash();
				if (view->retired || view->pending != request) return;
				if (state.branch != pull->branch || state.upstream != pull->upstream ||
					setting != pull->autoStash) {
					return RemoteMessage(RemoteText("GitRemotePullChanged", L"Refresh the Linux folder and check the branch and settings before pulling."));
				}
			}
			if (action == LinuxAction::Commit && view->commit != request->text) {
				return RemoteMessage(RemoteFailure(L"invalid_params"));
			}
		}
		auto complete = [this, weak = std::weak_ptr<RemoteGitView>(view), request](remote::RemoteGitResult result) {
			if (const auto current = weak.lock(); current && !current->retired) {
				FinishRemoteCommand(current, request, std::move(result));
			}
		};
		// The service rechecks the captured session evidence and epoch. Neither
		// launch nor any mutation is ever retried after uncertain publication.
		view->submitted = action != LinuxAction::Authorize && !DisplaysGitOutput(action);
		const auto id = action == LinuxAction::Authorize
			? remoteSource->GitAuthorize(view->connection, true, complete)
			: remoteSource->GitCommand(*request, complete);
		if (!id && !view->retired && view->pending == request) complete({});
	}

	void SelectRemoteHunk(const std::shared_ptr<RemoteGitView>& view,
		const std::shared_ptr<remote::RemoteGitRequest>& request, remote::RemoteGitDiff reply)
	{
		if (view->retired || view->pending != request) return;
		diffRequest = 0;
		if (!reply.Succeeded() || !reply.native || request->epoch != reply.epoch ||
			request->path != reply.path || request->reverse != reply.staged) return RemoteMessage(RemoteFailure(reply.errorCode));
		const RemoteHunks hunks(reply.patch);
		if (hunks.starts.empty()) return RemoteMessage(RemoteFailure(L"unsupported"));
		const auto title = RemoteActionLabel(request->action, request->reverse);
		view->actions.showText(title, RemoteText("GitRemoteHunkList", L"Select a numbered hunk from this diff.")
			+ L"\n\n" + hunks.Numbered());
		if (view->retired) return;
		const auto value = view->actions.prompt(title, RemoteText("GitRemoteHunk", L"Hunk number (starting at 1)"));
		if (view->retired) return;
		if (!value) return RemoteMessage({});
		const auto number = RemoteNumber(*value, static_cast<int>(hunks.starts.size()));
		if (!number || !*number) return RemoteMessage(RemoteFailure(L"invalid_params"));
		const auto selected = hunks.Hunk(static_cast<std::size_t>(*number - 1));
		request->text = reply.patch.substr(0, hunks.starts.front());
		request->text.append(selected);
		SubmitRemoteCommand(view, request, std::wstring(selected.substr(0, selected.find(L'\n'))));
	}

	// Join the current publication by group AND exact path. The same file
	// may have both a staged and an unstaged row, with different left URIs.
	GitDiffInput RemoteRowInput(const ScmRow& resource) const
	{
		if (resource.header || resource.remotePath.empty() || !resource.group ||
			resource.group == EGitResourceGroup::Merge) return {};
		for (const auto& entry : CollectGitDiffRows(state)) {
			if (entry.group == resource.group && entry.row.path == resource.remotePath)
				return ResolveGitDiffInput(entry.row, publicationText);
		}
		return {};
	}

	void OpenRemoteResource(const ScmRow* resource, std::string_view command)
	{
		if (!remoteSource->GitAuthorized()) return RemoteMessage(RemoteFailure(L"trust_required"));
		if (!remoteView || !remoteView->nativeStatus || remoteView->needsRefresh || !RemoteRepository())
			return RemoteMessage(RemoteText("GitRemoteNeedRefresh", L"Refresh Git status before running another command."));
		if (!resource && list) {
			const auto index = static_cast<std::size_t>(::SendMessageW(list, LB_GETCURSEL, 0, 0));
			if (index < rows.size()) resource = &rows[index];
		}
		const auto comparison = resource ? RemoteRowInput(*resource) : GitDiffInput{};
		const auto& options = remoteView->connection.options;
		const auto endpointUri = [&options](const GitDiffEndpoint& side) -> std::wstring {
			if (side.source == EGitDiffSource::Repository)
				return remote::RemoteGitRevisionUri(options, side.path, side.ref);
			const auto file = remote::RemoteFileUri(options, side.path);
			return file ? file->ToString() : std::wstring{};
		};
		if (command == "git.openChange" && comparison.original && comparison.modified) {
			commands::ApiDiffArguments args{ endpointUri(*comparison.original), endpointUri(*comparison.modified),
				comparison.title };
			if (runCommand && !args.originalUri.empty() && !args.modifiedUri.empty()
				&& runCommand("vscode.diff", commands::BuildApiDiffArguments(args))) return;
		}
		else {
			const auto& endpoint = command == "git.openHEADFile" ? comparison.original : comparison.modified;
			if (endpoint && endpoint->source == EGitDiffSource::Repository && runCommand) {
				auto uri = endpointUri(*endpoint);
				if (!uri.empty() && runCommand("vscode.open", commands::BuildApiOpenArguments({ std::move(uri) }))) return;
			}
			else if (command == "git.openChange" && endpoint && openUntracked) {
				auto open = openUntracked;
				open(endpoint->path);
				return;
			}
		}
		RemoteMessage(RemoteText("GitRemoteNoRevision", L"Unable to open this Git revision."));
	}

	void RunRemote(std::string_view command, const ScmRow* resource = nullptr)
	{
		if (!remoteSource || closed || !remoteEpoch || RemoteBusy()) return;
		if (command == "git.refresh") return RequestRemoteStatus();
		if (statusRequest || diffRequest) return;
		const auto view = remoteView;
		if (view && view->uncertain) return;
		if (command == "git.openHEADFile" || command == "git.openChange")
			return OpenRemoteResource(resource, command);
		if (command == "git.commit") command = "git.commitStaged";
		else if (command == "git.stageFile") command = "git.stage";
		else if (command == "git.unstageFile") command = "git.unstage";
		else if (command == "git.stageChange") command = "git.diff.stageHunk";
		const auto entry = std::ranges::find(kLinuxGitCommands, command, &RemoteCommand::id);
		if (!view || entry == std::end(kLinuxGitCommands)) return RemoteMessage(RemoteFailure(L"unsupported"));
		const auto action = entry->action;
		if (action != LinuxAction::Authorize) {
			if (!remoteSource->GitAuthorized()) return RemoteMessage(RemoteFailure(L"trust_required"));
			if (!view->nativeStatus || view->needsRefresh || !RemoteRepository()) {
				if (view->needsRefresh && !view->message.empty()) return;
				return RemoteMessage(partialStatus ? RemoteText("GitRemoteTruncated", L"Partial Git status")
					: RemoteText("GitRemoteNeedRefresh", L"Refresh Git status before running another command."));
			}
		}
		else if (remoteSource->GitAuthorized()) return;
		if ((DisplaysGitOutput(action) || action == LinuxAction::ApplyPatch) && !view->actions.showText) {
			return RemoteMessage(RemoteFailure(L"unsupported"));
		}
		std::optional<remote::RemoteGitPull> pull;
		if (Pulls(action)) {
			if (state.branch.empty() || state.upstream.empty()) return RemoteMessage(RemoteFailure(L"no_upstream"));
			const auto setting = view->actions.autoStash ? view->actions.autoStash() : std::nullopt;
			if (view->retired) return;
			if (!setting) return RemoteMessage(RemoteText("GitRemotePullChanged", L"Refresh the Linux folder and check the branch and settings before pulling."));
			pull.emplace(state.branch, state.upstream, *setting);
		}
		const auto request = std::make_shared<remote::RemoteGitRequest>(remote::RemoteGitRequest{
			.action = action, .epoch = remoteEpoch, .reverse = entry->reverse, .pull = std::move(pull),
		});
		if (NeedsResource(action)) {
			if (!resource && list) {
				const auto index = static_cast<std::size_t>(::SendMessageW(list, LB_GETCURSEL, 0, 0));
				if (index < rows.size()) resource = &rows[index];
			}
			const bool staged = action == LinuxAction::Unstage || request->reverse;
			if (!resource || resource->header || !resource->group || resource->remotePath.empty() ||
				(*resource->group == EGitResourceGroup::Index) != staged ||
				(action == LinuxAction::ApplyPatch && (resource->untracked || *resource->group == EGitResourceGroup::Merge))) {
				return RemoteMessage(RemoteText("GitRemoteSelect", L"Select a matching resource in Changes or Staged Changes."));
			}
			request->path = resource->remotePath;
		}
		if (action == LinuxAction::Commit) {
			if (!HasStagedChanges()) return RemoteMessage(RemoteText("GitRemoteNoStaged", L"Stage changes before committing."));
			if (view->commit.find_first_not_of(L" \t\r\n") == view->commit.npos) {
				if (input && ::IsWindowVisible(input)) ::SetFocus(input);
				return RemoteMessage(RemoteText("GitRemoteMessage", L"Enter a commit message for Linux Git."));
			}
			request->text = view->commit;
		}
		view->pending = request;
		PublishAndRender(false);
		if (view->retired) return;
		if (action == LinuxAction::ApplyPatch) {
			if (!view->actions.prompt) return RemoteMessage(RemoteFailure(L"unsupported"));
			const auto id = remoteSource->GitDiff(request->path, request->reverse,
				[this, weak = std::weak_ptr<RemoteGitView>(view), request](remote::RemoteGitDiff reply) {
					if (const auto current = weak.lock(); current && !current->retired) {
						SelectRemoteHunk(current, request, std::move(reply));
					}
				});
			if (!view->retired && view->pending == request) diffRequest = id;
			return;
		}
		std::wstring detail;
		if (action == LinuxAction::Checkout || action == LinuxAction::CreateBranch ||
			action == LinuxAction::StashPush || action == LinuxAction::StashApply || action == LinuxAction::StashPop) {
			if (!view->actions.prompt) return RemoteMessage(RemoteFailure(L"unsupported"));
			const bool index = action == LinuxAction::StashApply || action == LinuxAction::StashPop;
			const auto placeholder = index ? RemoteText("GitRemoteStashIndex", L"Stash index (0-9999)")
				: action == LinuxAction::StashPush ? RemoteText("GitRemoteStashMessage", L"Stash message (optional)")
					: RemoteText("GitRemoteBranchName", L"Branch name");
			const auto value = view->actions.prompt(RemoteActionLabel(action), placeholder);
			if (view->retired) return;
			if (!value) return RemoteMessage({});
			if (index) {
				const auto selected = RemoteNumber(*value, 9999);
				if (!selected) return RemoteMessage(RemoteFailure(L"invalid_params"));
				request->index = *selected;
				detail = L"stash@{" + std::to_wstring(*selected) + L"}";
			}
			else {
				request->text = *value;
				detail = *value;
			}
		}
		if (action == LinuxAction::Commit) detail = request->text.substr(0, 512);
		SubmitRemoteCommand(view, request, std::move(detail));
	}

	void ShowRemoteMenu(POINT screen, const ScmRow* row = nullptr, bool includeToolbar = false)
	{
		const auto view = remoteView;
		if (!view || RemoteBusy() || statusRequest || diffRequest) return;
		std::vector<GitMenuItem> items = includeToolbar ? bandOverflowActions : std::vector<GitMenuItem>{};
		const bool enabled = remoteSource->GitAuthorized();
		if (enabled && row && view->nativeStatus && !view->needsRefresh) {
			const auto comparison = RemoteRowInput(*row);
			if (comparison.original && comparison.modified) {
				items.push_back({ "git.openChange", ResolveViewTitle(EScmTextKey::GitOpenChanges, L"Open Changes") });
			}
			if (comparison.original && comparison.original->source == EGitDiffSource::Repository) {
				items.push_back({ "git.openHEADFile", RemoteText("GitRemoteOpenHead", L"Open File (HEAD)") });
			}
			if (comparison.modified && comparison.modified->source == EGitDiffSource::Repository) {
				items.push_back({ "vscode.open", comparison.modified->ref.empty()
					? RemoteText("GitRemoteOpenIndex", L"Open Staged File")
					: RemoteText("GitRemoteOpenHead", L"Open File (HEAD)") });
			}
		}
		for (const auto& command : kLinuxGitCommands) {
			if (command.action == LinuxAction::Authorize) {
				if (enabled) continue;
			}
			else {
				if (!enabled || NeedsResource(command.action) != (row != nullptr)) continue;
				if (row) {
					const bool staged = row->group == EGitResourceGroup::Index;
					if (staged != (command.action == LinuxAction::Unstage || command.reverse)) continue;
					if (command.action == LinuxAction::ApplyPatch && (row->untracked || row->group == EGitResourceGroup::Merge)) continue;
				}
			}
			items.push_back({ std::string(command.id), RemoteActionLabel(command.action, command.reverse) });
		}
		const auto before = state;
		const auto chosen = TrackMenu(items, screen);
		if (!chosen || view->retired || state != before || !remoteSource || remoteSource->GitAuthorized() != enabled
			|| RemoteBusy() || statusRequest || diffRequest || view->uncertain) return;
		if (chosen->commandId == "vscode.open" && row) return OpenRemoteResource(row, chosen->commandId);
		RunRemote(chosen->commandId, row);
	}
	void CancelRemote()
	{
		++sourceGeneration;
		if (auto old = std::move(remoteView)) old->retired = true;
		if (!remoteSource) return;
		if (statusRequest) remoteSource->Cancel(std::exchange(statusRequest, 0));
		if (diffRequest) remoteSource->Cancel(std::exchange(diffRequest, 0));
	}
	void RequestRemoteStatus(bool afterCommand = false)
	{
		if (!remoteSource || closed || !remoteEpoch || statusRequest || RemoteBusy()) return;
		const auto generation = sourceGeneration;
		const auto id = remoteSource->GitStatus([this, generation, afterCommand](remote::RemoteGitStatus result) {
			if (closed || generation != sourceGeneration) return;
			statusRequest = 0;
			WorkerPresentationScope presentation(*this);
			if (result.epoch != remoteEpoch || (result.Succeeded() && remoteView &&
				(result.native != remoteSource->GitAuthorized() ||
				 result.options.kind != remoteView->connection.options.kind ||
				 result.options.target != remoteView->connection.options.target ||
				 result.options.workspace != remoteView->connection.options.workspace))) {
				result.errorCode = L"stale_session";
			}
			const bool republish = result.Succeeded() && (result.state != state ||
				(publisher && !publisher->HasProvider()));
			if (result.Succeeded()) {
				if (remoteView) {
					remoteView->nativeStatus = result.native && !result.truncated;
					remoteView->needsRefresh = false;
					remoteView->uncertain = false;
					if (!afterCommand) remoteView->message.clear();
				}
				remoteIssue.clear();
				diffIssue.clear();
				remoteOptions = std::move(result.options);
				partialStatus = result.truncated;
				state = std::move(result.state);
			}
			else {
				if (remoteView) remoteView->nativeStatus = false;
				remoteIssue = remoteView ? RemoteFailure(result.errorCode) : !result.message.empty() ? std::move(result.message) :
					RemoteText("GitRemoteUnavailable", L"Remote Git unavailable");
				if (result.errorCode == L"not_repository" || result.errorCode == L"disconnected"
					|| result.errorCode == L"git_unavailable" || result.errorCode == L"stale_session") {
					state = {};
					partialStatus = false;
				}
			}
			PublishAndRender(republish);
			if (const auto view = remoteView; view && view->actions.contextChanged) view->actions.contextChanged();
		});
		if (closed || generation != sourceGeneration) return;
		statusRequest = id;
		if (statusRequest) RebuildWelcome();
	}
	void RequestRemoteDiff(const ScmRow& row)
	{
		if (!remoteSource || closed || !remoteEpoch || !row.group || row.remotePath.empty() || RemoteBusy()) return;
		if (row.untracked) {
			if (openUntracked) {
				auto open = openUntracked;
				open(row.remotePath);
			}
			else {
				diffIssue = RemoteText("GitRemoteUnavailable", L"Remote Git unavailable");
				PublishAndRender(false);
			}
			return;
		}
		if (diffRequest) return;
		// The passive snapshot grants only patch access. Once authorized, use
		// the exact repository endpoints instead of reconstructing files from a patch.
		if (remoteView && remoteSource->GitAuthorized() && row.group != EGitResourceGroup::Merge)
			return RunRemote("git.openChange", &row);
		const auto generation = sourceGeneration;
		diffRequest = remoteSource->GitDiff(row.remotePath, *row.group == EGitResourceGroup::Index,
			[this, generation](remote::RemoteGitDiff result) {
				if (closed || generation != sourceGeneration) return;
				diffRequest = 0;
				if (result.epoch != remoteEpoch) return;
				if (!result.Succeeded() || !openPatch) {
					diffIssue = remoteView ? RemoteFailure(result.errorCode) : !result.message.empty() ? std::move(result.message) :
						RemoteText("GitRemoteUnavailable", L"Remote Git unavailable");
				}
				else if (result.patch.empty()) diffIssue = RemoteText("GitRemoteNoChanges", L"No changes");
				else diffIssue.clear();
				PublishAndRender(false);
				if (diffIssue.empty() && openPatch && !closed && generation == sourceGeneration) {
					auto open = openPatch;
					open(std::move(result));
				}
			});
	}
	bool RunCommand(std::string_view command, std::string_view arguments)
	{
		if (remoteSource) {
			RunRemote(command);
			return true; // A remote action must never fall back to a Windows command.
		}
		return runCommand && runCommand(command, arguments);
	}
	//! Apply the current Git state to the service, then re-render from what the
	//! service holds. Publishing and rendering are one step so the list can never
	//! show a generation the service has already replaced.
	/*!
		@brief Hands the last published badges to the decorations consumer.

		The projection runs here rather than in the consumer so the URI-to-path
		conversion stays beside the URIs that were published, and so a resource whose
		URI has no native path is dropped once instead of by every consumer.
	*/
	void PublishFileDecorations() const {
		if (!fileDecorations) return;
		if (remoteSource) return fileDecorations({});
		fileDecorations(BuildGitFileDecorationEntries(publishedDecorations));
	}
	void PublishAndRender(bool republish = true) {
		const auto selected = CaptureListSelection();
		std::vector<ScmProviderState> providers;
		std::vector<GitResourceDecoration> decorations;
		std::vector<GitResourceOperand> operands;
		const auto& repositoryRoot = remoteSource ? remoteOptions.workspace : root;
		GitReadOnlyUriResolver readOnly;
		if (remoteSource) {
			readOnly = [this](std::wstring_view path) { return remote::RemoteFileUri(remoteOptions, path); };
		}
		if (publisher) {
			// A non-repository root must retract rather than publish an empty
			// provider: "no repository here" and "a repository with no changes"
			// are different facts and must not render the same.
			if (state.repository) {
				const auto published = republish
					? publisher->Publish(repositoryRoot, state, EUntrackedChangesPolicy::Mixed, publicationText, readOnly)
					: EScmOperationStatus::Replayed;
				if (remoteSource && published != EScmOperationStatus::Succeeded && published != EScmOperationStatus::Replayed) {
					remoteIssue = RemoteText("GitRemoteUnavailable", L"Remote Git unavailable");
					(void)publisher->Retract();
				}
				decorations = publisher->Decorations();
				operands = publisher->Operands();
			} else {
				(void)publisher->Retract();
			}
		}
		if (service) {
			auto snapshot = service->Snapshot();
			providers = std::move(snapshot.providers);
			if (remoteSource) {
				const auto expected = readOnly({});
				std::erase_if(providers, [&](const ScmProviderState& provider) {
					return !publisher || !publisher->HasProvider() || provider.owner != BuiltinGitOwner() ||
						provider.handle != kGitProviderId || !expected || !provider.rootUri ||
						provider.rootUri->ToString() != expected->ToString();
				});
			}
		} else if (state.repository) {
			// Without a service there is still exactly one way to shape a row.
			// Building the same publication locally keeps that single renderer
			// instead of growing a second, drifting one for this configuration.
			auto publication = BuildGitPublication(
				BuiltinGitOwner(), repositoryRoot, state, EUntrackedChangesPolicy::Mixed, publicationText, readOnly);
			// With no service there is no publisher to own the typed message across
			// refreshes, so the view carries it exactly as the publisher would.
			// Otherwise every five-second refresh would erase what the user typed.
			if (remoteSource && !publication.rejectedPaths.empty()) {
				remoteIssue = RemoteText("GitRemoteUnavailable", L"Remote Git unavailable");
			}
			else {
				if (!remoteSource) publication.provider.inputBox.value = ToUtf8(inputModel.value);
				providers.push_back(std::move(publication.provider));
				decorations = std::move(publication.decorations);
				operands = std::move(publication.operands);
			}
		}
		openRepositoryCount = providers.size();
		RebuildWelcome();
		const bool rowsChanged = RebuildRows(providers, decorations, operands);
		RebuildBand(providers);
		RebuildInput(providers);
		RebuildActionButton(providers);
		if (rowsChanged) Populate(selected);
		PublishStatusBarCommands(providers);
		if (remoteSource && window) {
			const auto notice = RemoteNotice();
			::SetWindowTextW(window, notice.c_str());
		}
		publishedDecorations = std::move(decorations);
		PublishFileDecorations();
	}
	//! Keep sibling HWNDs off the compositor while one worker result replaces the
	//! Changes and Graph projections. This is a UI-thread presentation boundary,
	//! not a worker lock: no thread waits for another thread and no Git work runs
	//! inside it.
	void BeginWorkerPresentation()
	{
		deferChildRepaint = true;
		listRedrawDeferred = false;
		graphRedrawDeferred = false;
	}
	void EndWorkerPresentation()
	{
		if (listRedrawDeferred && list != nullptr) ::SendMessageW(list, WM_SETREDRAW, TRUE, 0);
		if (graphRedrawDeferred && graphList != nullptr) ::SendMessageW(graphList, WM_SETREDRAW, TRUE, 0);
		listRedrawDeferred = false;
		graphRedrawDeferred = false;
		deferChildRepaint = false;
		if (window != nullptr) {
			::RedrawWindow(window, nullptr, nullptr,
				RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
		}
	}
	class WorkerPresentationScope final {
	public:
		explicit WorkerPresentationScope(Impl& owner) noexcept
			: m_owner(owner), m_ownsPresentation(!owner.deferChildRepaint)
		{
			if (m_ownsPresentation) m_owner.BeginWorkerPresentation();
		}
		~WorkerPresentationScope() noexcept
		{
			if (m_ownsPresentation) m_owner.EndWorkerPresentation();
		}
		WorkerPresentationScope(const WorkerPresentationScope&) = delete;
		WorkerPresentationScope& operator=(const WorkerPresentationScope&) = delete;
	private:
		Impl& m_owner;
		bool m_ownsPresentation{};
	};
	//! Apply one immutable worker result. Valid status snapshots become one visible
	//! SCM revision; a failed status only records diagnostics. Identical periodic
	//! results are discarded before touching the service, controls, decorations,
	//! status bar, or invalidation state.
	void ApplyWorkerResult(std::unique_ptr<WorkerResult> result)
	{
		if (!result || remoteSource) return;
		// `state` and the provider are the last successfully read repository
		// snapshot. A failed status command or rootless availability check does
		// not produce a replacement snapshot: its default-constructed state is
		// only the worker's empty payload. Treating that payload as a real state would
		// retract the provider during a timeout, launch failure, or an
		// unavailable/over-limit git invocation. This is also why an unattempted
		// history query must not clear the last graph page on this path.
		const bool statusSucceeded = ClassifyGitStatusRefresh(result->execution)
			== EGitStatusRefreshDisposition::ApplySnapshot;
		const bool stateChanged = statusSucceeded && state != result->state;
		const bool diagnosticsChanged = execution != result->execution
			|| failureReason != result->failureReason;
		const bool gitAvailabilityChanged = (execution == EGitExecutionStatus::GitUnavailable)
			!= (result->execution == EGitExecutionStatus::GitUnavailable);
		const bool historyChanged = statusSucceeded && (result->historyRead
			? graphPresentation.status != EScmGraphPresentationStatus::Available
				|| history != result->history
			: graphPresentation.status != EScmGraphPresentationStatus::Unavailable
				|| !history.empty());
		if (!stateChanged && !historyChanged && !gitAvailabilityChanged) {
			if (diagnosticsChanged) {
				execution = result->execution;
				failureReason = std::move(result->failureReason);
			}
			return;
		}

		WorkerPresentationScope presentation(*this);
		if (diagnosticsChanged) {
			execution = result->execution;
			failureReason = std::move(result->failureReason);
		}
		if (stateChanged) {
			state = std::move(result->state);
			PublishAndRender();
		} else if (gitAvailabilityChanged) RebuildWelcome();
		if (historyChanged) ApplyHistory(std::move(result->history), result->historyRead);
	}
	//! Drop the old repository's authoritative presentation before a new root's
	//! first status result arrives. The next result is generation-fenced, but an
	//! unknown refresh must not leave the previous root's provider or Graph visible.
	void ResetForRootChange()
	{
		WorkerPresentationScope presentation(*this);
		state = {};
		execution = EGitExecutionStatus::InvalidRequest;
		failureReason.clear();
		PublishAndRender();
		// A Git history page belongs to the previous root just as its provider does;
		// provider disposal also clears the typed commit input through RebuildInput.
		ApplyHistory({}, false);
	}
	[[nodiscard]] int BandHeight() const noexcept
	{
		return band.visible ? icons::ScaleDip(kRepositoryRowHeightDip, dpi) + bandDetailHeight : 0;
	}
	//! VS Code merges a sole Changes view into the Source Control container. The
	//! Git welcome variants appear only with no provider, so the container title
	//! is the only header in that state.
	[[nodiscard]] bool ChangesHeaderVisible() const noexcept
	{
		return welcomeModel.content == EGitScmWelcomeContent::None;
	}
	[[nodiscard]] bool GraphFrameVisible() const noexcept
	{
		return !remoteSource && graphPresentation.ShouldRenderFrameForProvider(band.visible);
	}
	//! The body the user last dragged the sash to, scaled for the current DPI and
	//! never smaller than one usable row.
	[[nodiscard]] int GraphBodyHeight() const noexcept
	{
		return icons::ScaleDip(std::max(kGraphMinimumBodyHeightDip, graphBodyDip), dpi);
	}
	//! The box's own height, auto-grown between upstream's two line-count bounds.
	[[nodiscard]] int InputHeight() const noexcept
	{
		if (!inputModel.visible) return 0;
		const int lines = std::clamp(inputLineCount, inputMinLineCount, inputMaxLineCount);
		return BuildScmInputGeometry(0, inputLineHeight, lines, dpi).frameHeight;
	}
	[[nodiscard]] ScmViewStackLayout ViewStack() const
	{
		RECT client{};
		if (window) ::GetClientRect(window, &client);
		return BuildScmViewStackLayout({
			.clientTop = client.top,
			.clientBottom = client.bottom,
			.viewHeaderHeight = icons::ScaleDip(kScmViewHeaderHeightDip, dpi),
			.repositoryRowHeight = BandHeight(),
			.inputOuterMargin = icons::ScaleDip(kInputOuterMarginDip, dpi),
			.inputHeight = InputHeight(),
			.actionButtonHeight = ActionButtonHeight(),
			.graphBodyHeight = GraphBodyHeight(),
			.sashHeight = icons::ScaleDip(kSashHeightDip, dpi),
			.minimumBodyHeight = icons::ScaleDip(kChangesMinimumBodyHeightDip, dpi),
			.repositoriesVisible = band.visible,
			.repositoriesCollapsed = repositoriesCollapsed,
			.changesCollapsed = changesCollapsed,
			.graphCollapsed = graphCollapsed,
			.changesHeaderVisible = ChangesHeaderVisible(),
			.inputVisible = inputModel.visible,
			.actionButtonVisible = actionButton.has_value(),
			.graphVisible = GraphFrameVisible(),
		});
	}
	[[nodiscard]] RECT ViewBounds(const ScmVerticalBounds& vertical) const
	{
		RECT client{};
		if (window) ::GetClientRect(window, &client);
		return RECT{ client.left, vertical.top, client.right, vertical.bottom };
	}
	[[nodiscard]] RECT RepositoriesHeaderBounds() const
	{
		return ViewBounds(ViewStack().repositoriesHeader);
	}
	[[nodiscard]] RECT ChangesHeaderBounds() const
	{
		return ViewBounds(ViewStack().changesHeader);
	}
	[[nodiscard]] RECT GraphHeaderBounds() const
	{
		return ViewBounds(ViewStack().graphHeader);
	}
	[[nodiscard]] RECT GraphBodyBounds() const
	{
		return ViewBounds(ViewStack().graphBody);
	}
	[[nodiscard]] RECT InputBounds() const
	{
		RECT client{};
		if (window) ::GetClientRect(window, &client);
		const int inset = icons::ScaleDip(kRowInsetDip, dpi);
		const auto layout = ViewStack();
		const LONG left = client.left + inset;
		return RECT{ left, layout.input.top, std::max(left, client.right - inset), layout.input.bottom };
	}
	//! The Changes list starts after its own header and input.  The Graph frame is
	//! reserved from its lower edge by `ViewStack`, so neither the list nor the
	//! empty-state welcome content can paint through it.
	[[nodiscard]] int ListTop() const noexcept
	{
		return ViewStack().changesBody.top;
	}
	void MeasureInputLineHeight()
	{
		// The same measurement Search and Quick Input take; CSS gives the three
		// widgets one line box upstream, so they take one measurement here.
		const int measured = controls::MeasureTextLineHeight(window, font.Get());
		if (measured > 0) inputLineHeight = measured;
	}
	void LayoutInput()
	{
		if (!window || !input) return;
		MeasureInputLineHeight();
		// The provider can still own a draft while Changes is collapsed. Its
		// empty input frame starts exactly where the Graph header now belongs.
		const RECT bounds = InputBounds();
		if (::IsRectEmpty(&bounds)) {
			if (::GetFocus() == input) ::SetFocus(window);
			::ShowWindow(input, SW_HIDE);
			return;
		}
		const LONG width = bounds.right - bounds.left;
		const int lines = std::clamp(inputLineCount, inputMinLineCount, inputMaxLineCount);
		const auto inputGeometry = BuildScmInputGeometry(width, inputLineHeight, lines, dpi);
		const auto& editor = inputGeometry.editor;
		::SetWindowPos(input, nullptr, bounds.left + editor.left, bounds.top + editor.top,
			editor.right - editor.left, editor.bottom - editor.top,
			SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW);
		// A multiline edit has no vertical margin message, so the padding is the
		// formatting rectangle; without it the first line would hug the border.
		const auto& inputFormatting = inputGeometry.formatting;
		RECT formatting{
			inputFormatting.left,
			inputFormatting.top,
			inputFormatting.right,
			inputFormatting.bottom,
		};
		::SendMessageW(input, EM_SETRECTNP, 0, reinterpret_cast<LPARAM>(&formatting));
		inputFormattingRect = formatting;
		::ShowWindow(input, SW_SHOWNA);
	}
	//! Re-measure how many rendered lines the box holds and resize if it changed.
	void UpdateInputHeight()
	{
		if (!input) return;
		// A wrapping multiline edit counts wrapped lines here, which is the same
		// content height upstream's word-wrapped editor reports.
		const auto lines = static_cast<int>(::SendMessageW(input, EM_GETLINECOUNT, 0, 0));
		const int clamped = std::clamp(std::max(1, lines), inputMinLineCount, inputMaxLineCount);
		if (clamped == inputLineCount) return;
		inputLineCount = clamped;
		LayoutInput();
		LayoutActionButton();
		LayoutList();
		LayoutWelcome();
		if (window) ::InvalidateRect(window, nullptr, FALSE);
	}
	[[nodiscard]] std::wstring ReadInputText() const
	{
		if (!input) return {};
		const int length = ::GetWindowTextLengthW(input);
		if (length <= 0) return {};
		std::wstring value(static_cast<std::size_t>(length), L'\0');
		const int copied = ::GetWindowTextW(input, value.data(), length + 1);
		value.resize(static_cast<std::size_t>(std::max(0, copied)));
		return value;
	}
	//! Set the box's text without letting the resulting `EN_CHANGE` echo back.
	void WriteInputText(const std::wstring& value)
	{
		if (!input) return;
		updatingInput = true;
		::SetWindowTextW(input, value.c_str());
		updatingInput = false;
		::InvalidateRect(input, nullptr, FALSE);
	}
	void OnInputChanged()
	{
		if (!input || updatingInput || (remoteSource && (!remoteView || !inputModel.visible || !inputModel.enabled))) return;
		const bool wasEmpty = inputModel.value.empty();
		inputModel.value = ReadInputText();
		// The publisher owns the typed message across provider replacements. Going
		// through the service snapshot instead would deep-copy every provider on
		// every keystroke, which is why nothing here re-renders.
		if (remoteView) remoteView->commit = inputModel.value;
		else if (publisher) (void)publisher->SetInputBoxValue(ToUtf8(inputModel.value));
		// The placeholder is painted only while the box is empty, so only crossing
		// that boundary needs a repaint.
		if (wasEmpty != inputModel.value.empty()) ::InvalidateRect(input, nullptr, FALSE);
		UpdateInputHeight();
	}
	//! Upstream's `scm.acceptInput`: run the provider's own `acceptInputCommand`.
	//! A disabled box accepts nothing, exactly as upstream's does.
	void AcceptInput()
	{
		if (remoteSource) {
			if (inputModel.visible && inputModel.enabled) RunRemote("git.commitStaged");
			return;
		}
		if (!inputModel.enabled || !inputModel.accept || !runCommand) return;
		(void)RunCommand(inputModel.accept->command, inputModel.accept->argumentsJson);
	}
	//! The commit box's half of `RebuildBand`, reading the same published state.
	void RebuildInput(const std::vector<ScmProviderState>& providers)
	{
		const auto previous = inputModel;
		InputModel next;
		if (!providers.empty()) {
			const auto& provider = providers.front();
			next.visible = provider.inputBox.visible;
			next.enabled = provider.inputBox.enabled;
			next.placeholder = ToWide(provider.inputBox.placeholder);
			next.value = ToWide(provider.inputBox.value);
			next.accept = provider.acceptInputCommand;
			// The remote draft belongs to this connection, never to the local
			// built-in Git publisher or its Windows command operands.
			if (remoteView && remoteSource->GitAuthorized()) {
				next.visible = true;
				next.enabled = remoteView->nativeStatus && !remoteView->needsRefresh && !RemoteBusy();
				next.value = remoteView->commit;
				next.placeholder = RemoteText("GitCommitMessage", L"Message (Ctrl+Enter to commit)");
			}
		}
		if (next == previous) return;
		inputModel = std::move(next);
		if (input) {
			// Only when the authority's value really changed: `SetWindowText` drops
			// the selection and moves the caret to the start, which would fight the
			// user on every refresh while they are still typing.
			if (inputModel.value != previous.value) WriteInputText(inputModel.value);
			::EnableWindow(input, inputModel.enabled ? TRUE : FALSE);
			UpdateInputHeight();
		}
		LayoutInput();
		LayoutActionButton();
		LayoutList();
		LayoutWelcome();
		if (window) ::InvalidateRect(window, nullptr, FALSE);
	}
	//! The button's own box, which is `.monaco-text-button` exactly as the
	//! ViewWelcome buttons are, so the two cannot disagree about its height.
	[[nodiscard]] int ActionButtonHeight() const noexcept
	{
		return actionButton ? views::WelcomeButtonHeight(dpi) : 0;
	}
	//! Full width between the same insets the commit box uses, because upstream's
	//! button is a block element inside the same `.scm-editor` container.
	[[nodiscard]] RECT ActionButtonBounds() const
	{
		RECT client{};
		if (window) ::GetClientRect(window, &client);
		const int inset = icons::ScaleDip(kRowInsetDip, dpi);
		const auto layout = ViewStack();
		const LONG left = client.left + inset;
		return RECT{ left, layout.actionButton.top, std::max(left, client.right - inset),
			layout.actionButton.bottom };
	}
	//! Split the box into upstream's two halves once, so a hit test never depends
	//! on a paint having happened.
	void LayoutActionButton()
	{
		actionButtonPrimaryRect = RECT{};
		actionButtonDropdownRect = RECT{};
		if (!window || !actionButton) return;
		const RECT bounds = ActionButtonBounds();
		if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;
		// With no secondary command there is no dropdown half at all, exactly as
		// upstream renders a plain `Button` instead of a `ButtonWithDropdown`.
		const LONG dropdown = actionButton->secondaryCommands.empty()
			? 0 : icons::ScaleDip(kActionButtonDropdownDip, dpi);
		const LONG split = std::max(bounds.left, bounds.right - dropdown);
		actionButtonPrimaryRect = RECT{ bounds.left, bounds.top, split, bounds.bottom };
		if (dropdown > 0) {
			actionButtonDropdownRect = RECT{ split, bounds.top, bounds.right, bounds.bottom };
		}
	}
	//! Recompute the button from the same published providers the commit box and
	//! the repository row read, so the three can never describe different state.
	void RebuildActionButton(const std::vector<ScmProviderState>& providers)
	{
		const auto previous = actionButton;
		std::optional<GitActionButton> next;
		if (remoteView && !providers.empty()) {
			if (!remoteSource->GitAuthorized()) {
				next = GitActionButton{ L"$(shield) " + RemoteActionLabel(LinuxAction::Authorize),
					"sakura.remote.enableGit", !RemoteBusy() };
			}
			else {
				next = GitActionButton{ L"$(check) " + RemoteActionLabel(LinuxAction::Commit),
					"git.commitStaged", inputModel.enabled && HasStagedChanges() };
			}
		}
		else if (!remoteSource && !providers.empty()) {
			std::size_t resources = 0;
			for (const auto& group : providers.front().groups) resources += group.resources.size();
			next = BuildGitCommitActionButton(resources != 0, inputModel.enabled);
			LocalizeActionButton(next);
		}
		if (next == previous) return;
		actionButton = std::move(next);
		hoveredActionButtonPart = 0;
		LayoutActionButton();
		// The button occupies its own band in the View stack, so appearing or
		// disappearing moves the list and the welcome content with it.
		LayoutList();
		LayoutWelcome();
		if (window) ::InvalidateRect(window, nullptr, FALSE);
	}
	//! Replace the model's upstream English with the running language's own
	//! strings. The model stays the authority on which rows exist and in what
	//! order; only the rendered titles are resolved here, exactly as the resource
	//! context menu does it.
	void LocalizeActionButton(std::optional<GitActionButton>& button) const
	{
		if (!button || !text) return;
		const auto resolve = [this](EScmTextKey key, std::wstring& title) {
			if (std::wstring localized = text(key, {}); !localized.empty()) title = std::move(localized);
		};
		// The icon prefix is `renderLabelWithIcons` syntax, not text: it survives
		// translation and only the label after it is replaced.
		std::wstring label = L"Commit";
		resolve(EScmTextKey::GitCommitAction, label);
		button->title = L"$(check) " + label;
		for (auto& item : button->secondaryCommands) {
			if (item.commandId == "git.commit" && item.argumentsJson == "[]") {
				resolve(EScmTextKey::GitCommitAction, item.title);
			}
			else if (item.commandId == "git.commitAmend") {
				resolve(EScmTextKey::GitCommitAmendAction, item.title);
			}
			else if (item.commandId == "git.commit" && item.argumentsJson == R"(["git.push"])") {
				resolve(EScmTextKey::GitCommitAndPushAction, item.title);
			}
			else if (item.commandId == "git.commit" && item.argumentsJson == R"(["git.sync"])") {
				resolve(EScmTextKey::GitCommitAndSyncAction, item.title);
			}
		}
	}
	void PaintActionButton(HDC dc)
	{
		if (!actionButton) return;
		if (actionButtonPrimaryRect.right <= actionButtonPrimaryRect.left) return;
		const int radius = views::WelcomeButtonCornerRadius(dpi);
		const int iconSide = icons::ScaleDip(kRepositoryIconDip, dpi);
		const RECT bounds{ actionButtonPrimaryRect.left, actionButtonPrimaryRect.top,
			actionButtonDropdownRect.right > actionButtonDropdownRect.left
				? actionButtonDropdownRect.right : actionButtonPrimaryRect.right,
			actionButtonPrimaryRect.bottom };
		// A disabled action stays visible without the primary action's accent.
		const bool enabled = actionButton->enabled;
		const COLORREF background = (!enabled ? palette.inputBackground :
			hoveredActionButtonPart != 0 ? palette.buttonHoverBackground : palette.buttonBackground).ToColorRef();
		const HBRUSH brush = ::CreateSolidBrush(background);
		const HPEN border = ::CreatePen(PS_SOLID, 1, background);
		if (brush != nullptr && border != nullptr) {
			const HGDIOBJ previousBrush = ::SelectObject(dc, brush);
			const HGDIOBJ previousPen = ::SelectObject(dc, border);
			::RoundRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom, radius, radius);
			::SelectObject(dc, previousPen);
			::SelectObject(dc, previousBrush);
		}
		if (border != nullptr) ::DeleteObject(border);
		if (brush != nullptr) ::DeleteObject(brush);

		const COLORREF foreground =
			(enabled ? palette.buttonForeground : palette.descriptionText).ToColorRef();
		auto runs = ParseRuns(actionButton->title);
		const int width = icons::MeasureLabelRuns(dc, runs, iconSide);
		const LONG centre = (actionButtonPrimaryRect.left + actionButtonPrimaryRect.right) / 2;
		RECT label{ std::max(actionButtonPrimaryRect.left, centre - width / 2), actionButtonPrimaryRect.top,
			actionButtonPrimaryRect.right, actionButtonPrimaryRect.bottom };
		::SetTextColor(dc, foreground);
		icons::DrawLabelRuns(dc, runs, label, iconSide, foreground, GlyphFonts());
		if (actionButtonDropdownRect.right <= actionButtonDropdownRect.left) return;
		// `.monaco-button-dropdown-separator`: a hairline in the button's own
		// foreground, inset from both ends.
		const LONG inset = icons::ScaleDip(4, dpi);
		const HPEN separator = ::CreatePen(PS_SOLID, 1, foreground);
		if (separator != nullptr) {
			const HGDIOBJ previousPen = ::SelectObject(dc, separator);
			::MoveToEx(dc, actionButtonDropdownRect.left, actionButtonDropdownRect.top + inset, nullptr);
			::LineTo(dc, actionButtonDropdownRect.left, actionButtonDropdownRect.bottom - inset);
			::SelectObject(dc, previousPen);
			::DeleteObject(separator);
		}
		auto chevron = ParseRuns(L"$(chevron-down)");
		const int chevronWidth = icons::MeasureLabelRuns(dc, chevron, iconSide);
		const LONG chevronCentre = (actionButtonDropdownRect.left + actionButtonDropdownRect.right) / 2;
		RECT chevronRect{ std::max(actionButtonDropdownRect.left, chevronCentre - chevronWidth / 2),
			actionButtonDropdownRect.top, actionButtonDropdownRect.right, actionButtonDropdownRect.bottom };
		icons::DrawLabelRuns(dc, chevron, chevronRect, iconSide, foreground, GlyphFonts());
	}
	[[nodiscard]] int ActionButtonPartAt(POINT point) const
	{
		if (!actionButton) return 0;
		if (::PtInRect(&actionButtonPrimaryRect, point)) return 1;
		if (::PtInRect(&actionButtonDropdownRect, point)) return 2;
		return 0;
	}
	void SetHoveredActionButtonPart(int part)
	{
		if (hoveredActionButtonPart == part) return;
		hoveredActionButtonPart = part;
		if (!window) return;
		RECT bounds = ActionButtonBounds();
		::InvalidateRect(window, &bounds, FALSE);
	}
	//! The dropdown half's menu: upstream's `secondaryCommands`, run through the
	//! same command route the primary half uses.
	void ShowActionButtonMenu()
	{
		if (!window || !actionButton || actionButton->secondaryCommands.empty()) return;
		// A copy, because `TrackPopupMenu` pumps messages and a refresh landing
		// while the menu is open can replace the button under it.
		const auto items = actionButton->secondaryCommands;
		const HMENU menu = ::CreatePopupMenu();
		if (menu == nullptr) return;
		for (std::size_t position = 0; position < items.size(); ++position) {
			if (items[position].separator) {
				::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
				continue;
			}
			::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(position + 1),
				items[position].title.c_str());
		}
		// Upstream drops the menu from the button's lower edge, right-aligned with
		// the dropdown half it belongs to.
		POINT anchor{ actionButtonDropdownRect.right, actionButtonDropdownRect.bottom };
		::ClientToScreen(window, &anchor);
		::SetForegroundWindow(window);
		const auto chosen = ::TrackPopupMenu(menu,
			TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTALIGN | TPM_TOPALIGN | TPM_LEFTBUTTON,
			anchor.x, anchor.y, 0, window, nullptr);
		::DestroyMenu(menu);
		::PostMessageW(window, WM_NULL, 0, 0);
		if (chosen <= 0 || static_cast<std::size_t>(chosen) > items.size()) return;
		const auto& item = items[static_cast<std::size_t>(chosen) - 1];
		if (item.commandId.empty() || !runCommand) return;
		(void)RunCommand(item.commandId, item.argumentsJson);
	}
	bool InvokeActionButtonAt(POINT point)
	{
		const int part = ActionButtonPartAt(point);
		if (part == 0) return false;
		// A disabled button consumes the click without running anything, which is
		// what upstream's disabled button does too.
		if (!actionButton->enabled) return true;
		if (part == 2) { ShowActionButtonMenu(); return true; }
		if (actionButton->commandId.empty() || (!remoteSource && !runCommand)) return true;
		(void)RunCommand(actionButton->commandId, {});
		return true;
	}
	//! The box's themed border. The control itself has no `WS_BORDER`, because a
	//! non-client frame is drawn in system colors and would ignore the theme.
	//! Upstream's `.scm-editor-container` is a text input, so it takes the
	//! `input.background` / `input.border` roles rather than the list-hover and
	//! side-bar-separator roles the surrounding rows use, and `accent`
	//! (`focusBorder`) replaces the border while the box has focus.
	void PaintInputFrame(HDC dc)
	{
		if (!input) return;
		const RECT frame = InputBounds();
		if (::IsRectEmpty(&frame)) return;
		const HBRUSH background = ::CreateSolidBrush(palette.inputBackground.ToColorRef());
		if (background != nullptr) {
			::FillRect(dc, &frame, background);
			::DeleteObject(background);
		}
		const COLORREF borderColor = ::GetFocus() == input
			? palette.accent.ToColorRef() : palette.inputBorder.ToColorRef();
		const HBRUSH border = ::CreateSolidBrush(borderColor);
		if (border != nullptr) {
			::FrameRect(dc, &frame, border);
			::DeleteObject(border);
		}
	}
	[[nodiscard]] RECT BandBounds() const
	{
		return ViewBounds(ViewStack().repositoryRow);
	}
	//! A wheel that lands on the SCM frame itself has no native child target:
	//! headers, collapsed bodies, and the unavailable Graph message are all
	//! painted by the frame.  Route scrollable regions to their owning list and
	//! consume every other wheel here so DefWindowProc cannot bounce the message
	//! back to the editor frame.
	void HandleMouseWheel(WPARAM wParam, LPARAM lParam)
	{
		if (!window) return;
		POINT point{
			GET_X_LPARAM(lParam),
			GET_Y_LPARAM(lParam),
		};
		if (!::ScreenToClient(window, &point)) return;

		const auto layout = ViewStack();
		const auto route = ResolveScmWheelRoute(layout, GraphFrameVisible(),
			list != nullptr && ::IsWindowVisible(list) != FALSE,
			graphList != nullptr && ::IsWindowVisible(graphList) != FALSE, point.y);
		if (route == EScmWheelRoute::Changes && list != nullptr) {
			::SendMessageW(list, WM_MOUSEWHEEL, wParam, lParam);
		} else if (route == EScmWheelRoute::Graph && graphList != nullptr) {
			::SendMessageW(graphList, WM_MOUSEWHEEL, wParam, lParam);
		}
	}
	void LayoutList()
	{
		if (!window || !list) return;
		const RECT bounds = ViewBounds(ViewStack().changesBody);
		// A collapsed section owns no body at all, so the control is hidden rather
		// than moved to a zero-height rectangle it would still paint a border into.
		const bool visible = !changesCollapsed && bounds.bottom > bounds.top
			&& welcomeModel.content == EGitScmWelcomeContent::None;
		::ShowWindow(list, visible ? SW_SHOW : SW_HIDE);
		if (visible) {
			::SetWindowPos(list, nullptr, bounds.left, bounds.top,
				std::max(0L, bounds.right - bounds.left),
				std::max(0L, bounds.bottom - bounds.top),
				SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW);
		}
		UpdateListScrollbar();
		LayoutGraphList();
	}
	void LayoutGraphList()
	{
		if (!window || !graphList) return;
		const RECT bounds = GraphBodyBounds();
		const bool visible = GraphFrameVisible() && !graphCollapsed
			&& graphPresentation.status == EScmGraphPresentationStatus::Available
			&& bounds.bottom > bounds.top;
		::ShowWindow(graphList, visible ? SW_SHOW : SW_HIDE);
		if (visible) {
			::SetWindowPos(graphList, nullptr, bounds.left, bounds.top,
				std::max(0L, bounds.right - bounds.left),
				std::max(0L, bounds.bottom - bounds.top),
				SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW);
		}
		UpdateGraphScrollbar();
	}
	void UpdateGraphScrollbar()
	{
		graphScrollbar.SetDpi(dpi);
		graphScrollbar.SetColors(controls::ResolveOverlayScrollbarColors(palette, palette.sideBar));
		graphScrollbar.SetScrollModel(controls::ListBoxOverlayScrollbarModel(graphList));
		graphScrollbar.Update();
	}
	//! Feeds the overlay the current DPI and the Side Bar tokens the Explorer maps
	//! its own overlay from, then lets it reposition itself over the list.
	void UpdateListScrollbar()
	{
		listScrollbar.SetDpi(dpi);
		listScrollbar.SetColors(controls::ResolveOverlayScrollbarColors(palette, palette.sideBar));
		listScrollbar.SetScrollModel(controls::ListBoxOverlayScrollbarModel(list));
		listScrollbar.Update();
	}
	void InvalidateListRow(int index) const
	{
		if (list == nullptr || index < 0) return;
		RECT bounds{};
		if (::SendMessageW(list, LB_GETITEMRECT, static_cast<WPARAM>(index),
			reinterpret_cast<LPARAM>(&bounds)) == LB_ERR) return;
		::InvalidateRect(list, &bounds, FALSE);
	}
	//! Upstream's `RepositoryRenderer.renderElement`, reading the same fields.
	void RebuildBand(const std::vector<ScmProviderState>& providers)
	{
		const auto previous = band;
		band = {};
		if (!providers.empty()) {
			// Exactly one repository is visible here, so upstream's `repoSelected`
			// icon (multiple repositories only) and its disambiguating description
			// (same name or same root as another repository) both stay absent.
			const auto& provider = providers.front();
			band.visible = true;
			band.name = ToWide(provider.Name());
			band.title = ToWide(provider.label);
			if (remoteSource) band.DescribeRemote(RemoteNotice(), !RemoteDetail().empty());
			if (provider.rootUri) {
				band.title += L": ";
				band.title += remoteSource ? provider.rootUri->ToString() :
					provider.rootUri->ToWindowsPath().value.value_or(provider.rootUri->ToString());
			}
			std::size_t resources = 0;
			for (const auto& group : provider.groups) resources += group.resources.size();
			// Upstream: `provider.count ?? getRepositoryResourceCount(provider)`.
			const auto count = provider.count.has_value()
				? static_cast<std::int64_t>(*provider.count)
				: static_cast<std::int64_t>(resources);
			if (ShowsProviderCountBadge(count)) band.count = std::to_wstring(count);
			band.commands = provider.statusBarCommands;
		}
		if (band == previous) return;
		hoveredSegment = 0;
		// A wrapped notice moves the EDIT and list with SWP_NOREDRAW. Include
		// both children in the final invalidation, even outside a status refresh.
		RelayoutStack();
	}
	//! Measure the row and store its regions. Kept separate from painting so a hit
	//! test never depends on whether a paint has happened yet.
	void LayoutBand()
	{
		bandSegments.clear();
		bandOverflowActions.clear();
		bandCountRect = RECT{};
		bandDetailHeight = 0;
		graphHeaderActionsLeft = 0;
		if (!window) { SyncTooltips(); return; }
		const HDC dc = ::GetDC(window);
		if (dc == nullptr) return;
		const HGDIOBJ previousFont = font.Get() == nullptr ? nullptr : ::SelectObject(dc, font.Get());
		if (band.visible) {
			RECT bounds = BandBounds();
			if (!band.Detail().empty() && bounds.bottom > bounds.top) {
				const int inset = icons::ScaleDip(kRowInsetDip, dpi);
				RECT detail{ inset, 0, bounds.right - inset, 0 };
				if (detail.right > detail.left) {
					bandDetailHeight = ::DrawTextW(dc, band.Detail().c_str(), -1, &detail,
						DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX | DT_EXTERNALLEADING)
						+ 2 * icons::ScaleDip(kInputOuterMarginDip, dpi);
				}
			}
			LayoutBandRow(dc, bounds);
		}
		LayoutGraphHeaderActions(dc);
		if (previousFont != nullptr) ::SelectObject(dc, previousFont);
		::ReleaseDC(window, dc);
		SyncTooltips();
	}
	//! The repository row proper. Split out of `LayoutBand` so the Graph header's
	//! own toolbar can share `bandSegments` -- and with it one hover model, one
	//! tooltip model, and one dispatch path -- without depending on whether a
	//! repository row is rendered at all.
	void LayoutBandRow(HDC dc, const RECT& bounds)
	{
		const int inset = icons::ScaleDip(kRowInsetDip, dpi);
		const int gap = icons::ScaleDip(kRepositoryIconGapDip, dpi);
		const int actionInset = icons::ScaleDip(kRepositoryActionInsetDip, dpi);
		const int iconSide = icons::ScaleDip(kRepositoryIconDip, dpi);

		LONG right = std::max(bounds.left, bounds.right - inset);
		if (!band.count.empty()) {
			SIZE extent{};
			(void)::GetTextExtentPoint32W(dc, band.count.c_str(), static_cast<int>(band.count.size()), &extent);
			bandCountRect = RECT{ std::max(bounds.left, right - extent.cx), bounds.top, right, bounds.bottom };
			right = std::max(bounds.left, bandCountRect.left - gap);
		}

		std::vector<BandSegment> actions;
		const auto appendAction = [&](std::wstring_view label, std::wstring tooltip, std::string command,
			std::string arguments = {}) {
			BandSegment segment;
			segment.kind = EBandSegment::Action;
			segment.horizontalPadding = actionInset;
			segment.runs = ParseRuns(label);
			segment.command = std::move(command);
			segment.argumentsJson = std::move(arguments);
			segment.tooltip = std::move(tooltip);
			if (segment.tooltip.empty()) {
				for (const auto& run : segment.runs) {
					if (!run.icon) segment.tooltip += run.text;
				}
				if (segment.tooltip.empty()) segment.tooltip = ToWide(segment.command);
			}
			segment.rect.right = icons::MeasureLabelRuns(dc, segment.runs, iconSide) + 2 * actionInset;
			actions.push_back(std::move(segment));
		};
		for (const auto& command : band.commands) {
			if (command.title.empty()) continue;
			appendAction(ToWide(command.title), ToWide(command.tooltip), command.command, command.argumentsJson);
		}
		// Upstream's `RepositoryRenderer` appends `scm/title`'s `navigation` group
		// after the provider's `statusBarCommands`, then the `...` that opens the
		// rest of that menu. The order here is that order.
		for (const auto& action : BuildGitScmTitleToolbarActions(text)) {
			if (remoteSource && action.commandId != "git.refresh") continue;
			appendAction(action.icon, action.tooltip, action.commandId);
		}

		const bool hasOverflow = !remoteSource || remoteView;
		const LONG buttonWidth = iconSide + 2 * actionInset;
		const LONG overflowWidth = hasOverflow ? buttonWidth : 0;
		const LONG left = std::min(right, bounds.left + inset);
		SIZE nameExtent{};
		::GetTextExtentPoint32W(dc, band.name.c_str(), static_cast<int>(band.name.size()), &nameExtent);
		// The repository label keeps its measured width when possible. Leave one
		// compact button beside the overflow, even for a very long name.
		const LONG nameRight = std::min(left + iconSide + gap + nameExtent.cx,
			std::max(left, right - overflowWidth - buttonWidth - gap));
		LONG cursor = std::max(left, right - overflowWidth);
		std::vector<BandSegment> visible;
		LONG available = std::max(0L, cursor - nameRight - gap);
		for (auto& action : actions) {
			if (action.rect.right > available && !action.runs.empty() && action.runs.front().icon
				&& buttonWidth <= available) {
				action.runs.resize(1);
				action.rect.right = buttonWidth;
			}
			if (action.rect.right > available && hasOverflow) {
				bandOverflowActions.push_back({ std::move(action.command), std::move(action.tooltip), false,
					std::move(action.argumentsJson) });
				continue;
			}
			const LONG width = std::min(action.rect.right, available);
			action.rect.right = width;
			available -= width;
			visible.push_back(std::move(action));
		}
		for (auto it = visible.rbegin(); it != visible.rend(); ++it) {
			const LONG width = it->rect.right;
			it->rect = RECT{ cursor - width, bounds.top, cursor, bounds.bottom };
			cursor -= width;
		}
		BandSegment name;
		name.kind = EBandSegment::Name;
		name.rect = RECT{ left, bounds.top, std::max(left, cursor - gap), bounds.bottom };
		name.tooltip = band.title;
		bandSegments.push_back(std::move(name));
		for (auto& segment : visible) bandSegments.push_back(std::move(segment));
		if (hasOverflow) {
			BandSegment overflow;
			overflow.kind = EBandSegment::Overflow;
			overflow.horizontalPadding = actionInset;
			overflow.runs = ParseRuns(L"$(ellipsis)");
			overflow.tooltip = ResolveViewTitle(EScmTextKey::MoreActions, L"More Actions...");
			overflow.rect = RECT{ std::max(left, right - overflowWidth), bounds.top, right, bounds.bottom };
			bandSegments.push_back(std::move(overflow));
		}
	}
	//! `MenuId.SCMHistoryTitle`'s `navigation` group, right-aligned in the Graph
	//! pane header exactly as upstream right-aligns a view title's action bar. A
	//! collapsed pane has no toolbar, because upstream hides the whole title menu
	//! along with the view's body.
	void LayoutGraphHeaderActions(HDC dc)
	{
		if (!GraphFrameVisible() || graphCollapsed) return;
		const RECT bounds = GraphHeaderBounds();
		if (bounds.right <= bounds.left) return;
		const int inset = icons::ScaleDip(kRowInsetDip, dpi);
		const int actionInset = icons::ScaleDip(kActionInsetDip, dpi);
		const int iconSide = icons::ScaleDip(kRepositoryIconDip, dpi);
		std::vector<BandSegment> actions;
		int width = 0;
		for (const auto& action : BuildGitScmHistoryTitleToolbarActions(text)) {
			BandSegment segment;
			segment.kind = EBandSegment::Action;
			segment.horizontalPadding = actionInset;
			segment.runs = ParseRuns(action.icon);
			segment.command = action.commandId;
			segment.tooltip = action.tooltip;
			const int extent = icons::MeasureLabelRuns(dc, segment.runs, iconSide) + 2 * actionInset;
			segment.rect = RECT{ 0, bounds.top, extent, bounds.bottom };
			width += extent;
			actions.push_back(std::move(segment));
		}
		if (actions.empty()) return;
		const LONG right = std::max(bounds.left, bounds.right - inset);
		LONG cursor = std::max(bounds.left, right - width);
		graphHeaderActionsLeft = cursor;
		for (auto& segment : actions) {
			const LONG extent = segment.rect.right;
			segment.rect = RECT{ cursor, bounds.top + 1, std::min(right, cursor + extent), bounds.bottom };
			cursor = std::min(right, cursor + extent);
			bandSegments.push_back(std::move(segment));
		}
	}
	void PaintBand(HDC dc)
	{
		if (bandDetailHeight > 0) {
			RECT detail = BandBounds();
			detail.top += icons::ScaleDip(kRepositoryRowHeightDip, dpi) + icons::ScaleDip(kInputOuterMarginDip, dpi);
			::InflateRect(&detail, -icons::ScaleDip(kRowInsetDip, dpi), 0);
			if (detail.bottom > detail.top && detail.right > detail.left) {
				::SetTextColor(dc, palette.primaryText.ToColorRef());
				::DrawTextW(dc, band.Detail().c_str(), -1, &detail,
					DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX | DT_EXTERNALLEADING);
			}
		}
		if (bandSegments.empty()) return;
		const int iconSide = icons::ScaleDip(kRepositoryIconDip, dpi);
		const int gap = icons::ScaleDip(kRepositoryIconGapDip, dpi);
		for (std::size_t index = 0; index < bandSegments.size(); ++index) {
			const auto& segment = bandSegments[index];
			if (segment.rect.right <= segment.rect.left) continue;
			if (segment.kind == EBandSegment::Name) {
				if (!band.visible) continue;
				const int height = static_cast<int>(segment.rect.bottom - segment.rect.top);
				const int side = std::min<int>(iconSide, static_cast<int>(segment.rect.right - segment.rect.left));
				const int left = static_cast<int>(segment.rect.left);
				const int top = static_cast<int>(segment.rect.top) + (height - side) / 2;
				const icons::IconRect box{ left, top, left + side, top + side };
				const auto icon = icons::ResolveThemeIcon(L"repo", icons::CCodiconFont::Instance().FaceName());
				const COLORREF color = palette.primaryText.ToColorRef();
				if (icon.font) {
					const HFONT glyphFont = icons::CreateLabelRunGlyphFont(icon.fontIcon.faceName, std::max(1, box.Height()));
					if (glyphFont != nullptr) {
						if (!icon.fontIcon.glyph.empty()) {
							const HGDIOBJ previous = ::SelectObject(dc, glyphFont);
							::SetTextColor(dc, color);
							RECT glyph{ box.left, box.top, box.right, box.bottom };
							::DrawTextW(dc, icon.fontIcon.glyph.c_str(), static_cast<int>(icon.fontIcon.glyph.size()),
								&glyph, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP | DT_NOPREFIX);
							::SelectObject(dc, previous);
						}
						::DeleteObject(glyphFont);
					}
				} else {
					icons::codicons::Draw(dc, box, icon.builtin, color);
				}
				RECT labelRect{ std::min<LONG>(segment.rect.right, static_cast<LONG>(box.right) + gap), segment.rect.top,
					segment.rect.right, segment.rect.bottom };
				::SetTextColor(dc, color);
				::DrawTextW(dc, band.name.c_str(), static_cast<int>(band.name.size()), &labelRect,
					DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
				continue;
			}
			if (hoveredSegment == index + 1) {
				const HBRUSH brush = ::CreateSolidBrush(palette.raised.ToColorRef());
				if (brush != nullptr) { ::FillRect(dc, &segment.rect, brush); ::DeleteObject(brush); }
			}
			const RECT content{ segment.rect.left + segment.horizontalPadding, segment.rect.top,
				segment.rect.right - segment.horizontalPadding, segment.rect.bottom };
			icons::DrawLabelRuns(dc, segment.runs, content, iconSide, palette.primaryText.ToColorRef(), GlyphFonts());
		}
		if (!band.count.empty() && bandCountRect.right > bandCountRect.left) {
			::SetTextColor(dc, palette.descriptionText.ToColorRef());
			RECT count = bandCountRect;
			::DrawTextW(dc, band.count.c_str(), static_cast<int>(band.count.size()), &count,
				DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		}
	}
	[[nodiscard]] std::wstring ResolveViewTitle(EScmTextKey key, std::wstring_view fallback) const
	{
		if (text) {
			if (std::wstring resolved = text(key, {}); !resolved.empty()) return resolved;
		}
		return std::wstring(fallback);
	}
	//! Upstream's pane header: a twistie, then the title. The chevron is the same
	//! pair the resource-group headers already use, so one gesture reads the same
	//! way everywhere in this view.
	void PaintViewHeader(HDC dc, RECT bounds, EScmTextKey key, std::wstring_view fallback,
		bool collapsed, LONG actionsLeft = 0)
	{
		RECT client{};
		if (window) ::GetClientRect(window, &client);
		bool separator = bounds.top > client.top;
		if (actionsLeft > bounds.left) {
			if (separator) {
				const auto previous = ::SetDCBrushColor(dc, palette.border.ToColorRef());
				const RECT line{ bounds.left, bounds.top, bounds.right, bounds.top + 1 };
				::FillRect(dc, &line, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
				::SetDCBrushColor(dc, previous);
				separator = false;
			}
			// Only the title clips to the action bar. The section boundary
			// runs beneath the whole row, including the toolbar.
			bounds.right = std::max(bounds.left, actionsLeft - icons::ScaleDip(4, dpi));
		}
		const std::wstring title = ResolveViewTitle(key, fallback);
		viewcontainer::PaintViewPaneHeader(dc, bounds, title, collapsed, separator, dpi, palette);
	}
	void PaintGraph(HDC dc)
	{
		if (!GraphFrameVisible()) return;
		PaintViewHeader(dc, GraphHeaderBounds(), EScmTextKey::GraphTitle, L"Graph", graphCollapsed,
			graphHeaderActionsLeft);
		if (graphCollapsed) return;
		RECT body = GraphBodyBounds();
		if (body.right <= body.left || body.bottom <= body.top) return;
		// With a history to show the body belongs to the graph list, which paints
		// its own rows; a frame here would give this section a border the change
		// list above it does not have.
		if (graphPresentation.status == EScmGraphPresentationStatus::Available) return;
		const std::wstring message =
			ResolveViewTitle(EScmTextKey::GraphUnavailable, L"Graph view is not available yet.");
		if (message.empty()) return;
		const int inset = icons::ScaleDip(kRowInsetDip, dpi);
		::InflateRect(&body, -inset, -1);
		if (body.right <= body.left || body.bottom <= body.top) return;
		::SetTextColor(dc, palette.descriptionText.ToColorRef());
		::DrawTextW(dc, message.c_str(), static_cast<int>(message.size()), &body,
			DT_CENTER | DT_VCENTER | DT_WORDBREAK | DT_NOPREFIX);
	}
	//! Take the worker's history page and rebuild the swimlane model from it. The
	//! rows are derived here and nowhere else, so what the list draws and what the
	//! model computed cannot drift.
	void ApplyHistory(std::vector<GitHistoryItem> items, bool read)
	{
		if (!read) {
			if (history.empty() && graphPresentation.status == EScmGraphPresentationStatus::Unavailable) return;
			history.clear();
			graphRows.clear();
			graphPresentation.status = EScmGraphPresentationStatus::Unavailable;
		} else {
			if (items == history && graphPresentation.status == EScmGraphPresentationStatus::Available) return;
			history = std::move(items);
			graphRows = BuildScmHistoryGraph(history);
			graphPresentation.status = EScmGraphPresentationStatus::Available;
		}
		PopulateGraph();
		LayoutGraphList();
		if (window) ::InvalidateRect(window, nullptr, FALSE);
	}
	void PopulateGraph()
	{
		if (!graphList) return;
		const bool suspendRedraw = ::IsWindowVisible(graphList) != FALSE;
		if (suspendRedraw) ::SendMessageW(graphList, WM_SETREDRAW, FALSE, 0);
		::SendMessageW(graphList, LB_RESETCONTENT, 0, 0);
		for (const auto& item : history) {
			::SendMessageW(graphList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.subject.c_str()));
		}
		::SendMessageW(graphList, LB_SETITEMHEIGHT, 0, icons::ScaleDip(kGraphRowHeightDip, dpi));
		if (!deferChildRepaint) {
			if (suspendRedraw) ::SendMessageW(graphList, WM_SETREDRAW, TRUE, 0);
			// Outside a multi-surface result transaction this is the complete state
			// transition, so the Graph can be presented immediately.
			::RedrawWindow(graphList, nullptr, nullptr,
				RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
		} else if (suspendRedraw) graphRedrawDeferred = true;
		UpdateGraphScrollbar();
	}
	//! `%at` is seconds since the epoch, rendered here in local time.
	[[nodiscard]] static std::wstring FormatHistoryDate(std::int64_t timestamp)
	{
		if (timestamp <= 0) return {};
		const auto value = static_cast<__time64_t>(timestamp);
		tm parts{};
		if (::_localtime64_s(&parts, &value) != 0) return {};
		wchar_t buffer[32]{};
		const int written = ::swprintf(buffer, _countof(buffer), L"%04d/%02d/%02d",
			parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday);
		if (written <= 0) return {};
		return std::wstring(buffer, static_cast<std::size_t>(written));
	}
	//! One history row: the swimlanes, the subject and author, then ref badges.
	void PaintGraphRow(HDC dc, int index, const RECT& bounds, UINT itemState)
	{
		if (index < 0 || static_cast<std::size_t>(index) >= history.size()) return;
		if (static_cast<std::size_t>(index) >= graphRows.size()) return;
		const auto& item = history[static_cast<std::size_t>(index)];
		const auto& row = graphRows[static_cast<std::size_t>(index)];
		const int previousBackgroundMode = ::SetBkMode(dc, TRANSPARENT);
		const bool selected = (itemState & ODS_SELECTED) != 0;
		const bool activeSelection = selected && ::GetFocus() == graphList;
		const auto surface = activeSelection ? palette.listActiveSelectionBackground
			: selected ? palette.raised : palette.sideBar;
		const COLORREF background = surface.ToColorRef();
		const HBRUSH brush = ::CreateSolidBrush(background);
		if (brush != nullptr) { ::FillRect(dc, &bounds, brush); ::DeleteObject(brush); }
		std::array<COLORREF, kScmGraphColorCount> laneColors{};
		std::ranges::transform(kGraphLaneColors, laneColors.begin(), [surface](theme::ThemeColor color) {
			return ReadableScmColor(color, surface, 3.0).ToColorRef();
		});
		const auto laneColor = [&](std::size_t index) { return laneColors[index % laneColors.size()]; };

		const int inset = icons::ScaleDip(kRowInsetDip, dpi);
		const int lane = icons::ScaleDip(kGraphLaneWidthDip, dpi);
		const LONG middle = (bounds.top + bounds.bottom) / 2;
		// Upstream's `drawCircle` puts lane `n` at `SWIMLANE_WIDTH * (n + 1)`, so the
		// first lane sits one whole swimlane in from the graph's left edge rather than
		// half of one.
		const auto laneX = [&](std::size_t position) {
			return static_cast<LONG>(bounds.left + inset + static_cast<LONG>(position + 1) * lane);
		};
		// Upstream's `renderSCMHistoryItemGraph` draws SVG paths, not bare vertical
		// lines: a lane that changes position curves into its new one, and every parent
		// after the first gets an explicit connector out of the commit's circle. Without
		// those two a merge is invisible -- the rows read as unrelated columns.
		// `gx(k)` is upstream's `SWIMLANE_WIDTH * k`, so lane `n` is centred on `gx(n + 1)`.
		const LONG curve = icons::ScaleDip(5, dpi); // upstream `SWIMLANE_CURVE_RADIUS`
		const auto gx = [&](std::size_t k) {
			return static_cast<LONG>(bounds.left + inset + static_cast<LONG>(k) * lane);
		};
		LONG penX = 0;
		LONG penY = 0;
		const auto moveTo = [&](LONG x, LONG y) { penX = x; penY = y; ::MoveToEx(dc, x, y, nullptr); };
		const auto lineTo = [&](LONG x, LONG y) { penX = x; penY = y; (void)::LineTo(dc, x, y); };
		// One `A r r 0 0 s` quarter turn. Both of its tangents are axis-aligned, so the
		// arc is the cubic Bezier whose control points sit 0.5523 of the way from each
		// end towards the corner those tangents meet at -- the standard quarter-circle
		// approximation, which GDI can draw directly and `Arc` cannot express as
		// conveniently from a current position.
		const auto arcTo = [&](LONG x, LONG y, LONG cornerX, LONG cornerY) {
			const auto toward = [](LONG from, LONG to) {
				return static_cast<LONG>(from + (to - from) * 5523 / 10000);
			};
			const POINT points[3]{
				{ toward(penX, cornerX), toward(penY, cornerY) },
				{ toward(x, cornerX), toward(y, cornerY) },
				{ x, y },
			};
			(void)::PolyBezierTo(dc, points, 3);
			penX = x;
			penY = y;
		};
		const auto stroke = [&](std::size_t color, const auto& path) {
			const HPEN pen = ::CreatePen(PS_SOLID, std::max(1, icons::ScaleDip(1, dpi)), laneColor(color));
			if (pen == nullptr) return;
			const HGDIOBJ previousPen = ::SelectObject(dc, pen);
			path();
			::SelectObject(dc, previousPen);
			::DeleteObject(pen);
		};

		const auto& inputLanes = row.inputSwimlanes;
		const auto& output = row.outputSwimlanes;
		constexpr std::size_t kNoLane = static_cast<std::size_t>(-1);
		std::size_t inputIndex = kNoLane;
		for (std::size_t laneIndex = 0; laneIndex < inputLanes.size(); ++laneIndex) {
			if (inputLanes[laneIndex].id == item.id) {
				inputIndex = laneIndex;
				break;
			}
		}
		// Upstream: the commit sits on whichever lane was waiting for it, or on a new
		// lane just past the right-hand end when nothing was.
		const std::size_t circleIndex = inputIndex != kNoLane ? inputIndex : inputLanes.size();
		const std::size_t circleColorIndex =
			circleIndex < output.size()  ? output[circleIndex].colorIndex
			: circleIndex < inputLanes.size() ? inputLanes[circleIndex].colorIndex
			                             : row.circleColorIndex;

		std::size_t outputIndex = 0;
		for (std::size_t laneIndex = 0; laneIndex < inputLanes.size(); ++laneIndex) {
			const std::size_t color = inputLanes[laneIndex].colorIndex;
			if (inputLanes[laneIndex].id == item.id) {
				// A second lane arriving at this same commit: it turns into the circle
				// instead of continuing down. This is a merge's incoming side, `/` then `-`.
				if (laneIndex != circleIndex) {
					stroke(color, [&] {
						moveTo(gx(laneIndex + 1), bounds.top);
						arcTo(gx(laneIndex), middle, gx(laneIndex + 1), middle);
						lineTo(gx(circleIndex + 1), middle);
					});
				} else {
					++outputIndex;
				}
				continue;
			}
			if (outputIndex >= output.size() || inputLanes[laneIndex].id != output[outputIndex].id) continue;
			if (laneIndex == outputIndex) {
				stroke(color, [&] {
					moveTo(gx(laneIndex + 1), bounds.top);
					lineTo(gx(laneIndex + 1), bounds.bottom);
				});
			} else {
				// The lane shifted left because a lane to its left ended here. Upstream
				// draws `|` down to y=6, a curve, the horizontal run, a second curve, `|`.
				stroke(color, [&] {
					moveTo(gx(laneIndex + 1), bounds.top);
					lineTo(gx(laneIndex + 1), bounds.top + icons::ScaleDip(6, dpi));
					arcTo(gx(laneIndex + 1) - curve, middle, gx(laneIndex + 1), middle);
					lineTo(gx(outputIndex + 1) + curve, middle);
					arcTo(gx(outputIndex + 1), middle + curve, gx(outputIndex + 1), middle);
					lineTo(gx(outputIndex + 1), bounds.bottom);
				});
			}
			++outputIndex;
		}

		// Every parent after the first: the `-` out of the circle and the `\` that turns
		// down into that parent's own lane, drawn in the parent's colour. This is the
		// stroke that makes a merge readable, and the one this row had no equivalent of.
		for (std::size_t parent = 1; parent < item.parentIds.size(); ++parent) {
			std::size_t parentLane = kNoLane;
			for (std::size_t laneIndex = output.size(); laneIndex-- > 0;) {
				if (output[laneIndex].id == item.parentIds[parent]) {
					parentLane = laneIndex;
					break;
				}
			}
			if (parentLane == kNoLane) continue;
			stroke(output[parentLane].colorIndex, [&] {
				moveTo(gx(parentLane), middle);
				arcTo(gx(parentLane + 1), bounds.bottom, gx(parentLane + 1), middle);
				moveTo(gx(parentLane), middle);
				lineTo(gx(circleIndex + 1), middle);
			});
		}

		// `|` into the circle and `|` out of it, each in its own end's colour.
		if (inputIndex != kNoLane) {
			stroke(inputLanes[inputIndex].colorIndex, [&] {
				moveTo(gx(circleIndex + 1), bounds.top);
				lineTo(gx(circleIndex + 1), middle);
			});
		}
		if (!item.parentIds.empty()) {
			stroke(circleColorIndex, [&] {
				moveTo(gx(circleIndex + 1), middle);
				lineTo(gx(circleIndex + 1), bounds.bottom);
			});
		}

		// The three node shapes are upstream's own: HEAD is `CIRCLE_RADIUS + 3` with a
		// `CIRCLE_STROKE_WIDTH` hole, a multi-parent commit is `CIRCLE_RADIUS + 2`, and
		// every other commit is `CIRCLE_RADIUS + 1`. Direct2D owns the circles so the
		// small diagonal edge pixels are antialiased like the SVG renderer.
		const COLORREF circleColor = laneColor(circleColorIndex);
		const LONG circleX = gx(circleIndex + 1);
		const bool isHead = std::ranges::any_of(item.refs, [](const GitHistoryRef& ref) {
			return ref.kind == EGitHistoryRefKind::Head;
		});
		const bool isMerge = item.parentIds.size() > 1;
		const int outerRadius = icons::ScaleDip(
			isHead ? kGraphCircleRadiusDip + 3
			: isMerge ? kGraphCircleRadiusDip + 2
			          : kGraphCircleRadiusDip + 1, dpi);
		const int strokeWidth = icons::ScaleDip(kGraphCircleStrokeWidthDip, dpi);
		const int innerRadius = icons::ScaleDip(kGraphCircleStrokeWidthDip, dpi);
		const int innerMergeRadius = icons::ScaleDip(kGraphCircleRadiusDip - 1, dpi);
		const int headInnerStrokeWidth = icons::ScaleDip(kGraphCircleRadiusDip, dpi);
		const auto disc = [&](int radius, COLORREF fillColor, int outlineWidth) {
			const HBRUSH fill = ::CreateSolidBrush(fillColor);
			const HPEN pen = ::CreatePen(PS_SOLID, std::max(1, outlineWidth), background);
			if (fill != nullptr && pen != nullptr) {
				const HGDIOBJ previousBrush = ::SelectObject(dc, fill);
				const HGDIOBJ previousPen = ::SelectObject(dc, pen);
				::Ellipse(dc, circleX - radius, middle - radius,
					circleX + radius + 1, middle + radius + 1);
				::SelectObject(dc, previousPen);
				::SelectObject(dc, previousBrush);
			}
			if (pen != nullptr) ::DeleteObject(pen);
			if (fill != nullptr) ::DeleteObject(fill);
		};
		if (!graphShapePainter.PaintNode(dc, bounds, circleX, middle,
			outerRadius, strokeWidth, innerRadius, innerMergeRadius, headInnerStrokeWidth,
			isHead, isMerge, circleColor, background)) {
			if (isHead) {
				disc(outerRadius, circleColor, strokeWidth);
				disc(innerRadius, background, headInnerStrokeWidth);
			} else if (isMerge) {
				disc(outerRadius, circleColor, strokeWidth);
				disc(innerMergeRadius, circleColor, strokeWidth);
			} else {
				disc(outerRadius, circleColor, strokeWidth);
			}
		}

		const std::size_t lanes = std::max<std::size_t>(1,
			std::max(row.inputSwimlanes.size(), row.outputSwimlanes.size()));
		LONG cursor = laneX(lanes) + icons::ScaleDip(4, dpi);
		const LONG contentRight = bounds.right - std::max(inset, controls::OverlayScrollbarThickness(dpi));
		const COLORREF textColor = (activeSelection ? palette.listActiveSelectionForeground : palette.primaryText).ToColorRef();
		const COLORREF mutedColor = ScmDescriptionColor(palette, surface, activeSelection);
		const int iconSide = icons::ScaleDip(12, dpi);

		// Upstream's row is the graph, then one `IconLabel` whose label is the subject
		// and whose description is the author, then the badge container -- so a ref
		// badge trails the text. Cap their combined width to give the subject
		// priority in a narrow native sidebar.
		struct GraphBadge final {
			std::vector<icons::SLabelRun> runs;
			LONG width{};
			EGitHistoryRefKind kind{};
		};
		std::vector<GraphBadge> badges;
		const LONG badgePadding = icons::ScaleDip(3, dpi);
		const LONG badgeGap = icons::ScaleDip(4, dpi);
		const LONG minimumBadgeWidth = iconSide + 2 * badgePadding;
		const LONG badgeBudget = std::max(0L, (contentRight - cursor) / 3);
		const LONG maximumNamedBadgeWidth = icons::ScaleDip(64, dpi);
		LONG badgesWidth = 0;
		for (const auto& ref : item.refs) {
			if (ref.name.empty()) continue;
			const LONG available = badgeBudget - badgesWidth - badgeGap;
			if (available < minimumBadgeWidth) break;
			GraphBadge badge{ ParseRuns(GraphRefIcon(ref.kind)), minimumBadgeWidth, ref.kind };
			if (badges.empty() && available >= minimumBadgeWidth + icons::ScaleDip(20, dpi)) {
				// A literal ref name cannot introduce codicon runs.
				badge.runs.push_back({ .text = L" " + ref.name });
				badge.width = std::min({ static_cast<LONG>(icons::MeasureLabelRuns(dc, badge.runs, iconSide))
					+ 2 * badgePadding, available, maximumNamedBadgeWidth });
			}
			badgesWidth += badge.width + badgeGap;
			badges.push_back(std::move(badge));
		}
		const LONG textRight = std::max<LONG>(cursor, contentRight - badgesWidth);

		const auto drawRun = [&](std::wstring_view text, COLORREF color) {
			if (text.empty() || cursor >= textRight) return;
			SIZE extent{};
			(void)::GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &extent);
			RECT area{ cursor, bounds.top, textRight, bounds.bottom };
			::SetTextColor(dc, color);
			::DrawTextW(dc, text.data(), static_cast<int>(text.size()), &area,
				DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
			cursor = std::min<LONG>(textRight, cursor + extent.cx);
		};
		drawRun(item.subject, textColor);
		if (!item.authorName.empty()) {
			cursor = std::min<LONG>(textRight, cursor + icons::ScaleDip(6, dpi));
			drawRun(item.authorName, mutedColor);
		}

		cursor += badgeGap;
		for (const auto& badge : badges) {
			const LONG right = cursor + badge.width;
			if (right > contentRight) break;
			RECT box{ cursor, bounds.top + icons::ScaleDip(3, dpi), right,
				bounds.bottom - icons::ScaleDip(3, dpi) };
			// Upstream gives the checked-out ref charts.blue and the remote ref
			// charts.purple. Ordinary refs use the neutral badge colors.
			auto badgeColor = theme::CompositeThemeColor({ 128, 128, 128, 0x40 }, surface);
			auto badgeInk = activeSelection ? palette.listActiveSelectionForeground : palette.primaryText;
			const bool light = RelativeLuminance(palette.sideBar) >= 0.5;
			if (badge.kind == EGitHistoryRefKind::Head || badge.kind == EGitHistoryRefKind::RemoteBranch) {
				badgeColor = badge.kind == EGitHistoryRefKind::Head
					? (light ? theme::ThemeColor{ 0x00, 0x63, 0xD3 } : theme::ThemeColor{ 0x59, 0xA4, 0xF9 })
					: (light ? theme::ThemeColor{ 0x65, 0x2D, 0x90 } : theme::ThemeColor{ 0xB1, 0x80, 0xD7 });
				badgeInk = palette.bottomPanel;
			}
			if (!graphShapePainter.PaintBadge(dc, box, badgeColor.ToColorRef())) {
				PaintScmBadge(dc, box, badgeColor.ToColorRef());
			}
			RECT label{ box.left + badgePadding, bounds.top, right - badgePadding, bounds.bottom };
			icons::DrawLabelRuns(dc, badge.runs, label, iconSide,
				ReadableScmColor(badgeInk, badgeColor, 4.5).ToColorRef(), GlyphFonts());
			cursor = right + badgeGap;
		}
		::SetBkMode(dc, previousBackgroundMode);
	}
	//! Which section header the pointer is over: 1 Repositories, 2 Changes,
	//! 3 Graph, 0 none. A header that is not rendered is never hit.
	[[nodiscard]] int SectionHeaderAt(POINT point) const
	{
		if (band.visible) {
			RECT bounds = RepositoriesHeaderBounds();
			if (::PtInRect(&bounds, point)) return 1;
		}
		if (ChangesHeaderVisible()) {
			RECT bounds = ChangesHeaderBounds();
			if (::PtInRect(&bounds, point)) return 2;
		}
		if (GraphFrameVisible()) {
			RECT bounds = GraphHeaderBounds();
			if (::PtInRect(&bounds, point)) return 3;
		}
		return 0;
	}
	bool ToggleSectionAt(POINT point)
	{
		// A header action lies inside the header rectangle, so it has to be tried
		// first: otherwise pressing Refresh would collapse the pane instead.
		if (SegmentIndexAt(point) != 0) return false;
		switch (SectionHeaderAt(point)) {
		case 1: repositoriesCollapsed = !repositoriesCollapsed; break;
		case 2: changesCollapsed = !changesCollapsed; break;
		case 3: graphCollapsed = !graphCollapsed; break;
		default: return false;
		}
		RelayoutStack(true);
		return true;
	}
	//! Every band moved, so every band is laid out again. Collapsing one section
	//! moves the input, the button, both lists, and the welcome content.
	void RelayoutStack(bool publish = false)
	{
		const bool previousDefer = deferChildRepaint;
		deferChildRepaint = true;
		LayoutBand();
		LayoutInput();
		LayoutActionButton();
		LayoutList();
		LayoutWelcome();
		deferChildRepaint = previousDefer;
		if (window && !previousDefer) {
			// Invalidate the complete stack once, after all sibling HWNDs have their
			// final rectangles. Do not erase first: every SCM surface paints its own
			// background and an erase pass exposes a blank intermediate frame.
			// A header gesture owns this frame. During a page switch the host
			// publishes the frame after its title and all pages have settled.
			::RedrawWindow(window, nullptr, nullptr,
				RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN | (publish ? RDW_UPDATENOW : 0));
		}
	}
	//! The Changes/Graph boundary's drag handle. It is an overlay band, exactly as
	//! upstream's `.monaco-sash` is, so it consumes no layout space.
	[[nodiscard]] RECT SashBounds() const
	{
		return ViewBounds(ViewStack().sash);
	}
	[[nodiscard]] bool PointInSash(POINT point) const
	{
		RECT bounds = SashBounds();
		if (bounds.bottom <= bounds.top) return false;
		return ::PtInRect(&bounds, point) != FALSE;
	}
	bool BeginSashDrag(POINT point)
	{
		if (!window || !PointInSash(point)) return false;
		draggingSash = true;
		sashDragOriginY = point.y;
		sashDragOriginDip = std::max(kGraphMinimumBodyHeightDip, graphBodyDip);
		::SetCapture(window);
		return true;
	}
	void UpdateSashDrag(POINT point)
	{
		if (!draggingSash) return;
		// Dragging upwards grows the Graph, because the boundary is its top edge.
		// The delta is measured against the drag's own origin rather than the
		// previous message, so repeated rounding cannot accumulate.
		const int deltaPixels = sashDragOriginY - point.y;
		const int scale = static_cast<int>(dpi == 0 ? 96 : dpi);
		const int next = std::max(kGraphMinimumBodyHeightDip,
			sashDragOriginDip + ::MulDiv(deltaPixels, 96, scale));
		if (next == graphBodyDip) return;
		graphBodyDip = next;
		RelayoutStack();
	}
	void EndSashDrag()
	{
		if (!draggingSash) return;
		draggingSash = false;
		::ReleaseCapture();
	}
	[[nodiscard]] RECT WelcomeBounds() const
	{
		return ViewBounds(ViewStack().changesBody);
	}
	//! Recompute upstream's `viewsWelcome` choice from the same providers count
	//! already read for `openRepositoryCount` and the explicit workspace state
	//! projected by the composition root.
	void RebuildWelcome()
	{
		const auto previous = welcomeModel;
		if (remoteSource) {
			welcomeModel = {};
			if (openRepositoryCount == 0) {
				welcomeModel.content = EGitScmWelcomeContent::RemoteUnavailable;
				welcomeModel.message = RemoteNotice();
				if (remoteEpoch && !statusRequest) {
					if (remoteView && !remoteSource->GitAuthorized() && !RemoteBusy()) {
						welcomeModel.actions.push_back({
							RemoteActionLabel(LinuxAction::Authorize), "sakura.remote.enableGit", "[]" });
					}
					welcomeModel.actions.push_back({
						ResolveViewTitle(EScmTextKey::GitRefreshToolbar, L"Refresh"), "git.refresh", "[]" });
				}
			}
		}
		else welcomeModel = BuildGitScmWelcomeModel(
			welcomeWorkspaceState, openRepositoryCount != 0, text, execution);
		if (welcomeModel == previous) return;
		hoveredWelcomeSegment = 0;
		// The empty resource list and the welcome content occupy the same region
		// and are mutually exclusive, exactly as upstream's tree body and its
		// `viewsWelcome` overlay are: showing both would draw an "open a folder"
		// prompt over rows that do not exist.
		LayoutList();
		LayoutWelcome();
		if (window) ::InvalidateRect(window, nullptr, FALSE);
	}
	void HideWelcomeDetails()
	{
		if (welcomeDetailsButton == nullptr) return;
		if (::GetFocus() == welcomeDetailsButton && window != nullptr) {
			::SetFocus(list != nullptr && ::IsWindowVisible(list) ? list : window);
		}
		::ShowWindow(welcomeDetailsButton, SW_HIDE);
		welcomeDetailsHovered = false;
	}
	//! ViewWelcome is a top-flow flex column: its content starts one `em` below
	//! the view body, each direct child gets a one-`em` block-start margin, and
	//! the action container is a centered column capped at 300px.
	void LayoutWelcome()
	{
		welcomeSegments.clear();
		welcomeMessageRect = RECT{};
		if (!window || welcomeModel.content == EGitScmWelcomeContent::None) {
			HideWelcomeDetails();
			return;
		}
		const RECT body = WelcomeBounds();
		const int inset = views::WelcomeHorizontalInset(dpi);
		const LONG availableWidth = std::max<LONG>(0, body.right - body.left - 2 * inset);
		const LONG messageLeft = body.left + inset;
		const LONG messageRight = body.right - inset;
		const LONG buttonWidth = views::WelcomeButtonColumnWidth(static_cast<int>(availableWidth), dpi);
		const LONG buttonLeft = messageLeft + (availableWidth - buttonWidth) / 2;
		const LONG buttonRight = buttonLeft + buttonWidth;
		const LONG top = body.top;
		const LONG bottom = std::max(top, body.bottom);
		if (messageRight <= messageLeft || buttonRight <= buttonLeft || bottom <= top) {
			HideWelcomeDetails();
			return;
		}

		const HDC dc = ::GetDC(window);
		if (dc == nullptr) {
			HideWelcomeDetails();
			return;
		}
		const HGDIOBJ previousFont = font.Get() == nullptr ? nullptr : ::SelectObject(dc, font.Get());

		TEXTMETRICW metrics{};
		(void)::GetTextMetricsW(dc, &metrics);
		const LONG em = std::max<LONG>(1, metrics.tmHeight);
		RECT messageRect{ messageLeft, 0, messageRight, 0 };
		if (!welcomeModel.message.empty()) {
			::DrawTextW(dc, welcomeModel.message.c_str(), static_cast<int>(welcomeModel.message.size()),
				&messageRect, DT_LEFT | DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
		}
		const LONG messageHeight = messageRect.bottom - messageRect.top;

		// `.monaco-text-button` fixes its own font-size and line-height, so the
		// box does not grow with the label's font.
		const LONG buttonHeight = views::WelcomeButtonHeight(dpi);

		struct WelcomeButton {
			std::wstring label;
			std::string command;
			std::string argumentsJson;
			EGitScmWelcomeActionKind kind{ EGitScmWelcomeActionKind::Command };
		};
		std::vector<WelcomeButton> buttons;
		for (const auto& action : welcomeModel.actions) {
			if (action.label.empty()
				|| (action.kind == EGitScmWelcomeActionKind::Command && action.command.empty())) continue;
			buttons.push_back(WelcomeButton{ action.label, action.command, action.argumentsJson, action.kind });
		}

		LONG cursorTop = top + em;
		if (messageHeight > 0) {
			messageRect.top = cursorTop;
			messageRect.bottom = cursorTop + messageHeight;
			welcomeMessageRect = messageRect;
			cursorTop = messageRect.bottom;
		}
		if (!buttons.empty()) cursorTop += em;
		for (auto& button : buttons) {
			WelcomeSegment segment;
			segment.rect = RECT{ buttonLeft, cursorTop, buttonRight, cursorTop + buttonHeight };
			segment.label = std::move(button.label);
			segment.command = std::move(button.command);
			segment.argumentsJson = std::move(button.argumentsJson);
			segment.kind = button.kind;
			welcomeSegments.push_back(std::move(segment));
			cursorTop += buttonHeight + em;
		}

		if (previousFont != nullptr) ::SelectObject(dc, previousFont);
		::ReleaseDC(window, dc);
		const auto details = std::ranges::find(welcomeSegments,
			EGitScmWelcomeActionKind::OpenTroubleshootingGuide, &WelcomeSegment::kind);
		if (welcomeDetailsButton == nullptr || details == welcomeSegments.end()
			|| details->rect.top < body.top || details->rect.bottom > body.bottom) {
			HideWelcomeDetails();
			return;
		}
		if (welcomeDetailsText != details->label) {
			welcomeDetailsText = details->label;
			if (!::SetWindowTextW(welcomeDetailsButton, welcomeDetailsText.c_str())) {
				HideWelcomeDetails();
				return;
			}
		}
		const auto& rect = details->rect;
		if (!::SetWindowPos(welcomeDetailsButton, nullptr, rect.left, rect.top,
			rect.right - rect.left, rect.bottom - rect.top,
			SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS | SWP_NOREDRAW | SWP_SHOWWINDOW)) {
			HideWelcomeDetails();
		} else {
			::InvalidateRect(welcomeDetailsButton, nullptr, FALSE);
		}
	}
	void PaintWelcomeButton(HDC dc, const RECT& rect, std::wstring_view label,
		bool hovered, bool focused) const
	{
		if (rect.right <= rect.left || rect.bottom <= rect.top) return;
		const COLORREF background =
			(hovered ? palette.buttonHoverBackground : palette.buttonBackground).ToColorRef();
		const HBRUSH brush = ::CreateSolidBrush(background);
		const HPEN border = ::CreatePen(PS_SOLID, 1, background);
		if (brush != nullptr && border != nullptr) {
			const HGDIOBJ previousBrush = ::SelectObject(dc, brush);
			const HGDIOBJ previousPen = ::SelectObject(dc, border);
			const int radius = views::WelcomeButtonCornerRadius(dpi);
			::RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
			::SelectObject(dc, previousPen);
			::SelectObject(dc, previousBrush);
		} else {
			::SetDCBrushColor(dc, background);
			::FillRect(dc, &rect, reinterpret_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
		}
		if (border != nullptr) ::DeleteObject(border);
		if (brush != nullptr) ::DeleteObject(brush);
		::SetBkMode(dc, TRANSPARENT);
		::SetTextColor(dc, palette.buttonForeground.ToColorRef());
		RECT labelRect = rect;
		::DrawTextW(dc, label.data(), static_cast<int>(label.size()), &labelRect,
			DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		if (focused) {
			RECT focus = rect;
			::InflateRect(&focus, -2, -2);
			::DrawFocusRect(dc, &focus);
		}
	}
	void DrawWelcomeDetails(const DRAWITEMSTRUCT& draw) const
	{
		const HGDIOBJ previousFont = font.Get() ? ::SelectObject(draw.hDC, font.Get()) : nullptr;
		PaintWelcomeButton(draw.hDC, draw.rcItem, welcomeDetailsText,
			welcomeDetailsHovered || (draw.itemState & ODS_SELECTED) != 0,
			(draw.itemState & ODS_FOCUS) != 0);
		if (previousFont != nullptr) ::SelectObject(draw.hDC, previousFont);
	}
	void PaintWelcome(HDC dc)
	{
		if (welcomeModel.content == EGitScmWelcomeContent::None) return;
		if (welcomeMessageRect.right > welcomeMessageRect.left && !welcomeModel.message.empty()) {
			::SetTextColor(dc, palette.primaryText.ToColorRef());
			RECT message = welcomeMessageRect;
			::DrawTextW(dc, welcomeModel.message.c_str(), static_cast<int>(welcomeModel.message.size()),
			&message, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
		}
		for (std::size_t index = 0; index < welcomeSegments.size(); ++index) {
			const auto& segment = welcomeSegments[index];
			if (segment.kind == EGitScmWelcomeActionKind::OpenTroubleshootingGuide) continue;
			PaintWelcomeButton(dc, segment.rect, segment.label, hoveredWelcomeSegment == index + 1, false);
		}
	}
	//! Counts and resource letters share a gutter beside the scrollbar.
	[[nodiscard]] RECT RowDecorationBounds(const RECT& bounds, LONG textWidth = 0) const
	{
		const LONG right = std::max(bounds.left,
			bounds.right - controls::OverlayScrollbarThickness(dpi) - icons::ScaleDip(3, dpi));
		const LONG width = std::max(static_cast<LONG>(icons::ScaleDip(22, dpi)),
			textWidth + 2 * icons::ScaleDip(4, dpi));
		return RECT{ std::max(bounds.left, right - width), bounds.top, right, bounds.bottom };
	}
	[[nodiscard]] RECT GroupCountBounds(HDC dc, const RECT& bounds, const std::wstring& count) const
	{
		SIZE extent{};
		::GetTextExtentPoint32W(dc, count.c_str(), static_cast<int>(count.size()), &extent);
		return RowDecorationBounds(bounds, extent.cx);
	}
	//! `scm/resourceGroup/context`'s `inline` group starts left of the count.
	//! Paint and hit testing use these same action rectangles.
	[[nodiscard]] std::vector<GroupRowAction> GroupRowActions(HDC dc, const ScmRow& row,
		const RECT& bounds) const
	{
		std::vector<GroupRowAction> actions;
		if (remoteSource || !row.header || !row.group) return actions;
		// `mixed` is the `git.untrackedChanges` value this product publishes, and
		// it is the same value the row's context menu is built with.
		const auto built = BuildGitResourceGroupInlineActions(*row.group, EUntrackedChangesPolicy::Mixed);
		if (built.empty()) return actions;
		const int iconSide = icons::ScaleDip(16, dpi);
		const int actionInset = icons::ScaleDip(kActionInsetDip, dpi);
		const int width = iconSide + 2 * actionInset;
		LONG right = GroupCountBounds(dc, bounds, std::to_wstring(row.resourceCount)).left - icons::ScaleDip(4, dpi);
		for (auto entry = built.rbegin(); entry != built.rend(); ++entry) {
			const LONG left = right - width;
			if (left <= bounds.left) break;
			GroupRowAction action;
			action.rect = RECT{ left, bounds.top, right, bounds.bottom };
			action.icon = StripCodiconWrapper(entry->icon);
			action.command = entry->commandId;
			action.tooltip = entry->tooltip;
			actions.push_back(std::move(action));
			right = left;
		}
		std::ranges::reverse(actions);
		return actions;
	}
	//! Run a group row's inline action. Returns false when the press was not on
	//! one, which leaves the row's own collapse gesture in charge.
	bool InvokeGroupRowActionAt(int index, POINT point)
	{
		if (index < 0 || static_cast<std::size_t>(index) >= rows.size()) return false;
		const auto& row = rows[static_cast<std::size_t>(index)];
		if (!row.header) return false;
		RECT bounds{};
		if (::SendMessageW(list, LB_GETITEMRECT, index, reinterpret_cast<LPARAM>(&bounds)) == LB_ERR) {
			return false;
		}
		const HDC dc = ::GetDC(list);
		if (dc == nullptr) return false;
		const HGDIOBJ previousFont = font.Get() == nullptr ? nullptr : ::SelectObject(dc, font.Get());
		const auto actions = GroupRowActions(dc, row, bounds);
		if (previousFont != nullptr) ::SelectObject(dc, previousFont);
		::ReleaseDC(list, dc);
		for (const auto& action : actions) {
			if (!::PtInRect(&action.rect, point)) continue;
			if (action.command.empty() || !runCommand) return false;
			// Upstream's group-scoped commands take the group itself, which the
			// executor resolves; the row's own context menu dispatches the same way.
			(void)RunCommand(action.command, {});
			return true;
		}
		return false;
	}
	void ToggleGroupAt(int index)
	{
		if (index < 0 || static_cast<std::size_t>(index) >= rows.size() || !rows[index].header) return;
		const std::string key = rows[index].groupKey;
		if (key.empty()) return;
		if (!collapsedGroups.insert(key).second) collapsedGroups.erase(key);
		PublishAndRender(!remoteSource);
		if (list == nullptr) return;
		for (std::size_t rowIndex = 0; rowIndex < rows.size(); ++rowIndex) {
			if (rows[rowIndex].header && rows[rowIndex].groupKey == key) {
				(void)::SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(rowIndex), 0);
				break;
			}
		}
	}

	[[nodiscard]] RECT RemoteStageButton(const ScmRow& row, const RECT& bounds) const
	{
		if (!remoteView || !remoteView->nativeStatus || remoteView->needsRefresh || !row.group
			|| row.header || row.remotePath.empty() || RemoteBusy() || !remoteSource->GitAuthorized()) return {};
		const LONG right = RowDecorationBounds(bounds).left - icons::ScaleDip(2, dpi);
		return RECT{ std::max(bounds.left, right - icons::ScaleDip(22, dpi)), bounds.top, right, bounds.bottom };
	}

	bool InvokeRemoteStage(int index, POINT point)
	{
		if (!remoteView || index < 0 || index != listHoverIndex || static_cast<std::size_t>(index) >= rows.size()) return false;
		RECT rect{};
		if (::SendMessageW(list, LB_GETITEMRECT, index, reinterpret_cast<LPARAM>(&rect)) == LB_ERR) return false;
		const auto& row = rows[static_cast<std::size_t>(index)];
		const auto button = RemoteStageButton(row, rect);
		if (!::PtInRect(&button, point)) return false;
		listPointerDownIndex = -1;
		RunRemote(row.group == EGitResourceGroup::Index ? "git.unstage" : "git.stage", &row);
		return true;
	}
	bool ToggleSelectedGroup()
	{
		if (list == nullptr) return false;
		const LRESULT selection = ::SendMessageW(list, LB_GETCURSEL, 0, 0);
		if (selection == LB_ERR) return false;
		const int index = static_cast<int>(selection);
		if (index < 0 || static_cast<std::size_t>(index) >= rows.size() || !rows[index].header) return false;
		ToggleGroupAt(index);
		return true;
	}
	[[nodiscard]] theme::ThemeColor ResourceStatusInk(decorations::EFileDecorationColor color) const noexcept
	{
		using Role = decorations::EFileDecorationColor;
		switch (color) {
		case Role::GitAdded: return palette.gitAddedResourceForeground;
		case Role::GitModified: return palette.gitModifiedResourceForeground;
		case Role::GitDeleted: return palette.gitDeletedResourceForeground;
		case Role::GitRenamed: return palette.gitRenamedResourceForeground;
		case Role::GitStageModified: return palette.gitStageModifiedResourceForeground;
		case Role::GitStageDeleted: return palette.gitStageDeletedResourceForeground;
		case Role::GitUntracked: return palette.gitUntrackedResourceForeground;
		case Role::GitConflicting: return palette.gitConflictingResourceForeground;
		default: return palette.secondaryText;
		}
	}
	void PaintResourceLabel(HDC dc, const ScmRow& row, RECT bounds, COLORREF filenameInk, COLORREF directoryInk) const
	{
		if (::IsRectEmpty(&bounds)) return;
		constexpr UINT format = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;
		SIZE filenameExtent{};
		::GetTextExtentPoint32W(dc, row.filename.c_str(), static_cast<int>(row.filename.size()), &filenameExtent);
		::SetTextColor(dc, filenameInk);
		::DrawTextW(dc, row.filename.c_str(), static_cast<int>(row.filename.size()), &bounds, format);
		const LONG filenameEnd = std::min(bounds.right, bounds.left + filenameExtent.cx);
		if (row.strikeThrough) {
			const LONG y = (bounds.top + bounds.bottom) / 2;
			const RECT line{ bounds.left, y, filenameEnd, y + 1 };
			const auto oldBrush = ::SetDCBrushColor(dc, filenameInk);
			::FillRect(dc, &line, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
			::SetDCBrushColor(dc, oldBrush);
		}
		bounds.left = filenameEnd + icons::ScaleDip(6, dpi);
		if (!row.directory.empty() && !::IsRectEmpty(&bounds)) {
			::SetTextColor(dc, directoryInk);
			::DrawTextW(dc, row.directory.c_str(), static_cast<int>(row.directory.size()), &bounds, format);
		}
	}
	void PaintRow(HDC dc, int index, const RECT& bounds, UINT itemState)
	{
		if (index < 0 || static_cast<std::size_t>(index) >= rows.size()) return;
		const int previousBackgroundMode = ::SetBkMode(dc, TRANSPARENT);
		const COLORREF previousTextColor = ::GetTextColor(dc);
		const auto& row = rows[static_cast<std::size_t>(index)];
		const bool selected = (itemState & ODS_SELECTED) != 0;
		const bool activeSelection = selected && ::GetFocus() == list;
		const bool hovered = index == listHoverIndex;
		const auto surface = activeSelection ? palette.listActiveSelectionBackground
			: selected ? palette.raised : hovered ? palette.listHoverBackground : palette.sideBar;
		const HBRUSH brush = ::CreateSolidBrush(surface.ToColorRef());
		if (brush != nullptr) { ::FillRect(dc, &bounds, brush); ::DeleteObject(brush); }
		const int inset = icons::ScaleDip(kRowInsetDip, dpi);
		const int iconSide = icons::ScaleDip(16, dpi);
		RECT iconRect{ bounds.left + inset, bounds.top + (bounds.bottom - bounds.top - iconSide) / 2,
			bounds.left + inset + iconSide, bounds.top + (bounds.bottom - bounds.top - iconSide) / 2 + iconSide };
		const COLORREF textColor = activeSelection ? palette.listActiveSelectionForeground.ToColorRef()
			: (row.faded ? palette.descriptionText.ToColorRef() : palette.primaryText.ToColorRef());
		if (row.header) {
			const bool collapsed = collapsedGroups.contains(row.groupKey);
			DrawScmIcon(dc, collapsed ? L"chevron-right" : L"chevron-down", iconRect, textColor);
			const std::wstring count = std::to_wstring(row.resourceCount);
			RECT countRect = GroupCountBounds(dc, bounds, count);
			const auto actions = GroupRowActions(dc, row, bounds);
			LONG labelRight = countRect.left - icons::ScaleDip(4, dpi);
			for (const auto& action : actions) {
				const bool actionHovered = hovered && ::PtInRect(&action.rect, listPointer);
				if (actionHovered) {
					const HBRUSH actionBrush = ::CreateSolidBrush(palette.raised.ToColorRef());
					if (actionBrush != nullptr) {
						RECT fill = action.rect;
						::FillRect(dc, &fill, actionBrush);
						::DeleteObject(actionBrush);
					}
				}
				const int side = icons::ScaleDip(16, dpi);
				const LONG left = action.rect.left + (action.rect.right - action.rect.left - side) / 2;
				const LONG top = action.rect.top + (action.rect.bottom - action.rect.top - side) / 2;
				const RECT glyph{ left, top, left + side, top + side };
				DrawScmIcon(dc, action.icon, glyph, textColor);
				labelRight = std::min(labelRight, action.rect.left - icons::ScaleDip(2, dpi));
			}
			RECT label{ iconRect.right + icons::ScaleDip(4, dpi), bounds.top,
				std::max<LONG>(iconRect.right + icons::ScaleDip(4, dpi), labelRight), bounds.bottom };
			::SetTextColor(dc, textColor);
			::DrawTextW(dc, row.label.c_str(), static_cast<int>(row.label.size()), &label,
				DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
			auto countSurface = theme::CompositeThemeColor({ 128, 128, 128, 0x40 }, surface);
			RECT badge = countRect;
			::InflateRect(&badge, 0, -icons::ScaleDip(3, dpi));
			PaintScmBadge(dc, badge, countSurface.ToColorRef());
			const auto countInk = activeSelection ? palette.listActiveSelectionForeground : palette.primaryText;
			::SetTextColor(dc, ReadableScmColor(countInk, countSurface, 4.5).ToColorRef());
			::DrawTextW(dc, count.c_str(), static_cast<int>(count.size()), &countRect,
				DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		} else {
			iconRect.left += inset;
			iconRect.right += inset;
			DrawScmFileIcon(dc, row.filename, iconRect, palette.secondaryText.ToColorRef());
			RECT statusRect = RowDecorationBounds(bounds);
			RECT label{ iconRect.right + icons::ScaleDip(4, dpi), bounds.top,
				statusRect.left - icons::ScaleDip(4, dpi), bounds.bottom };
			if (hovered && remoteView) {
				const auto button = RemoteStageButton(row, bounds);
				if (button.right > button.left) {
					label.right = button.left - icons::ScaleDip(2, dpi);
					const auto left = button.left + (button.right - button.left - iconSide) / 2;
					const RECT glyph{ left, iconRect.top, left + iconSide, iconRect.bottom };
					DrawScmIcon(dc, row.group == EGitResourceGroup::Index ? L"remove" : L"add", glyph, textColor);
				}
			}
			PaintResourceLabel(dc, row, label, textColor, ScmDescriptionColor(palette, surface, activeSelection));
			if (row.statusLetter != L' ' && !::IsRectEmpty(&statusRect)) {
				const auto statusInk = ResourceStatusInk(row.statusColor);
				const COLORREF status = ReadableScmColor(statusInk, surface, 4.5).ToColorRef();
				::SetTextColor(dc, status);
				::DrawTextW(dc, &row.statusLetter, 1, &statusRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
			}
		}
		if ((itemState & ODS_FOCUS) != 0) {
			const HBRUSH focusBrush = ::CreateSolidBrush(palette.accent.ToColorRef());
			if (focusBrush != nullptr) { ::FrameRect(dc, &bounds, focusBrush); ::DeleteObject(focusBrush); }
		}
		::SetTextColor(dc, previousTextColor);
		::SetBkMode(dc, previousBackgroundMode);
	}
	//! Paint the Changes LISTBOX as one retained frame. Native fixed-owner-draw
	//! dispatches one WM_DRAWITEM per row, so a resize can expose a valid empty
	//! background between row callbacks even though every callback is buffered.
	void PaintChangesListFrame(HDC target, const RECT& dirtyRect)
	{
		if (target == nullptr || list == nullptr) return;
		RECT client{};
		::GetClientRect(list, &client);
		const int width = std::max(0L, client.right - client.left);
		const int height = std::max(0L, client.bottom - client.top);
		if (width == 0 || height == 0) return;
		const bool buffered = listBuffer.Ensure(target, width, height);
		const HDC dc = buffered ? listBuffer.Dc() : target;
		(void)::SelectClipRgn(dc, nullptr);
		const HBRUSH background = ::CreateSolidBrush(palette.sideBar.ToColorRef());
		if (background != nullptr) {
			::FillRect(dc, &client, background);
			::DeleteObject(background);
		}
		const HGDIOBJ previousFont = font.Get() != nullptr ? ::SelectObject(dc, font.Get()) : nullptr;
		const int selected = static_cast<int>(::SendMessageW(list, LB_GETCURSEL, 0, 0));
		const int top = std::max(0, static_cast<int>(::SendMessageW(list, LB_GETTOPINDEX, 0, 0)));
		const int itemHeight = std::max(1,
			static_cast<int>(::SendMessageW(list, LB_GETITEMHEIGHT, 0, 0)));
		for (int index = top; static_cast<std::size_t>(index) < rows.size(); ++index) {
			const LONG itemTop = static_cast<LONG>((index - top) * itemHeight);
			if (itemTop >= client.bottom) break;
			const RECT item{ client.left, itemTop, client.right, itemTop + itemHeight };
			UINT itemState = index == selected ? ODS_SELECTED : 0;
			if (index == selected && ::GetFocus() == list) itemState |= ODS_FOCUS;
			PaintRow(dc, index, item, itemState);
		}
		if (previousFont != nullptr) ::SelectObject(dc, previousFont);
		if (buffered) (void)listBuffer.Present(target, client);
		// Publish only after the retained list image is complete. The source DC
		// remains valid until the caller ends WM_PAINT, and the adapter copies only
		// dirtyRect into its immutable payload.
		nativeSurface.CaptureAndSubmit(list, buffered ? listBuffer.Dc() : target, dirtyRect);
	}
	//! Paint the Graph LISTBOX as one retained frame. The native fixed-owner-draw
	//! path can split visible rows across multiple WM_DRAWITEM callbacks after a
	//! resize, which lets DWM present a valid background between row batches.
	void PaintGraphListFrame(HDC target)
	{
		if (target == nullptr || graphList == nullptr) return;
		RECT client{};
		::GetClientRect(graphList, &client);
		const int width = std::max(0L, client.right - client.left);
		const int height = std::max(0L, client.bottom - client.top);
		if (width == 0 || height == 0) return;
		const bool buffered = graphBuffer.Ensure(target, width, height);
		const HDC dc = buffered ? graphBuffer.Dc() : target;
		const HBRUSH background = ::CreateSolidBrush(palette.sideBar.ToColorRef());
		if (background != nullptr) {
			::FillRect(dc, &client, background);
			::DeleteObject(background);
		}
		const HGDIOBJ previousFont = font.Get() != nullptr ? ::SelectObject(dc, font.Get()) : nullptr;
		const int selected = static_cast<int>(::SendMessageW(graphList, LB_GETCURSEL, 0, 0));
		const int top = std::max(0, static_cast<int>(::SendMessageW(graphList, LB_GETTOPINDEX, 0, 0)));
		const int itemHeight = std::max(1,
			static_cast<int>(::SendMessageW(graphList, LB_GETITEMHEIGHT, 0, 0)));
		for (int index = top; static_cast<std::size_t>(index) < history.size(); ++index) {
			const LONG itemTop = static_cast<LONG>((index - top) * itemHeight);
			if (itemTop >= client.bottom) break;
			const RECT item{ client.left, itemTop, client.right, itemTop + itemHeight };
			UINT itemState = index == selected ? ODS_SELECTED : 0;
			if (index == selected && ::GetFocus() == graphList) itemState |= ODS_FOCUS;
			PaintGraphRow(dc, index, item, itemState);
		}
		if (previousFont != nullptr) ::SelectObject(dc, previousFont);
		if (buffered) (void)graphBuffer.Present(target, client);
	}
	[[nodiscard]] std::size_t WelcomeSegmentIndexAt(POINT point) const
	{
		for (std::size_t index = 0; index < welcomeSegments.size(); ++index) {
			if (::PtInRect(&welcomeSegments[index].rect, point)) return index + 1;
		}
		return 0;
	}
	void SetHoveredWelcomeSegment(std::size_t segment)
	{
		if (hoveredWelcomeSegment == segment) return;
		hoveredWelcomeSegment = segment;
		if (window) {
			const RECT bounds = WelcomeBounds();
			::InvalidateRect(window, &bounds, FALSE);
		}
	}
	//! Run the pressed welcome action button, which dispatches `git.init` or
	//! `git.clone` exactly as the Command Palette entry for the same command
	//! would.
	bool InvokeWelcomeSegmentAt(POINT point)
	{
		const auto index = WelcomeSegmentIndexAt(point);
		if (index == 0) return false;
		const auto& segment = welcomeSegments[index - 1];
		if (segment.kind != EGitScmWelcomeActionKind::Command) return false;
		if (segment.command.empty() || (!remoteSource && !runCommand)) return false;
		(void)RunCommand(segment.command, segment.argumentsJson);
		return true;
	}
	void OpenWelcomeDetails()
	{
		if (welcomeModel.content != EGitScmWelcomeContent::MissingGit
			|| welcomeDetailsButton == nullptr || !::IsWindowVisible(welcomeDetailsButton)) return;
		auto title = text ? text(EScmTextKey::SourceControlTitle, L"Source Control") : L"Source Control";
		if (title.empty()) title = L"Source Control";
		workbench::OpenGitTroubleshootingGuide(window, title);
	}
	static LRESULT CALLBACK WelcomeDetailsSubclassProc(HWND button, UINT message,
		WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR data)
	{
		auto& impl = *reinterpret_cast<Impl*>(data);
		switch (message) {
		case WM_ERASEBKGND: return 1;
		case WM_MOUSEMOVE: {
			TRACKMOUSEEVENT track{ sizeof(track), TME_LEAVE, button, 0 };
			(void)::TrackMouseEvent(&track);
			if (!impl.welcomeDetailsHovered) {
				impl.welcomeDetailsHovered = true;
				::InvalidateRect(button, nullptr, FALSE);
			}
			break;
		}
		case WM_MOUSELEAVE:
			impl.welcomeDetailsHovered = false;
			::InvalidateRect(button, nullptr, FALSE);
			break;
		case WM_SETFOCUS:
		case WM_KILLFOCUS:
			::InvalidateRect(button, nullptr, FALSE);
			break;
		case WM_KEYDOWN:
			if (wParam == VK_RETURN) { impl.OpenWelcomeDetails(); return 0; }
			break;
		case WM_NCDESTROY:
			impl.welcomeDetailsButton = nullptr;
			impl.welcomeDetailsHovered = false;
			break;
		}
		return ::DefSubclassProc(button, message, wParam, lParam);
	}
	//! Replace the row's tools. Upstream's title and its command tooltips are the
	//! only place the repository path, the remote, and the commit counts appear.
	void SyncTooltips()
	{
		if (tooltip == nullptr || window == nullptr) return;
		for (std::size_t index = 0; index < tooltipToolCount; ++index) {
			TOOLINFOW tool{};
			tool.cbSize = sizeof(tool);
			tool.hwnd = window;
			tool.uId = index + 1;
			::SendMessageW(tooltip, TTM_DELTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
		}
		tooltipToolCount = bandSegments.size();
		for (std::size_t index = 0; index < bandSegments.size(); ++index) {
			const auto& segment = bandSegments[index];
			if (segment.tooltip.empty()) continue;
			TOOLINFOW tool{};
			tool.cbSize = sizeof(tool);
			tool.uFlags = TTF_SUBCLASS;
			tool.hwnd = window;
			tool.uId = index + 1;
			tool.rect = segment.rect;
			tool.lpszText = LPSTR_TEXTCALLBACKW;
			::SendMessageW(tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
		}
	}
	[[nodiscard]] std::size_t SegmentIndexAt(POINT point) const
	{
		for (std::size_t index = 0; index < bandSegments.size(); ++index) {
			if (::PtInRect(&bandSegments[index].rect, point)) return index + 1;
		}
		return 0;
	}
	void SetHoveredSegment(std::size_t segment)
	{
		if (hoveredSegment == segment) return;
		hoveredSegment = segment;
		if (window) {
			RECT bounds = BandBounds();
			::InvalidateRect(window, &bounds, FALSE);
			if (GraphFrameVisible()) {
				bounds = GraphHeaderBounds();
				::InvalidateRect(window, &bounds, FALSE);
			}
		}
	}
	//! Run the row's toolbar action, which is upstream's `StatusBarAction.run`.
	bool InvokeSegmentAt(POINT point)
	{
		const auto index = SegmentIndexAt(point);
		if (index == 0) return false;
		const auto& segment = bandSegments[index - 1];
		if (segment.kind == EBandSegment::Overflow) {
			POINT anchor{ segment.rect.left, segment.rect.bottom };
			if (window) ::ClientToScreen(window, &anchor);
			ShowTitleOverflowMenu(anchor);
			return true;
		}
		if (segment.command.empty() || (!remoteSource && !runCommand)) return false;
		(void)RunCommand(segment.command, segment.argumentsJson);
		// The press belonged to this row either way: an unrecognized command has
		// no second meaning here, unlike a resource row's file fallback.
		return true;
	}
	//! Upstream's `SCMStatusBarController` renders exactly one repository's
	//! `statusBarCommands`: the one owning the active editor, falling back to the
	//! first repository. There is only ever one built-in provider here, so the
	//! fallback is the whole rule; concatenating every provider's commands would
	//! be a behavior upstream does not have.
	void PublishStatusBarCommands(const std::vector<ScmProviderState>& providers) {
		if (!statusBarCommands) return;
		static const std::vector<ScmCommand> none;
		statusBarCommands(providers.empty() ? none : providers.front().statusBarCommands);
	}
	bool RebuildRows(const std::vector<ScmProviderState>& providers,
		const std::vector<GitResourceDecoration>& decorations,
		const std::vector<GitResourceOperand>& operands) {
		// Index the two side tables once. The previous per-resource `find_if`
		// made a refresh O(R * (O + D)), which becomes visible as the repository
		// grows and keeps the UI thread busy before it can service paint messages.
		std::unordered_map<std::wstring, const GitResourceDecoration*> decorationByUri;
		decorationByUri.reserve(decorations.size());
		for (const auto& decoration : decorations) {
			decorationByUri.try_emplace(decoration.resourceUri, &decoration);
		}
		const auto operandKey = [](EGitResourceGroup group, std::wstring_view uri) {
			std::wstring key = std::to_wstring(static_cast<int>(group));
			key.push_back(L'\x1f');
			key.append(uri);
			return key;
		};
		std::unordered_map<std::wstring, const GitResourceOperand*> operandByGroupAndUri;
		operandByGroupAndUri.reserve(operands.size());
		for (const auto& operand : operands) {
			operandByGroupAndUri.try_emplace(
				operandKey(operand.resource.group, operand.resourceUri), &operand);
		}
		std::vector<ScmRow> nextRows;
		std::size_t nextResourceCount = 0;
		for (const auto& provider : providers) {
			// Git's menus belong to Git's rows. A provider an extension published
			// is a different SCM system, and offering it `git.stage` would name a
			// command that does not own its resources.
			const bool builtinGit = provider.id == kGitProviderId;
			for (const auto& group : provider.groups) {
				if (!IsVisibleGroup(group)) continue;
				const auto groupKind = builtinGit ? ParseGitResourceGroupId(group.id) : std::nullopt;
				const std::string groupKey = provider.id + "\x1f" + group.id;
				ScmRow header;
				header.header = true;
				header.group = groupKind;
				header.label = ToWide(group.label);
				header.groupKey = groupKey;
				header.resourceCount = group.resources.size();
				nextRows.push_back(std::move(header));
				nextResourceCount += group.resources.size();
				if (collapsedGroups.contains(groupKey)) continue;
				for (const auto& resource : group.resources) {
					const auto uri = resource.resourceUri.ToString();
					ScmRow row;
					if (remoteSource) {
						const auto& path = resource.resourceUri.Path();
						const auto& workspace = remoteOptions.workspace;
						const auto base = workspace.size() + (workspace == L"/" ? 0 : 1);
						if (!path.starts_with(workspace) || path.size() <= base || path[base - 1] != L'/') continue;
						row.remotePath = path.substr(base);
					}
					else row.windowsPath = resource.resourceUri.ToWindowsPath().value.value_or(std::wstring{});
					row.resourceUri = uri;
					row.command = resource.command;
					row.group = groupKind;
					row.groupKey = groupKey;
					row.tooltip = resource.tooltip ? ToWide(*resource.tooltip) : std::wstring{};
					row.faded = resource.faded;
					row.strikeThrough = resource.strikeThrough;
					if (groupKind) {
						// Keyed by URI *and* group: the same path legitimately has a
						// row in Staged Changes and one in Changes, and those two
						// rows stage and unstage different things.
						const auto operand = operandByGroupAndUri.find(operandKey(*groupKind, uri));
						if (operand != operandByGroupAndUri.end()) row.operand = operand->second->resource;
					}
					const auto found = decorationByUri.find(uri);
					// A provider we did not publish has no badge of ours, and
					// inventing one would claim a status nobody reported.
					row.statusLetter = found == decorationByUri.end() ? L' ' : found->second->letter;
					if (found != decorationByUri.end()) row.statusColor = GitFileStatusDecorationColor(found->second->status);
					row.untracked = remoteSource && found != decorationByUri.end() &&
						found->second->status == EGitFileStatus::Untracked;
					row.label = remoteSource ? row.remotePath :
						(row.windowsPath.empty() ? uri : RelativeDisplayPath(root, row.windowsPath));
					const std::wstring_view displayPath = !remoteSource && row.windowsPath.empty() && !resource.resourceUri.Path().empty()
						? resource.resourceUri.Path() : row.label;
					const auto separator = displayPath.find_last_of(row.windowsPath.empty() ? L"/" : L"/\\");
					if (separator != displayPath.npos && separator + 1 < displayPath.size()) {
						row.filename = displayPath.substr(separator + 1);
						row.directory = displayPath.substr(0, separator == 0 ? 1 : separator);
					} else {
						row.filename = displayPath;
					}
					nextRows.push_back(std::move(row));
				}
			}
		}
		const bool changed = rows != nextRows || resourceCount != nextResourceCount;
		rows = std::move(nextRows);
		resourceCount = nextResourceCount;
		return changed;
	}
	[[nodiscard]] std::optional<ScmRowSelection> CaptureListSelection() const
	{
		if (list == nullptr) return std::nullopt;
		const LRESULT selection = ::SendMessageW(list, LB_GETCURSEL, 0, 0);
		if (selection == LB_ERR || selection < 0 || static_cast<std::size_t>(selection) >= rows.size()) {
			return std::nullopt;
		}
		const auto& row = rows[static_cast<std::size_t>(selection)];
		return ScmRowSelection{ row.header, row.groupKey, row.resourceUri };
	}

	void RestoreListSelection(const std::optional<ScmRowSelection>& selected)
	{
		if (list == nullptr || !selected) return;
		for (std::size_t index = 0; index < rows.size(); ++index) {
			const auto& row = rows[index];
			if (row.header == selected->header && row.groupKey == selected->groupKey
				&& (row.header || row.resourceUri == selected->resourceUri)) {
				(void)::SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(index), 0);
				return;
			}
		}
	}

	void Populate(const std::optional<ScmRowSelection>& selected) {
		if (!list) return;
		const bool suspendRedraw = ::IsWindowVisible(list) != FALSE;
		if (suspendRedraw) ::SendMessageW(list, WM_SETREDRAW, FALSE, 0);
		::SendMessageW(list, LB_RESETCONTENT, 0, 0);
		for (const auto& row : rows) {
			::SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.label.c_str()));
		}
		::SendMessageW(list, LB_SETITEMHEIGHT, 0, icons::ScaleDip(kRepositoryRowHeightDip, dpi));
		RestoreListSelection(selected);
		if (!deferChildRepaint) {
			if (suspendRedraw) ::SendMessageW(list, WM_SETREDRAW, TRUE, 0);
			// A direct refresh owns the complete transition. A worker-result
			// transaction leaves redraw disabled until its sibling Graph is ready.
			::RedrawWindow(list, nullptr, nullptr,
				RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
		} else if (suspendRedraw) listRedrawDeferred = true;
		UpdateListScrollbar();
		::InvalidateRect(window, nullptr, FALSE);
	}
	void ActivateRow(const ScmRow& row) {
		if (row.header) return;
		if (remoteSource) return RequestRemoteDiff(row);
		// The published command is the resource's real activation contract; the
		// file callback is the fallback for a host that does not recognize it.
		if (row.command && RunCommand(row.command->command, row.command->argumentsJson)) return;
		if (activateFile && !row.windowsPath.empty()) activateFile(row.windowsPath);
	}
	void ActivateSelection() {
		if (!list) return;
		const auto index = static_cast<int>(::SendMessageW(list, LB_GETCURSEL, 0, 0));
		if (index < 0 || static_cast<std::size_t>(index) >= rows.size()) return;
		ActivateRow(rows[static_cast<std::size_t>(index)]);
	}
	//! Run one chosen menu entry against the row it was built for.
	void InvokeMenuItem(const GitMenuItem& item, const ScmRow& row) {
		if (remoteSource || item.commandId.empty()) return;
		// The row's own published command already carries its payload, so the open
		// entry runs exactly what a double-click runs, fallback included.
		if (row.command && row.command->command == item.commandId) { ActivateRow(row); return; }
		// A resource-scoped command names the one row the menu was opened on. A
		// group-scoped one takes no arguments at all: upstream's `stageAll` and
		// friends read the repository's own groups, and so do ours.
		std::string arguments;
		if (!row.header && row.operand) arguments = BuildGitStageArguments({ *row.operand });
		(void)RunCommand(item.commandId, arguments);
	}
	//!
	//! @brief Track one of upstream's menu models and return the chosen entry.
	//!
	//! Every popup this view shows goes through here, so a resource menu, a
	//! group menu, and the row toolbar's overflow all dismiss, anchor, and
	//! report the same way. Nothing for a dismissal or an empty model: an empty
	//! popup would claim the surface has actions that merely happen to be
	//! unavailable.
	//!
	[[nodiscard]] std::optional<GitMenuItem> TrackMenu(const std::vector<GitMenuItem>& items, POINT screen)
	{
		if (items.empty() || !window) return std::nullopt;
		const HMENU menu = ::CreatePopupMenu();
		if (menu == nullptr) return std::nullopt;
		for (std::size_t position = 0; position < items.size(); ++position) {
			if (items[position].separator) {
				::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
				continue;
			}
			::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(position + 1),
				items[position].title.c_str());
		}
		// The owning window must be foreground or the menu never sees its own
		// dismissal; the trailing `WM_NULL` is that requirement's documented half.
		::SetForegroundWindow(window);
		const auto chosen = ::TrackPopupMenu(menu,
			TPM_RETURNCMD | TPM_NONOTIFY | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON,
			screen.x, screen.y, 0, window, nullptr);
		::DestroyMenu(menu);
		::PostMessageW(window, WM_NULL, 0, 0);
		if (chosen <= 0 || static_cast<std::size_t>(chosen) > items.size()) return std::nullopt;
		return items[static_cast<std::size_t>(chosen) - 1];
	}
	//!
	//! @brief `scm/historyItem/context` for the clicked commit in the Graph.
	//!
	//! Anchors and selects exactly as the resource list's menu does, so the row
	//! the user sees and the row the command receives are the same row. A gesture
	//! that names no commit shows nothing rather than acting on the selection it
	//! happens to find.
	//!
	void ShowHistoryItemContextMenu(POINT screen, bool fromKeyboard)
	{
		if (remoteSource) return;
		if (!graphList || !window) return;
		int index = -1;
		if (fromKeyboard) {
			index = static_cast<int>(::SendMessageW(graphList, LB_GETCURSEL, 0, 0));
			if (index < 0) return;
			RECT item{};
			if (::SendMessageW(graphList, LB_GETITEMRECT, static_cast<WPARAM>(index),
					reinterpret_cast<LPARAM>(&item)) == LB_ERR) {
				return;
			}
			POINT anchor{ item.left, item.bottom };
			::ClientToScreen(graphList, &anchor);
			screen = anchor;
		} else {
			POINT client = screen;
			::ScreenToClient(graphList, &client);
			const auto hit = ::SendMessageW(graphList, LB_ITEMFROMPOINT, 0,
				MAKELPARAM(static_cast<WORD>(client.x), static_cast<WORD>(client.y)));
			if (HIWORD(hit) != 0) return;
			index = static_cast<int>(LOWORD(hit));
			::SendMessageW(graphList, LB_SETCURSEL, static_cast<WPARAM>(index), 0);
		}
		if (index < 0 || static_cast<std::size_t>(index) >= history.size()) return;
		// A copy of the id, not a reference into `history`: `TrackPopupMenu` pumps
		// messages, so a refresh can replace the page while the menu is open.
		const std::wstring historyItemId = history[static_cast<std::size_t>(index)].id;
		const auto chosen = TrackMenu(BuildGitHistoryItemContextMenu(text), screen);
		if (!chosen || chosen->commandId.empty() || !runCommand) return;
		(void)RunCommand(chosen->commandId, BuildGitHistoryItemArguments(historyItemId));
	}
	//! The repository row toolbar's `...`: `scm/title`'s secondary actions.
	void ShowTitleOverflowMenu(POINT screen)
	{
		if (remoteSource) return ShowRemoteMenu(screen, nullptr, true);
		auto items = bandOverflowActions;
		auto secondary = BuildGitScmTitleOverflowMenu(text);
		std::erase_if(secondary, [&](const GitMenuItem& item) {
			return std::ranges::any_of(items, [&](const GitMenuItem& moved) {
				return item.commandId == moved.commandId && item.argumentsJson == moved.argumentsJson;
			});
		});
		if (!items.empty() && !secondary.empty()) items.push_back({ {}, {}, true });
		for (auto& item : secondary) {
			item.argumentsJson.clear();
			items.push_back(std::move(item));
		}
		const auto chosen = TrackMenu(items, screen);
		if (!chosen || chosen->commandId.empty() || !runCommand) return;
		(void)RunCommand(chosen->commandId, chosen->argumentsJson);
	}
	//!
	//! @brief `scm/resourceState/context` and `scm/resourceGroup/context`, tracked.
	//!
	//! `screen` is where the popup goes. `fromKeyboard` marks the menu-key path,
	//! which carries no cursor position and must anchor on the focused row instead.
	//!
	void ShowContextMenu(POINT screen, bool fromKeyboard) {
		if (!list || !window) return;
		int index = -1;
		if (fromKeyboard) {
			index = static_cast<int>(::SendMessageW(list, LB_GETCURSEL, 0, 0));
			if (index < 0) return;
			RECT item{};
			if (::SendMessageW(list, LB_GETITEMRECT, static_cast<WPARAM>(index),
					reinterpret_cast<LPARAM>(&item)) == LB_ERR) {
				return;
			}
			POINT anchor{ item.left, item.bottom };
			::ClientToScreen(list, &anchor);
			screen = anchor;
		} else {
			POINT client = screen;
			::ScreenToClient(list, &client);
			const auto hit = ::SendMessageW(list, LB_ITEMFROMPOINT, 0,
				MAKELPARAM(static_cast<WORD>(client.x), static_cast<WORD>(client.y)));
			// The nearest row is reported even for a click past the last one, so the
			// outside flag is the only thing separating "this row" from "no row".
			if (HIWORD(hit) != 0) return;
			index = static_cast<int>(LOWORD(hit));
			// Selecting first is what makes the row the user sees and the row the
			// command receives the same row, exactly as VS Code's list does.
			::SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(index), 0);
		}
		if (index < 0 || static_cast<std::size_t>(index) >= rows.size()) return;
		// A copy, not a reference: `TrackPopupMenu` pumps messages, so a refresh
		// result can rebuild `rows` while the menu is open and leave a reference
		// naming a row that no longer exists.
		const ScmRow row = rows[static_cast<std::size_t>(index)];
		if (remoteSource) {
			if (!row.header && row.group && !row.remotePath.empty()) ShowRemoteMenu(screen, &row);
			else ShowRemoteMenu(screen);
			return;
		}
		// A provider we did not publish has no group of ours, and a resource row
		// with no operand cannot say what a command would act on. Either way Git's
		// menu would promise something about a row it cannot describe.
		if (!row.group) return;
		if (!row.header && !row.operand) return;
		// `Mixed` is the policy both publish paths use, so the menu's untracked
		// branch matches the groups the rows were actually built from.
		const auto items = row.header
			? BuildGitResourceGroupContextMenu(*row.group, EUntrackedChangesPolicy::Mixed)
			: BuildGitResourceContextMenu(*row.group);
		// An empty model means every upstream entry for this row is unroutable
		// here. Showing an empty popup would claim the row has actions that merely
		// happen to be unavailable.
		if (items.empty()) return;
		const HMENU menu = ::CreatePopupMenu();
		if (menu == nullptr) return;
		for (std::size_t position = 0; position < items.size(); ++position) {
			if (items[position].separator) {
				::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
				continue;
			}
			std::wstring title = items[position].title;
			if (text) {
				const auto localize = [this, &title](EScmTextKey key) {
					if (std::wstring localized = text(key, {}); !localized.empty()) title = std::move(localized);
				};
				if (items[position].commandId == "git.openChange") localize(EScmTextKey::GitOpenChanges);
				else if (items[position].commandId == "git.openFile") localize(EScmTextKey::GitOpenFile);
				else if (items[position].commandId == "git.stage") localize(EScmTextKey::GitStageChanges);
				else if (items[position].commandId == "git.unstage") localize(EScmTextKey::GitUnstageChanges);
				else if (items[position].commandId == "git.clean") localize(EScmTextKey::GitDiscardChanges);
				else if (items[position].commandId == "git.stageAll") localize(EScmTextKey::GitStageAllChanges);
				else if (items[position].commandId == "git.unstageAll") localize(EScmTextKey::GitUnstageAllChanges);
				else if (items[position].commandId == "git.cleanAll") localize(EScmTextKey::GitDiscardAllChanges);
			}
			::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(position + 1), title.c_str());
		}
		// The owning window must be foreground or the menu never sees its own
		// dismissal; the trailing `WM_NULL` is that requirement's documented half.
		::SetForegroundWindow(window);
		const auto chosen = ::TrackPopupMenu(menu,
			TPM_RETURNCMD | TPM_NONOTIFY | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON,
			screen.x, screen.y, 0, window, nullptr);
		::DestroyMenu(menu);
		::PostMessageW(window, WM_NULL, 0, 0);
		if (chosen <= 0 || static_cast<std::size_t>(chosen) > items.size()) return;
		InvokeMenuItem(items[static_cast<std::size_t>(chosen) - 1], row);
	}
};

LRESULT CALLBACK CScmWorkbenchTool::InputSubclassProc(HWND window, UINT message, WPARAM wParam,
	LPARAM lParam, UINT_PTR id, DWORD_PTR data)
{
	auto* const impl = reinterpret_cast<Impl*>(data);
	if (message == WM_NCDESTROY) {
		::RemoveWindowSubclass(window, &CScmWorkbenchTool::InputSubclassProc, id);
		return ::DefSubclassProc(window, message, wParam, lParam);
	}
	if (message == WM_ERASEBKGND && impl != nullptr) return 1;
	if (impl != nullptr && (message == WM_SETFOCUS || message == WM_KILLFOCUS)) {
		const RECT frame = impl->InputBounds();
		::InvalidateRect(impl->window, &frame, FALSE);
	}
	// A multiline EDIT does not send EN_CHANGE for WM_SETTEXT. Keep the
	// verified Linux draft in sync for programmatic and accessibility edits
	// too. WriteInputText already guards our own model-to-control writes.
	if (message == WM_SETTEXT && impl && impl->remoteView && !impl->updatingInput) {
		const auto result = ::DefSubclassProc(window, message, wParam, lParam);
		if (result) impl->OnInputChanged();
		return result;
	}
	if (message != WM_PAINT || impl == nullptr) {
		return ::DefSubclassProc(window, message, wParam, lParam);
	}

	PAINTSTRUCT paint{};
	const HDC target = ::BeginPaint(window, &paint);
	if (target == nullptr) return 0;
	RECT client{};
	::GetClientRect(window, &client);
	const int width = std::max(0L, client.right - client.left);
	const int height = std::max(0L, client.bottom - client.top);
	const bool buffered = impl->inputBuffer.Ensure(target, width, height);
	const HDC dc = buffered ? impl->inputBuffer.Dc() : target;
	const int frameState = ::SaveDC(dc);
	::SetMapMode(dc, MM_TEXT);
	::SetWindowOrgEx(dc, 0, 0, nullptr);
	::SetViewportOrgEx(dc, 0, 0, nullptr);
	(void)::SelectClipRgn(dc, nullptr);
	// The native EDIT paints only inside its EM_SETRECTNP formatting rectangle,
	// and this subclass answers WM_ERASEBKGND without painting, so the padding
	// around that rectangle has no owner: the WM_PRINTCLIENT below delegates its
	// erase back through this same chain, where it is swallowed. Those rows would
	// then reach the screen as raw CreateCompatibleBitmap memory -- pure black --
	// because the host's WS_CLIPCHILDREN keeps PaintInputFrame's fill out of this
	// rectangle. Establish the same color WM_CTLCOLOREDIT hands the control, and
	// let the control draw its own line over it, exactly as PaintChangesListFrame
	// fills before drawing rows.
	const HBRUSH background = ::CreateSolidBrush(impl->palette.inputBackground.ToColorRef());
	if (background != nullptr) {
		::FillRect(dc, &client, background);
		::DeleteObject(background);
	}
	const int nativeState = ::SaveDC(dc);
	(void)::DefSubclassProc(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc),
		PRF_CLIENT | PRF_ERASEBKGND);
	if (nativeState != 0) (void)::RestoreDC(dc, nativeState);

	// Upstream shows the placeholder whenever the box is empty, focused or not.
	if (impl->inputModel.value.empty() && !impl->inputModel.placeholder.empty()) {
	const HGDIOBJ previousFont = impl->font.Get() == nullptr ? nullptr : ::SelectObject(dc, impl->font.Get());
	// Use the formatting rectangle so the placeholder shares the caret's left
	// inset, then center the single line vertically like Monaco's SCM editor.
	// `DT_END_ELLIPSIS` is important here: a long branch name must clip inside
	// the input instead of wrapping and making the short input look top-heavy.
	RECT bounds = impl->inputFormattingRect;
	::SetBkMode(dc, TRANSPARENT);
	::SetTextColor(dc, impl->palette.descriptionText.ToColorRef());
	::DrawTextW(dc, impl->inputModel.placeholder.c_str(), -1, &bounds,
		DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
	if (previousFont != nullptr) ::SelectObject(dc, previousFont);
	}
	if (frameState != 0) (void)::RestoreDC(dc, frameState);
	if (buffered) (void)impl->inputBuffer.Present(target, client);
	::EndPaint(window, &paint);
	return 0;
}

LRESULT CALLBACK CScmWorkbenchTool::ListSubclassProc(HWND window, UINT message, WPARAM wParam,
	LPARAM lParam, UINT_PTR id, DWORD_PTR data)
{
	auto* const impl = reinterpret_cast<Impl*>(data);
	if (message == WM_NCDESTROY) {
		::RemoveWindowSubclass(window, &CScmWorkbenchTool::ListSubclassProc, id);
		return ::DefSubclassProc(window, message, wParam, lParam);
	}
	if (impl != nullptr && (window == impl->list || window == impl->graphList)) {
		if (message == WM_ERASEBKGND) return 1;
		if (message == WM_PAINT) {
			PAINTSTRUCT paint{};
			const HDC target = ::BeginPaint(window, &paint);
			if (window == impl->list) impl->PaintChangesListFrame(target, paint.rcPaint);
			else impl->PaintGraphListFrame(target);
			::EndPaint(window, &paint);
			return 0;
		}
	}
	// Both lists share this subclass. Row hover, group toggling, and the change
	// list's own hit tests belong to the change list alone; the graph list only
	// needs the focus and scroll handling below.
	const bool isChangeList = impl != nullptr && window == impl->list;
	if (isChangeList) {
		if (message == WM_MOUSEMOVE) {
			const auto hit = ::SendMessageW(window, LB_ITEMFROMPOINT, 0,
				MAKELPARAM(static_cast<WORD>(GET_X_LPARAM(lParam)), static_cast<WORD>(GET_Y_LPARAM(lParam))));
			const int index = HIWORD(hit) == 0 ? static_cast<int>(LOWORD(hit)) : -1;
			const POINT pointer{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			const bool moved = impl->listPointer.x != pointer.x || impl->listPointer.y != pointer.y;
			impl->listPointer = pointer;
			const int previousIndex = impl->listHoverIndex;
			if (previousIndex != index) {
				impl->listHoverIndex = index;
				impl->InvalidateListRow(previousIndex);
				impl->InvalidateListRow(index);
			} else if (moved && index >= 0 && static_cast<std::size_t>(index) < impl->rows.size()
				&& impl->rows[static_cast<std::size_t>(index)].header) {
				// Only group-row action hover depends on the pointer's position inside
				// an already-hovered row. Redraw that row, not every visible resource.
				impl->InvalidateListRow(index);
			}
			if (!impl->trackingListMouse) {
				TRACKMOUSEEVENT track{ sizeof(track), TME_LEAVE, window, 0 };
				impl->trackingListMouse = ::TrackMouseEvent(&track) != FALSE;
			}
		} else if (message == WM_MOUSELEAVE) {
			impl->trackingListMouse = false;
			const int previousIndex = impl->listHoverIndex;
			impl->listHoverIndex = -1;
			impl->InvalidateListRow(previousIndex);
		} else if (message == WM_LBUTTONDOWN) {
			const auto hit = ::SendMessageW(window, LB_ITEMFROMPOINT, 0,
				MAKELPARAM(static_cast<WORD>(GET_X_LPARAM(lParam)), static_cast<WORD>(GET_Y_LPARAM(lParam))));
			impl->listPointerDownIndex = HIWORD(hit) == 0 ? static_cast<int>(LOWORD(hit)) : -1;
		} else if (message == WM_LBUTTONUP) {
			const auto hit = ::SendMessageW(window, LB_ITEMFROMPOINT, 0,
				MAKELPARAM(static_cast<WORD>(GET_X_LPARAM(lParam)), static_cast<WORD>(GET_Y_LPARAM(lParam))));
			const int index = HIWORD(hit) == 0 ? static_cast<int>(LOWORD(hit)) : -1;
			if (index == impl->listPointerDownIndex &&
				impl->InvokeRemoteStage(index, POINT{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) })) return 0;
			if (index >= 0 && index == impl->listPointerDownIndex && index < static_cast<int>(impl->rows.size())
				&& impl->rows[static_cast<std::size_t>(index)].header) {
				const POINT pointer{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
				if (impl->InvokeGroupRowActionAt(index, pointer)) {
					impl->listPointerDownIndex = -1;
					return 0;
				}
				impl->ToggleGroupAt(index);
				impl->listPointerDownIndex = -1;
				return 0;
			}
			impl->listPointerDownIndex = -1;
		}
	}
	if (impl != nullptr && message == WM_MOUSEWHEEL) {
		// The overlay scrollbar hides the platform bar, and a list box with no
		// visible scroll bar drops WM_MOUSEWHEEL on the floor -- the wheel scrolls
		// nothing even though WS_VSCROLL is set and the SCROLLINFO is authoritative.
		// Scroll explicitly instead, exactly as the Explorer tree does.
		controls::ScrollListBoxByWheel(window, wParam);
		if (window == impl->list) impl->UpdateListScrollbar();
		else if (window == impl->graphList) impl->UpdateGraphScrollbar();
		return 0;
	}
	const LRESULT result = ::DefSubclassProc(window, message, wParam, lParam);
	if (impl != nullptr && (message == WM_SETFOCUS || message == WM_KILLFOCUS)) {
		::InvalidateRect(window, nullptr, FALSE);
	}
	// Every path that can move or resize the list's own scroll state: the control
	// updates its SCROLLINFO inside DefSubclassProc, so the overlay is refreshed
	// after it rather than before.
	if (impl != nullptr && (message == WM_VSCROLL || message == WM_MOUSEWHEEL
		|| message == WM_KEYDOWN || message == WM_SIZE)) {
		if (window == impl->list) impl->UpdateListScrollbar();
		else if (window == impl->graphList) impl->UpdateGraphScrollbar();
	}
	return result;
}

CScmWorkbenchTool::CScmWorkbenchTool() : m_impl(std::make_unique<Impl>()) {}
CScmWorkbenchTool::~CScmWorkbenchTool() { Close(); }

bool CScmWorkbenchTool::Create(HWND parent)
{
	if (m_impl->closed || m_impl->window || !parent) return false;
	auto instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(parent, GWLP_HINSTANCE));
	if (!instance) instance = ::GetModuleHandleW(nullptr);
	if (!EnsureClass(instance)) return false;
	m_impl->window = ::CreateWindowExW(WS_EX_CONTROLPARENT, kWindowClass, L"",
		WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
		0, 0, 0, 0, parent, nullptr, instance, this);
	if (!m_impl->window) return false;
	m_impl->list = ::CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT
		| LBS_OWNERDRAWFIXED | LBS_HASSTRINGS,
		0, 0, 0, 0, m_impl->window, reinterpret_cast<HMENU>(1), instance, nullptr);
	if (!m_impl->list) { Close(); return false; }
	(void)::SetWindowSubclass(m_impl->list, &CScmWorkbenchTool::ListSubclassProc, 1,
		reinterpret_cast<DWORD_PTR>(m_impl.get()));
	// The list keeps WS_VSCROLL for keyboard semantics, while the overlay derives
	// its geometry from the stable row count/height/top-index contract. LISTBOX
	// SCROLLINFO can lag a resize by one paint and must not be presentation truth.
	Impl* const impl = m_impl.get();
	(void)m_impl->listScrollbar.Create(m_impl->window, m_impl->list, [impl](int topRow) {
		if (impl->list != nullptr) (void)::SendMessageW(impl->list, LB_SETTOPINDEX, static_cast<WPARAM>(topRow), 0);
	}, controls::OverlayScrollbarSource::ExplicitModel);
	m_impl->listScrollbar.SetHideNativeBar(true);
	// The Graph is a second owner-drawn list rather than a hand-scrolled canvas,
	// so it inherits the same keyboard, wheel, and overlay-scrollbar behaviour the
	// change list already has.
	m_impl->graphList = ::CreateWindowExW(0, L"LISTBOX", L"",
		WS_CHILD | WS_CLIPSIBLINGS | WS_VSCROLL | LBS_NOINTEGRALHEIGHT | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS,
		0, 0, 0, 0, m_impl->window,
		reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kGraphControlId)), instance, nullptr);
	if (!m_impl->graphList) { Close(); return false; }
	(void)::SetWindowSubclass(m_impl->graphList, &CScmWorkbenchTool::ListSubclassProc,
		static_cast<UINT_PTR>(kGraphControlId), reinterpret_cast<DWORD_PTR>(m_impl.get()));
	(void)m_impl->graphScrollbar.Create(m_impl->window, m_impl->graphList, [impl](int topRow) {
		if (impl->graphList != nullptr) {
			(void)::SendMessageW(impl->graphList, LB_SETTOPINDEX, static_cast<WPARAM>(topRow), 0);
		}
	}, controls::OverlayScrollbarSource::ExplicitModel);
	m_impl->graphScrollbar.SetHideNativeBar(true);
	// Multiline and wrapping, because upstream's SCM input is a real multi-line
	// editor: a commit body is not one line. `ES_WANTRETURN` keeps Enter
	// inserting a newline, which is what leaves Ctrl+Enter free to mean commit.
	m_impl->input = ::CreateWindowExW(0, L"EDIT", L"",
		WS_CHILD | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | ES_NOHIDESEL,
		0, 0, 0, 0, m_impl->window,
		reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kInputControlId)), instance, nullptr);
	if (!m_impl->input) { Close(); return false; }
	(void)::SetWindowSubclass(m_impl->input, &CScmWorkbenchTool::InputSubclassProc,
		static_cast<UINT_PTR>(kInputControlId), reinterpret_cast<DWORD_PTR>(m_impl.get()));
	m_impl->welcomeDetailsButton = ::CreateWindowExW(0, L"BUTTON", L"",
		WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
		0, 0, 0, 0, m_impl->window,
		reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kWelcomeDetailsControlId)), instance, nullptr);
	if (m_impl->welcomeDetailsButton == nullptr
		|| !::SetWindowSubclass(m_impl->welcomeDetailsButton, &Impl::WelcomeDetailsSubclassProc,
			static_cast<UINT_PTR>(kWelcomeDetailsControlId), reinterpret_cast<DWORD_PTR>(m_impl.get()))) {
		Close();
		return false;
	}
	// The repository row's own hover text. `TTF_SUBCLASS` relays the pointer
	// messages, so the row needs no manual `TTM_RELAYEVENT` pump.
	m_impl->tooltip = ::CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
		WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
		CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
		m_impl->window, nullptr, instance, nullptr);
	if (m_impl->tooltip) ::SendMessageW(m_impl->tooltip, TTM_SETMAXTIPWIDTH, 0, 640);
	m_impl->NotifyWindow(m_impl->window, true);
	m_impl->Start();
	Refresh();
	return true;
}

void CScmWorkbenchTool::Layout(const RECT& rect, unsigned int dpi)
{
	if (m_impl->closed || !m_impl->window) return;
	const bool previousDefer = m_impl->deferChildRepaint;
	m_impl->deferChildRepaint = true;
	m_impl->dpi = dpi == 0 ? 96 : dpi;
	const bool fontChanged = m_impl->font.Dpi() != m_impl->dpi;
	if (fontChanged) {
		(void)m_impl->font.Recreate(theme::ThemeFontKind::Chrome, m_impl->dpi);
		::SendMessageW(m_impl->list, WM_SETFONT, reinterpret_cast<WPARAM>(m_impl->font.Get()), FALSE);
		if (m_impl->graphList) {
			::SendMessageW(m_impl->graphList, WM_SETFONT, reinterpret_cast<WPARAM>(m_impl->font.Get()), FALSE);
		}
		if (m_impl->input) {
			::SendMessageW(m_impl->input, WM_SETFONT, reinterpret_cast<WPARAM>(m_impl->font.Get()), FALSE);
		}
		if (m_impl->welcomeDetailsButton) {
			::SendMessageW(m_impl->welcomeDetailsButton, WM_SETFONT,
				reinterpret_cast<WPARAM>(m_impl->font.Get()), FALSE);
		}
	}
	::SetWindowPos(m_impl->window, nullptr, rect.left, rect.top,
		rect.right - rect.left, rect.bottom - rect.top,
		SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS | SWP_NOREDRAW);
	m_impl->deferChildRepaint = previousDefer;
	// The ViewContainer host may still be attaching this page under the old
	// title. Reserve a single repaint for the committed frame, including both
	// retained list surfaces and the native draft editor.
	m_impl->RelayoutStack();
}

void CScmWorkbenchTool::Activate()
{
	m_impl->active = true;
	if (m_impl->welcomeDetailsButton != nullptr && ::IsWindowVisible(m_impl->welcomeDetailsButton)) {
		::SetFocus(m_impl->welcomeDetailsButton);
		Refresh();
		return;
	}
	// Upstream's `SCMViewPane.focus` focuses the rendered input widget when the
	// tree has no focused element, and the tree otherwise.
	const bool listVisible = m_impl->list && ::IsWindowVisible(m_impl->list);
	const bool listHasFocusRow = listVisible
		&& ::SendMessageW(m_impl->list, LB_GETCURSEL, 0, 0) != LB_ERR;
	if (m_impl->input && ::IsWindowVisible(m_impl->input) && !listHasFocusRow) {
		::SetFocus(m_impl->input);
	} else if (listVisible) {
		::SetFocus(m_impl->list);
	} else if (m_impl->graphList && ::IsWindowVisible(m_impl->graphList)) {
		::SetFocus(m_impl->graphList);
	} else if (m_impl->window) {
		::SetFocus(m_impl->window);
	}
	Refresh();
}
void CScmWorkbenchTool::Deactivate() { m_impl->active = false; }
bool CScmWorkbenchTool::PreTranslateMessage(MSG& message) {
	if (!m_impl->active) return false;
	if (message.hwnd == m_impl->welcomeDetailsButton) {
		if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN) {
			m_impl->OpenWelcomeDetails();
			return true;
		}
		if ((message.message == WM_KEYDOWN || message.message == WM_KEYUP)
			&& message.wParam == VK_SPACE) {
			::DispatchMessageW(&message);
			return true;
		}
	}
	if (m_impl->welcomeDetailsButton != nullptr && ::IsWindowVisible(m_impl->welcomeDetailsButton)
		&& message.message == WM_KEYDOWN && message.wParam == VK_TAB
		&& (message.hwnd == m_impl->window || ::IsChild(m_impl->window, message.hwnd))) {
		return ::IsDialogMessageW(m_impl->window, &message) != FALSE;
	}
	if (m_impl->input != nullptr && message.hwnd == m_impl->input) {
		if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN
			&& (::GetKeyState(VK_CONTROL) & 0x8000) != 0) {
			m_impl->AcceptInput();
			return true;
		}
		// Deliver the box's own keys here. The frame consults its legacy
		// accelerator table after this hook, and would otherwise claim ordinary
		// editing keys before the control ever saw them.
		::TranslateMessage(&message);
		::DispatchMessageW(&message);
		return true;
	}
	if (message.hwnd != m_impl->list) return false;
	if (message.message == WM_KEYDOWN) {
		if ((message.wParam == VK_RETURN || message.wParam == VK_SPACE) && m_impl->ToggleSelectedGroup()) return true;
		if (message.wParam == VK_RETURN) { m_impl->ActivateSelection(); return true; }
	}
	return false;
}

void CScmWorkbenchTool::Close()
{
	if (!m_impl || m_impl->closed) return;
	m_impl->nativeSurface.ClearTarget();
	m_impl->nativeSurface.SetSink({});
	m_impl->closed = true;
	m_impl->CancelRemote();
	m_impl->remoteSource = nullptr;
	m_impl->openPatch = {};
	m_impl->openUntracked = {};
	// Drop the provider first: after this point the tool stops refreshing, and a
	// surviving handle would keep advertising a repository nobody is watching.
	if (m_impl->publisher) { (void)m_impl->publisher->Retract(); m_impl->publisher.reset(); }
	m_impl->service = nullptr;
	m_impl->outputSink.service = nullptr;
	{
		// A refresh already in flight may finish its log append; a refresh that
		// picks its snapshot up after Close must observe "log nothing".
		std::lock_guard lock(m_impl->shared->mutex);
		m_impl->shared->outputSink.service = nullptr;
	}
	m_impl->rows.clear();
	m_impl->resourceCount = 0;
	m_impl->inputModel = {};
	m_impl->NotifyWindow(nullptr, false);
	::SetEvent(m_impl->shared->stop);
	::SetEvent(m_impl->shared->wake);
	if (m_impl->worker.joinable() && m_impl->workerRetirement) {
		(void)workbench::WorkerRetirementService::Instance().Retire(
			std::move(m_impl->worker), std::move(*m_impl->workerRetirement), m_impl->shared);
		m_impl->workerRetirement.reset();
	}
	m_impl->shared.reset();
	m_impl->bandSegments.clear();
	m_impl->band = {};
	m_impl->welcomeSegments.clear();
	m_impl->welcomeModel = {};
	m_impl->hoveredWelcomeSegment = 0;
	m_impl->welcomeDetailsHovered = false;
	m_impl->welcomeDetailsText.clear();
	m_impl->tooltipToolCount = 0;
	if (m_impl->tooltip && ::IsWindow(m_impl->tooltip)) ::DestroyWindow(m_impl->tooltip);
	m_impl->tooltip = nullptr;
	m_impl->listScrollbar.Destroy();
	m_impl->graphScrollbar.Destroy();
	m_impl->history.clear();
	m_impl->graphRows.clear();
	if (m_impl->window && ::IsWindow(m_impl->window)) ::DestroyWindow(m_impl->window);
	m_impl->window = nullptr;
	m_impl->list = nullptr;
	m_impl->graphList = nullptr;
	m_impl->input = nullptr;
	m_impl->welcomeDetailsButton = nullptr;
}

void CScmWorkbenchTool::SetRoot(std::wstring root)
{
	if (m_impl->closed || !m_impl->shared || m_impl->root == root) return;
	m_impl->root = std::move(root);
	if (m_impl->remoteSource) return;
	{
		std::lock_guard lock(m_impl->shared->mutex);
		m_impl->shared->root = m_impl->root;
		++m_impl->shared->generation;
	}
	m_impl->ResetForRootChange();
	if (!m_impl->closed && m_impl->shared->wake) ::SetEvent(m_impl->shared->wake);
}
void CScmWorkbenchTool::SetRemoteSource(remote::RemoteDevelopment* source, std::uint64_t epoch,
	std::function<void(remote::RemoteGitDiff)> openPatch, std::function<void(std::wstring)> openUntracked,
	const remote::RemoteSessionSnapshot* connected, RemoteGitViewActions actions)
{
	if (m_impl->closed) return;
	m_impl->openPatch = std::move(openPatch);
	m_impl->openUntracked = std::move(openUntracked);
	if (!source) epoch = 0;
	const auto identity = connected && epoch && connected->epoch == epoch && !connected->sessionId.empty()
		? remote::BuildRemoteProjectIdentity(*connected) : std::nullopt;
	if (m_impl->remoteSource == source && m_impl->remoteEpoch == epoch) {
		const auto& view = m_impl->remoteView;
		if (!view && !identity) return;
		if (view && identity && view->connection.sessionId == connected->sessionId
			&& remote::MatchesRemoteReconnect(*identity, view->connection)) {
			if (!view->pending) view->actions = std::move(actions);
			return;
		}
	}
	const bool unconfirmed = source && !epoch && m_impl->remoteSource == source && m_impl->remoteView
		&& (m_impl->remoteView->uncertain || m_impl->remoteView->submitted);
	m_impl->CancelRemote();
	m_impl->remoteSource = source;
	m_impl->remoteEpoch = epoch;
	if (identity) {
		auto view = std::make_shared<RemoteGitView>();
		view->connection = *connected;
		view->actions = std::move(actions);
		m_impl->remoteView = std::move(view);
	}
	if (m_impl->window) ::SetWindowTextW(m_impl->window, L"");
	m_impl->remoteOptions = {};
	m_impl->remoteIssue = unconfirmed ? m_impl->RemoteFailure(L"outcome_unknown") : std::wstring{};
	m_impl->diffIssue.clear();
	m_impl->partialStatus = false;
	m_impl->listPointerDownIndex = -1;
	{
		std::lock_guard lock(m_impl->shared->mutex);
		m_impl->shared->remoteSelected = source != nullptr;
		m_impl->shared->root = source ? std::wstring{} : m_impl->root;
		++m_impl->shared->generation;
	}
	m_impl->ResetForRootChange();
	if (m_impl->window) Refresh();
}

bool CScmWorkbenchTool::HasRemoteRepository() const noexcept
{
	return m_impl->RemoteRepository();
}

bool CScmWorkbenchTool::RemoteGitBusy() const noexcept
{
	return m_impl->RemoteBusy();
}

bool CScmWorkbenchTool::RunRemoteGitCommand(std::string_view command)
{
	if (m_impl->closed || !m_impl->remoteSource ||
		(!command.starts_with("git.") && std::ranges::find(kLinuxGitCommands, command, &RemoteCommand::id)
			== std::end(kLinuxGitCommands))) return false;
	m_impl->RunRemote(command);
	return true;
}

void CScmWorkbenchTool::SetWelcomeWorkspaceState(EGitScmWelcomeWorkspaceState workspaceState)
{
	if (m_impl->welcomeWorkspaceState == workspaceState) return;
	m_impl->welcomeWorkspaceState = workspaceState;
	if (!m_impl->closed) m_impl->RebuildWelcome();
}
void CScmWorkbenchTool::SetPalette(const theme::ThemePalette& palette)
{
	m_impl->palette = palette;
	m_impl->UpdateListScrollbar();
	m_impl->UpdateGraphScrollbar();
	if (m_impl->window) {
		// Commit the palette across the complete native subtree. Parent-only
		// invalidation does not repaint EDIT/LISTBOX client areas and used to leave
		// the previous theme visible until the next unrelated interaction.
		(void)::RedrawWindow(m_impl->window, nullptr, nullptr,
			RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
	}
}
void CScmWorkbenchTool::SetInputLineCountRange(int minLineCount, int maxLineCount)
{
	const int lower = std::clamp(minLineCount, kScmInputLineCountLowerBound, kScmInputLineCountUpperBound);
	// Upstream bounds each key independently and does not reject the pair, so a
	// maximum below the minimum resolves to the minimum instead of failing.
	const int upper = std::max(lower,
		std::clamp(maxLineCount, kScmInputLineCountLowerBound, kScmInputLineCountUpperBound));
	if (lower == m_impl->inputMinLineCount && upper == m_impl->inputMaxLineCount) return;
	m_impl->inputMinLineCount = lower;
	m_impl->inputMaxLineCount = upper;
	m_impl->inputLineCount = std::clamp(m_impl->inputLineCount, lower, upper);
	// The box may already be laid out at the previous minimum, so re-measure from
	// the control's own line count rather than trusting the cached value.
	m_impl->UpdateInputHeight();
	m_impl->LayoutInput();
	m_impl->LayoutActionButton();
	m_impl->LayoutList();
	m_impl->LayoutWelcome();
	if (m_impl->window) ::InvalidateRect(m_impl->window, nullptr, FALSE);
}
void CScmWorkbenchTool::SetFileActivationCallback(FileActivationCallback callback) { m_impl->activateFile = std::move(callback); }
void CScmWorkbenchTool::SetStatusBarCommandsCallback(StatusBarCommandsCallback callback) { m_impl->statusBarCommands = std::move(callback); }
void CScmWorkbenchTool::SetCommandCallback(CommandCallback callback) { m_impl->runCommand = std::move(callback); }
void CScmWorkbenchTool::SetFileDecorationsCallback(FileDecorationsCallback callback)
{
	m_impl->fileDecorations = std::move(callback);
	// A consumer that arrives after the first refresh must not wait for the next
	// one to see a decorated tree, so it is handed what has already been published.
	if (m_impl->fileDecorations) m_impl->PublishFileDecorations();
}
void CScmWorkbenchTool::RepublishFileDecorations() { m_impl->PublishFileDecorations(); }
void CScmWorkbenchTool::SetTextResolver(TextResolver resolver)
{
	m_impl->text = std::move(resolver);
	if (!m_impl->closed) {
		m_impl->RebuildWelcome();
		// View headers and the Graph unsupported message are direct presentation
		// text, rather than provider data, so invalidate even if the welcome model
		// itself remained structurally identical.
		if (m_impl->window) ::InvalidateRect(m_impl->window, nullptr, FALSE);
	}
}
void CScmWorkbenchTool::SetPublicationTextResolver(PublicationTextResolver resolver)
{
	m_impl->publicationText = std::move(resolver);
	if (!m_impl->closed) m_impl->PublishAndRender();
}
void CScmWorkbenchTool::SetNativeSurfaceSink(NativeSurfaceSink sink)
{
	m_impl->nativeSurface.SetSink(std::move(sink));
}
bool CScmWorkbenchTool::SetNativeSurfaceTarget(
	const ScmNativeSurfaceTarget& target) noexcept
{
	return m_impl->nativeSurface.SetTarget(target);
}
void CScmWorkbenchTool::ClearNativeSurfaceTarget() noexcept
{
	m_impl->nativeSurface.ClearTarget();
}
void CScmWorkbenchTool::RefreshStrings()
{
	if (m_impl->closed) return;
	// The provider stores group labels and serialized diff titles, so redrawing
	// alone would retain the previous language. Re-publish before painting.
	m_impl->PublishAndRender();
}

void CScmWorkbenchTool::SetSourceControlService(SourceControlService* service)
{
	if (m_impl->service == service) return;
	// Retract through the old service before adopting the new one, so a handle
	// can never outlive the authority that issued it.
	if (m_impl->publisher) { (void)m_impl->publisher->Retract(); m_impl->publisher.reset(); }
	m_impl->service = service;
	if (service) m_impl->publisher = std::make_unique<GitScmPublisher>(service, BuiltinGitOwner());
	m_impl->EnsureGitChannel();
	if (!m_impl->closed) m_impl->PublishAndRender();
}

void CScmWorkbenchTool::SetGitOutputSink(GitOutputSink sink)
{
	if (m_impl->closed) return;
	m_impl->outputSink = std::move(sink);
	if (m_impl->shared) {
		// Same lock as root and generation: the worker snapshots the three of
		// them together, so a sink never pairs with a stale generation.
		std::lock_guard lock(m_impl->shared->mutex);
		m_impl->shared->outputSink = m_impl->outputSink;
	}
	// The sink can arrive after the provider started; activation-time channel
	// creation fires from whichever ordering happens second.
	m_impl->EnsureGitChannel();
}

void CScmWorkbenchTool::SetVisible(bool visible) { if (m_impl->window) ::ShowWindow(m_impl->window, visible ? SW_SHOW : SW_HIDE); }
void CScmWorkbenchTool::Refresh()
{
	if (m_impl->closed) return;
	if (m_impl->remoteSource) return m_impl->RequestRemoteStatus();
	if (!m_impl->shared->wake) return;
	{
		// A manual refresh supersedes work already in flight. The timer does not
		// advance this value, so an ordinary periodic refresh remains publishable.
		std::lock_guard lock(m_impl->shared->mutex);
		++m_impl->shared->generation;
	}
	::SetEvent(m_impl->shared->wake);
}
const GitScmState& CScmWorkbenchTool::State() const noexcept { return m_impl->state; }
std::size_t CScmWorkbenchTool::OpenRepositoryCount() const noexcept
{
	return m_impl->remoteSource ? 0 : m_impl->openRepositoryCount;
}
std::optional<GitHistoryItem> CScmWorkbenchTool::HistoryItem(std::wstring_view id) const
{
	const auto found = std::ranges::find(m_impl->history, id, &GitHistoryItem::id);
	if (found == m_impl->history.end()) return std::nullopt;
	return *found;
}

std::wstring CScmWorkbenchTool::CommitMessage() const { return m_impl->inputModel.value; }

void CScmWorkbenchTool::SetCommitMessage(std::wstring value)
{
	if (m_impl->closed || m_impl->inputModel.value == value) return;
	if (m_impl->remoteSource) {
		if (!m_impl->remoteView || !m_impl->inputModel.visible || !m_impl->inputModel.enabled) return;
		m_impl->remoteView->commit = value;
		m_impl->inputModel.value = std::move(value);
		m_impl->WriteInputText(m_impl->inputModel.value);
		return;
	}
	m_impl->inputModel.value = std::move(value);
	// The publisher is the authority for this value across provider
	// replacements, so it is updated even when no control exists yet.
	if (m_impl->publisher) (void)m_impl->publisher->SetInputBoxValue(ToUtf8(m_impl->inputModel.value));
	m_impl->WriteInputText(m_impl->inputModel.value);
	m_impl->UpdateInputHeight();
}
HWND CScmWorkbenchTool::GetHwnd() const noexcept { return m_impl->window; }

LRESULT CALLBACK CScmWorkbenchTool::WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
	if (message == WM_NCCREATE) {
		auto* self = static_cast<CScmWorkbenchTool*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
		::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
	}
	auto* self = reinterpret_cast<CScmWorkbenchTool*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
	if (!self || !self->m_impl) return ::DefWindowProcW(window, message, wParam, lParam);
	auto& impl = *self->m_impl;
	switch (message) {
	case WM_MOUSEWHEEL:
		impl.HandleMouseWheel(wParam, lParam);
		return 0;
	case WM_SIZE: {
		const bool previousDefer = impl.deferChildRepaint;
		impl.deferChildRepaint = true;
		impl.LayoutBand();
		impl.LayoutInput();
		impl.LayoutActionButton();
		impl.LayoutList();
		impl.LayoutWelcome();
		impl.deferChildRepaint = previousDefer;
		if (!previousDefer) {
			::RedrawWindow(window, nullptr, nullptr,
				RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
		}
		return 0;
	}
	case WM_ERASEBKGND: return 1;
	case WM_PAINT: {
		PAINTSTRUCT paint{};
		const HDC target = ::BeginPaint(window, &paint);
		if (target == nullptr) return 0;
		RECT client{};
		::GetClientRect(window, &client);
		const int width = std::max(0L, client.right - client.left);
		const int height = std::max(0L, client.bottom - client.top);
		const bool buffered = impl.windowBuffer.Ensure(target, width, height);
		const HDC dc = buffered ? impl.windowBuffer.Dc() : target;
		const HBRUSH brush = ::CreateSolidBrush(impl.palette.sideBar.ToColorRef());
		::FillRect(dc, &client, brush);
		::DeleteObject(brush);
		const HGDIOBJ previousFont = impl.font.Get() ? ::SelectObject(dc, impl.font.Get()) : nullptr;
		::SetBkMode(dc, TRANSPARENT);
		if (impl.band.visible) {
			impl.PaintViewHeader(dc, impl.RepositoriesHeaderBounds(),
				EScmTextKey::RepositoriesTitle, L"Repositories", impl.repositoriesCollapsed);
		}
		if (impl.ChangesHeaderVisible()) {
			impl.PaintViewHeader(dc, impl.ChangesHeaderBounds(), EScmTextKey::ChangesTitle, L"Changes",
				impl.changesCollapsed);
		}
		impl.PaintInputFrame(dc);
		impl.PaintActionButton(dc);
		impl.PaintWelcome(dc);
		impl.PaintGraph(dc);
		impl.PaintBand(dc);
		if (previousFont != nullptr) ::SelectObject(dc, previousFont);
		if (buffered) (void)impl.windowBuffer.Present(target, paint.rcPaint);
		::EndPaint(window, &paint);
		return 0;
	}
	case WM_LBUTTONDOWN: {
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (impl.BeginSashDrag(point)) return 0;
		break;
	}
	case WM_LBUTTONUP: {
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (impl.draggingSash) { impl.EndSashDrag(); return 0; }
		if (impl.ToggleSectionAt(point)) return 0;
		if (impl.InvokeSegmentAt(point)) return 0;
		if (impl.InvokeActionButtonAt(point)) return 0;
		if (impl.InvokeWelcomeSegmentAt(point)) return 0;
		break;
	}
	case WM_CAPTURECHANGED:
		// Capture can be taken away, so the drag ends here as well as on the button
		// up: a drag that believed it was still running would move the boundary on
		// the next unrelated mouse move.
		if (impl.draggingSash) { impl.draggingSash = false; }
		return 0;
	case WM_SETCURSOR: {
		if (reinterpret_cast<HWND>(wParam) != window) break;
		POINT point{};
		if (!::GetCursorPos(&point) || !::ScreenToClient(window, &point)) break;
		if (impl.draggingSash || impl.PointInSash(point)) {
			::SetCursor(::LoadCursorW(nullptr, IDC_SIZENS));
			return TRUE;
		}
		if (impl.SectionHeaderAt(point) != 0) {
			::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
			return TRUE;
		}
		const auto index = impl.SegmentIndexAt(point);
		if (index != 0 && !impl.bandSegments[index - 1].command.empty()) {
			::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
			return TRUE;
		}
		if (impl.actionButton && impl.actionButton->enabled && impl.ActionButtonPartAt(point) != 0) {
			::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
			return TRUE;
		}
		if (impl.WelcomeSegmentIndexAt(point) != 0) {
			::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
			return TRUE;
		}
		break;
	}
	case WM_MOUSEMOVE: {
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (impl.draggingSash) { impl.UpdateSashDrag(point); return 0; }
		const auto index = impl.SegmentIndexAt(point);
		// Only an action highlights: the name segment carries a title but runs
		// nothing, and highlighting it would advertise a click that does nothing.
		impl.SetHoveredSegment(index != 0 && impl.bandSegments[index - 1].kind == EBandSegment::Action ? index : 0);
		impl.SetHoveredActionButtonPart(impl.ActionButtonPartAt(point));
		impl.SetHoveredWelcomeSegment(impl.WelcomeSegmentIndexAt(point));
		if (!impl.trackingMouse) {
			TRACKMOUSEEVENT track{ sizeof(track), TME_LEAVE, window, 0 };
			impl.trackingMouse = ::TrackMouseEvent(&track) != FALSE;
		}
		return 0;
	}
	case WM_MOUSELEAVE:
		impl.trackingMouse = false;
		impl.SetHoveredSegment(0);
		impl.SetHoveredActionButtonPart(0);
		impl.SetHoveredWelcomeSegment(0);
		return 0;
	case WM_NOTIFY: {
		auto* const header = reinterpret_cast<NMHDR*>(lParam);
		if (header == nullptr || header->hwndFrom != impl.tooltip) break;
		if (header->code != TTN_GETDISPINFOW) break;
		// The tooltip keeps the returned pointer, so the text has to outlive this
		// call; `tooltipText` is that storage and is overwritten per request.
		const auto index = static_cast<std::size_t>(header->idFrom);
		if (index == 0 || index > impl.bandSegments.size()) break;
		impl.tooltipText = impl.bandSegments[index - 1].tooltip;
		reinterpret_cast<NMTTDISPINFOW*>(lParam)->lpszText = impl.tooltipText.data();
		return 0;
	}
	case WM_CONTEXTMENU: {
		// The list is a child window, so its own `DefWindowProc` forwards the
		// message here while `wParam` still names where the gesture landed.
		const HWND source = reinterpret_cast<HWND>(wParam);
		if (source != impl.list && source != impl.graphList) break;
		const bool fromKeyboard = lParam == static_cast<LPARAM>(-1);
		const POINT screen{
			static_cast<LONG>(static_cast<short>(LOWORD(lParam))),
			static_cast<LONG>(static_cast<short>(HIWORD(lParam))),
		};
		if (source == impl.graphList) impl.ShowHistoryItemContextMenu(screen, fromKeyboard);
		else impl.ShowContextMenu(screen, fromKeyboard);
		return 0;
	}
	case WM_DRAWITEM: {
		auto* draw = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
		if (draw != nullptr && draw->CtlID == kWelcomeDetailsControlId
			&& draw->hwndItem == impl.welcomeDetailsButton) {
			impl.DrawWelcomeDetails(*draw);
			return TRUE;
		}
		if (draw != nullptr && draw->CtlID == 1 && draw->hwndItem == impl.list
			&& draw->itemID != static_cast<UINT>(-1)) {
			RECT client{};
			::GetClientRect(impl.list, &client);
			const bool buffered = impl.listBuffer.Ensure(draw->hDC,
				std::max(0L, client.right - client.left), std::max(0L, client.bottom - client.top));
			const HDC dc = buffered ? impl.listBuffer.Dc() : draw->hDC;
			const HGDIOBJ previousFont = impl.font.Get() ? ::SelectObject(dc, impl.font.Get()) : nullptr;
			impl.PaintRow(dc, static_cast<int>(draw->itemID), draw->rcItem, draw->itemState);
			if (previousFont != nullptr) ::SelectObject(dc, previousFont);
			if (buffered) (void)impl.listBuffer.Present(draw->hDC, draw->rcItem);
			return TRUE;
		}
		if (draw != nullptr && draw->CtlID == kGraphControlId && draw->hwndItem == impl.graphList
			&& draw->itemID != static_cast<UINT>(-1)) {
			RECT client{};
			::GetClientRect(impl.graphList, &client);
			const bool buffered = impl.graphBuffer.Ensure(draw->hDC,
				std::max(0L, client.right - client.left), std::max(0L, client.bottom - client.top));
			const HDC dc = buffered ? impl.graphBuffer.Dc() : draw->hDC;
			const HGDIOBJ previousFont = impl.font.Get() ? ::SelectObject(dc, impl.font.Get()) : nullptr;
			impl.PaintGraphRow(dc, static_cast<int>(draw->itemID), draw->rcItem, draw->itemState);
			if (previousFont != nullptr) ::SelectObject(dc, previousFont);
			if (buffered) (void)impl.graphBuffer.Present(draw->hDC, draw->rcItem);
			return TRUE;
		}
		break;
	}
	case WM_CTLCOLORSTATIC: // A disabled EDIT asks for its background through this message.
	case WM_CTLCOLOREDIT: {
		if (reinterpret_cast<HWND>(lParam) != impl.input) break;
		const HDC dc = reinterpret_cast<HDC>(wParam);
		::SetTextColor(dc, impl.palette.primaryText.ToColorRef());
		::SetBkColor(dc, impl.palette.inputBackground.ToColorRef());
		::SetDCBrushColor(dc, impl.palette.inputBackground.ToColorRef());
		return reinterpret_cast<LRESULT>(::GetStockObject(DC_BRUSH));
	}
	case WM_CTLCOLORLISTBOX: {
		const HDC dc = reinterpret_cast<HDC>(wParam);
		::SetTextColor(dc, impl.palette.primaryText.ToColorRef());
		::SetBkColor(dc, impl.palette.sideBar.ToColorRef());
		::SetDCBrushColor(dc, impl.palette.sideBar.ToColorRef());
		return reinterpret_cast<LRESULT>(::GetStockObject(DC_BRUSH));
	}
	case WM_COMMAND:
		if (LOWORD(wParam) == kWelcomeDetailsControlId && HIWORD(wParam) == BN_CLICKED
			&& reinterpret_cast<HWND>(lParam) == impl.welcomeDetailsButton) {
			impl.OpenWelcomeDetails();
			return 0;
		}
		if (LOWORD(wParam) == 1 && HIWORD(wParam) == LBN_DBLCLK) { impl.ActivateSelection(); return 0; }
		if (LOWORD(wParam) == kInputControlId && HIWORD(wParam) == EN_CHANGE) { impl.OnInputChanged(); return 0; }
		break;
	case kResultMessage: {
		auto result = impl.TakeLatest();
		std::uint64_t generation = 0;
		{
			std::lock_guard lock(impl.shared->mutex);
			generation = impl.shared->generation;
		}
		if (result && result->generation == generation) {
			impl.ApplyWorkerResult(std::move(result));
		}
		return 0;
	}
	}
	return ::DefWindowProcW(window, message, wParam, lParam);
}

} // namespace workbench::scm
