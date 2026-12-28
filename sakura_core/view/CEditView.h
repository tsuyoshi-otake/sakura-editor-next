/*!	@file
	@brief 文書ウィンドウの管理

	@author Norio Nakatani
	@date	1998/03/13 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000-2001, genta, jepro
	Copyright (C) 2001, asa-o, MIK, hor, Misaka, Stonee, YAZAKI
	Copyright (C) 2002, genta, hor, YAZAKI, Azumaiya, KK, novice, minfu, ai, aroka, MIK
	Copyright (C) 2003, genta, MIK, Moca
	Copyright (C) 2004, genta, Moca, novice, Kazika, isearch
	Copyright (C) 2005, genta, Moca, MIK, ryoji, maru
	Copyright (C) 2006, genta, aroka, fon, yukihane, ryoji
	Copyright (C) 2007, ryoji, maru
	Copyright (C) 2008, ryoji
	Copyright (C) 2009, nasukoji
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CEDITVIEW_54DE503F_6F97_4A16_8165_27F5F0D232E2_H_
#define SAKURA_CEDITVIEW_54DE503F_6F97_4A16_8165_27F5F0D232E2_H_
#pragma once
#include <span>
#include "cxx/WindowMessage.hpp"

#include <Windows.h>
#include <ObjIdl.h>  // LPDATAOBJECT
#include <shellapi.h>  // HDROP
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "cxx/ResourceHolder.hpp"
#include "CTextMetrics.h"
#include "CTextDrawer.h"
#include "view/CCaret.h"
#include "view/CRuler.h"
#include "view/CTextArea.h"
#include "view/CViewFont.h"
#include "CViewCalc.h" // parent
#include "CEditView_Paint.h"	// parent
#include "CViewParser.h"
#include "CViewSelect.h"
#include "agent/CSearchAgent.h"
#include "view/colors/EColorIndexType.h"
#include "window/CTipWnd.h"
#include "window/CAutoScrollWnd.h"
#include "env/CMarkMgr.h"
//	Jun. 26, 2001 genta	正規表現ライブラリの差し替え
#include "extmodule/CBregexp.h"
#include "basis/CEol.h"				// EEolType
#include "cmd/CViewCommander.h"
#include "doc/CDocListener.h"	// parent
#include "basis/SakuraBasis.h"	// CLogicInt, CLayoutInt
#include "util/container.h"		// vector_ex
#include "util/design_template.h"
#include "util/WindowTimer.h"
#include "_os/CClipboard.h"
#include "workbench/controls/COverlayScrollbar.h"
#include "view/CEditView_RenderingState.h"
#include "view/MiniMapOverview.h"
#include "workbench/rendering/FrameNativeSurfacePayloadAdapter.h"
#include "senp/SenpLanguageService.h"
#include "textmate/TextMateLineCache.h"

struct CommonSetting;
class CEditWnd;
class CDropTarget; /// 2002/2/3 aroka ヘッダー軽量化
class COpeBlk;///
class CSplitBoxWnd;///
class CRegexKeyword;///
class CLayout;	//	2002/5/13 YAZAKI ヘッダー軽量化
class CMigemo;	// 2004.09.14 isearch
struct SColorStrategyInfo;
struct CColor3Setting;
class COutputAdapter;

// struct DispPos; //	誰かがincludeしてます
// class CColorStrategy;	// 誰かがincludeしてます
class CColor_Found;

#ifndef IDM_COPYDICINFO
#define IDM_COPYDICINFO 2000
#endif
#ifndef IDM_JUMPDICT
#define IDM_JUMPDICT 2001	// 2006.04.10 fon
#endif

///	マウスからコマンドが実行された場合の上位ビット
///	@date 2006.05.19 genta
const int CMD_FROM_MOUSE = 2;

/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/
/*!
	@brief 文書ウィンドウの管理
	
	1つの文書ウィンドウにつき1つのCEditDocオブジェクトが割り当てられ、
	1つのCEditDocオブジェクトにつき、4つのCEditViweオブジェクトが割り当てられる。
	ウィンドウメッセージの処理、コマンドメッセージの処理、
	画面表示などを行う。
	
	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
*/
//2007.08.25 kobake 文字間隔配列の機能をCTextMetricsに移動
//2007.10.02 kobake Command_TRIM2をCConvertに移動

