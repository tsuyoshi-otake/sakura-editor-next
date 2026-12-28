/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "CMruListener.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "recent/CMRUFile.h"
#include "doc/CEditDoc.h"
#include "window/CEditWnd.h"
#include "view/CEditView.h"
#include "charset/CCodePage.h"
#include "charset/CCodeMediator.h"
#include "util/file.h"
#include "CSelectLang.h"

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        セーブ前後                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

void CMruListener::OnAfterSave([[maybe_unused]] const SSaveInfo& sSaveInfo)
{
	_HoldBookmarks_And_AddToMRU();
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        ロード前後                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//@@@ 2001.12.26 YAZAKI MRUリストは、CMRUに依頼する
void CMruListener::OnBeforeLoad(SLoadInfo* pLoadInfo)
{
	// 再ロード用に現在ファイルをMRU登録しておく
	// Mar. 30, 2003 genta ブックマーク保存のためMRUへ登録
	_HoldBookmarks_And_AddToMRU();	// ← 新規オープン（ファイル名未設定）では何もしない

	// 文字コード指定は明示的であるか
	const bool bSpecified = IsValidCodeOrCPType(pLoadInfo->eCharCode);
	auto& frame = GetListeningDoc()->RequireEditorWindow();

	// 前回のコード -> ePrevCode
	EditInfo	fi;
	ECodeType ePrevCode = CODE_NONE;
	int nPrevTypeId = -1;
	if(CMRUFile().GetEditInfo( pLoadInfo->cFilePath, &fi )){
		ePrevCode = fi.Encoding();
		nPrevTypeId = fi.TypeId();
	}

	// タイプ別設定
	if( !pLoadInfo->nType.IsValidType() ){
		if( 0 <= nPrevTypeId ){
			pLoadInfo->nType = CDocTypeManager().GetDocumentTypeOfId(nPrevTypeId);
		}
		if( !pLoadInfo->nType.IsValidType() ){
			pLoadInfo->nType = CDocTypeManager().GetDocumentTypeOfPath( pLoadInfo->cFilePath );
		}
	}

	// 指定のコード -> pLoadInfo->eCharCode
	if( CODE_AUTODETECT == pLoadInfo->eCharCode ){
		pLoadInfo->eCharCode = ePrevCode;
		// デフォルト文字コード認識のために一時的に読み込み対象ファイルのファイルタイプを適用する
		const STypeConfigMini* type = nullptr;
		if( CDocTypeManager().GetTypeConfigMini( pLoadInfo->nType, &type ) && fexist( pLoadInfo->cFilePath ) ){
			CCodeMediator cmediator( type->Encoding() );
			pLoadInfo->eCharCode = cmediator.CheckKanjiCodeOfFile( pLoadInfo->cFilePath );
		}
	}
	else if( CODE_NONE == pLoadInfo->eCharCode ){
		pLoadInfo->eCharCode = ePrevCode;
	}
	if( CODE_NONE == pLoadInfo->eCharCode ){
		const STypeConfigMini* type;
		if( CDocTypeManager().GetTypeConfigMini(pLoadInfo->nType, &type) ){
			pLoadInfo->eCharCode = type->Encoding().DefaultCode();	//無効値の回避	// 2011.01.24 ryoji CODE_DEFAULT -> DefaultCode()
		}else{
			const auto settings = legacy::shareddata::OpenSharedDataCapabilities(*frame.GetShareData()).Settings();
			pLoadInfo->eCharCode = settings.DefaultType().Encoding().DefaultCode();
		}
	}

	//食い違う場合
	if(IsValidCodeOrCPType(ePrevCode) && pLoadInfo->eCharCode!=ePrevCode){
		//オプション：前回と文字コードが異なるときに問い合わせを行う
		if( frame.GetActiveView().ViewSettings().m_sFile.m_bQueryIfCodeChange && !pLoadInfo->bRequestReload ){
			WCHAR szCpNameNew[260];
			WCHAR szCpNameOld[260];
			CCodePage::GetNameLong(szCpNameOld, ePrevCode);
			CCodePage::GetNameLong(szCpNameNew, pLoadInfo->eCharCode);
			ConfirmBeep();
			int nRet = MYMESSAGEBOX(
				frame.GetHwnd(),
				MB_YESNO | MB_ICONQUESTION | MB_TOPMOST,
				LS(STR_ERR_DLGEDITDOC5),
				LS(STR_ERR_DLGEDITDOC6),
				pLoadInfo->cFilePath.c_str(),
				szCpNameNew,
				szCpNameOld,
				szCpNameOld,
				szCpNameNew
			);
			if( IDYES == nRet ){
				// 前回の文字コードを採用する
				pLoadInfo->eCharCode = ePrevCode;
			}
		}
		else if( !bSpecified ){
			// 問い合わせなしの自動判別では前回のコードを採用。明示指定はそのまま。
			pLoadInfo->eCharCode = ePrevCode;
		}
	}
}

void CMruListener::OnAfterLoad([[maybe_unused]] const SLoadInfo& sLoadInfo)
{
	CEditDoc* pcDoc = GetListeningDoc();

	CMRUFile		cMRU;

	EditInfo	eiOld;
	const bool bIsExistInMRU = cMRU.GetEditInfo(pcDoc->m_cDocFile.GetFilePath(),&eiOld);
	auto& cView = pcDoc->RequireEditorWindow().GetActiveView();
	const auto& fileSettings = cView.ViewSettings().m_sFile;

	//キャレット位置の復元
	if( bIsExistInMRU && fileSettings.GetRestoreCurPosition() ){
		//キャレット位置取得
		CLayoutPoint ptCaretPos;
		pcDoc->m_cLayoutMgr.LogicToLayout(eiOld.Caret(), &ptCaretPos);

		if( ptCaretPos.GetY2() >= pcDoc->m_cLayoutMgr.GetLineCount() ){
			//ファイルの最後に移動
			cView.GetCommander().HandleCommand( F_GOFILEEND, false, 0, 0, 0, 0 );
		}
		else{
			cView.GetTextArea().SetViewTopLine( eiOld.ViewOrigin().y ); // 2001/10/20 novice
			cView.GetTextArea().SetViewLeftCol( eiOld.ViewOrigin().x ); // 2001/10/20 novice
			// From Here Mar. 28, 2003 MIK
			// 改行の真ん中にカーソルが来ないように。
			const CDocLine *pTmpDocLine = pcDoc->m_cDocLineMgr.GetLine( eiOld.Caret().GetY2() );	// 2008.08.22 ryoji 改行単位の行番号を渡すように修正
			if( pTmpDocLine ){
				if( pTmpDocLine->GetLengthWithoutEOL() < eiOld.Caret().x ) --ptCaretPos.x;
			}
			// To Here Mar. 28, 2003 MIK
			cView.GetCaret().MoveCursor( ptCaretPos, true );
			cView.GetCaret().RememberCurrentColumn();
		}
	}

	EditInfo eiNew;
	pcDoc->GetEditInfo(&eiNew);
	if( bIsExistInMRU && fileSettings.GetRestoreBookmarks() ){
		// 旧形式の SetBookMarks は区切りを NUL に書き換える。復元前に
		// 元の文字列を保存し、同じ履歴を読み直さずに再登録する。
		eiNew.SetBookmarks(eiOld.Bookmarks());
		wchar_t writable[MAX_MARKLINES_LEN + 2]{};
		::wcscpy_s(writable, eiOld.Bookmarks());
		CBookmarkManager(&pcDoc->m_cDocLineMgr).SetBookMarks(writable);
	}
	cMRU.Add( &eiNew );
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                       クローズ前後                          //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

ECallbackResult CMruListener::OnBeforeClose()
{
	//	Mar. 30, 2003 genta サブルーチンにまとめた
	_HoldBookmarks_And_AddToMRU();

	return CALLBACK_CONTINUE;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          ヘルパ                             //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/*!
	カレントファイルをMRUに登録する。
	ブックマークも一緒に登録する。

	@date 2003.03.30 genta 作成

*/
void CMruListener::_HoldBookmarks_And_AddToMRU()
{
	//EditInfo取得
	CEditDoc* pcDoc = GetListeningDoc();
	EditInfo	fi;
	pcDoc->GetEditInfo( &fi );

	//ブックマーク情報の保存
	fi.SetBookmarks(CBookmarkManager(&pcDoc->m_cDocLineMgr).GetBookMarks());

	//MRUリストに登録
	CMRUFile	cMRU;
	cMRU.Add( &fi );
}
