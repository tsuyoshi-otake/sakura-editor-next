/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "CMainStatusBar.h"
#include "window/CEditWnd.h"
#include "CEditApp.h"
#include "apiwrap/CommonControl.h"
#include "apiwrap/DarkMode.h"
#include "workbench/IconMetrics.h"
#include "workbench/icons/CCodiconFont.h"
#include "workbench/icons/CodiconGlyphTable.h"
#include "workbench/icons/CodiconsActivityIcons.h"
#include "workbench/icons/LabelRunPainter.h"
#include "workbench/icons/ThemeIconResolver.h"

#include "charset/CCodeFactory.h"

#include <algorithm>
#include <array>
#include <cwctype>
#include <set>
#include <string_view>
#include <vector>

namespace {

constexpr UINT_PTR kSakuraStatusBarSubclassId = 1;

constexpr std::string_view kNotificationStatusId = "status.notifications";
constexpr std::string_view kRemoteHostStatusId = "status.host";
constexpr std::string_view kProblemsStatusId = "status.problems";
//! No VS Code counterpart (documented divergence in window/CLAUDE.md), so the id is
//! product-owned rather than borrowed from `status.scm.*`.
constexpr std::string_view kRepositoryStatusId = "sakura.status.scm.repository";
constexpr std::string_view kProblemsVisibilityStatusId = "status.problemsVisibility";
constexpr std::string_view kCurrentProblemStatusId = "statusbar.currentProblem";
constexpr std::string_view kRemoteShowMenuCommand = "workbench.action.remote.showMenu";
constexpr std::string_view kShowNotificationsCommand = "notifications.showList";
constexpr std::string_view kToggleStatusbarCommand = "workbench.action.toggleStatusbarVisibility";
constexpr std::string_view kToggleProblemsCommand = "workbench.actions.view.toggleProblems";
constexpr std::string_view kOpenSettingsCommand = "workbench.action.openSettings";
//! upstream getMarkersItemTurnedOff: `Command.arguments = ['@id:problems.visibility']`.
constexpr std::string_view kProblemsVisibilityCommandArguments = "[\"@id:problems.visibility\"]";
constexpr wchar_t kRemoteHostLabel[] = L"$(remote)";
//! upstream getMarkersItemTurnedOff().text is exactly '$(whole-word)'.
constexpr wchar_t kProblemsVisibilityLabel[] = L"$(whole-word)";

constexpr std::array<std::string_view, 8> kLegacyStatusbarIds{
	"", "status.editor.selection", "status.editor.eol", "sakura.status.editor.characterCode",
	"status.editor.encoding", "sakura.status.macroRecording", "status.editor.inputMode",
	"status.editor.zoom",
};

void FillSolidRect(HDC dc, const RECT& rect, COLORREF color) noexcept
{
	const HBRUSH brush = ::CreateSolidBrush(color);
	if (brush != nullptr) {
		::FillRect(dc, &rect, brush);
		::DeleteObject(brush);
	}
}

//! インラインアイコン 1 個が占める正方形の一辺。矩形の高さで頭打ちにする。
[[nodiscard]] int InlineStatusIconSide(int availableHeight, UINT dpi) noexcept
{
	return std::max(0, std::min(workbench::icons::ScaleDip(workbench::icons::kStatusIconDip, dpi),
		std::max(0, availableHeight)));
}

} // namespace

/*!
 * 文字コードの16進表示
 *
 * ステータスバー表示用に文字を16進表記に変換する
 *
 * @param [in] eCodeType 文字コードセット種別
 * @param [in] wide 表示する文字
 * @param [in] sStatusBar 共通設定 ステータスバー
 */
/* static */ std::wstring CMainStatusBar::UnicodeToHex(ECodeType eCodeType, std::wstring_view wide, const CommonSetting_Statusbar& sStatusBar)
{
	// 出力先バッファを確保する
	std::wstring buffer(32, L'\0');

	// Hex変換
	if (CCodeFactory::CreateCodeBase(eCodeType)->UnicodeToHex(std::data(wide), int(std::size(wide)), std::data(buffer), &sStatusBar) != RESULT_COMPLETE) {
		// 変換に失敗したらUNICODEで変換する
		CCodeFactory::CreateCodeBase(CODE_UTF16BE)->UnicodeToHex(std::data(wide), int(std::size(wide)), std::data(buffer), &sStatusBar);
	}

	// 出力先バッファのサイズを調整する
	buffer.resize(::wcsnlen(buffer.c_str(), std::size(buffer)));

	return buffer;
}

CMainStatusBar::CMainStatusBar(CEditWnd& owner) noexcept
	: m_owner(owner)
{
}

CMainStatusBar::~CMainStatusBar()
{
	// The frame's splitter and function-key bar may already be gone.
	ReleaseStatusWindows();
}