class CEditView
: public CViewCalc //$$ これが親クラスである必要は無いが、このクラスのメソッド呼び出しが多いので、暫定的に親クラスとする。
, public CEditView_Paint
, public CDocListenerEx
{
private:
	CEditWnd& m_frame;
	using CAutoMarkMgrHolder = std::unique_ptr<CAutoMarkMgr>;
	using CCaretHolder = std::unique_ptr<CCaret>;
	using CRulerHolder = std::unique_ptr<CRuler>;
	using CTextAreaHolder = std::unique_ptr<CTextArea>;

public:
	const CEditDoc* GetDocument() const
	{
		return m_pcEditDoc;
	}
	CEditDoc* GetDocument()
	{
		return m_pcEditDoc;
	}
public:
	//! 背景にビットマップを使用するかどうか
	//! 2010.10.03 背景実装
	bool IsBkBitmap() const{
		return nullptr != m_pcEditDoc->m_hBackImg
			&& 0 != GetDocument()->m_cDocType.GetDocumentAttribute().Background().Opacity();
	}

public:
	CEditView* GetEditView() override
	{
		return this;
	}
	const CEditView* GetEditView() const
	{
		return this;
	}

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                        生成と破棄                           //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	/* Constructors */
	explicit CEditView(CEditWnd& frame);
	[[nodiscard]] CEditWnd& Frame() const noexcept { return m_frame; }
	[[nodiscard]] const CommonSetting& ViewSettings() const noexcept;
	~CEditView() override;
	void Close();
	/* 初期化系メンバ関数 */
	BOOL Create(
		cxx::WindowMessage::Handle hwndParent,	//!< 親
		CEditDoc*	pcEditDoc,	//!< 参照するドキュメント
		int			nMyIndex,	//!< ビューのインデックス
		BOOL		bShow,		//!< 作成時に表示するかどうか
		bool		bMiniMap
	);
	void CopyViewStatus( CEditView* ) const;					/* 自分の表示状態を他のビューにコピー */

	[[nodiscard]] cxx::WindowMessage::Handle GetHwnd() const noexcept { return m_hWnd; }
	//! Parent supplied to Create. The pane owns this view, never the reverse.
	[[nodiscard]] cxx::WindowMessage::Handle GetPaneWindow() const noexcept { return m_hwndParent; }
	[[nodiscard]] bool HasHorizontalScrollBar() const noexcept { return m_hwndHScrollBar != nullptr; }
	void InvalidateRect(LPCRECT lpRect, BOOL bErase = FALSE) {
		MarkRenderDamage(editor::rendering::EEditViewDamage::BaseText);
		::InvalidateRect(m_hWnd, lpRect, bErase);
	}
	int ScrollWindowEx(int dx, int dy, const RECT* prcScroll, const RECT* prcClip, HRGN hrgnUpdate, RECT* prcUpdate, UINT uFlags) {
		return ::ScrollWindowEx(m_hWnd, dx, dy, prcScroll, prcClip, hrgnUpdate, prcUpdate, uFlags);
	}
	HDC GetDC() const { return ::GetDC(m_hWnd); }
	int ReleaseDC(HDC hdc) const { return ::ReleaseDC(m_hWnd, hdc); }
	BOOL CreateCaret(HBITMAP hBitmap, int nWidth, int nHeight) { return ::CreateCaret(m_hWnd, hBitmap, nWidth, nHeight); }
	BOOL ClientToScreen(LPPOINT lpPoint) const { return ::ClientToScreen(m_hWnd, lpPoint); }
	cxx::WindowMessage::Handle SetFocus() { return ::SetFocus(m_hWnd); }
	BOOL GetClientRect(LPRECT lpRect) const { return ::GetClientRect(m_hWnd, lpRect); }

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                      クリップボード                         //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	//取得
	bool MyGetClipboardData( CNativeW& cmemBuf, bool* pbColumnSelect, bool* pbLineSelect = nullptr );			/* クリップボードからデータを取得 */
	bool MyGetClipboardData( std::wstring& cmemBuf, bool* pbColumnSelect, bool* pbLineSelect = nullptr);			/* クリップボードからデータを取得 */

	//設定
	bool MySetClipboardData( const WCHAR* pszText, size_t nTextLen, bool bColumnSelect, bool bLineSelect = false );	/* クリップボードにデータを設定 */

	//利用
	void CopyCurLine( bool bAddCRLFWhenCopy, EEolType neweol, bool bEnableLineModePaste );	/* カーソル行をクリップボードにコピーする */	// 2007.10.08 ryoji
	void CopySelectedAllLines( const wchar_t* pszQuote, BOOL bWithLineNumber );			/* 選択範囲内の全行をクリップボードにコピーする */

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                         イベント                            //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	//ドキュメントイベント
	void OnAfterLoad(const SLoadInfo& sLoadInfo) override;
	/* メッセージディスパッチャ */
	LRESULT DispatchEvent(cxx::WindowMessage::Handle hwnd, UINT uMsg,
		cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);
	//
	void OnChangeSetting();										/* 設定変更を反映させる */
	void OnPaint(HDC _hdc, PAINTSTRUCT *pPs, BOOL bDrawFromComptibleBmp);			/* 通常の描画処理 */
	//! Requests the current retained-surface ticket without doing any work.
	void RequestGdiFrame() noexcept;
	//! Completes the ticket only after the enclosing GDI paint boundary.
	void CommitGdiPaintBoundary(bool paintSucceeded = true) noexcept;
	//! Binds the optional per-surface native presentation mailbox. Callbacks
	//! are non-blocking registration/update/close/submit operations; the view
	//! remains GDI-authoritative when no sink is installed.
	using NativeSurfaceSink = workbench::rendering::FrameNativeSurfacePayloadSink;
	using NativeSurfaceTarget = workbench::rendering::FrameNativeSurfacePayloadTarget;
	using NativeSurfaceFrame = workbench::rendering::FrameNativeSurfaceFrame;
	using NativeSurfaceResult = workbench::rendering::FrameNativeSurfacePayloadResult;
	void SetNativeSurfaceSink(NativeSurfaceSink sink) noexcept;
	[[nodiscard]] bool SetNativeSurfaceTarget(const NativeSurfaceTarget& target) noexcept;
	[[nodiscard]] bool SetNativeSurfaceVisible(bool visible) noexcept;
	[[nodiscard]] const std::optional<NativeSurfaceTarget>& NativeSurfaceTargetSnapshot() const noexcept
	{
		return m_nativeSurfaceTarget;
	}
	void ClearNativeSurfaceTarget() noexcept;
	//! Captures the just-painted dirty region while the borrowed HDC is valid.
	void CaptureNativeSurface(HDC paintedDc, const RECT& dirtyRect) noexcept;
	//! Publishes the latest captured payload after the enclosing GDI boundary.
	[[nodiscard]] NativeSurfaceResult PublishNativeSurface() noexcept;
	void SyncNativeSurfaceSize(std::uint32_t width, std::uint32_t height) noexcept;
	//! Records bounded damage without forcing a synchronous redraw.
	void MarkRenderDamage(editor::rendering::EditViewDamageMask mask) noexcept;
	void MarkRenderDamage(editor::rendering::EEditViewDamage damage) noexcept
	{
		MarkRenderDamage(static_cast<editor::rendering::EditViewDamageMask>(damage));
	}
	bool OnPaint2(HDC _hdc, PAINTSTRUCT *pPs, BOOL bDrawFromComptibleBmp);			/* 通常の描画処理 */
	void DrawMiniMapFrame(HDC hdc);
	void SetMiniMapOptions(const minimap::Options& options);
	[[nodiscard]] const minimap::Options& GetMiniMapOptions() const noexcept { return m_miniMapOptions; }
	void SetIndentGuidesEnabled(bool enabled);
	[[nodiscard]] minimap::Layout CalculateMiniMapLayout() const noexcept;
	void OnMiniMapMouseLeave();
	void NavigateMiniMapToPointer(int y, bool centerViewport);
	void RevealMiniMapForScroll();
	[[nodiscard]] bool EnsureAlphaOverlaySource(HDC target) noexcept;
	void FillAlphaOverlay(HDC target, const RECT& rectangle, COLORREF color, BYTE alpha) noexcept;
	HDC GetBackImageDC(HDC hdc);
	void DrawBackImage(HDC hdc, RECT& rcPaint, HDC hdcBgImg);
	void OnTimer(UINT_PTR idEvent);
	//ウィンドウ
	void OnSize(int cx, int cy);							/* ウィンドウサイズの変更処理 */
	void OnMove(int x, int y, int nWidth, int nHeight);
	//フォーカス
	void OnSetFocus( void );
	void OnKillFocus( void );
	//スクロール
	CLayoutInt  OnVScroll(int nScrollCode, int nPos);							/* 垂直スクロールバーメッセージ処理 */
	CLayoutInt  OnHScroll(int nScrollCode, int nPos);							/* 水平スクロールバーメッセージ処理 */
	//マウス
	void OnLBUTTONDOWN(cxx::WindowMessage::Word fwKeys, int _xPos, int _yPos);				/* マウス左ボタン押下 */
	void OnMOUSEMOVE(cxx::WindowMessage::Word fwKeys, int xPos_, int yPos_);				/* マウス移動のメッセージ処理 */
	void OnLBUTTONUP(cxx::WindowMessage::Word fwKeys, int xPos, int yPos);				/* マウス左ボタン開放のメッセージ処理 */
	void OnLBUTTONDBLCLK(cxx::WindowMessage::Word fwKeys, int _xPos, int _yPos);			/* マウス左ボタンダブルクリック */
	void OnRBUTTONUP(cxx::WindowMessage::Word fwKeys, int xPos, int yPos);				/* マウス右ボタン開放 */
	void ShowMiniMapContextMenu(int xPos, int yPos);
	void OnMBUTTONDOWN(cxx::WindowMessage::Word fwKeys, int xPos, int yPos);				/* マウス中ボタン押下 */
	void OnMBUTTONUP(cxx::WindowMessage::Word fwKeys, int xPos, int yPos);				/* マウス中ボタン開放 */
	void OnXLBUTTONDOWN(cxx::WindowMessage::Word fwKeys, int xPos, int yPos);			/* マウスサイドボタン1押下 */
	void OnXLBUTTONUP(cxx::WindowMessage::Word fwKeys, int xPos, int yPos);				/* マウスサイドボタン1開放 */		// 2009.01.17 nasukoji
	void OnXRBUTTONDOWN(cxx::WindowMessage::Word fwKeys, int xPos, int yPos);			/* マウスサイドボタン2押下 */
	void OnXRBUTTONUP(cxx::WindowMessage::Word fwKeys, int xPos, int yPos);				/* マウスサイドボタン2開放 */		// 2009.01.17 nasukoji
	//! Physical wheel messages use F_0 and resolve key bindings in the view.
	//! A macro chooses its command explicitly and supplies a distance in wheel units.
	struct WheelInput final {
		const short delta = 0;
		const bool horizontal = false;
		const EFunctionCode command = F_0;
		[[nodiscard]] static WheelInput FromCommand(EFunctionCode command, cxx::WindowMessage::Long distance) noexcept;
	};
	LRESULT ApplyWheelDelta(WheelInput input);
	static bool IsSpecialScrollMode(int nSelect);			/* キー・マウスボタン状態よりスクロールモードを判定する */		// 2009.01.17 nasukoji

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           描画                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	// 2006.05.14 Moca  互換BMPによる画面バッファ
	// 2007.09.30 genta CompatibleDC操作関数
protected:
	//! ロジック行を1行描画
	bool DrawLogicLine(
		SColorStrategyInfo* pInfo,		//!< [in,out] 作画情報
		CLayoutInt		nLineTo			//!< [in]     作画終了するレイアウト行番号
	);

	//! レイアウト行を1行描画
	bool DrawLayoutLine(SColorStrategyInfo* pInfo);
	//! Returns the grammar tokens for one logical line. Tokenization is carried
	//! forward in bounded chunks because TextMate rule stacks are line-ordered.
	[[nodiscard]] const std::vector<textmate::TextMateToken>* GetTextMateTokens(
		CLogicInt logicalLine);
	void ApplyTextMateTokenStyle(SColorStrategyInfo& info,
		const textmate::TextMateToken* token);
	//! True when the TextMate line cache holds no invalid line -- the state the
	//! minimap needs before rebuilding its token-colored overview raster.
	[[nodiscard]] bool IsTextMateFullyResolved() const noexcept {
		return m_textMateSession != nullptr
			&& m_textMateCache.FirstInvalidLine() >= m_textMateCache.LineCount();
	}

	//色分け
public:
	CColor3Setting GetColorIndex( const CLayout* pcLayout, CLayoutYInt nLineNum, int nIndex, SColorStrategyInfo* pInfo, bool bPrev = false );	/* 指定位置のColorIndexの取得 02/12/13 ai */
	void SetCurrentColor( CGraphics& gr, EColorIndexType, EColorIndexType, EColorIndexType);
	COLORREF GetTextColorByColorInfo2(const ColorInfo& info, const ColorInfo& info2);
	COLORREF GetBackColorByColorInfo2(const ColorInfo& info, const ColorInfo& info2);

	//画面バッファ
protected:
	bool CreateOrUpdateCompatibleBitmap( int cx, int cy );	//!< メモリBMPを作成または更新
	void UseCompatibleDC(BOOL fCache);
public:
	void DeleteCompatibleBitmap();							//!< メモリBMPを削除

public:
	void DispTextSelected( HDC hdc, CLayoutInt nLineNum, const CMyPoint& ptXY, CLayoutInt nX_Layout );	/* テキスト反転 */
	void RedrawAll();											/* フォーカス移動時の再描画 */
	void Redraw();										// 2001/06/21 asa-o 再描画
	void RedrawLines( CLayoutYInt top, CLayoutYInt bottom );
	//! Rebind cached editor colors and repaint after a workbench color-theme change.
	void UpdateWorkbenchTheme() noexcept;
	void CaretUnderLineON(bool bDraw, bool bDrawPaint, bool disableUnderline);						/* カーソル行アンダーラインのON */
	void CaretUnderLineOFF(CaretHighlightErase options, bool disableUnderline);				/* カーソル行アンダーラインのOFF */
	bool GetDrawSwitch() const
	{
		return m_bDrawSWITCH;
	}
	bool SetDrawSwitch(bool b)
	{
		bool bOld = m_bDrawSWITCH;
		m_bDrawSWITCH = b;
		return bOld;
	}
	bool IsDrawCursorVLinePos(int posX);
	void DrawBracketCursorLine(bool bDraw);

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                        スクロール                           //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	void AdjustScrollBars( BOOL bRedraw = TRUE );						/* スクロールバーの状態を更新する */
	BOOL CreateScrollBar();												/* スクロールバー作成 */	// 2006.12.19 ryoji
	void DestroyScrollBar();											/* スクロールバー破棄 */	// 2006.12.19 ryoji
	void UpdateOverlayVScrollBar();										/* オーバーレイ縦スクロールバーの色・DPI・位置を更新する */
	void UpdateOverlayHScrollBar();										/* オーバーレイ横スクロールバーの色・DPI・位置を更新する */
	CLayoutInt GetWrapOverhang( void ) const;							/* 折り返し桁以後のぶら下げ余白計算 */	// 2008.06.08 ryoji
	CKetaXInt ViewColNumToWrapColNum( CLayoutXInt nViewColNum ) const;	/* 「右端で折り返す」用にビューの桁数から折り返し桁数を計算する */	// 2008.06.08 ryoji
	CLayoutInt GetRightEdgeForScrollBar( void );								/* スクロールバー制御用に右端座標を取得する */		// 2009.08.28 nasukoji

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           IME                               //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	//	Aug. 25, 2002 genta protected->publicに移動
	bool IsImeON( void );	// IME ONか	// 2006.12.04 ryoji
	
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                        スクロール                           //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	CLayoutInt  ScrollAtV(CLayoutInt nPos, BOOL bRedrawScrollBar = TRUE);		/* 指定上端行位置へスクロール */
	CLayoutInt  ScrollAtH(CLayoutInt nPos, BOOL bRedrawScrollBar = TRUE);		/* 指定左端桁位置へスクロール */
	//	From Here Sep. 11, 2004 genta ずれ維持の同期スクロール
	void ScrollDraw(CLayoutInt nScrollRowNum, CLayoutInt nScrollColNum, const RECT& rcScroll, const RECT& rcClip, const RECT& rcClip2);
	void MiniMapRedraw(bool bUpdateAll);
public:
	void SyncScrollV(CLayoutInt line);									/* 垂直同期スクロール */
	void SyncScrollH(CLayoutInt col);									/* 水平同期スクロール */

	void SetBracketPairPos(bool flag);								/* 対括弧の強調表示位置設定 03/02/18 ai */

	void AutoScrollEnter();
	void AutoScrollExit();
	void AutoScrollMove( CMyPoint& point );
	void AutoScrollOnTimer();

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                        過去の遺産                           //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	void SetIMECompFormPos( void );								/* IME編集エリアの位置を変更 */
	void SetIMECompFormFont( void );							/* IME編集エリアの表示フォントを変更 */

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                       テキスト選択                          //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	// 2002/01/19 novice public属性に変更
	bool GetSelectedDataSimple( CNativeW& cmemBuf );// 選択範囲のデータを取得
	bool GetSelectedDataOne( CNativeW& cmemBuf, int nMaxLen );
	bool GetSelectedData( IWBuffer* buffer, BOOL bLineOnly, const wchar_t* pszQuote, BOOL bWithLineNumber, bool bAddCRLFWhenCopy, EEolType neweol = EEolType::none);/* 選択範囲のデータを取得 */
	bool GetSelectedData( CNativeW* cmemBuf, BOOL bLineOnly, const wchar_t* pszQuote, BOOL bWithLineNumber, bool bAddCRLFWhenCopy, EEolType neweol = EEolType::none);/* 選択範囲のデータを取得 */
	bool GetSelectedData( std::wstring* wstr, BOOL bLineOnly, const wchar_t* pszQuote, BOOL bWithLineNumber, bool bAddCRLFWhenCopy, EEolType neweol = EEolType::none);/* 選択範囲のデータを取得 */
	int IsCurrentPositionSelected( CLayoutPoint ptCaretPos );					/* 指定カーソル位置が選択エリア内にあるか */
	int IsCurrentPositionSelectedTEST( const CLayoutPoint& ptCaretPos, const CLayoutRange& sSelect ) const;/* 指定カーソル位置が選択エリア内にあるか */
	// 2006.07.09 genta 行桁指定によるカーソル移動(選択領域を考慮)
	void MoveCursorSelecting( CLayoutPoint ptWk_CaretPos, bool bSelect, int = _CARETMARGINRATE );
	void ConvSelectedArea(EFunctionCode nFuncCode);								/* 選択エリアのテキストを指定方法で変換 */
	//!指定位置または指定範囲がテキストの存在しないエリアかチェックする		// 2008.08.03 nasukoji
	bool IsEmptyArea( CLayoutPoint ptFrom, CLayoutPoint ptTo = CLayoutPoint( CLayoutInt(-1), CLayoutInt(-1) ), bool bSelect = false, bool bBoxSelect = false ) const;

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                         各種判定                            //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	bool IsCurrentPositionURL( const CLayoutPoint& ptCaretPos, CLogicRange* pUrlRange, std::wstring* pstrURL );/* カーソル位置にURLが有る場合のその範囲を調べる */
	BOOL CheckTripleClick( CMyPoint ptMouse );							/* トリプルクリックをチェックする */	// 2007.10.02 nasukoji

	bool ExecCmd(const WCHAR* pszCmd, int nFlgOpt, const WCHAR* pszCurDir, COutputAdapter* customOa = nullptr ) ;							// 子プロセスの標準出力をリダイレクトする
	static void AddToCmdArr(const WCHAR* szCmd);
	BOOL ChangeCurRegexp(bool bRedrawIfChanged= true);									// 2002.01.16 hor 正規表現の検索パターンを必要に応じて更新する(ライブラリが使用できないときはFALSEを返す)
	void SendStatusMessage( const WCHAR* msg );					// 2002.01.26 hor 検索／置換／ブックマーク検索時の状態をステータスバーに表示する
	LRESULT SetReconvertStruct(PRECONVERTSTRING pReconv, bool bDocumentFeed = false);	/* 再変換用構造体を設定する 2002.04.09 minfu */
	LRESULT SetSelectionFromReonvert(const RECONVERTSTRING* pReconv);				/* 再変換用構造体の情報を元に選択範囲を変更する 2002.04.09 minfu */

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           D&D                               //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public: /* テスト用にアクセス属性を変更 */
	/* IDropTarget実装 */
	STDMETHODIMP DragEnter(LPDATAOBJECT pDataObject, DWORD dwKeyState, POINTL pt, LPDWORD pdwEffect);
	STDMETHODIMP DragOver(DWORD dwKeyState, POINTL pt, LPDWORD pdwEffect);
	STDMETHODIMP DragLeave( void );
	STDMETHODIMP Drop(LPDATAOBJECT pDataObject, DWORD dwKeyState, POINTL pt, LPDWORD pdwEffect);
	STDMETHODIMP PostMyDropFiles( LPDATAOBJECT pDataObject );		/* 独自ドロップファイルメッセージをポストする */	// 2008.06.20 ryoji
	void OnMyDropFiles( HDROP hDrop );								/* 独自ドロップファイルメッセージ処理 */	// 2008.06.20 ryoji
	void ExecuteFileDropMenuAction(HDROP hDrop, int menuId); // Takes ownership of hDrop.
	CLIPFORMAT GetAvailableClipFormat( LPDATAOBJECT pDataObject );
	DWORD TranslateDropEffect( CLIPFORMAT cf, DWORD dwKeyState, POINTL pt, DWORD dwEffect );
	bool IsDragSource( void );

	void _SetDragMode(BOOL b)
	{
		m_bDragMode = b;
	}

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           編集                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	/* 指定位置の指定長データ削除 */
	void DeleteData2(
		const CLayoutPoint&	ptCaretPos,
		CLogicInt			nDelLen,
		CNativeW*			pcMem
	);

	/* 現在位置のデータ削除 */
	void DeleteData( bool bRedraw );

	/* 現在位置にデータを挿入 */
	void InsertData_CEditView(
		CLayoutPoint	ptInsertPos,
		const wchar_t*	pData,
		int				nDataLen,
		CLayoutPoint*	pptNewPos,	//挿入された部分の次の位置のデータ位置
		bool			bRedraw
	);

	/* データ置換 削除&挿入にも使える */
	void ReplaceData_CEditView(
		const CLayoutRange&	sDelRange,			// 削除範囲。レイアウト単位。
		const wchar_t*		pInsData,			// 挿入するデータ
		CLogicInt			nInsDataLen,		// 挿入するデータの長さ
		bool				bRedraw,
		COpeBlk*			pcOpeBlk,
		bool				bFastMode = false,
		const CLogicRange*	psDelRangeLogicFast = nullptr
	);
	void ReplaceData_CEditView2(
		const CLogicRange&	sDelRange,			// 削除範囲。ロジック単位。
		const wchar_t*		pInsData,			// 挿入するデータ
		CLogicInt			nInsDataLen,		// 挿入するデータの長さ
		bool				bRedraw,
		COpeBlk*			pcOpeBlk,
		bool				bFastMode = false
	);
	bool ReplaceData_CEditView3(
		CLayoutRange	sDelRange,			// 削除範囲。レイアウト単位。
		COpeLineData*	pcmemCopyOfDeleted,	// 削除されたデータのコピー(NULL可能)
		COpeLineData*	pInsData,
		bool			bRedraw,
		COpeBlk*		pcOpeBlk,
		int				nDelSeq,
		int*			pnInsSeq,
		bool			bFastMode = false,
		const CLogicRange*	psDelRangeLogicFast = nullptr
	);
	void RTrimPrevLine( void );		/* 2005.10.11 ryoji 前の行にある末尾の空白を削除 */

	//	Oct. 2, 2005 genta 挿入モードの設定・取得
	bool IsInsMode() const;
	void SetInsMode(bool mode);

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           検索                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	//2004.10.13 インクリメンタルサーチ関係
	void TranslateCommand_isearch(EFunctionCode& command, cxx::WindowMessage::Long& argument);
	bool ProcessCommand_isearch(EFunctionCode command, cxx::WindowMessage::Long argument);

	//	Jan. 10, 2005 genta HandleCommandからgrep関連処理を分離
	void TranslateCommand_grep(EFunctionCode& nCommand, bool& bRedraw, cxx::WindowMessage::Long& param1, cxx::WindowMessage::Long& param2, cxx::WindowMessage::Long& param3, cxx::WindowMessage::Long& param4 );

	//	Jan. 10, 2005 インクリメンタルサーチ
	bool IsISearchEnabled(int nCommand) const;

	BOOL KeySearchCore( const CNativeW* pcmemCurText );	// 2006.04.10 fon

	/*!	CEditView::KeyWordHelpSearchDictのコール元指定用ローカルID
		@date 2006.04.10 fon 新規作成
	*/
	enum LID_SKH {
		LID_SKH_ONTIMER		= 1,	/*!< CEditView::OnTimer */
		LID_SKH_POPUPMENU_R = 2,	/*!< CEditView::CreatePopUpMenu_R */
	};
	BOOL KeyWordHelpSearchDict( LID_SKH nID, POINT* po, RECT* rc );	// 2006.04.10 fon

	// The compiled pattern borrows its text and regex engine from this view
	// until the next compilation. Search consumers may match but not rebind it.
	[[nodiscard]] bool CompileCurrentSearchPattern();
	[[nodiscard]] const CSearchStringPattern& CurrentSearchPattern() noexcept { return m_sSearchPattern; }

	// Matching updates the view's regex engine. On success copy the offsets
	// before another search can replace the engine's current match.
	[[nodiscard]] int MatchSearchHighlight(const CStringRef& text, CLogicInt position,
		CLogicInt& start, CLogicInt& end);

	void GetCurrentTextForSearch( CNativeW& cmemCurText, bool bStripMaxPath = true, bool bTrimSpaceTab = false );			/* 現在カーソル位置単語または選択範囲より検索等のキーを取得 */
	bool GetCurrentTextForSearchDlg(CNativeW& cmemCurText, bool bGetHistory = false );		/* 現在カーソル位置単語または選択範囲より検索等のキーを取得（ダイアログ用） 2006.08.23 ryoji */

private:
	/* インクリメンタルサーチ */ 
	//2004.10.24 isearch migemo
	void ISearchEnter( ESearchMode mode, ESearchDirection direction);
	void ISearchExit();
	void ISearchExec(DWORD wChar);
	void ISearchExec(LPCWSTR pszText);
	void ISearchExec(bool bNext);
	void ISearchBack(void) ;
	[[nodiscard]] bool ISearchWordMake();
	[[nodiscard]] bool CompileSearchPattern(const std::wstring& key);
	void ISearchSetStatusMsg(CNativeW* msg) const;

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           括弧                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	//	Jun. 16, 2000 genta
	bool  SearchBracket( const CLayoutPoint& ptPos, CLayoutPoint* pptLayoutNew, int* mode );	// 対括弧の検索		// modeの追加 02/09/18 ai
	bool  SearchBracketForward( CLogicPoint ptPos, CLayoutPoint* pptLayoutNew,
						const wchar_t* upChar, const wchar_t* dnChar, const int* mode );	//	対括弧の前方検索	// modeの追加 02/09/19 ai
	bool  SearchBracketBackward( CLogicPoint ptPos, CLayoutPoint* pptLayoutNew,
						const wchar_t* dnChar, const wchar_t* upChar, const int* mode );	//	対括弧の後方検索	// modeの追加 02/09/19 ai
	void DrawBracketPair(bool bDraw);								/* 対括弧の強調表示 02/09/18 ai */
	static bool IsBracket(const wchar_t *pLine, CLogicInt x, CLogicInt size);					/* 括弧判定 03/01/09 ai */

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           補完                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	/* 支援 */
	//	Jan. 10, 2005 genta HandleCommandから補完関連処理を分離
	void PreprocessCommand_hokan( int nCommand );
	void PostprocessCommand_hokan(void);

	// 補完ウィンドウを表示する。Ctrl+Spaceや、文字の入力/削除時に呼び出されます。 YAZAKI 2002/03/11
	void ShowHokanMgr( CNativeW& cmemData, BOOL bAutoDecided );

	size_t HokanSearchByFile(const wchar_t* pszKey, bool bHokanLoHiCase, vector_ex<std::wstring>& vKouho, size_t nMaxKouho ); // 2003.06.25 Moca

private:
	bool HideActiveCompletion();

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                         ジャンプ                            //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	//@@@ 2003.04.13 MIK, Apr. 21, 2003 genta bClose追加
	//	Feb. 17, 2007 genta 相対パスの基準ディレクトリ指示を追加
	bool TagJumpSub( const WCHAR* pszJumpToFile, CMyPoint ptJumpTo,bool bClose = false,
		bool bRelFromIni = false, bool* pbJumpToSelf = nullptr );

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                         メニュー                            //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

	int	CreatePopUpMenu_R( void );		/* ポップアップメニュー(右クリック) */
	int	CreatePopUpMenuSub( HMENU hMenu, int nMenuIdx, int* pParentMenus, EKeyHelpRMenuType eRmenuType );		/* ポップアップメニュー */
	void AddKeyHelpMenu(HMENU hMenu, EKeyHelpRMenuType eRmenuType);

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           DIFF                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	void AnalyzeDiffInfo( const char* pszDiffInfo, int nFlgFile12);	/* DIFF情報の解析 */	//@@@ 2002.05.25 MIK
	BOOL MakeDiffTmpFile( std::span<WCHAR> outputPath, cxx::WindowMessage::Handle hWnd, ECodeType code, bool bBom);	/* DIFF一時ファイル作成 */	//@@@ 2002.05.28 MIK	//2005.10.29 maru
	BOOL MakeDiffTmpFile2( std::span<WCHAR> outputPath, const WCHAR* orgName, ECodeType code, ECodeType saveCode);
	void ViewDiffInfo( const WCHAR* pszFile1, const WCHAR* pszFile2, int nFlgOpt, bool bUTF8);		/* DIFF差分表示 */		//2005.10.29 maru

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                           履歴                              //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	//	Aug. 31, 2000 genta
	void AddCurrentLineToHistory(void);	//現在行を履歴に追加する

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                          その他                             //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	BOOL OPEN_ExtFromtoExt( BOOL bCheckOnly, BOOL bBeepWhenMiss,
							const WCHAR* file_ext[], const WCHAR* open_ext[],
							int file_extno, int open_extno, const WCHAR* errmes ); // 指定拡張子のファイルに対応するファイルを開く補助関数 // 2003.08.12 Moca
	//	Jan.  8, 2006 genta 折り返しトグル動作判定
	enum TOGGLE_WRAP_ACTION {
		TGWRAP_NONE = 0,
		TGWRAP_FULL,
		TGWRAP_WINDOW,
		TGWRAP_PROP,
	};
	TOGGLE_WRAP_ACTION GetWrapMode( CKetaXInt* newKetas );
	void SmartIndent_CPP(wchar_t wcChar);	/* C/C++スマートインデント処理 */
	/* コマンド操作 */
	void SetFont( void );										/* フォントの変更 */
	void SplitBoxOnOff(BOOL bVert, BOOL bHorz, BOOL bSizeBox);						/* 縦・横の分割ボックス・サイズボックスのＯＮ／ＯＦＦ */

