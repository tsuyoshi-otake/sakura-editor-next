/*!	@file
	@brief タブウィンドウ

	@author MIK
	@date 2003.5.30
*/
/*
	Copyright (C) 2003, MIK
	Copyright (C) 2004, MIK, Kazika
	Copyright (C) 2005, ryoji
	Copyright (C) 2006, ryoji, fon
	Copyright (C) 2007, ryoji
	Copyright (C) 2012, Moca, syat
	Copyright (C) 2013, Uchi, aroka, novice, syat, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CTABWND_E95D57BD_51E6_467A_9F6D_2C68BF122449_H_
#define SAKURA_CTABWND_E95D57BD_51E6_467A_9F6D_2C68BF122449_H_
#pragma once

#include "CWnd.h"
#include "util/design_template.h"
#include "util/WindowTimer.h"
#include "env/CommonSetting.h"

#include "cxx/WindowMessage.hpp"

#include <string>
#include <functional>
#include <optional>
#include <vector>
#include "workbench/icons/CodiconGlyphPainter.h"
#include "workbench/rendering/CGdiBackBuffer.h"

class CGraphics;
struct EditNode;
class CEditWnd;

// A tab notification normally belongs to the editor-group tab strip. Only
// changes that alter the strip's participation in the parent layout should
// cause CEditWnd::RequestLayout() to relayout the workbench.
enum class ETabWindowNotifyImpact
{
	TabStripOnly,
	WorkbenchLayout,
};

//! A logical input in the window-local Editor Core group. While this projection
//! is present, tab clicks address opaque input identities instead of process HWNDs.
struct EditorTabProjectionItem final
{
	std::string inputId;
	std::wstring title;
	std::wstring tooltip;
};

//! タブバーウィンドウ
class CTabWnd final : public CWnd
{
public:
	/*
	||  Constructors
	*/
	explicit CTabWnd(CEditWnd& owner);
	~CTabWnd() override;

	/*
	|| メンバ関数
	*/
	cxx::WindowMessage::Handle Open( HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent );		/*!< ウィンドウ オープン */
	[[nodiscard]] cxx::WindowMessage::Handle TabControl() const noexcept { return m_hwndTab; }
	[[nodiscard]] ETabPosition TabPosition() const noexcept { return m_eTabPosition; }
	void SetTabPosition(ETabPosition position) noexcept { m_eTabPosition = position; }
	void Close( void );					/*!< ウィンドウ クローズ */
	[[nodiscard]] ETabWindowNotifyImpact TabWindowNotify( cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam );
	void Refresh( BOOL bEnsureVisible = TRUE, BOOL bRebuild = FALSE );			// 2006.02.06 ryoji 引数削除
	void NextGroup( void );			/* 次のグループ */			// 2007.06.20 ryoji
	void PrevGroup( void );			/* 前のグループ */			// 2007.06.20 ryoji
	void MoveRight( void );			/* タブを右に移動 */		// 2007.06.20 ryoji
	void MoveLeft( void );			/* タブを左に移動 */		// 2007.06.20 ryoji
	void Separate( void );			/* 新規グループ */			// 2007.06.20 ryoji
	void JoinNext( void );			/* 次のグループに移動 */	// 2007.06.20 ryoji
	void JoinPrev( void );			/* 前のグループに移動 */	// 2007.06.20 ryoji

	LRESULT TabListMenu( POINT pt, BOOL bSel = TRUE, BOOL bFull = FALSE, BOOL bOtherGroup = TRUE );	/*!< タブ一覧メニュー作成処理 */	// 2006.03.23 fon

	void SizeBox_ONOFF( bool bSizeBox );
	[[nodiscard]] cxx::WindowMessage::Handle GetHwndSizeBox() const noexcept {
		return m_hwndSizeBox;
	}
	void OnSize(){
		OnSize( GetHwnd(), WM_SIZE, 0, 0 );
	}
	void UpdateStyle();
	void UpdateTheme();		/*!< ダークモード切替時のテーマ更新 */
	void RefreshDocumentActionState();	/*!< Markdownプレビュー操作の表示・状態更新 */
	[[nodiscard]] bool SetEditorProjection(std::vector<EditorTabProjectionItem> items,
		std::optional<std::string> activeInputId,
		std::function<void(std::string_view)> select,
		std::function<void(std::string_view)> close);
	//! The retained remote document can be dirty even while a revision is active.
	void SetProjectedDirtyInput(std::string_view inputId);
	void ClearEditorProjection();
	[[nodiscard]] bool HasEditorProjection() const noexcept { return !m_editorProjection.empty(); }
	[[nodiscard]] std::wstring GetCurrentProcessTabTitle(bool full = false);
