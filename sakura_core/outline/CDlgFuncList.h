/*!	@file
	@brief アウトライン解析ダイアログボックス

	@author Norio Nakatani
	@date 1998/06/23 新規作成
	@date 1998/12/04 再作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2001, genta, hor
	Copyright (C) 2002, aroka, hor, YAZAKI, frozen
	Copyright (C) 2003, little YOSHI
	Copyright (C) 2005, genta
	Copyright (C) 2006, aroka
	Copyright (C) 2007, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CDLGFUNCLIST_B22A3877_572A_49B7_B683_50ECA451A6F8_H_
#define SAKURA_CDLGFUNCLIST_B22A3877_572A_49B7_B683_50ECA451A6F8_H_
#pragma once

#include <Windows.h>
#include <CommCtrl.h>
#include "util/WindowTimer.h"
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <functional>
#include "dlg/CDialog.h"
#include "doc/CEditDoc.h"
#include "outline/CFuncInfoArr.h"
#include "workbench/outline/OutlineParserWorker.h"
#include "workbench/outline/OutlineRefreshScheduler.h"
#include "workbench/outline/OutlineViewLifecycle.h"

class CFuncInfo;
class CFuncInfoArr; // 2002/2/10 aroka
class CDataProfile;
class CEditView;
class CEditWnd;
class CLoadAgent;

namespace workbench::outline {

class COutlineWorkbenchTool;

[[nodiscard]] DWORD NormalizeWorkbenchOutlineTreeStyle( DWORD style ) noexcept;
[[nodiscard]] DWORD NormalizeWorkbenchOutlineListStyle( DWORD style ) noexcept;
[[nodiscard]] DWORD NormalizeWorkbenchOutlineControlExStyle( DWORD exStyle ) noexcept;
[[nodiscard]] bool NormalizeWorkbenchOutlineDialogTemplate( void* data, size_t size ) noexcept;

} // namespace workbench::outline

//! アウトライン動作指定
#define OUTLINE_LAYOUT_FOREGROUND (0)   //!< 前面用の動作
#define OUTLINE_LAYOUT_BACKGROUND (1)   //!< 背後用の動作
#define OUTLINE_LAYOUT_FILECHANGED (2)  //!< ファイル切替用の動作（前面だが特殊）

//! ツリービューをソートする基準
#define SORTTYPE_DEFAULT       0 //!< デフォルト(ノードに関連づけれられた値順,昇順)
#define SORTTYPE_DEFAULT_DESC  1 //!< デフォルト(ノードに関連づけれられた値順,降順)
#define SORTTYPE_ATOZ          2 //!< アルファベット順(昇順)
#define SORTTYPE_ZTOA          3 //!< アルファベット順(降順)

// ファイルツリー関連クラス
enum EFileTreeSettingFrom{
	EFileTreeSettingFrom_Common,
	EFileTreeSettingFrom_Type,
	EFileTreeSettingFrom_File
};

class CFileTreeSetting{
	friend class CDlgFuncList;
	friend class CDlgFileTree;
	int m_docType = 0;
	std::vector<SFileTreeItem>	m_aItems;		//!< ツリーアイテム
	bool		m_bProject{};				//!< プロジェクトファイルモード
	SFilePath	m_szDefaultProjectIni;	//!< デフォルトiniファイル名
	SFilePath	m_szLoadProjectIni;		//!< 現在読み込んでいるiniファイル名
	EFileTreeSettingFrom	m_eFileTreeSettingOrgType = EFileTreeSettingFrom_Common;
	EFileTreeSettingFrom	m_eFileTreeSettingLoadType = EFileTreeSettingFrom_Common;
};

//!	アウトライン解析ダイアログボックス
class CDlgFuncList final : public CDialog
{
public:
	using WorkbenchNativeSurfaceSubmitter = std::function<void(HDC, const RECT&)>;
	/*
	||  Constructors
	*/
	//! The containing frame outlives the dialog. A detached object can host
	//! workbench page metadata, but cannot open or rearrange an editor window.
	explicit CDlgFuncList(CEditWnd* frame = nullptr);
	/*
	||  Attributes & Operations
	*/
	cxx::WindowMessage::Handle DoModeless( HINSTANCE, cxx::WindowMessage::Handle, CEditView&, CFuncInfoArr*, CLayoutInt, CLayoutInt, int, int, bool );/* モードレスダイアログの表示 */
	void ChangeView(CEditView& view);	/* モードレス時：検索対象となるビューの変更 */
	//! The editor can adopt another resource without changing CEditDoc*.
	void ResetWorkbenchInput() noexcept;
	static constexpr int WorkbenchSymbolImageCount() noexcept { return 10; }
	[[nodiscard]] static int WorkbenchSymbolImageIndex( int info ) noexcept;
	[[nodiscard]] static std::wstring_view WorkbenchSymbolCodiconName( int imageIndex ) noexcept;
	[[nodiscard]] bool IsWorkbenchMode() const noexcept { return m_hwndWorkbenchParent != nullptr; }
	[[nodiscard]] static bool IsAsyncWorkbenchOutlineType( int outlineType ) noexcept;
	[[nodiscard]] workbench::outline::OutlineDocumentVersion GetWorkbenchDocumentVersion() noexcept;
	[[nodiscard]] bool HasCurrentWorkbenchModel() noexcept;
	[[nodiscard]] std::uint64_t GetWorkbenchModelGeneration() const noexcept { return m_workbenchModelGeneration; }
	[[nodiscard]] std::uint64_t GetWorkbenchReparseCount() const noexcept { return m_workbenchReparseCount; }
	[[nodiscard]] const workbench::outline::OutlinePhaseTimings& GetLastWorkbenchTimings() const noexcept { return m_workbenchLastTimings; }
	[[nodiscard]] workbench::outline::OutlineWorkerTerminal GetLastWorkbenchTerminal() const noexcept { return m_workbenchLastTerminal; }
	[[nodiscard]] bool IsDocking() const noexcept { return !IsWorkbenchMode() && m_eDockSide > DOCKSIDE_FLOAT; }
	[[nodiscard]] EDockSide GetDockSide() const noexcept { return m_eDockSide; }