//	2001/06/18 asa-o
	bool  ShowKeywordHelp( POINT po, LPCWSTR pszHelp, LPRECT prcHokanWin);	// 補完ウィンドウ用のキーワードヘルプ表示
	void SetUndoBuffer( bool bPaintLineNumber = false );			// アンドゥバッファの処理

	//! Own the visibility and position of the view's status-bar progress for one edit.
	class EditProgress final {
	public:
		EditProgress(CEditView& view, bool enabled);
		EditProgress(const EditProgress&) = delete;
		EditProgress& operator=(const EditProgress&) = delete;
		~EditProgress() { Finish(); }
		void Update(int completed, int total);
		void Finish() noexcept;
	private:
		cxx::WindowMessage::Handle m_control;
		int m_position = 0;
	};

	void	DragSelection();

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                         アクセサ                            //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	//主要構成部品アクセス
	CTextArea& GetTextArea() noexcept { return *m_pcTextArea; }
	const CTextArea& GetTextArea() const noexcept { return *m_pcTextArea; }
	CCaret& GetCaret() noexcept { return *m_pcCaret; }
	const CCaret& GetCaret() const noexcept { return *m_pcCaret; }
	CRuler& GetRuler() noexcept { return *m_pcRuler; }
	const CRuler& GetRuler() const noexcept { return *m_pcRuler; }

	//主要属性アクセス
	CTextMetrics& GetTextMetrics(){ return m_cTextMetrics; }
	const CTextMetrics& GetTextMetrics() const{ return m_cTextMetrics; }
	CViewSelect& GetSelectionInfo(){ return m_cViewSelect; }
	const CViewSelect& GetSelectionInfo() const{ return m_cViewSelect; }

	//主要オブジェクトアクセス
	CViewFont& GetFontset() noexcept { return m_viewFont.get(); }
	const CViewFont& GetFontset() const noexcept { return m_viewFont.get(); }

	//主要ヘルパアクセス
	const CViewParser& GetParser() const{ return m_cParser; }
	const CTextDrawer& GetTextDrawer() const{ return m_cTextDrawer; }
	CViewCommander& GetCommander(){ return m_cCommander; }

	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
	//                       メンバ変数群                          //
	// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