protected:
	/*
	|| 実装ヘルパ系
	*/
	int FindTabIndexByHWND( cxx::WindowMessage::Handle hWnd );
	void AdjustWindowPlacement( void );							/*!< 編集ウィンドウの位置合わせ */	// 2007.04.03 ryoji
	static int SetCarmWindowPlacement( cxx::WindowMessage::Handle hwnd, const WINDOWPLACEMENT* pWndpl );	/* アクティブ化の少ない SetWindowPlacement() を実行する */	// 2007.11.30 ryoji
	void ShowHideWindow( cxx::WindowMessage::Handle hwnd, BOOL bDisp );
	void HideOtherWindows( cxx::WindowMessage::Handle hwndExclude );					/*!< 他の編集ウィンドウを隠す */	// 2007.05.17 ryoji
	static void ForceActiveWindow( cxx::WindowMessage::Handle hwnd );
	static void TabWnd_ActivateFrameWindow( cxx::WindowMessage::Handle hwnd, bool bForce = true );	//2004.08.27 Kazika 引数追加
	cxx::WindowMessage::Handle GetNextGroupWnd( void );	/* 次のグループの先頭ウィンドウを探す */	// 2007.06.20 ryoji
	cxx::WindowMessage::Handle GetPrevGroupWnd( void );	/* 前のグループの先頭ウィンドウを探す */	// 2007.06.20 ryoji
	void GetTabName( EditNode* pEditNode, BOOL bFull, BOOL bDupamp, LPWSTR pszName, int nLen );	/* タブ名取得処理 */	// 2007.06.28 ryoji 新規作成

	/* 仮想関数 */

	/* 仮想関数 メッセージ処理 */
	LRESULT OnSize( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;		/*!< WM_SIZE処理 */
	LRESULT OnDestroy( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;	/*!< WM_DSESTROY処理 */
	LRESULT OnNotify( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;		/*!< WM_NOTIFY処理 */
	LRESULT OnPaint( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;		/*!< WM_PAINT処理 */
	LRESULT OnCaptureChanged( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;	/*!< WM_CAPTURECHANGED 処理 */
	LRESULT OnLButtonDown( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;	/*!< WM_LBUTTONDOWN処理 */
	LRESULT OnLButtonUp( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;	/*!< WM_LBUTTONUP処理 */
	LRESULT OnRButtonDown( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;	/*!< WM_RBUTTONDOWN処理 */
	LRESULT OnLButtonDblClk( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;	/*!< WM_LBUTTONDBLCLK処理 */
	LRESULT OnMouseMove( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;	/*!< WM_MOUSEMOVE処理 */
	LRESULT OnTimer( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;		/*!< WM_TIMER処理 */
	LRESULT OnMeasureItem( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;	/*!< WM_MEASUREITEM処理 */
	LRESULT OnDrawItem( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam ) override;		/*!< WM_DRAWITEM処理 */
	// 2005.09.01 ryoji ドラッグアンドドロップでタブの順序変更を可能に
	/* サブクラス化した Tab でのメッセージ処理 */
	static LRESULT CALLBACK TabWndProc(cxx::WindowMessage::Handle control, UINT message, cxx::WindowMessage::Word word, cxx::WindowMessage::Long data,
		UINT_PTR subclassId, DWORD_PTR reference) noexcept;
	LRESULT TabWndDispatchEvent(UINT message, cxx::WindowMessage::Word word, cxx::WindowMessage::Long data);
	LRESULT PaintNativeTabFrame() noexcept;
	void DrawNativeTabs(HDC dc, const RECT& client);
	LRESULT OnTabLButtonDown( POINTS point );	/*!< タブ部 WM_LBUTTONDOWN 処理 */
	LRESULT OnTabLButtonUp( POINTS point );		/*!< タブ部 WM_LBUTTONUP 処理 */
	LRESULT OnTabMouseMove(cxx::WindowMessage::Word modifiers, POINTS point);
	LRESULT OnTabTimer(UINT_PTR timerId);

	// Cancel releases our capture. Capture loss itself only clears the gesture.
	void ResetGesture() noexcept;
	void BreakDrag() noexcept;
	enum class ProjectedAction { Select, Close };
	void CompleteProjectedGesture(int index, ProjectedAction action) noexcept;
	BOOL ReorderTab( int nSrcTab, int nDstTab );	/*!< タブ順序変更処理 */
	void BroadcastRefreshToGroup( void );
	BOOL SeparateGroup( cxx::WindowMessage::Handle hwndSrc, cxx::WindowMessage::Handle hwndDst, POINT ptDrag, POINT ptDrop );	/*!< タブ分離処理 */	// 2007.06.20 ryoji
	LRESULT ExecTabCommand( int nId, POINTS pts );	/*!< タブ部 コマンド実行処理 */
	void LayoutTab( void );							/*!< タブのレイアウト調整処理 */
	void RebuildEditorProjection( BOOL bEnsureVisible );

	HIMAGELIST InitImageList( void );				/*!< イメージリストの初期化処理 */
	int GetImageIndex( EditNode* pNode );			/*!< イメージリストのインデックス取得処理 */
	HIMAGELIST ImageList_Duplicate( HIMAGELIST himl );	/*!< イメージリストの複製処理 */

	// 2006.02.01 ryoji タブ一覧を追加
	static void DrawBtnBkgnd( HDC hdc, const LPRECT lprcBtn, BOOL bBtnHilighted );	/*!< ボタン背景描画処理 */	// 2006.10.21 ryoji
	void DrawMarkdownPreviewBtn( CGraphics& gr, const LPRECT lprcClient );	/*!< Markdownプレビューボタン描画処理 */
	void DrawListBtn( CGraphics& gr, const LPRECT lprcClient );			/*!< 一覧ボタン描画処理 */
	void DrawCloseFigure( CGraphics& gr, const RECT &btnRect, COLORREF color );	/*!< 閉じるマーク描画処理 */
	void DrawCloseBtn( CGraphics& gr, const LPRECT lprcClient );			/*!< 閉じるボタン描画処理 */		// 2006.10.21 ryoji
	void DrawTabCloseBtn( CGraphics& gr, const LPRECT lprcClient, bool selected, bool bHover );	/*!< タブを閉じるボタン描画処理 */		// 2012.04.14 syat
	void DrawTopBand( const CGraphics& gr, const RECT& rcClient, int nTabIndex ) const;
	void DrawBreadcrumbs( CGraphics& gr, const RECT& rcClient, const std::vector<std::wstring>& segments ) const;
	void GetMarkdownPreviewBtnRect( const LPRECT lprcClient, LPRECT lprc );	/*!< Markdownプレビューボタンの矩形取得処理 */
	void GetListBtnRect( const LPRECT lprcClient, LPRECT lprc );	/*!< 一覧ボタンの矩形取得処理 */
	void GetCloseBtnRect( const LPRECT lprcClient, LPRECT lprc );	/*!< 閉じるボタンの矩形取得処理 */	// 2006.10.21 ryoji
	void GetTabCloseBtnRect( const LPRECT lprcClient, LPRECT lprc, bool selected );	/*!< タブを閉じるボタンの矩形取得処理 */	// 2012.04.14 syat
	void GetDocumentActionRects( const RECT& rcClient, RECT* preview, RECT* list, RECT* close, int* tabControlRight ) const;
	[[nodiscard]] bool IsMarkdownPreviewActionAvailable() const;
	[[nodiscard]] bool IsMarkdownPreviewActionActive() const;
	[[nodiscard]] bool IsCloseAllActionAvailable() const;
	[[nodiscard]] std::vector<std::wstring> GetBreadcrumbSegments() const;
	[[nodiscard]] static int GetBreadcrumbHeight( const std::vector<std::wstring>& segments );

	static HFONT CreateMenuFont( void )
	{
		// メニュー用フォント作成
		NONCLIENTMETRICS	ncm{};
		// 以前のプラットフォームに WINVER >= 0x0600 で定義される構造体のフルサイズを渡すと失敗する	// 2007.12.21 ryoji
		ncm.cbSize = CCSIZEOF_STRUCT( NONCLIENTMETRICS, lfMessageFont );
		if (!::SystemParametersInfo(SPI_GETNONCLIENTMETRICS, ncm.cbSize, &ncm, 0)) return nullptr;
		return ::CreateFontIndirect( &ncm.lfMenuFont );
	}

protected:
	enum DragState { DRAG_NONE, DRAG_CHECK, DRAG_DRAG };
	enum CaptureSrc { CAPT_NONE, CAPT_MARKDOWN_PREVIEW, CAPT_CLOSE };

	/*
	|| メンバ変数
	*/
private:
	HFONT			m_hFont = nullptr;		/*!< 表示用フォント */
	cxx::WindowMessage::Handle			m_hwndTab = nullptr;		/*!< タブコントロール */
	cxx::WindowMessage::Handle			m_hwndToolTip = nullptr;	/*!< ツールチップ（ボタン用） */
	WCHAR			m_szTextTip[1024]{};	/*!< ツールチップのテキスト（タブ用） */
	ETabPosition	m_eTabPosition = TabPosition_None;	//!< タブ表示位置

	CEditWnd& m_owner;
	DragState	m_eDragState = DRAG_NONE;			//!< ドラッグ状態
	int			m_nSrcTab = -1;				//!< 移動元タブ
	POINT		m_ptSrcCursor{};			//!< ドラッグ開始カーソル位置
	HCURSOR		m_hDefaultCursor{};		//!< ドラッグ開始時のカーソル

	HIMAGELIST	m_hIml = nullptr;					//!< イメージリスト
	HICON		m_hIconApp{};				//!< アプリケーションアイコン
	HICON		m_hIconGrep{};			//!< Grepアイコン
	int			m_iIconApp = -1;				//!< アプリケーションアイコンのインデックス
	int			m_iIconGrep = -1;			//!< Grepアイコンのインデックス

	BOOL		m_bVisualStyle = FALSE;			//!< ビジュアルスタイルかどうか	// 2007.04.01 ryoji
	sakura::win32::WindowTimer m_tabHoverTimer;
	sakura::win32::WindowTimer m_barHoverTimer;
	BOOL		m_bHovering = FALSE;
	BOOL		m_bMarkdownPreviewBtnHilighted = FALSE;
	//! Tab-bar codicons draw through the embedded font; the vector path
	//! renderer has no antialiasing and visibly distorts a 16 px glyph.
	workbench::icons::CCodiconGlyphFont m_cCodiconGlyphFont;
	workbench::rendering::CGdiBackBuffer m_tabBackBuffer;
	BOOL		m_bListBtnHilighted = FALSE;
	BOOL		m_bCloseBtnHilighted = FALSE;	//!< 閉じるボタンハイライト状態	// 2006.10.21 ryoji
	CaptureSrc	m_eCaptureSrc = CAPT_NONE;			//!< キャプチャ元
	BOOL		m_bTabSwapped{};			//!< ドラッグ中にタブの入れ替えがあったかどうか
	std::vector<LONG> m_tabBorders;		//!< ドラッグ前のタブ境界位置配列
	LOGFONT		m_lf{};					//!< 表示フォントの特性情報
	bool		m_bMultiLine{};			//!< 複数行

	// タブ内の閉じるボタン用変数
	int			m_nTabHover = -1;			//!< マウスカーソル下のタブ（無いときは-1）
	bool		m_bTabCloseHover = false;		//!< マウスカーソル下にタブ内の閉じるボタンがあるか
	int			m_nTabCloseCapture = -1;		//!< 閉じるボタンがマウス押下されているタブ（無いときは-1）

	cxx::WindowMessage::Handle		m_hwndSizeBox = nullptr;
	bool		m_bSizeBox = false;
	int			m_nBreadcrumbHeight = 0;
	std::vector<EditorTabProjectionItem> m_editorProjection;
	std::optional<std::string> m_editorProjectionActive;
	std::string m_projectedDirtyInput;
	std::function<void(std::string_view)> m_selectProjectedEditor;
	std::function<void(std::string_view)> m_closeProjectedEditor;

	DISALLOW_COPY_AND_ASSIGN(CTabWnd);
};
#endif /* SAKURA_CTABWND_E95D57BD_51E6_467A_9F6D_2C68BF122449_H_ */