protected:
	INT_PTR DispatchEvent(cxx::WindowMessage::Handle dialog, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long value) override;	// 2007.11.07 ryoji 標準以外のメッセージを捕捉する

	CommonSetting_OutLine& CommonSet(void){ return m_pShareData->EditCommonSettings().m_sOutline; }
	STypeConfig& TypeSet(void){ return m_type; }
	[[nodiscard]] OutlineDockEditor DockProfile()
	{
		return CommonSet().DockProfile() == 0 ? OutlineDockEditor(CommonSet()) : OutlineDockEditor(TypeSet());
	}
	static void SetTypeConfig(CTypeConfig docType, const STypeConfig& type);

public:
	/*! 現在の種別と同じなら
	*/
	bool CheckListType( int nOutLineType ) const { return nOutLineType == m_nOutlineType; }
	void Redraw( int nOutLineType, int nListType, CFuncInfoArr*, CLayoutInt nCurLine, CLayoutInt nCurCol );
	void Refresh( void );
	bool ChangeLayout( int nId );
	void SyncColor( void );
	void SetWindowText( const WCHAR* szTitle );		//ダイアログタイトルの設定
	static EFunctionCode GetFuncCodeRedraw(int outlineType);
	void LoadFileTreeSetting( CFileTreeSetting& data, SFilePath& IniDirPath );
	void NotifyCaretMovement( CLayoutInt nCurLine, CLayoutInt nCurCol );
	void NotifyDocModification();
	[[nodiscard]] bool RequestWorkbenchOutline( int outlineType, bool forceRefresh = false );
	void StopWorkbenchOutlineWorker() noexcept;
	[[nodiscard]] workbench::outline::OutlineWorkerStateSnapshot GetWorkbenchWorkerState() const noexcept;