public:
	//参照
	CEditDoc*		m_pcEditDoc = GetListeningDoc();	//!< ドキュメント
	const STypeConfig*	m_pTypeData = &m_pcEditDoc->m_cDocType.GetDocumentAttribute();

private:
	// All three components are mandatory. Construction either creates them
	// with this view as their owner or fails before any reference escapes.
	const CTextAreaHolder	m_pcTextArea = std::make_unique<CTextArea>(this);
	const CCaretHolder	m_pcCaret = std::make_unique<CCaret>(this, m_pcEditDoc);
	const CRulerHolder	m_pcRuler = std::make_unique<CRuler>(this, m_pcEditDoc);

public:
	//主要属性
	CTextMetrics	m_cTextMetrics;
	CViewSelect		m_cViewSelect;

private:
	// Frame owns both font sets and constructs them before any of its views.
	// Bind the regular font before constructing helpers. Create selects the role.
	std::reference_wrapper<CViewFont> m_viewFont;

public:
	//主要ヘルパ
	CViewParser		m_cParser;
	CTextDrawer		m_cTextDrawer;
	CViewCommander	m_cCommander;

private:
	//ウィンドウ
	cxx::WindowMessage::Handle m_hwndParent = nullptr;		/* 親ウィンドウハンドル */
	cxx::WindowMessage::Handle m_hwndVScrollBar = nullptr;	/* 垂直スクロールバーウィンドウハンドル */
	//! VS Code 風オーバーレイ縦スクロールバー。実体のスクロールバーコントロールは
	//! スクロールモデルとして残したまま非表示にし、同じ矩形に重ねて描画する。
	workbench::controls::COverlayScrollbar	m_cOverlayVScrollBar;
	//! 同じくオーバーレイ横スクロールバー。Sakura 由来の 3D バーを置き換える。
	workbench::controls::COverlayScrollbar m_cOverlayHScrollBar{workbench::controls::OverlayScrollbarOrientation::Horizontal};
	int				m_nVScrollRate;		/* 垂直スクロールバーの縮尺 */
	cxx::WindowMessage::Handle m_hwndHScrollBar = nullptr;	/* 水平スクロールバーウィンドウハンドル */
	cxx::WindowMessage::Handle m_hwndSizeBox = nullptr;		/* サイズボックスウィンドウハンドル */
	cxx::WindowMessage::Handle m_hwndSizeBoxPlaceholder = nullptr;	/* サイズボックス代替スタティックウィンドウハンドル */

