/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "CDocEditor.h"
#include "cmd/COpeBlk.h"
#include "CEditDoc.h"
#include "doc/logic/CDocLine.h"
#include "doc/logic/CDocLineMgr.h"
#include "_main/CAppMode.h"
#include "basis/CEol.h"
#include "window/CEditWnd.h"
#include "debug/CRunningTimer.h"
#include "_os/CClipboard.h"
#include "parse/DetectIndentationStyle.h"
#include "charset/charcode.h"
#include <limits>
#include <utility>

CDocEditor::~CDocEditor() = default;

COpeBlk& CDocEditor::EnsureOperation()
{
	if (!m_operation) {
		m_operation = std::make_unique<COpeBlk>();
		m_redrawExclusions = 0;
	}
	return *m_operation;
}

int CDocEditor::FinishOperation()
{
	if (!m_operation || m_operation->Release() != 0) return 0;
	const int count = m_operation->GetNum();
	if (count == 0) {
		m_operation.reset();
	} else {
		m_cOpeBuf.AppendOpeBlk(std::move(m_operation));
	}
	return count;
}

COpeBlk* CDocEditor::StepHistory(HistoryStep step, bool& modified)
{
	return step == HistoryStep::Undo
		? m_cOpeBuf.DoUndo(&modified)
		: m_cOpeBuf.DoRedo(&modified);
}

void CDocEditor::RecordSavedRevision() noexcept
{
	m_cOpeBuf.SetNoModified();
	m_bIsDocModified = false;
}

void CDocEditor::InvalidateSavedRevision() noexcept
{
	m_cOpeBuf.InvalidateNoModified();
	m_bIsDocModified = true;
}

void CDocEditor::SwapRevertState(COpeBuf& history, EEolType& eol, bool& modified) noexcept
{
	m_cOpeBuf.SwapRevertHistory(history);
	const auto previous = m_cNewLineCode.GetType();
	SetNewLineCode(eol);
	eol = previous;
	std::swap(m_bIsDocModified, modified);
}

CDocEditor::CDocEditor(CEditDoc& document)
: m_document(document)
, m_cNewLineCode( EEolType::cr_and_lf )		//	New Line Type
, m_bInsMode( true )	// Oct. 2, 2005 genta
, m_bIsDocModified( false )	/* 変更フラグ */ // Jan. 22, 2002 genta 型変更
{
	//	Oct. 2, 2005 genta 挿入モード
	this->SetInsMode( legacy::shareddata::RequireSharedDataCapabilities().Settings().StartInInsertMode() );
}

/*! 変更フラグの設定

	@param flag [in] 設定する値．true: 変更有り / false: 変更無し
	@param redraw [in] true: タイトルの再描画を行う / false: 行わない
	
	@author genta
	@date 2002.01.22 新規作成
*/
void CDocEditor::SetModified( bool flag, bool redraw)
{
	if( redraw ){
		m_document.RequireEditorWindow().m_cDlgFuncList.NotifyDocModification();
	}

	if( m_bIsDocModified == flag )	//	変更がなければ何もしない
		return;

	m_bIsDocModified = flag;
	if( redraw )
		m_document.RequireEditorWindow().UpdateCaption();
}

void CDocEditor::OnBeforeLoad([[maybe_unused]] SLoadInfo* sLoadInfo)
{
	//ビューのテキスト選択解除
	m_document.RequireEditorWindow().Views_DisableSelectArea(true);
}

void CDocEditor::OnAfterLoad(const SLoadInfo& sLoadInfo)
{
	CEditDoc* pcDoc = GetListeningDoc();
	const STypeConfig& type = pcDoc->m_cDocType.GetDocumentAttribute();

	if (type.Indentation().DetectOnLoad()) {
		// インデントスタイル検出
		// 現時点の実装ではレイアウトには影響しないのでここで実行する
		const auto indentStyle = DetectIndentationStyle(pcDoc, 256);
		auto& inputType = pcDoc->m_cDocType.GetDocumentAttributeWrite();
		auto setTemporaryTabSpaceKetas = [&]() {
			// タブ幅を一時的に設定
			pcDoc->m_bTabSpaceCurTemp = true;
			auto& layoutMgr = pcDoc->m_cLayoutMgr;
			layoutMgr.SetTabSpaceKetas(CKetaXInt(indentStyle.tabSpace));
		};
		if (indentStyle.character == IndentationStyle::Character::Spaces) { // 半角空白でインデント
			if (indentStyle.tabSpace > 0) { // インデント幅が検出できた場合のみ設定
				// スペースの挿入設定を有効化
				inputType.SetInsertSpaces(true);
				setTemporaryTabSpaceKetas();
			}
		}else if (indentStyle.character == IndentationStyle::Character::Tabs) { // タブ文字でインデント
			// スペースの挿入設定を無効化
			inputType.SetInsertSpaces(false);
			if (indentStyle.tabSpace == -1) {
				// タブ幅は元のままで変更しない
			}
			else {
				setTemporaryTabSpaceKetas();
			}
		}else {
			// 検出出来なかったので何も設定しない
		}
	}

	//	May 12, 2000 genta
	//	編集用改行コードの設定
	{
		if ( pcDoc->m_cDocFile.GetCodeSet() == type.Encoding().DefaultCode() ){
			SetNewLineCode( type.Encoding().DefaultEol() );	// 2011.01.24 ryoji デフォルトEOL
		}
		else{
			SetNewLineCode( EEolType::cr_and_lf );
		}
		if( const CDocLine* pFirstline = pcDoc->m_cDocLineMgr.GetLine( CLogicInt(0) ); pFirstline != nullptr ){
			if( const auto cEol = pFirstline->GetEol(); cEol.IsValid() ){
				SetNewLineCode( cEol.GetType() );
			}
		}
	}

	//	Nov. 20, 2000 genta
	//	IME状態の設定
	this->SetImeMode( pcDoc->m_cDocType.GetDocumentAttribute().ImeState() );

	// カレントディレクトリの変更
	::SetCurrentDirectory( pcDoc->m_cDocFile.GetFilePathClass().GetDirPath().c_str() );

	CAppMode::getInstance()->SetViewMode(sLoadInfo.bViewMode);		// ビューモード	##ここも、アリかな
}