protected:
	bool m_bInChangeLayout;

	CFuncInfoArr*	m_pcFuncInfoArr;	/* 関数情報配列 */
	CLayoutInt		m_nCurLine;			/* 現在行 */
	CLayoutInt		m_nCurCol;			/* 現在桁 */
	int				m_nSortCol;			/* ソートする列番号 */
	int				m_nSortColOld;		//!< ソートする列番号(OLD)
	bool			m_bSortDesc;		//!< 降順
	CNativeW		m_cmemClipText;		/* クリップボードコピー用テキスト */
	bool			m_bLineNumIsCRLF;	/* 行番号の表示 false=折り返し単位／true=改行単位 */
	int				m_nListType;		/* 一覧の種類 */
	int				m_nDocType;			//! ドキュメントの種類 */
	int				m_nOutlineType;		/* アウトライン解析の種別 */
	friend class CEditWnd;
	friend class CLoadAgent;
	bool			m_bEditWndReady;	/* エディタ画面の準備完了 */
	BOOL OnInitDialog() override;
	BOOL OnBnClicked(int wID) override;
	BOOL OnNotify(NMHDR* pNMHDR) override;
	BOOL OnSize(bool maximized) override;
	BOOL OnMinMaxInfo(MINMAXINFO& limits) override;
	BOOL OnDestroy(void) override; // 20060201 aroka
	BOOL OnCbnSelEndOk(ControlSource control) override;
	BOOL OnContextMenu(cxx::WindowMessage::Handle source, POINT screen) override;
	void SetData() override;	/* ダイアログデータの設定 */
	[[nodiscard]] bool ReadJumpTarget(std::wstring& file, CMyPoint& point);

	/*
	||  実装ヘルパ関数
	*/
	BOOL OnJump( bool bCheckAutoClose = true, bool bFileJump = true );	//	bCheckAutoClose：「このダイアログを自動的に閉じる」をチェックするかどうか
	void SetTreeJava(HTREEITEM hInsertAfter, BOOL bAddClass);	/* ツリーコントロールの初期化：Javaメソッドツリー */
	void SetTree(HTREEITEM hInsertAfter, bool tagjump = false, bool nolabel = false);		/* ツリーコントロールの初期化：汎用品 */
	void SetTreeFile();				// ツリーコントロールの初期化：ファイルツリー
	void SetListVB( void );			/* リストビューコントロールの初期化：VisualBasic */		// Jul 10, 2003  little YOSHI
	void SetDocLineFuncList();
	void SetItemSelection( int nSelectItemIndex, bool bAllowExpand );
	void SetItemSelectionForTreeView(int nSelectItemIndex, bool bAllowExpand);
	void SetItemSelectionForListView(int nSelectItemIndex);
	bool GetFuncInfoIndex( CLayoutInt nCurLine, CLayoutInt nCurCol, int* pnIndexOut );

	void SetTreeFileSub(HTREEITEM hParent, const WCHAR* pszFile);
	void SortTree();
	void SortListView();

	LPVOID GetHelpIdTable(void) override;	//@@@ 2002.01.18 add
	void Key2Command(WORD KeyCode);		//	キー操作→コマンド変換
	bool HitTestSplitter( int xPos, int yPos );
	int HitTestCaptionButton( int xPos, int yPos );
	INT_PTR OnNcCalcSize(RECT& client);
	INT_PTR OnNcHitTest(POINT screen);
	INT_PTR OnNcMouseMove(POINT screen);
	INT_PTR OnMouseMove(POINT client);
	INT_PTR OnNcLButtonDown(bool onCaption, POINT screen);
	INT_PTR OnLButtonUp(POINT client);
	INT_PTR OnNcPaint();
	BOOL OnTimer(UINT_PTR timerId) override;
	void GetDockSpaceRect( LPRECT pRect );
	void GetCaptionRect( LPRECT pRect );
	bool GetCaptionButtonRect( int nButton, LPRECT pRect );
	void DoMenu(POINT pt, bool dropDown);
	void PostDockingChange();
	EDockSide GetDropRect( POINT ptDrag, POINT ptDrop, LPRECT pRect, bool bForceFloat );
	BOOL Track( POINT ptDrag );
	bool GetTreeFileFullName(HTREEITEM target, std::wstring& path, int& index);
	bool TagJumpTimer(const WCHAR*, CMyPoint, bool);