//	キーワード：ステータスバー順序
/* ステータスバー作成 */
void CMainStatusBar::CreateStatusBar()
{
	if( m_hwndStatusBar )return;

	/* ステータスバー */
	// WS_EX_COMPOSITED must not be set here.  This control paints entirely
	// through our own WM_PAINT handler (PaintStatusBar), which already renders
	// into a compatible-DC back buffer, so the extended style buys nothing --
	// and on this control it never stops re-invalidating: the client region is
	// dirty again the moment EndPaint returns, so GetMessage synthesises another
	// WM_PAINT forever and starves every other window's pending update region.
	// That is what produced the missing SCM / Activity Bar / terminal content
	// right after startup.  See window/CLAUDE.md.
	m_hwndStatusBar = ::CreateWindowEx(
		WS_EX_RIGHT,
		STATUSCLASSNAME,
		nullptr,
		// VS Code's status bar has no legacy resize grip.  Keeping SBARS_SIZEGRIP
		// reserves an extra system-scrollbar width after the rightmost item and
		// leaves the notifications bell visibly detached from the window edge.
		WS_CHILD/* | WS_VISIBLE*/,	// 2007.03.08 ryoji WS_VISIBLE 除去
		0, 0, 0, 0, // X, Y, nWidth, nHeight
		m_owner.GetHwnd(),
		cxx::WindowMessage::ChildId(IDW_STATUSBAR),
		CEditApp::getInstance()->GetAppInstance(),
		nullptr
	);

	if (!m_hwndStatusBar) return;
	InstallPaletteSubclass();

	/* プログレスバー */
	m_hwndProgressBar = ::CreateWindowEx(
		WS_EX_TOOLWINDOW,
		PROGRESS_CLASS,
		nullptr,
		WS_CHILD /*|  WS_VISIBLE*/,
		3,
		5,
		150,
		13,
		m_hwndStatusBar,
		nullptr,
		CEditApp::getInstance()->GetAppInstance(),
		nullptr
	);

	DarkMode::setProgressBarCtrlSubclass(m_hwndProgressBar);

	// ステータス項目のツールチップ。TTF_SUBCLASS でこのバーへ流れる
	// マウスメッセージをフックしてもらい、各ヒット領域の矩形を登録する。
	m_hwndTooltip = ::CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
		WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
		CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
		m_hwndStatusBar, nullptr,
		CEditApp::getInstance()->GetAppInstance(), nullptr);

	if( nullptr != m_owner.m_cFuncKeyWnd.GetHwnd() ){
		m_owner.m_cFuncKeyWnd.SizeBox_ONOFF( FALSE );
	}

	//スプリッターの、サイズボックスの位置を変更
	if (m_owner.m_cSplitterWnd.GetHwnd()) m_owner.m_cSplitterWnd.DoSplit(-1, -1);
}

void CMainStatusBar::ResetPaintState() noexcept
{
	if (m_hwndTooltip && ::IsWindow(m_hwndTooltip)) ::DestroyWindow(m_hwndTooltip);
	m_hwndTooltip = nullptr;
	m_statusbarTooltipTools.clear();
	m_statusbarHitTargets.clear();
	// WM_DRAWITEM may synchronously tear down the control. The active paint
	// restores its DC before releasing the selected resources in that case.
	if (!m_painting) {
		m_pendingHitTargets.clear();
		m_backBuffer.Reset();
		m_iconFontCache.clear();
	}
}

void CMainStatusBar::ReleaseStatusWindows() noexcept
{
	if (m_hwndProgressBar) ::DestroyWindow(m_hwndProgressBar);
	m_hwndProgressBar = nullptr;
	if (m_hwndStatusBar) {
		::RemoveWindowSubclass(m_hwndStatusBar, StatusBarSubclassProc, kSakuraStatusBarSubclassId);
		::DestroyWindow(m_hwndStatusBar);
		m_hwndStatusBar = nullptr;
	}
	ResetPaintState();
}

/* ステータスバー破棄 */
void CMainStatusBar::DestroyStatusBar()
{
	ReleaseStatusWindows();
	if( nullptr != m_owner.m_cFuncKeyWnd.GetHwnd() ){
		// Only a bottom function-key bar takes the grip from the closed status bar.
		m_owner.m_cFuncKeyWnd.SizeBox_ONOFF(m_owner.GetShareData()->CommonSettings().m_sWindow.m_nFUNCKEYWND_Place != 0);
	}
	//スプリッターの、サイズボックスの位置を変更
	if (m_owner.m_cSplitterWnd.GetHwnd()) m_owner.m_cSplitterWnd.DoSplit(-1, -1);
}

void CMainStatusBar::SetPalette(const theme::ThemePalette& palette) noexcept
{
	m_palette = palette;
	if (m_hwndStatusBar != nullptr) {
		::InvalidateRect(m_hwndStatusBar, nullptr, FALSE);
	}
}

void CMainStatusBar::SetScmStatusCommands(std::vector<workbench::scm::ScmCommand> commands)
{
	if (m_scmCommands == commands) return;
	m_scmCommands = std::move(commands);
	if (m_hwndStatusBar != nullptr) ::InvalidateRect(m_hwndStatusBar, nullptr, FALSE);
}

void CMainStatusBar::SetWorkbenchCommandCallback(
	std::function<void(std::string_view, std::string_view)> callback)
{
	m_workbenchCommandCallback = std::move(callback);
}

void CMainStatusBar::SetStatusbarVisibilityCallback(
	std::function<void(std::string_view, bool)> callback)
{
	m_statusbarVisibilityCallback = std::move(callback);
}

void CMainStatusBar::SetStatusbarViewSnapshot(workbench::statusbar::StatusbarViewSnapshot snapshot)
{
	m_statusbarViewSnapshot = std::move(snapshot);
	if (m_hwndStatusBar != nullptr) ::InvalidateRect(m_hwndStatusBar, nullptr, FALSE);
}

void CMainStatusBar::SetProblemsStatus(ProblemsStatusbarState state)
{
	if (m_problemsStatus == state) return;
	m_problemsStatus = std::move(state);
	if (m_hwndStatusBar != nullptr) ::InvalidateRect(m_hwndStatusBar, nullptr, FALSE);
}

