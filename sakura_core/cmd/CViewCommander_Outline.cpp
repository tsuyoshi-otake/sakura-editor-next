/*!	@file
@brief CViewCommanderクラスのコマンド(検索系 アウトライン解析)関数群

	2012/12/17	CViewCommander.cppから分離
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000-2001, jepro, genta
	Copyright (C) 2001, hor
	Copyright (C) 2002, YAZAKI
	Copyright (C) 2003, zenryaku
	Copyright (C) 2006, aroka
	Copyright (C) 2007, genta, kobake
	Copyright (C) 2009, genta
	Copyright (C) 2011, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holders to use this code for other purpose.
*/

#include "StdAfx.h"
#include "CViewCommander.h"
#include "CViewCommander_inline.h"

#include "outline/CFuncInfoArr.h"
#include "plugin/CJackManager.h"
#include "plugin/COutlineIfObj.h"
#include "apiwrap/StdApi.h"
#include "sakura_rc.h"
#include "apiwrap/DarkMode.h"
#include "workbench/IWorkbenchTool.h"

/*!	アウトライン解析

	@date 2002/03/13 YAZAKI nOutlineTypeとnListTypeを統合。
	@date 2006/02/01 aroka トグル用のフラグに変更
*/
BOOL CViewCommander::Command_FUNCLIST(
	int nAction,
	EOutlineType nOutlineType = OUTLINE_DEFAULT
)
{
	static bool bIsProcessing = false;	//アウトライン解析処理中フラグ

	//アウトラインプラグイン内でのEditor.Outline呼び出しによる再入を禁止する
	if( bIsProcessing )return FALSE;

	const auto resolved = GetDocument()->m_cDocType.ResolveOutlineType(nOutlineType);
	if( !resolved ) return FALSE;
	nOutlineType = *resolved;
	bIsProcessing = true;

	// 自プロセスが前面にいるかどうか調べる
	DWORD dwPid1, dwPid2;
	dwPid1 = ::GetCurrentProcessId();
	::GetWindowThreadProcessId( ::GetForegroundWindow(), &dwPid2 );
	// A background resource switch must not move typing into the Outline.
	const bool remoteDocument = GetDocument()->IsRemoteDocument();
	const bool bForeground = dwPid1 == dwPid2 && !(remoteDocument && nAction == SHOW_RELOAD);

//	if( bCheckOnly ){
//		return TRUE;
//	}

	static CFuncInfoArr	cFuncInfoArr;
	std::wstring sTitleOverride;				//プラグインによるダイアログタイトル上書き

	//	2001.12.03 hor & 2002.3.13 YAZAKI
	// The workbench host owns visibility and lifetime.  Legacy outline commands keep
	// their parsing semantics, but must not destroy or float the hosted child dialog.
	if( GetEditWindow()->m_cDlgFuncList.IsWorkbenchMode() ){
		if( nAction == SHOW_TOGGLE ){
			const bool show = !GetEditWindow()->IsWorkbenchPanelVisible( workbench::WorkbenchEdge::Right );
			GetEditWindow()->SetWorkbenchPanelVisible( workbench::WorkbenchEdge::Right, show, show && bForeground );
			if( !show ){
				bIsProcessing = false;
				return TRUE;
			}
			nAction = SHOW_NORMAL;
		}else{
			GetEditWindow()->SetWorkbenchPanelVisible(
				workbench::WorkbenchEdge::Right, true, nAction == SHOW_NORMAL && bForeground );
		}
	}

	// Built-in C/C++ and Java parsing in the workbench uses the snapshot worker.
	// Keep all other outline types below on the legacy synchronous boundary: those
	// parsers may call document/layout/settings state or invoke an outline plugin.
	const bool asyncWorkbenchOutline = GetEditWindow()->m_cDlgFuncList.IsWorkbenchMode()
		&& (nOutlineType == OUTLINE_C || nOutlineType == OUTLINE_C_CPP
			|| nOutlineType == OUTLINE_CPP || nOutlineType == OUTLINE_JAVA);
	if( asyncWorkbenchOutline ) {
		// SHOW_TOGGLE is normally consumed by the host visibility block above. If
		// it reaches this point, the host has just made the panel visible; treat it
		// as an activation/reparse request rather than silently dropping the action.
		if( nAction == SHOW_TOGGLE ) nAction = SHOW_NORMAL;
		const bool forceRefresh = nAction == SHOW_RELOAD;
		if( GetEditWindow()->m_cDlgFuncList.GetHwnd() != nullptr
			&& !GetEditWindow()->m_cDlgFuncList.CheckListType(nOutlineType) ) {
			// The dialog template is selected when the child is created. Recreate it
			// for a type change; the workbench mode and host parent remain owned by
			// COutlineWorkbenchTool.
			::DestroyWindow( GetEditWindow()->m_cDlgFuncList.GetHwnd() );
		}

		CLayoutPoint poCaret = GetCaret().GetCaretLayoutPos();
		if( GetEditWindow()->m_cDlgFuncList.GetHwnd() == nullptr ) {
			auto hWnd = GetEditWindow()->m_cDlgFuncList.DoModeless(
				G_AppInstance(),
				m_pCommanderView->GetHwnd(),
				*m_pCommanderView,
				nullptr,
				poCaret.GetY2() + CLayoutInt(1),
				poCaret.GetX2() + CLayoutInt(1),
				nOutlineType,
				nOutlineType,
				m_pCommanderView->m_pTypeData->Layout().UsesLogicalLineNumbers() );
			DarkMode::setDarkWndSafe(hWnd);
			const bool createdChild = hWnd != nullptr;
			if( hWnd == nullptr || !GetEditWindow()->m_cDlgFuncList.RequestWorkbenchOutline(nOutlineType, forceRefresh) ) {
				if( createdChild ) ::DestroyWindow( hWnd );
				GetEditWindow()->SetWorkbenchPanelVisible(workbench::WorkbenchEdge::Right, false, false);
				bIsProcessing = false;
				return FALSE;
			}
		}else if( !GetEditWindow()->m_cDlgFuncList.RequestWorkbenchOutline(nOutlineType, forceRefresh) ){
			GetEditWindow()->SetWorkbenchPanelVisible(workbench::WorkbenchEdge::Right, false, false);
			bIsProcessing = false;
			return FALSE;
		}
		GetEditWindow()->SetWorkbenchPanelVisible(
			workbench::WorkbenchEdge::Right, true, nAction == SHOW_NORMAL && bForeground );
		if( bForeground ) ::SetFocus( GetEditWindow()->m_cDlgFuncList.GetHwnd() );
		bIsProcessing = false;
		return TRUE;
	}

	if( nullptr != GetEditWindow()->m_cDlgFuncList.GetHwnd() && nAction != SHOW_RELOAD ){
		switch(nAction ){
		case SHOW_NORMAL: // アクティブにする
			//	開いているものと種別が同じならActiveにするだけ．異なれば再解析
			GetEditWindow()->m_cDlgFuncList.SyncColor();
			if( GetEditWindow()->m_cDlgFuncList.CheckListType( nOutlineType )){
				if( bForeground ){
					::SetFocus( GetEditWindow()->m_cDlgFuncList.GetHwnd() );
				}
				bIsProcessing = false;
				return TRUE;
			}
			break;
		case SHOW_TOGGLE: // 閉じる
			//	開いているものと種別が同じなら閉じる．異なれば再解析
			if( GetEditWindow()->m_cDlgFuncList.CheckListType( nOutlineType )){
				if( GetEditWindow()->m_cDlgFuncList.IsDocking() )
					::DestroyWindow( GetEditWindow()->m_cDlgFuncList.GetHwnd() );
				else
					::SendMessageAny( GetEditWindow()->m_cDlgFuncList.GetHwnd(), WM_CLOSE, 0, 0 );
				bIsProcessing = false;
				return TRUE;
			}
			break;
		default:
			break;
		}
	}

	/* 解析結果データを空にする */
	cFuncInfoArr.Empty();
	int		nListType = nOutlineType;			//2011.06.25 syat

	switch( nOutlineType ){
	// 2015.11.14 「C」「C++」「C/C++」から選べるように
	case OUTLINE_C:			// C/C++ は MakeFuncList_C
	case OUTLINE_C_CPP:
	case OUTLINE_CPP:
		{
			GetDocument()->m_cDocOutline.MakeFuncList_C( &cFuncInfoArr,
				nOutlineType, CDocOutline::MemberDeclarations::Include);
			nListType = nOutlineType; // 変更された可能性あり
			break;
		}
	case OUTLINE_PLSQL:		GetDocument()->m_cDocOutline.MakeFuncList_PLSQL( &cFuncInfoArr );break;
	case OUTLINE_JAVA:		GetDocument()->m_cDocOutline.MakeFuncList_Java( &cFuncInfoArr );break;
	case OUTLINE_COBOL:		GetDocument()->m_cDocOutline.MakeTopicList_cobol( &cFuncInfoArr );break;
	case OUTLINE_ASM:		GetDocument()->m_cDocOutline.MakeTopicList_asm( &cFuncInfoArr );break;
	case OUTLINE_PERL:		GetDocument()->m_cDocOutline.MakeFuncList_Perl( &cFuncInfoArr );break;	//	Sep. 8, 2000 genta
	case OUTLINE_VB:		GetDocument()->m_cDocOutline.MakeFuncList_VisualBasic( &cFuncInfoArr );break;	//	June 23, 2001 N.Nakatani
	case OUTLINE_WZTXT:		GetDocument()->m_cDocOutline.MakeTopicList_wztxt(&cFuncInfoArr);break;		// 2003.05.20 zenryaku 階層付テキスト アウトライン解析
	case OUTLINE_HTML:		GetDocument()->m_cDocOutline.MakeTopicList_html(&cFuncInfoArr, false);break;		// 2003.05.20 zenryaku HTML アウトライン解析
	case OUTLINE_TEX:		GetDocument()->m_cDocOutline.MakeTopicList_tex(&cFuncInfoArr);break;		// 2003.07.20 naoh TeX アウトライン解析
	case OUTLINE_BOOKMARK:	GetDocument()->m_cDocOutline.MakeFuncList_BookMark( &cFuncInfoArr );break;	//	2001.12.03 hor
	case OUTLINE_FILE:
		GetDocument()->m_cDocOutline.MakeFuncList_RuleFile(&cFuncInfoArr,
			GetDocument()->m_cDocType.GetDocumentAttribute().Outline().RuleFile().c_str(), sTitleOverride);
		break;
//	case OUTLINE_UNKNOWN:	//Jul. 08, 2001 JEPRO 使わないように変更
	case OUTLINE_PYTHON:	GetDocument()->m_cDocOutline.MakeFuncList_python(&cFuncInfoArr);break;		// 2007.02.08 genta
	case OUTLINE_ERLANG:	GetDocument()->m_cDocOutline.MakeFuncList_Erlang(&cFuncInfoArr);break;		// 2009.08.10 genta
	case OUTLINE_XML:		GetDocument()->m_cDocOutline.MakeTopicList_html(&cFuncInfoArr, true);break;		// 2014.12.25 Moca
	case OUTLINE_FILETREE:	/* 特に何もしない*/ ;break;	// 2013.12.08 Moca
	case OUTLINE_TEXT:
		[[fallthrough]];
		//	ここには何も入れてはいけない 2007.02.28 genta 注意書き
	default:
		if( remoteDocument ){
			// ResolveOutlineType permits only the built-in text parser here.
			GetDocument()->m_cDocOutline.MakeTopicList_txt( &cFuncInfoArr );
			break;
		}
		//プラグインから検索する
		{
			CPlug::Array plugs;
			CJackManager::getInstance()->GetUsablePlug( PP_OUTLINE, nOutlineType, &plugs );

			if( plugs.size() > 0 ){
				assert_warning( 1 == plugs.size() );
				//インターフェースオブジェクト準備
				CWSHIfObj::List params;
				auto owner = CWSHIfObj::to_com_pointer(std::make_unique<COutlineIfObj>(cFuncInfoArr));
				auto* objOutline = static_cast<COutlineIfObj*>(owner.GetInterfacePtr());
				params.push_back( objOutline );
				//プラグイン呼び出し
				( *plugs.begin() )->Invoke( m_pCommanderView, params );

				objOutline->ApplyPresentation(nListType, sTitleOverride);

				break;
			}
		}

		//それ以外
		GetDocument()->m_cDocOutline.MakeTopicList_txt( &cFuncInfoArr );
		break;
	}

	/* 解析対象ファイル名 */
	cFuncInfoArr.SetSourcePath(GetDocument()->m_cDocFile.GetFilePath());

	/* アウトライン ダイアログの表示 */
	CLayoutPoint poCaret = GetCaret().GetCaretLayoutPos();
	if( nullptr == GetEditWindow()->m_cDlgFuncList.GetHwnd() ){
		const auto window = GetEditWindow()->m_cDlgFuncList.DoModeless(
			G_AppInstance(),
			m_pCommanderView->GetHwnd(),
			*m_pCommanderView,
			&cFuncInfoArr,
			poCaret.GetY2() + CLayoutInt(1),
			poCaret.GetX2() + CLayoutInt(1),
			nOutlineType,
			nListType,
			m_pCommanderView->m_pTypeData->Layout().UsesLogicalLineNumbers()	/* 行番号の表示 false=折り返し単位／true=改行単位 */
		);
		if (window) DarkMode::setDarkWndSafe(window);
	}else{
		/* アクティブにする */
		GetEditWindow()->m_cDlgFuncList.Redraw( nOutlineType, nListType, &cFuncInfoArr, poCaret.GetY2() + 1, poCaret.GetX2() + 1 );
		if( bForeground ){
			::SetFocus( GetEditWindow()->m_cDlgFuncList.GetHwnd() );
		}
	}

	// ダイアログタイトルを上書き
	if( ! sTitleOverride.empty() ){
		GetEditWindow()->m_cDlgFuncList.SetWindowText( sTitleOverride.c_str() );
	}
	if( GetEditWindow()->m_cDlgFuncList.IsWorkbenchMode() ){
		// DoModeless may have created the child after the host's previous layout pass.
		GetEditWindow()->SetWorkbenchPanelVisible(
			workbench::WorkbenchEdge::Right, true, nAction == SHOW_NORMAL && bForeground );
	}

	bIsProcessing = false;
	return TRUE;
}