public:
	std::unique_ptr<CSplitBoxWnd> m_pcsbwVSplitBox;	/* 垂直分割ボックス */
	std::unique_ptr<CSplitBoxWnd> m_pcsbwHSplitBox;	/* 水平分割ボックス */
	CAutoScrollWnd	m_cAutoScrollWnd;	//!< オートスクロール

public:
	//描画
	bool			m_bDrawSWITCH;
	COLORREF		m_crBack;				/* テキストの背景色 */			// 2006.12.07 ryoji
	COLORREF		m_crBack2;				// テキストの背景(キャレット用)
	CLayoutInt		m_nOldUnderLineY;		// 前回作画したカーソルアンダーラインの位置 0未満=非表示
	CLayoutInt		m_nOldUnderLineYBg;
	int				m_nOldUnderLineYMargin;
	int				m_nOldUnderLineYHeight;
	int				m_nOldUnderLineYHeightReal;
	int				m_nOldCursorLineX;		/* 前回作画したカーソル位置縦線の位置 */ // 2007.09.09 Moca
	int				m_nOldCursorVLineWidth;	// カーソル位置縦線の太さ(px)

public:
	//画面バッファ
	HDC				m_hdcCompatDC = nullptr;		/* 再描画用コンパチブルＤＣ */
	HBITMAP			m_hbmpCompatBMP = nullptr;	/* 再描画用メモリＢＭＰ */
	HBITMAP			m_hbmpCompatBMPOld = nullptr;	/* 再描画用メモリＢＭＰ(OLD) */
	HDC				m_hdcBackImage = nullptr;	/* 背景画像用コンパチブルＤＣ */
	int				m_nCompatBMPWidth = -1;  /* 再作画用メモリＢＭＰの幅 */	// 2007.09.09 Moca 互換BMPによる画面バッファ
	int				m_nCompatBMPHeight = -1; /* 再作画用メモリＢＭＰの高さ */	// 2007.09.09 Moca 互換BMPによる画面バッファ