void CMainStatusBar::SetRemoteHost(std::wstring label)
{
	if (m_remoteHost == label) return;
	m_remoteHost = std::move(label);
	if (m_hwndStatusBar) ::InvalidateRect(m_hwndStatusBar, nullptr, FALSE);
}

void CMainStatusBar::SetRepositoryStatus(RepositoryStatusbarState state)
{
	if (m_repositoryStatus == state) return;
	m_repositoryStatus = std::move(state);
	if (m_hwndStatusBar != nullptr) ::InvalidateRect(m_hwndStatusBar, nullptr, FALSE);
}

bool CMainStatusBar::IsStatusbarEntryVisible(std::string_view id, bool providerVisible) const noexcept
{
	return m_statusbarViewSnapshot.IsVisible(id, providerVisible);
}

int CMainStatusBar::ReservedRightWidth() const noexcept
{
	if (!IsStatusbarEntryVisible(kNotificationStatusId)) return 0;
	const UINT dpi = m_hwndStatusBar != nullptr ? (std::max)(96u, ::GetDpiForWindow(m_hwndStatusBar)) : 96u;
	return workbench::icons::ScaleDip(28, dpi);
}

std::string_view CMainStatusBar::LegacyEntryIdForPart(int part) noexcept
{
	if (part < 0 || static_cast<std::size_t>(part) >= kLegacyStatusbarIds.size()) return {};
	return kLegacyStatusbarIds[static_cast<std::size_t>(part)];
}

HFONT CMainStatusBar::AcquireIconFont(std::wstring_view faceName, int height) noexcept
{
	const auto existing = std::ranges::find_if(m_iconFontCache, [faceName, height](const auto& font) {
		return font.Matches(faceName, height);
	});
	if (existing != m_iconFontCache.end()) return existing->Get();

	// `workbench/icons/LabelRunPainter.h` が唯一の LOGFONTW 組み立て規則。ここで
	// 別の複製を持つと、ホバーと違う書体でグリフが描かれかねない。空の書体名・
	// 高さ 0 以下・LF_FACESIZE を超える書体名はそちら側で弾かれる（fail-closed）。
	cxx::ResourceHolder<&::DeleteObject, HFONT> font{ workbench::icons::CreateLabelRunGlyphFont(faceName, height) };
	if (!font) return nullptr;
	const auto handle = font.get();
	const bool cached = platform::foundation::CallbackBoundary::Try([&] {
		m_iconFontCache.emplace_back(faceName, height, std::move(font));
	});
	return cached ? handle : nullptr;
}

void CMainStatusBar::InstallPaletteSubclass() noexcept
{
	if (m_hwndStatusBar == nullptr) return;
	// The recursive darkmodelib pass runs after child creation. Remove only its
	// status-bar painter, then put Sakura's palette-aware painter last in the chain.
	DarkMode::removeStatusBarCtrlSubclass(m_hwndStatusBar);
	::RemoveWindowSubclass(m_hwndStatusBar, StatusBarSubclassProc, kSakuraStatusBarSubclassId);
	::SetWindowSubclass(m_hwndStatusBar, StatusBarSubclassProc, kSakuraStatusBarSubclassId,
		reinterpret_cast<DWORD_PTR>(this));
	::InvalidateRect(m_hwndStatusBar, nullptr, FALSE);
}

LRESULT CALLBACK CMainStatusBar::StatusBarSubclassProc(cxx::WindowMessage::Handle window, UINT message,
	cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR subclassId, DWORD_PTR referenceData) noexcept
{
	auto* self = reinterpret_cast<CMainStatusBar*>(referenceData);
	switch (message) {
	case WM_ERASEBKGND:
		return TRUE;
	case WM_PRINTCLIENT:
		if (self != nullptr && reinterpret_cast<HDC>(wParam) != nullptr) {
			self->PaintStatusBar(reinterpret_cast<HDC>(wParam));
			return 0;
		}
		break;
	case WM_PAINT:
		if (self != nullptr) {
			PAINTSTRUCT paint{};
			const HDC dc = ::BeginPaint(window, &paint);
			self->PaintStatusBar(dc);
			::EndPaint(window, &paint);
			return 0;
		}
		break;
	case WM_THEMECHANGED:
		::InvalidateRect(window, nullptr, FALSE);
		break;
	case WM_LBUTTONUP:
	case WM_CONTEXTMENU:
		if (self && platform::foundation::CallbackBoundary::Invoke([&] {
			const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			if (message == WM_LBUTTONUP) return self->InvokeBuiltinItemAt(point);
			self->ShowContextMenu(point);
			return true;
		}, []() noexcept { return true; })) {
			// A failed command is consumed, never replayed by the native bar.
			return 0;
		}
		break;
	case WM_SETCURSOR:
		if (self != nullptr) {
			POINT point{};
			if (::GetCursorPos(&point) && ::ScreenToClient(window, &point) && self->CommandAt(point)) {
				::SetCursor(::LoadCursor(nullptr, IDC_HAND));
				return TRUE;
			}
		}
		break;
	case WM_NCDESTROY:
		::RemoveWindowSubclass(window, StatusBarSubclassProc, subclassId);
		if (self != nullptr && self->m_hwndStatusBar == window) {
			self->m_hwndStatusBar = nullptr;
			self->m_hwndProgressBar = nullptr;
			self->ResetPaintState();
		}
		break;
	default:
		break;
	}
	return ::DefSubclassProc(window, message, wParam, lParam);
}

