/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CMAINSTATUSBAR_E2FC11D7_4513_4F96_BDCC_E9B278ED0718_H_
#define SAKURA_CMAINSTATUSBAR_E2FC11D7_4513_4F96_BDCC_E9B278ED0718_H_
#pragma once

#include "doc/CDocListener.h"
#include "cxx/WindowMessage.hpp"
#include "cxx/ResourceHolder.hpp"
#include "theme/CThemeService.h"
#include "workbench/scm/SourceControlService.h"
#include "workbench/rendering/CGdiBackBuffer.h"
#include "workbench/statusbar/StatusbarViewModel.h"

#include <CommCtrl.h>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class CEditWnd;

class CMainStatusBar : public CDocListenerEx{
public:
	static std::wstring UnicodeToHex(ECodeType eCodeType, std::wstring_view wide, const CommonSetting_Statusbar& sStatusbar);

	//作成・破棄
	explicit CMainStatusBar(CEditWnd& owner) noexcept;
	~CMainStatusBar() override;
	void CreateStatusBar();		// ステータスバー作成
	void DestroyStatusBar();		/* ステータスバー破棄 */
	void SendStatusMessage2( const WCHAR* msg );	//	Jul. 9, 2005 genta メニューバー右端には出したくない長めのメッセージを出す
	/*!	SendStatusMessage2()が効き目があるかを予めチェック
		@date 2005.07.09 genta
		@note もしSendStatusMessage2()でステータスバー表示以外の処理を追加
		する場合にはここを変更しないと新しい場所への出力が行われない．
		
		@sa SendStatusMessage2
	*/
	bool SendStatusMessage2IsEffective() const
	{
		return nullptr != m_hwndStatusBar;
	}

	//取得
	cxx::WindowMessage::Handle GetStatusHwnd() const{ return m_hwndStatusBar; }
	cxx::WindowMessage::Handle GetProgressHwnd() const{ return m_hwndProgressBar; }

	//設定
	bool SetStatusText(int nIndex, int nOption, const WCHAR* pszText, size_t textLen = SIZE_MAX);
	void ShowProgressBar(bool bShow) const;
	void SetPalette(const theme::ThemePalette& palette) noexcept;
	/*!
		@brief SCM プロバイダーが公開した statusBarCommands をそのまま描く

		実 VS Code では左端の `status.host`（Open a Remote Window）の直後に
		`SourceControl.statusBarCommands` が並ぶ。ラベルは `$(git-branch) main`
		のように `Command.title` そのもので、アイコンもクリック先コマンドもそこに
		含まれる。Remote Host 項目は別の安定 ID / コマンドであり、ここに畳まない。
	*/
	void SetScmStatusCommands(std::vector<workbench::scm::ScmCommand> commands);
	//! Stable workbench commands used by built-in status entries and the context menu.
	void SetWorkbenchCommandCallback(std::function<void(std::string_view, std::string_view)> callback);
	void SetStatusbarVisibilityCallback(std::function<void(std::string_view, bool)> callback);
	void SetStatusbarViewSnapshot(workbench::statusbar::StatusbarViewSnapshot snapshot);
	//! `status.problems` / `status.problemsVisibility` / `statusbar.currentProblem`
	//! の表示値。upstream の IStatusbarEntry.text/tooltip を
	//! `$(name)` codicon 形式のまま受け取り、描画は LabelRunPainter が解決する。
	class ProblemsStatusbarState final {
	public:
		void SetCounts(std::wstring label, std::wstring tooltip)
		{
			problemsText = std::move(label);
			problemsTooltip = std::move(tooltip);
		}
		void SetCurrentProblem(std::wstring label) { currentProblemText = std::move(label); }
		void ShowVisibilityWarning(std::wstring tooltip)
		{
			problemsVisibilityOff = true;
			problemsVisibilityTooltip = std::move(tooltip);
		}

	private:
		friend class CMainStatusBar;
		std::wstring problemsText;
		std::wstring problemsTooltip;
		bool problemsVisibilityOff{};
		std::wstring problemsVisibilityTooltip;
		std::wstring currentProblemText;
		[[nodiscard]]
		friend bool operator==(const ProblemsStatusbarState&, const ProblemsStatusbarState&) noexcept = default;
	};
	void SetProblemsStatus(ProblemsStatusbarState state);
	//! Product-owned `sakura.status.scm.repository`: the `$(codicon) owner/repo  Visibility`
	//! label and its tooltip, already resolved. Empty text means there is no entry to paint.
	class RepositoryStatusbarState final {
	public:
		RepositoryStatusbarState() = default;
		RepositoryStatusbarState(std::wstring label, std::wstring description)
			: text(std::move(label)), tooltip(std::move(description)) {}

	private:
		friend class CMainStatusBar;
		std::wstring text;
		std::wstring tooltip;
		[[nodiscard]] friend bool operator==(const RepositoryStatusbarState&, const RepositoryStatusbarState&) noexcept = default;
	};
	void SetRepositoryStatus(RepositoryStatusbarState state);
	void SetRemoteHost(std::wstring label);
	[[nodiscard]] bool IsStatusbarEntryVisible(std::string_view id, bool providerVisible = true) const noexcept;
	[[nodiscard]] int ReservedRightWidth() const noexcept;
	[[nodiscard]] static std::string_view LegacyEntryIdForPart(int part) noexcept;
	void InstallPaletteSubclass() noexcept;
	//! The owner-drawn REC part shares the accent background with text and icons.
	[[nodiscard]] COLORREF GetTextColor() const noexcept { return m_palette.Color(theme::ColorRole::HighlightText).ToColorRef(); }
private:
	//! 書体名と字高の組に対して 1 個だけ作るアイコン描画用フォント
	class IconFont final {
	public:
		IconFont(std::wstring_view faceName, int height, cxx::ResourceHolder<&::DeleteObject, HFONT>&& font)
			: m_faceName(faceName), m_height(height), m_font(std::move(font)) {}