public:
	//D&D
	std::unique_ptr<CDropTarget> m_pcDropTarget;
	BOOL			m_bDragMode;	/* 選択テキストのドラッグ中か */
	CLIPFORMAT		m_cfDragData;	/* ドラッグデータのクリップ形式 */	// 2008.06.20 ryoji
	BOOL			m_bDragBoxData;	/* ドラッグデータは矩形か */
	CLayoutPoint	m_ptCaretPos_DragEnter;			/* ドラッグ開始時のカーソル位置 */	// 2007.12.09 ryoji
	CLayoutInt		m_nCaretPosX_Prev_DragEnter;	/* ドラッグ開始時のX座標記憶 */	// 2007.12.09 ryoji

	//括弧
	CLogicPoint		m_ptBracketCaretPos_PHY;	// 前カーソル位置の括弧の位置 (改行単位行先頭からのバイト数(0開始), 改行単位行の行番号(0開始))
	CLogicPoint		m_ptBracketPairPos_PHY;		// 対括弧の位置 (改行単位行先頭からのバイト数(0開始), 改行単位行の行番号(0開始))
	BOOL			m_bDrawBracketPairFlag;		/* 対括弧の強調表示を行なうか */						// 03/02/18 ai

	//マウス
	bool			m_bActivateByMouse = false;		//!< マウスによるアクティベート	//2007.10.02 nasukoji
	DWORD			m_dwTripleClickCheck;	//!< トリプルクリックチェック用時刻	//2007.10.02 nasukoji
	CMyPoint		m_cMouseDownPos;	//!< クリック時のマウス座標
	int				m_nWheelDelta = 0;	//!< ホイール変化量
	EFunctionCode	m_eWheelScroll = F_0; //!< スクロールの種類
	int				m_nMousePause = 0;	// マウス停止時間
	CMyPoint		m_cMousePausePos;	// マウスの停止位置
	bool			m_bHideMouse;

	sakura::win32::WindowTimer m_autoScrollTimer;
	sakura::win32::WindowTimer m_rollMouseTimer;
	sakura::win32::WindowTimer m_miniMapHideTimer;
	int				m_nAutoScrollMode = 0;		//!< オートスクロールモード
	bool			m_bAutoScrollDragMode;		//!< ドラッグモード
	CMyPoint		m_cAutoScrollMousePos;		//!< オートスクロールのマウス基準位置
	bool			m_bAutoScrollVertical;		//!< 垂直スクロール可
	bool			m_bAutoScrollHorizontal;	//!< 水平スクロール可