// Owner-draw, painting and a tracked menu can run nested window procedures.
bool CMainStatusBar::OwnsStatusWindow(cxx::WindowMessage::Handle window) const noexcept
{
	return window == m_hwndStatusBar && ::IsWindow(window);
}

void CMainStatusBar::PaintStatusBar(HDC dc) noexcept
{
	const auto window = m_hwndStatusBar;
	if (!dc || !window || m_painting) return;

	RECT client{};
	if (!::GetClientRect(window, &client)) return;
	const int width = client.right - client.left;
	const int height = client.bottom - client.top;
	if (width <= 0 || height <= 0) return;

	const bool buffered = m_backBuffer.Ensure(dc, width, height);
	const HDC target = buffered ? m_backBuffer.Dc() : dc;
	const int saved = ::SaveDC(target);
	if (!saved) return;

	m_painting = true;
	const bool drawn = platform::foundation::CallbackBoundary::Try([&] {
		DrawStatusBar(target, client, m_pendingHitTargets);
	});
	::RestoreDC(target, saved);
	m_painting = false;
	if (!OwnsStatusWindow(window)) {
		m_pendingHitTargets.clear();
		m_backBuffer.Reset();
		m_iconFontCache.clear();
		return;
	}

	if (drawn && (!buffered || m_backBuffer.Present(dc, client))) {
		m_statusbarHitTargets.swap(m_pendingHitTargets);
		m_pendingHitTargets.clear();
		if (!platform::foundation::CallbackBoundary::Try([&] { SyncStatusbarTooltips(); })) {
			UnregisterStatusbarTooltips();
		}
	} else if (!buffered) {
		// A direct partial draw no longer corresponds to any complete layout.
		m_statusbarHitTargets.clear();
		UnregisterStatusbarTooltips();
	}
	m_pendingHitTargets.clear();
}