		[[nodiscard]] bool Matches(std::wstring_view faceName, int height) const noexcept
		{
			return m_height == height && m_faceName == faceName;
		}
		[[nodiscard]] HFONT Get() const noexcept { return m_font.get(); }

	private:
		std::wstring m_faceName;
		int m_height;
		cxx::ResourceHolder<&::DeleteObject, HFONT> m_font;
	};

	class StatusbarHitTarget final {
	public:
		StatusbarHitTarget(std::string entry, RECT area, std::string action = {},
		                   std::string arguments = {}, std::wstring description = {})
			: id(std::move(entry)), bounds(area), command(std::move(action)),
			  argumentsJson(std::move(arguments)), tooltip(std::move(description)) {}
		[[nodiscard]] bool Contains(POINT point) const noexcept { return ::PtInRect(&bounds, point) != FALSE; }

	private:
		friend class CMainStatusBar;
		std::string id;
		RECT bounds{};
		//! クリック時に実行する安定コマンド ID。空なら押しても何も起きない項目。
		//! 1 つの表示 ID（`status.scm`）に複数の項目がぶら下がるため、実行先は
		//! 表示 ID ではなくヒット領域ごとに持つ。
		std::string command;
		//! コマンド引数 JSON（upstream `Command.arguments`）。空なら引数なし。
		std::string argumentsJson;
		//! ホバー時ツールチップ。空ならツールを登録しない。
		std::wstring tooltip;
	};

	//! ツールチップ 1 ツールの登録内容。ヒット領域は描画のたびに再計算されるため、
	//! 実際に変わった時だけ TTM 再登録する（連続再描画でツールチップが閉じないように）。
	class StatusbarTooltipTool final {
	public:
		StatusbarTooltipTool(RECT area, const std::wstring& label) : bounds(area), text(label) {}
		void Bind(TOOLINFOW& tool) noexcept
		{
			tool.rect = bounds;
			tool.lpszText = text.data();
		}
		[[nodiscard]] bool operator==(const StatusbarTooltipTool& rhs) const noexcept
		{
			return ::EqualRect(&bounds, &rhs.bounds) != FALSE && text == rhs.text;
		}

	private:
		RECT bounds;
		std::wstring text;
	};

	static LRESULT CALLBACK StatusBarSubclassProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam,
		UINT_PTR subclassId, DWORD_PTR referenceData) noexcept;
	void ReleaseStatusWindows() noexcept;
	void ResetPaintState() noexcept;
	void PaintStatusBar(HDC dc) noexcept;
	void DrawStatusBar(HDC target, const RECT& client, std::vector<StatusbarHitTarget>& targets);
	[[nodiscard]] bool OwnsStatusWindow(cxx::WindowMessage::Handle window) const noexcept;
	[[nodiscard]] const StatusbarHitTarget* CommandAt(POINT point) const noexcept;
	[[nodiscard]] bool InvokeBuiltinItemAt(POINT point) const;
	void ShowContextMenu(POINT screenPoint);
	[[nodiscard]] std::optional<std::string> EntryIdAt(POINT clientPoint) const;
	//! ヒット領域の tooltip を tooltip コントロールへ反映する。
	void SyncStatusbarTooltips();
	void UnregisterStatusbarTooltips() noexcept;
	//! アイコン用の HFONT を書体名と字高の組で貸し出す。同じ組は 1 個だけ作り、
	//! 再描画のたびに CreateFontIndirectW を呼ばない。失敗したら nullptr を返す。
	[[nodiscard]] HFONT AcquireIconFont(std::wstring_view faceName, int height) noexcept;

	CEditWnd& m_owner;
	cxx::WindowMessage::Handle		m_hwndStatusBar = nullptr;
	cxx::WindowMessage::Handle		m_hwndProgressBar = nullptr;
	cxx::WindowMessage::Handle		m_hwndTooltip = nullptr;
	theme::ThemePalette m_palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	std::vector<workbench::scm::ScmCommand> m_scmCommands;
	// Commit hit targets only for a completed frame. Both vectors retain
	// their capacity between paints, including continuous live resize.
	std::vector<StatusbarHitTarget> m_statusbarHitTargets;
	std::vector<StatusbarHitTarget> m_pendingHitTargets;
	bool m_painting = false;
	workbench::statusbar::StatusbarViewSnapshot m_statusbarViewSnapshot;
	ProblemsStatusbarState m_problemsStatus;
	RepositoryStatusbarState m_repositoryStatus;
	std::wstring m_remoteHost;
	std::vector<StatusbarTooltipTool> m_statusbarTooltipTools;
	std::function<void(std::string_view, std::string_view)> m_workbenchCommandCallback;
	std::function<void(std::string_view, bool)> m_statusbarVisibilityCallback;
	std::vector<IconFont> m_iconFontCache;
	workbench::rendering::CGdiBackBuffer m_backBuffer;
};
#endif /* SAKURA_CMAINSTATUSBAR_E2FC11D7_4513_4F96_BDCC_E9B278ED0718_H_ */