void CDocEditor::OnAfterSave([[maybe_unused]] const SSaveInfo& sSaveInfo)
{
	const CEditDoc* pcDoc = GetListeningDoc();

	RecordSavedRevision();

	// カレントディレクトリの変更
	::SetCurrentDirectory( pcDoc->m_cDocFile.GetFilePathClass().GetDirPath().c_str() );
}

//	From Here Nov. 20, 2000 genta
/*!	IME状態の設定
	
	@param mode [in] IMEのモード
	
	@date Nov 20, 2000 genta
*/
void CDocEditor::SetImeMode( int mode )
{
	DWORD	conv, sent;
	HIMC	hIme;
	const auto hwnd = m_document.RequireEditorWindow().GetActiveView().GetHwnd();

	hIme = ImmGetContext( hwnd ); //######大丈夫？ // 2013.06.04 EditWndからViewに変更

	//	最下位ビットはIME自身のOn/Off制御
	if( ( mode & 3 ) == 2 ){
		ImmSetOpenStatus( hIme, FALSE );
	}
	if( ( mode >> 2 ) > 0 ){
		ImmGetConversionStatus( hIme, &conv, &sent );

		switch( mode >> 2 ){
		case 1:	//	FullShape
			conv |= IME_CMODE_FULLSHAPE;
			conv &= ~IME_CMODE_NOCONVERSION;
			break;
		case 2:	//	FullShape & Hiragana
			conv |= IME_CMODE_FULLSHAPE | IME_CMODE_NATIVE;
			conv &= ~( IME_CMODE_KATAKANA | IME_CMODE_NOCONVERSION );
			break;
		case 3:	//	FullShape & Katakana
			conv |= IME_CMODE_FULLSHAPE | IME_CMODE_NATIVE | IME_CMODE_KATAKANA;
			conv &= ~IME_CMODE_NOCONVERSION;
			break;
		case 4: //	Non-Conversion
			conv |= IME_CMODE_NOCONVERSION;
			break;
		default:
			break;
		}
		ImmSetConversionStatus( hIme, conv, sent );
	}
	if( ( mode & 3 ) == 1 ){
		ImmSetOpenStatus( hIme, TRUE );
	}
	ImmReleaseContext( hwnd, hIme ); //######大丈夫？
}
//	To Here Nov. 20, 2000 genta

bool CDocEditor::IsEnablePaste()
{
	return CClipboard::HasValidData();
}

/*!
	末尾に行を追加

	@version 1.5

	@param pData    [in] 追加する文字列へのポインタ
	@param nDataLen [in] 文字列の長さ。文字単位。
	@param cEol     [in] 行末コード

*/
void CDocEditAgent::AddLineStrX( const wchar_t* pData, int nDataLen )
{
	//チェーン適用
	CDocLine* pDocLine = m_pcDocLineMgr->AddNewLine();

	//インスタンス設定
	pDocLine->SetDocLineString(pData, nDataLen, legacy::shareddata::RequireSharedDataCapabilities().SearchSettings().Snapshot().EnablesExtendedEol());
}

bool CDocEditAgent::AppendDecodedLines(std::wstring_view content, std::size_t maxLines)
{
	std::size_t count = 0;
	const bool extendedEol = legacy::shareddata::RequireSharedDataCapabilities().SearchSettings().Snapshot().EnablesExtendedEol();
	std::size_t lineStart = 0;
	std::size_t index = 0;
	while (index < content.size()) {
		std::size_t delimiterLength = 0;
		const wchar_t character = content[index];
		if (character == WCODE::CR) {
			delimiterLength = index + 1 < content.size() && content[index + 1] == WCODE::LF ? 2 : 1;
		} else if (character == WCODE::LF
			|| (extendedEol && (character == WCODE::NEL
				|| character == WCODE::LS_ || character == WCODE::PS_))) {
			delimiterLength = 1;
		}
		if (delimiterLength == 0) {
			++index;
			continue;
		}

		const std::size_t lineLength = index + delimiterLength - lineStart;
		if (lineLength > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return false;
		if (maxLines && ++count > maxLines) return false;
		AddLineStrX(content.data() + lineStart, static_cast<int>(lineLength));
		index += delimiterLength;
		lineStart = index;
	}
	if (lineStart < content.size()) {
		const std::size_t lineLength = content.size() - lineStart;
		if (lineLength > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return false;
		if (maxLines && ++count > maxLines) return false;
		AddLineStrX(content.data() + lineStart, static_cast<int>(lineLength));
	}
	return true;
}

void CDocEditAgent::AddLineStrXMove(CNativeW* pcData)
{
	// The decoded CNativeW is owned by the reader until this point.  Moving it
	// directly into CDocLine removes the otherwise unavoidable final line copy.
	CDocLine* pDocLine = m_pcDocLineMgr->AddNewLine();
	pDocLine->SetDocLineStringMove(pcData, legacy::shareddata::RequireSharedDataCapabilities().SearchSettings().Snapshot().EnablesExtendedEol());
}