void CMainStatusBar::DrawStatusBar(HDC target, const RECT& client, std::vector<StatusbarHitTarget>& targets)
{
	const int width = client.right - client.left;
	const int height = client.bottom - client.top;
	// Match the VS Code workbench status treatment: the complete bar carries
	// the active accent, while every label and line icon uses its paired
	// high-contrast foreground.
	FillSolidRect(target, client, m_palette.Color(theme::ColorRole::Accent).ToColorRef());
	::SetBkMode(target, TRANSPARENT);
	::SetTextColor(target, GetTextColor());
	const HFONT font = reinterpret_cast<HFONT>(::SendMessageW(m_hwndStatusBar, WM_GETFONT, 0, 0));
	if (font) (void)::SelectObject(target, font);

	const UINT dpi = static_cast<UINT>(::GetDpiForWindow(m_hwndStatusBar));
	const int itemInset = workbench::icons::ScaleDip(workbench::icons::kStatusItemInsetDip, dpi);
	const COLORREF iconColor = GetTextColor();

	// 実 VS Code は StatusBarItem.text も SourceControl.statusBarCommands の
	// Command.title も同じ renderLabelWithIcons で描く。
	// 測る側も描く側も `workbench/icons/LabelRunPainter.h` が唯一の規則。ここに 3 つ目
	// の写しを置くと、同じ `$(name)` がステータスバーと SCM ビューと他のワークベンチ面で別の絵・
	// 別の幅になり得る。`itemInset` の扱いだけはこの呼び出し側の都合なので、内側余白を
	// 差し引いた矩形を渡す（矩形の解釈を 2 通りにしない）。
	const auto measureLabelRuns = [&](const std::vector<workbench::icons::SLabelRun>& runs, int iconSide) {
		return workbench::icons::MeasureLabelRuns(target, runs, iconSide);
	};
	// `release` は空。ここで返る `HFONT` は `m_iconFontCache` の所有物で、書体レジストリ
	// 差し替え時にキャッシュ側がまとめて解放する（window/CLAUDE.md の解放契約）。
	// 描画のたびに破棄すると、次の再描画がぶら下がったハンドルを選択することになる。
	const workbench::icons::SLabelRunFontProvider glyphFonts{
		.acquire = [this](std::wstring_view faceName, int height) { return AcquireIconFont(faceName, height); },
		.release = {},
	};
	const auto drawLabelRuns = [&](const std::vector<workbench::icons::SLabelRun>& runs,
		const RECT& itemRect, int iconSide) {
		const RECT content{
			std::min<LONG>(std::max<LONG>(itemRect.left, itemRect.right - itemInset), itemRect.left + itemInset),
			itemRect.top,
			std::max<LONG>(itemRect.left, itemRect.right - itemInset),
			itemRect.bottom,
		};
		workbench::icons::DrawLabelRuns(target, runs, content, iconSide, iconColor, glyphFonts);
	};

	// VS Code's leftmost status entry is the remote host indicator (`status.host`),
	// then the SCM provider's published `statusBarCommands`. Do not fold the remote
	// glyph into the branch item: they are separate hit targets and commands.
	int leftCursor = 0;
	if (IsStatusbarEntryVisible(kRemoteHostStatusId)) {
		const int remoteIconSide = InlineStatusIconSide(height, dpi);
		const auto runs = workbench::icons::ParseLabelWithIcons(
			m_remoteHost.empty() ? std::wstring(kRemoteHostLabel) : kRemoteHostLabel + (L" " + m_remoteHost),
			workbench::icons::CCodiconFont::Instance().FaceName());
		const int itemWidth = workbench::icons::StatusItemPartWidthPixels(
			measureLabelRuns(runs, remoteIconSide), dpi);
		const int right = std::min(width, leftCursor + itemWidth);
		if (right > leftCursor) {
			const RECT itemRect{ leftCursor, 0, right, height };
			drawLabelRuns(runs, itemRect, remoteIconSide);
			targets.push_back({
				std::string(kRemoteHostStatusId), itemRect, std::string(kRemoteShowMenuCommand) });
			leftCursor = right;
		}
	}

	int scmWidth = leftCursor;
	if (IsStatusbarEntryVisible("status.scm")) {
		const int scmIconSide = InlineStatusIconSide(height, dpi);
		for (const auto& command : m_scmCommands) {
			if (command.Title().empty()) break;
			const std::wstring title = u8stowcs(command.Title());
			const auto runs = workbench::icons::ParseLabelWithIcons(
				title, workbench::icons::CCodiconFont::Instance().FaceName());
			const int itemWidth = workbench::icons::StatusItemPartWidthPixels(
				measureLabelRuns(runs, scmIconSide), dpi);
			const int right = std::min(width, scmWidth + itemWidth);
			if (right <= scmWidth) break;
			const RECT itemRect{ scmWidth, 0, right, height };
			drawLabelRuns(runs, itemRect, scmIconSide);
			targets.push_back({ "status.scm", itemRect, command.Id() });
			scmWidth = right;
		}
	}

	// Repository name and visibility sit right after the branch/sync commands, so the
	// answer to "which repository, public or private" is read next to the branch.
	if (IsStatusbarEntryVisible(kRepositoryStatusId) && !m_repositoryStatus.text.empty()) {
		const int iconSide = InlineStatusIconSide(height, dpi);
		const auto runs = workbench::icons::ParseLabelWithIcons(
			m_repositoryStatus.text, workbench::icons::CCodiconFont::Instance().FaceName());
		const int itemWidth = workbench::icons::StatusItemPartWidthPixels(
			measureLabelRuns(runs, iconSide), dpi);
		const int right = std::min(width, scmWidth + itemWidth);
		if (right > scmWidth) {
			const RECT itemRect{ scmWidth, 0, right, height };
			drawLabelRuns(runs, itemRect, iconSide);
			targets.push_back({
				std::string(kRepositoryStatusId), itemRect, {}, {}, m_repositoryStatus.tooltip });
			scmWidth = right;
		}
	}

	// VS Code の左寄せ優先度順: status.scm.*(10000) -> status.problems(50) ->
	// status.problemsVisibility(49) -> statusbar.currentProblem(0)。
	// `status.problems` のテキストは upstream の IStatusbarEntry.text
	// ("$(error) N $(warning) N[ $(info) N]") をそのまま渡されており、
	// ParseLabelWithIcons が `$(name)` を codicon に解決する。
	if (IsStatusbarEntryVisible(kProblemsStatusId) && !m_problemsStatus.problemsText.empty()) {
		const int iconSide = InlineStatusIconSide(height, dpi);
		const auto runs = workbench::icons::ParseLabelWithIcons(
			m_problemsStatus.problemsText, workbench::icons::CCodiconFont::Instance().FaceName());
		const int itemWidth = workbench::icons::StatusItemPartWidthPixels(
			measureLabelRuns(runs, iconSide), dpi);
		const int right = std::min(width, scmWidth + itemWidth);
		if (right > scmWidth) {
			const RECT itemRect{ scmWidth, 0, right, height };
			drawLabelRuns(runs, itemRect, iconSide);
			targets.push_back({
				std::string(kProblemsStatusId), itemRect,
				std::string(kToggleProblemsCommand), {}, m_problemsStatus.problemsTooltip });
			scmWidth = right;
		}
	}

	// `problems.visibility` が false の間だけ現れる警告項目（upstream kind:'warning'）。
	// パレットの警告色を背景にして警告 affordance に対応させる。
	if (m_problemsStatus.problemsVisibilityOff && IsStatusbarEntryVisible(kProblemsVisibilityStatusId)) {
		const int iconSide = InlineStatusIconSide(height, dpi);
		const auto runs = workbench::icons::ParseLabelWithIcons(
			kProblemsVisibilityLabel, workbench::icons::CCodiconFont::Instance().FaceName());
		const int itemWidth = workbench::icons::StatusItemPartWidthPixels(
			measureLabelRuns(runs, iconSide), dpi);
		const int right = std::min(width, scmWidth + itemWidth);
		if (right > scmWidth) {
			const RECT itemRect{ scmWidth, 0, right, height };
			FillSolidRect(target, itemRect, m_palette.Color(theme::ColorRole::Warning).ToColorRef());
			drawLabelRuns(runs, itemRect, iconSide);
			targets.push_back({
				std::string(kProblemsVisibilityStatusId), itemRect,
				std::string(kOpenSettingsCommand),
				std::string(kProblemsVisibilityCommandArguments),
				m_problemsStatus.problemsVisibilityTooltip });
			scmWidth = right;
		}
	}

	// `statusbar.currentProblem`: キャレットが乗ったマーカーの severity codicon +
	// メッセージ先頭行。コマンドもツールチップも持たない（upstream はクリック不可）。
	if (!m_problemsStatus.currentProblemText.empty() && IsStatusbarEntryVisible(kCurrentProblemStatusId)) {
		const int iconSide = InlineStatusIconSide(height, dpi);
		const auto runs = workbench::icons::ParseLabelWithIcons(
			m_problemsStatus.currentProblemText, workbench::icons::CCodiconFont::Instance().FaceName());
		const int itemWidth = workbench::icons::StatusItemPartWidthPixels(
			measureLabelRuns(runs, iconSide), dpi);
		const int right = std::min(width, scmWidth + itemWidth);
		if (right > scmWidth) {
			const RECT itemRect{ scmWidth, 0, right, height };
			drawLabelRuns(runs, itemRect, iconSide);
			targets.push_back({ std::string(kCurrentProblemStatusId), itemRect });
			scmWidth = right;
		}
	}

	const int partCount = static_cast<int>(::SendMessageW(m_hwndStatusBar, SB_GETPARTS, 0, 0));
	// パート 0 はレガシーのドキュメント状態が占める帯。ドキュメントが無い場合は
	// ステータスバー自身のクライアント矩形を使う。
	RECT messageRect = client;
	if (partCount > 0) {
		(void)::SendMessageW(m_hwndStatusBar, SB_GETRECT, 0, cxx::WindowMessage::ToLong(&messageRect));
	}
	messageRect.left = std::max<LONG>(messageRect.left, scmWidth);
	// The final right-aligned entry owns the full client edge.  The notification
	// item's own 28-DIP hit target supplies its padding, matching VS Code's
	// rightmost statusbar item instead of preserving a removed size-grip gap.
	LONG statusContentRight = client.right;
	statusContentRight = (std::max<LONG>)(messageRect.left, statusContentRight);
	RECT notificationRect{};
	if (IsStatusbarEntryVisible(kNotificationStatusId)) {
		const int notificationWidth = ReservedRightWidth();
		notificationRect = { (std::max<LONG>)(messageRect.left, statusContentRight - notificationWidth),
			messageRect.top, statusContentRight, messageRect.bottom };
		messageRect.right = (std::min)(messageRect.right, notificationRect.left);
	}

	for (int part = 0; part < partCount; ++part) {
		RECT partRect{};
		if (::SendMessageW(m_hwndStatusBar, SB_GETRECT, part, cxx::WindowMessage::ToLong(&partRect)) == FALSE) continue;
		if (part == 0) partRect = messageRect;
		const auto entryId = LegacyEntryIdForPart(part);
		if (!entryId.empty()) {
			if (!IsStatusbarEntryVisible(entryId)) continue;
			targets.push_back({ std::string(entryId), partRect });
		}
		const LRESULT textInfo = ::SendMessageW(m_hwndStatusBar, SB_GETTEXTLENGTHW, part, 0);
		const UINT textLength = LOWORD(textInfo);
		const UINT style = HIWORD(textInfo);
		std::vector<wchar_t> text(static_cast<size_t>(textLength) + 1, L'\0');
		const LRESULT itemData = ::SendMessageW(m_hwndStatusBar, SB_GETTEXTW, part,
			cxx::WindowMessage::ToLong(text.data()));
		if ((style & SBT_OWNERDRAW) != 0) {
			DRAWITEMSTRUCT drawItem{ ODT_STATIC, 0, static_cast<UINT>(part), ODA_DRAWENTIRE, 0,
				m_hwndStatusBar, target, partRect, static_cast<ULONG_PTR>(itemData) };
			// A part must not change the text, font or clipping of its neighbours.
			const int saved = ::SaveDC(target);
			if (saved) {
				const auto window = m_hwndStatusBar;
				::SendMessageW(::GetParent(window), WM_DRAWITEM,
					cxx::WindowMessage::ToWord(::GetDlgCtrlID(window)), cxx::WindowMessage::ToLong(&drawItem));
				::RestoreDC(target, saved);
				if (!OwnsStatusWindow(window)) return;
			}
		} else if (textLength != 0) {
			// Each part already reserves the full adjacent gap. Keep half before the
			// label and leave the other half after it so exact GDI extents do not
			// ellipsize and neighbouring labels still remain eight DIP apart.
			partRect.left = std::min<LONG>(partRect.right, partRect.left + itemInset);
			::DrawTextW(target, text.data(), static_cast<int>(textLength), &partRect,
				DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		}
	}

	if (notificationRect.right > notificationRect.left) {
		const int side = InlineStatusIconSide(notificationRect.bottom - notificationRect.top, dpi);
		// The notification center is unavailable. Keep the stable rightmost
		// entry and route its command through the workbench like other entries.
		const auto glyph = workbench::icons::FindCodiconGlyph(L"bell");
		const auto& codiconFont = workbench::icons::CCodiconFont::Instance();
		const HFONT glyphFont = codiconFont.IsAvailable()
			? AcquireIconFont(codiconFont.FaceName(), std::max(1, side)) : nullptr;
		if (glyph && glyphFont != nullptr) {
			const HFONT previousFont = static_cast<HFONT>(::SelectObject(target, glyphFont));
			wchar_t text[2]{ *glyph, L'\0' };
			RECT glyphRect = notificationRect;
			::DrawTextW(target, text, 1, &glyphRect,
				DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP | DT_NOPREFIX);
			::SelectObject(target, previousFont);
		}
		targets.emplace_back(std::string(kNotificationStatusId), notificationRect, std::string(kShowNotificationsCommand));
	}
}

const CMainStatusBar::StatusbarHitTarget* CMainStatusBar::CommandAt(POINT point) const noexcept
{
	const auto hit = std::ranges::find_if(m_statusbarHitTargets, [point](const auto& target) {
		return !target.command.empty() && target.Contains(point);
	});
	return hit == m_statusbarHitTargets.end() ? nullptr : &*hit;
}

bool CMainStatusBar::InvokeBuiltinItemAt(POINT point) const
{
	if (!m_workbenchCommandCallback) return false;
	const auto* target = CommandAt(point);
	if (!target) return false;
	// The callback may repaint twice or detach itself synchronously.
	// Its views must not depend on a vector slot or the installed handler.
	const auto command = target->command;
	const auto arguments = target->argumentsJson;
	const auto invoke = m_workbenchCommandCallback;
	invoke(command, arguments);
	return true;
}

void CMainStatusBar::UnregisterStatusbarTooltips() noexcept
{
	// Tool ids are local to the bar and assigned consecutively. Keep the
	// backing strings alive until their registrations have been removed.
	if (m_hwndTooltip && ::IsWindow(m_hwndTooltip)) {
		TOOLINFOW tool{};
		tool.cbSize = sizeof(tool);
		tool.hwnd = m_hwndStatusBar;
		for (std::size_t index = 0; index < m_statusbarTooltipTools.size(); ++index) {
			tool.uId = index + 1;
			::SendMessageW(m_hwndTooltip, TTM_DELTOOLW, 0, cxx::WindowMessage::ToLong(&tool));
		}
	}
	m_statusbarTooltipTools.clear();
}

void CMainStatusBar::SyncStatusbarTooltips()
{
	if (!m_hwndTooltip || !::IsWindow(m_hwndTooltip)) return;
	std::vector<StatusbarTooltipTool> tools;
	for (const auto& target : m_statusbarHitTargets) {
		if (!target.tooltip.empty()) tools.emplace_back(target.bounds, target.tooltip);
	}
	if (tools == m_statusbarTooltipTools) return;
	UnregisterStatusbarTooltips();
	m_statusbarTooltipTools.swap(tools);

	TOOLINFOW tool{};
	tool.cbSize = sizeof(tool);
	tool.uFlags = TTF_SUBCLASS;
	tool.hwnd = m_hwndStatusBar;
	for (std::size_t index = 0; index < m_statusbarTooltipTools.size(); ++index) {
		auto& entry = m_statusbarTooltipTools[index];
		tool.uId = index + 1;
		entry.Bind(tool);
		if (!cxx::WindowMessage::Send<bool>(m_hwndTooltip, TTM_ADDTOOLW, 0, &tool)) {
			UnregisterStatusbarTooltips();
			return;
		}
	}
}

std::optional<std::string> CMainStatusBar::EntryIdAt(POINT clientPoint) const
{
	const auto hit = std::ranges::find_if(m_statusbarHitTargets, [clientPoint](const auto& target) {
		return target.Contains(clientPoint);
	});
	if (hit == m_statusbarHitTargets.end()) return std::nullopt;
	return hit->id;
}

void CMainStatusBar::ShowContextMenu(POINT screenPoint)
{
	if (m_hwndStatusBar == nullptr) return;
	if (screenPoint.x == -1 && screenPoint.y == -1) {
		RECT rect{};
		::GetWindowRect(m_hwndStatusBar, &rect);
		screenPoint = { rect.left + (rect.right - rect.left) / 2, rect.top + (rect.bottom - rect.top) / 2 };
	}
	POINT clientPoint = screenPoint;
	(void)::ScreenToClient(m_hwndStatusBar, &clientPoint);
	const auto clickedId = EntryIdAt(clientPoint);

	cxx::ResourceHolder<&::DestroyMenu> menu{ ::CreatePopupMenu() };
	if (!menu) return;
	constexpr UINT kHideStatusbarMenu = 1;
	constexpr UINT kHideClickedMenu = 2;
	constexpr UINT kFirstEntryMenu = 100;
	::AppendMenuW(menu, MF_STRING, kHideStatusbarMenu, L"ステータス バーを非表示");
	::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

	// TrackPopupMenu can pump a new provider snapshot. Preserve the command
	// ids shown to the user instead of retaining pointers into that snapshot.
	std::vector<std::string> menuEntries;
	std::set<std::string, std::less<>> seen;
	for (const auto& entry : m_statusbarViewSnapshot.Entries()) {
		if (!entry.ProviderVisible() || entry.Name().empty() || !seen.insert(entry.Id()).second) continue;
		const UINT command = kFirstEntryMenu + static_cast<UINT>(menuEntries.size());
		const UINT flags = MF_STRING | (IsStatusbarEntryVisible(entry.Id()) ? MF_CHECKED : MF_UNCHECKED);
		::AppendMenuW(menu, flags, command, entry.Name().c_str());
		menuEntries.push_back(entry.Id());
	}

	bool canHideClicked = false;
	if (clickedId && IsStatusbarEntryVisible(*clickedId)) {
		const auto found = std::find_if(m_statusbarViewSnapshot.Entries().begin(), m_statusbarViewSnapshot.Entries().end(),
			[&clickedId](const auto& entry) { return entry.Id() == *clickedId; });
		if (found != m_statusbarViewSnapshot.Entries().end()) {
			::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
			const std::wstring label = L"'" + found->Name() + L"' を非表示";
			::AppendMenuW(menu, MF_STRING, kHideClickedMenu, label.c_str());
			canHideClicked = true;
		}
	}

	const auto window = m_hwndStatusBar;
	const UINT selected = ::TrackPopupMenu(menu,
		TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, screenPoint.x, screenPoint.y, 0,
		m_owner.GetHwnd(), nullptr);
	menu.reset(nullptr);
	if (!selected || !OwnsStatusWindow(window)) return;
	if (selected == kHideStatusbarMenu) {
		if (const auto invoke = m_workbenchCommandCallback) invoke(kToggleStatusbarCommand, {});
	} else if (selected == kHideClickedMenu && canHideClicked && clickedId) {
		if (const auto change = m_statusbarVisibilityCallback) change(*clickedId, true);
	} else if (selected >= kFirstEntryMenu && selected - kFirstEntryMenu < menuEntries.size()) {
		const auto& id = menuEntries[selected - kFirstEntryMenu];
		if (const auto change = m_statusbarVisibilityCallback) change(id, IsStatusbarEntryVisible(id));
	}
}

/*!
	@brief メッセージの表示
	
	指定されたメッセージをステータスバーに表示する．
	メニューバー右端に入らないものや，桁位置表示を隠したくないものに使う
	
	呼び出し前にSendStatusMessage2IsEffective()で処理の有無を
	確認することで無駄な処理を省くことが出来る．

	@param msg [in] 表示するメッセージ
	@date 2005.07.09 genta 新規作成
	
	@sa SendStatusMessage2IsEffective
*/
void CMainStatusBar::SendStatusMessage2( const WCHAR* msg )
{
	if( nullptr != m_hwndStatusBar ){
		SetStatusText(0, SBT_NOBORDERS, msg);
	}
}

/*!
	@brief 文字列をステータスバーの指定されたパートに表示する
	
	@param nIndex [in] パートのインデクス
	@param nOption [in] 描画オペレーションタイプ
	@param pszText [in] 表示テキスト
	@param textLen [in] 表示テキストの文字数
*/
bool CMainStatusBar::SetStatusText(int nIndex, int nOption, const WCHAR* pszText, size_t textLen /* = SIZE_MAX */)
{
	if( !m_hwndStatusBar ){
		assert(m_hwndStatusBar != nullptr);
		return false;
	}
	// StatusBar_SetText 関数を呼びだすかどうかを判定する
	// （StatusBar_SetText は SB_SETTEXT メッセージを SendMessage で送信する）
	bool bDraw = true;
	do {
		// オーナードローの場合は SB_SETTEXT メッセージを無条件に発行するように判定
		// 本来表示に変化が無い場合には呼び出さない方が表示のちらつきが減るので好ましいが
		// 判定が難しいので諦める
		if( nOption == SBT_OWNERDRAW ){
			break;
		}
		// オーナードローではない場合で NULLの場合は空文字に置き換える
		// NULL を渡しても問題が無いのかどうか公式ドキュメントに記載されていない
		// NULL のままでも問題は発生しないようだが念の為に対策を追加
		if( pszText == nullptr ){
			static const wchar_t emptyStr[] = L"";
			pszText = emptyStr;
			textLen = 0;
		}
		LRESULT res = ::ApiWrap::StatusBar_GetTextLength( m_hwndStatusBar, nIndex );
		// 表示オペレーション値が変化する場合は SB_SETTEXT メッセージを発行
		if( HIWORD(res) != nOption ){
			break;
		}
		size_t prevTextLen = LOWORD(res);
		WCHAR prev[1024];
		// 設定済みの文字列長が長過ぎて取得できない場合は、SB_SETTEXT メッセージを発行
		if( prevTextLen >= int(std::size(prev)) ){
			break;
		}
		// 設定する文字列長パラメータが SIZE_MAX（引数のデフォルト値）な場合は文字列長を取得
		if( textLen == SIZE_MAX ){
			textLen = wcslen(pszText);
		}
		// 設定済みの文字列長と設定する文字列長が異なる場合は、SB_SETTEXT メッセージを発行
		if( prevTextLen != textLen ){
			break;
		}
		if( prevTextLen > 0 ){
			if (!ApiWrap::StatusBar_GetText(m_hwndStatusBar, nIndex, prev)) break;
			// 設定済みの文字列と設定する文字列を比較して異なる場合は、SB_SETTEXT メッセージを発行
			bDraw = wcscmp(prev, pszText) != 0;
		}
		else {
			// 長さが一致し、既に空文字なら空文字を再設定する必要はない。
			bDraw = false;
		}
	}while (false);
	if (bDraw) {
		ApiWrap::StatusBar_SetText(m_hwndStatusBar, nIndex | nOption, pszText);
	}
	return bDraw;
}

//! プログレスバーの表示/非表示を切り替える
void CMainStatusBar::ShowProgressBar(bool bShow) const {
	if (m_hwndStatusBar && m_hwndProgressBar) {
		// プログレスバーを表示するステータスバー上の領域を取得
		RECT rcProgressArea = {};
		const bool located = ApiWrap::StatusBar_GetRect(m_hwndStatusBar, 0, rcProgressArea);
		if (bShow) {
			::ShowWindow(m_hwndProgressBar, SW_SHOW);
		} else {
			::ShowWindow(m_hwndProgressBar, SW_HIDE);
		}
		// プログレスバー表示領域を再描画
		::InvalidateRect(m_hwndStatusBar, located ? &rcProgressArea : nullptr, FALSE);
	}
}