private:
	// CSearchStringPattern retains pointers into both owners. It must be
	// destroyed first, including when the view never acquired a window.
	std::wstring m_compiledSearchKey;
	CBregexp m_CurRegexp;
	CSearchStringPattern m_sSearchPattern;

public:
	//検索
	bool				m_bCurSrchKeyMark;			/* 検索文字列のマーク */
	bool				m_bCurSearchUpdate;			//!< コンパイルデータ更新要求
	int					m_nCurSearchKeySequence;	//!< 検索キーシーケンス
	std::wstring		m_strCurSearchKey;			//!< 検索文字列
	SSearchOption		m_sCurSearchOption;			// 検索／置換  オプション
	CLogicPoint			m_ptSrchStartPos_PHY;		// 検索/置換開始時のカーソル位置 (改行単位行先頭からのバイト数(0開始), 改行単位行の行番号(0開始))
	BOOL				m_bSearch;					/* 検索/置換開始位置を登録するか */											// 02/06/26 ai
	ESearchDirection	m_nISearchDirection;		//!< 検索方向
	ESearchMode			m_nISearchMode;				//!< 検索モード
	bool				m_bISearchWrap;
	bool				m_bISearchFlagHistory[256];
	int					m_nISearchHistoryCount;
	bool				m_bISearchFirst;
	CLayoutRange		m_sISearchHistory[256];

	//マクロ
	bool			m_bExecutingKeyMacro;		/* キーボードマクロの実行中 */
	BOOL			m_bCommandRunning;	/* コマンドの実行中 */

	// 入力補完
	BOOL			m_bHokan;			//	補完中か？＝補完ウィンドウが表示されているか？かな？

	//編集
	bool			m_bDoing_UndoRedo;	/* アンドゥ・リドゥの実行中か */

	// 辞書Tip関連
	DWORD			m_dwTipTimer;			/* Tip起動タイマー */
	CTipWnd			m_cTipWnd;				/* Tip表示ウィンドウ */
	POINT			m_poTipCurPos;			/* Tip起動時のマウスカーソル位置 */
	BOOL			m_bInMenuLoop;			/* メニュー モーダル ループに入っています */

	WCHAR			m_szComposition[512]; // IMR_DOCUMENTFEED用入力中文字列データ

	// IME