private:
	friend class workbench::outline::COutlineWorkbenchTool;
	void SortListRows(cxx::WindowMessage::Handle hwndList, int sortColumn) const;
	void MoveToOpenedTag(const CEditView* source, const CMyPoint& point) const;

	//! The Explorer page owns this host for the duration of the tool. Moving
	//! the page moves all its children together; the outline parent is fixed.
	[[nodiscard]] bool AttachWorkbenchHost(cxx::WindowMessage::Handle parent,
		WorkbenchNativeSurfaceSubmitter submitter) noexcept;
	[[nodiscard]] bool HasWorkbenchHost(cxx::WindowMessage::Handle parent) const noexcept;
	void DetachWorkbenchHost() noexcept;
	void SetWorkbenchAppearance(
		COLORREF text,
		COLORREF background,
		COLORREF hover,
		COLORREF selection,
		COLORREF selectionText,
		HFONT font,
		int itemHeight,
		HIMAGELIST symbolImages ) noexcept;

	CEditWnd* const m_frame;
	// The frame owns its views. Rebinding also retires obsolete parser work.
	std::optional<std::reference_wrapper<CEditView>> m_view;
	[[nodiscard]] CEditView* BoundView() const noexcept { return m_view ? &m_view->get() : nullptr; }

	enum class WorkbenchApplyStage : std::uint8_t {
		MaterializeModel,
		PrepareControls,
		CollectTree,
		ClearList,
		ClearTree,
		InsertTree,
		ExpandTree,
		ApplyLineMarks,
		Finalize,
	};

	class WorkbenchApplyState final {
		friend class CDlgFuncList;
		std::uint64_t generation = 0;
		workbench::outline::OutlineParseResult parse;
		workbench::outline::OutlinePhaseTimings timings;
		std::unique_ptr<CFuncInfoArr> model;
		std::vector<HTREEITEM> nodeItems;
		std::vector<HTREEITEM> clearTreeItems;
		std::vector<HTREEITEM> treeScanPending;
		std::size_t symbolIndex = 0;
		std::size_t clearListRemaining = 0;
		std::size_t clearTreeIndex = 0;
		std::size_t treeIndex = 0;
		std::size_t expandIndex = 0;
		std::size_t lineIndex = 0;
		bool lineMarksReset = false;
		CDocLine* lineMarkResetCursor = nullptr;
		WorkbenchApplyStage stage = WorkbenchApplyStage::MaterializeModel;
		std::uint64_t startUs = 0;
		std::uint64_t layoutBeginUs = 0;
		std::uint64_t treeBeginUs = 0;
		std::uint64_t expansionBeginUs = 0;
		std::uint64_t lineMarksBeginUs = 0;
		HTREEITEM insertAfter = TVI_LAST;
		int previousOutlineType = OUTLINE_DEFAULT;
		int previousListType = OUTLINE_DEFAULT;
	};

	static constexpr UINT kWorkbenchApplyMessage = WM_APP + 0x573;
	[[nodiscard]] bool UsesCompactPanelLayout() const noexcept { return IsWorkbenchMode() || IsDocking(); }
	void ApplyWorkbenchAppearance() noexcept;
	void RememberDockedOutline(const CEditDoc& document);
	void DisarmWorkbenchRefreshTimer() noexcept;
	[[nodiscard]] bool RefreshesWorkbenchEdits() const noexcept;
	void RefreshWorkbenchEdits();
	void BeginWorkbenchApply( std::unique_ptr<workbench::outline::OutlineWorkerResult> result ) noexcept;
	void HandleWorkbenchApplyStep() noexcept;
	void CancelWorkbenchApply() noexcept;
	[[nodiscard]] bool IsWorkbenchApplyCurrent() const noexcept;
	[[nodiscard]] bool PostWorkbenchApplyStep() noexcept;
	void ObserveWorkbenchDocument( CEditView* view ) noexcept;
	void CommitWorkbenchModel() noexcept;
	[[nodiscard]] std::shared_ptr<const workbench::outline::OutlineDocumentSnapshot>
		CaptureWorkbenchSnapshot( std::uint64_t* captureUs ) const;
	void CommitWorkbenchParseResult(
		std::unique_ptr<workbench::outline::OutlineWorkerResult> result ) noexcept;
	void BuildWorkbenchClipboardText();

	//	May 18, 2001 genta
	/*!
		@brief アウトライン解析種別

		0: List, 1: Tree
	*/
	int	m_nViewType;

	// 2002.02.16 hor Treeのダブルクリックでフォーカス移動できるように 1/4
	// (無理矢理なのでどなたか修正お願いします)
	bool m_bWaitTreeProcess;

	int m_nSortType;						//!< ツリービューをソートする基準
	int m_nTreeItemCount = 0;
	bool m_bDummyLParamMode;				//!< m_vecDummylParams有効/無効
	std::vector<int> m_vecDummylParams;		//!< ダミー要素の識別値

	sakura::win32::WindowTimer m_hoverTimer;
	sakura::win32::WindowTimer m_jumpTimer;
	sakura::win32::WindowTimer m_expandTimer;
	sakura::win32::WindowTimer m_collapseTimer;
	std::wstring m_timerJumpFile;
	CMyPoint	m_pointTimerJump;
	bool		m_bTimerJumpAutoClose = false;

	EDockSide	m_eDockSide;	// 現在の画面の表示位置
	cxx::WindowMessage::Handle m_hwndWorkbenchParent = nullptr;
	COLORREF	m_workbenchText = RGB(0xCC, 0xCC, 0xCC);
	COLORREF	m_workbenchBackground = RGB(0x25, 0x25, 0x26);
	COLORREF	m_workbenchHover = RGB(0x2A, 0x2D, 0x2E);
	COLORREF	m_workbenchSelection = RGB(0x37, 0x37, 0x3D);
	COLORREF	m_workbenchSelectionText = RGB(0xFF, 0xFF, 0xFF);
	HFONT		m_workbenchFont = nullptr;
	int			m_workbenchItemHeight = 22;
	HIMAGELIST	m_workbenchSymbolImages = nullptr;
	CEditDoc*	m_workbenchDocument = nullptr;
	workbench::outline::OutlineDocumentVersion m_workbenchDocumentVersion{};
	workbench::outline::OutlineDocumentVersion m_workbenchModelVersion{};
	std::uint64_t m_workbenchNextDocumentIdentity = 0;
	std::uint64_t m_workbenchModelGeneration = 0;
	std::uint64_t m_workbenchReparseCount = 0;
	workbench::outline::OutlineDocumentVersion m_workbenchRequestedVersion{};
	std::uint64_t m_workbenchRequestedGeneration = 0;
	std::uint64_t m_workbenchRequestStartUs = 0;
	sakura::win32::WindowTimer m_refreshTimer;
	workbench::outline::OutlineRefreshScheduler m_workbenchRefreshScheduler;
	workbench::outline::OutlineWorkerTerminal m_workbenchLastTerminal = workbench::outline::OutlineWorkerTerminal::Closed;
	workbench::outline::OutlinePhaseTimings m_workbenchLastTimings{};
	std::unique_ptr<CFuncInfoArr> m_workbenchCommittedModel;
	std::unique_ptr<workbench::outline::OutlineParserWorker> m_workbenchParser;
	std::unique_ptr<WorkbenchApplyState> m_workbenchApply;
	std::vector<HTREEITEM> m_workbenchTreeItems;
	class WorkbenchTreeLabel final {
	public:
		WorkbenchTreeLabel() = default;
		WorkbenchTreeLabel( std::wstring text, int depth )
			: m_text(std::move(text))
			, m_depth(depth)
		{
		}

		[[nodiscard]] const std::wstring& Text() const noexcept { return m_text; }
		[[nodiscard]] int Depth() const noexcept { return m_depth; }

	private:
		std::wstring m_text;
		int m_depth = 0;
	};
	std::map<HTREEITEM, WorkbenchTreeLabel> m_workbenchTreeLabels;
	bool m_workbenchClipboardUsesGenericTree = false;
	bool m_workbenchClipboardTagJump = false;
	bool m_workbenchClipboardNoLabel = false;
	WorkbenchNativeSurfaceSubmitter m_workbenchNativeSurfaceSubmitter;
	int			m_workbenchAppearanceWidth = -1;
	bool		m_workbenchAppearanceDirty = true;
	bool		m_workbenchTreeContentDirty = true;
	cxx::ResourceHolder<&::DestroyWindow> m_tooltip;	/*!< ツールチップ（ボタン用） */
	bool		m_bStretching;
	bool		m_bHovering;
	int			m_nHilightedBtn;
	int			m_nCapturingBtn;

	STypeConfig m_type;
	CFileTreeSetting	m_fileTreeSetting;

	POINT				m_ptDefaultSize;
	POINT				m_ptDefaultSizeClient;
	RECT				m_rcItems[12];

	bool		m_bFuncInfoArrIsUpToDate = false;
};
#endif /* SAKURA_CDLGFUNCLIST_B22A3877_572A_49B7_B683_50ECA451A6F8_H_ */