private:
	cxx::WindowMessage::Handle			m_hWnd = nullptr;
	// UI-thread ownership until the posted drop is dispatched or the view is destroyed.
	bool m_acceptingDropFiles = false;
	std::unordered_map<HGLOBAL, cxx::ResourceHolder<&::GlobalFree>> m_pendingDropFiles;
	std::unique_ptr<editor::rendering::CEditViewRenderState> m_pRenderState;
	workbench::rendering::FrameNativeSurfacePayloadAdapter m_nativeSurface;
	std::optional<NativeSurfaceTarget> m_nativeSurfaceTarget;
	int				m_nLastReconvLine;             //2002.04.09 minfu 再変換情報保存用;
	int				m_nLastReconvIndex;            //2002.04.09 minfu 再変換情報保存用;

public:
	// その他
	CAutoMarkMgrHolder	m_cHistory = std::make_unique<CAutoMarkMgr>();	//	Jump履歴
	std::unique_ptr<CRegexKeyword> m_cRegexKeyword;	//@@@ 2001.11.17 add MIK
	int				m_nMyIndex;	/* 分割状態 */
	CMigemo*		m_pcmigemo;
	bool			m_bMiniMap = false;
	bool			m_bMiniMapMouseDown;
	bool			m_bMiniMapMouseOver = false;
	bool			m_bMiniMapTrackingMouseLeave = false;
	bool			m_bMiniMapScrollVisible = false;
	int				m_nMiniMapDragOffsetY = -1;
	CLayoutInt		m_nPageViewTop;
	CLayoutInt		m_nPageViewBottom;
	minimap::Options m_miniMapOptions{};
	bool m_indentGuidesEnabled = true;

	struct MiniMapRasterKey final {
		const CEditDoc* const document;
		const std::uint64_t layoutGeneration;
		const std::uint64_t styleFingerprint;
		const int width;
		const COLORREF background;
		const minimap::Options options;
		const minimap::OverviewIdentity geometry;

		// Only the document identity is retained. A viewport move changes the
		// raster key only if it changes the projected document window.
		MiniMapRasterKey(const CEditDoc& source, std::uint64_t generation,
			std::uint64_t style, int pixels, COLORREF backdrop,
			const minimap::Options& settings, const minimap::Layout& projection) noexcept
			: document(&source), layoutGeneration(generation), styleFingerprint(style),
			  width(pixels), background(backdrop), options(settings),
			  geometry(minimap::GetOverviewIdentity(projection)) {}

		[[nodiscard]] bool operator==(const MiniMapRasterKey& other) const noexcept
		{
			return document == other.document && layoutGeneration == other.layoutGeneration
				&& styleFingerprint == other.styleFingerprint && width == other.width
				&& background == other.background && geometry == other.geometry
				&& minimap::HasSameOverviewRendering(options, other.options);
		}
	};
	struct MiniMapOverviewCache final {
		const MiniMapRasterKey key;
		// Top-down 32-bit BI_RGB pixels. Only complete rasters are published.
		const std::vector<std::uint32_t> pixels;

		MiniMapOverviewCache(const MiniMapRasterKey& identity, std::vector<std::uint32_t>&& raster)
			: key(identity), pixels(std::move(raster)) {}
	};
	std::optional<MiniMapOverviewCache> m_miniMapOverviewCache;
	// Reused composition storage. A complete overview plus slider is assembled
	// here and transferred to the window in one operation.
	std::vector<std::uint32_t> m_miniMapFramePixels;
	std::unique_ptr<senp::ISenpTextMateSession> m_textMateSession;
	textmate::TextMateLineCache m_textMateCache;
	std::wstring m_textMateResourceIdentity;
	std::uint64_t m_textMateTextRevision = 0;	//!< last applied CDocLineMgr text revision
	std::uint64_t m_textMateServiceRevision = 0;
	std::size_t m_textMateTokenizeBudget = 128;
	// Translucent editor overlays share a one-pixel AlphaBlend source. Keep it
	// for the view lifetime instead of allocating GDI objects on every paint.
	HDC				m_hdcAlphaOverlay = nullptr;
	HBITMAP			m_hbmpAlphaOverlay = nullptr;
	HBITMAP			m_hbmpAlphaOverlayOld = nullptr;

	DISALLOW_COPY_AND_ASSIGN(CEditView);
};

class COutputAdapter
{
public:
	COutputAdapter(){};
	virtual  ~COutputAdapter(){};

	virtual bool OutputW(const WCHAR* pBuf, int size = -1) = 0;
	virtual bool OutputA(const ACHAR* pBuf, int size = -1) = 0;
	virtual bool IsEnableRunningDlg(){ return true; }
	virtual bool IsActiveDebugWindow(){ return true; }
};
#endif /* SAKURA_CEDITVIEW_54DE503F_6F97_4A16_8165_27F5F0D232E2_H_ */
