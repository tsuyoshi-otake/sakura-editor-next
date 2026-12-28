/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "env/CDicMgr.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include <limits.h>
#include "CEditView.h"
#include "window/CEditWnd.h"
#include "parse/CWordParse.h"
#include "util/string_ex2.h"
#include "CSelectLang.h"

const int STRNCMP_MAX = 100;	/* MAXキーワード長：_strnicmp文字列比較最大値(CEditView::KeySearchCore) */	// 2006.04.10 fon

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                           検索                              //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/*! キーワード辞書検索の前提条件チェックと、検索

	@date 2006.04.10 fon OnTimer, CreatePopUpMenu_Rから分離
*/
BOOL CEditView::KeyWordHelpSearchDict( LID_SKH nID, POINT* po, RECT* rc )
{
	CNativeW	cmemCurText;

	/* キーワードヘルプを使用するか？ */
	if( !m_pTypeData->Help().UsesKeywordHelp() )	/* キーワードヘルプ機能を使用する */	// 2006.04.10 fon
		goto end_of_search;
	/* フォーカスがあるか？ */
	if( !GetCaret().ExistCaretFocus() ) 
		goto end_of_search;
	/* ウィンドウ内にマウスカーソルがあるか？ */
	GetCursorPos( po );
	GetWindowRect( GetHwnd(), rc );
	if( !PtInRect( rc, *po ) )
		goto end_of_search;
	switch(nID){
	case LID_SKH_ONTIMER:
		/* 右コメントの１～３でない場合 */
		if(!( m_bInMenuLoop == FALSE	&&			/* １．メニュー モーダル ループに入っていない */
			0 != m_dwTipTimer			&&			/* ２．辞書Tipを表示していない */
			300 < ::GetTickCount() - m_dwTipTimer	/* ３．一定時間以上、マウスが固定されている */
		) )	goto end_of_search;
		break;
	case LID_SKH_POPUPMENU_R:
		if(!( m_bInMenuLoop == FALSE	//&&			/* １．メニュー モーダル ループに入っていない */
		//	0 != m_dwTipTimer			&&			/* ２．辞書Tipを表示していない */
		//	1000 < ::GetTickCount() - m_dwTipTimer	/* ３．一定時間以上、マウスが固定されている */
		) )	goto end_of_search;
		break;
	default:
		PleaseReportToAuthor( nullptr, L"CEditView::KeyWordHelpSearchDict\nnID=%d", (int)nID );
	}
	/* 選択範囲のデータを取得(複数行選択の場合は先頭の行のみ) */
	if( GetSelectedDataOne( cmemCurText, STRNCMP_MAX + 1 ) ){
	}
	/* キャレット位置の単語を取得する処理 */	// 2006.03.24 fon
	else if(legacy::shareddata::OpenSharedDataCapabilities(*Frame().GetShareData()).SearchSettings().Snapshot().UsesCaretKeyword()){
		if(!GetParser().GetCurrentWord(&cmemCurText))
			goto end_of_search;
	}
	else
		goto end_of_search;

	if( CNativeW::IsEqual( cmemCurText, m_cTipWnd.m_cKey ) &&	/* 既に検索済みか */
		(!m_cTipWnd.HasDictionaryHit()) )								/* 該当するキーがなかった */
		goto end_of_search;
	m_cTipWnd.m_cKey = cmemCurText;

	/* 検索実行 */
	if( !KeySearchCore(&m_cTipWnd.m_cKey) )
		goto end_of_search;
	m_dwTipTimer = 0;		/* 辞書Tipを表示している */
	m_poTipCurPos = *po;	/* 現在のマウスカーソル位置 */
	return TRUE;			/* ここまで来ていればヒット・ワード */

	/* キーワードヘルプ表示処理終了 */
	end_of_search:
	return FALSE;
}

/*! キーワード辞書検索処理メイン

	@date 2006.04.10 fon KeyWordHelpSearchDictから分離
*/
BOOL CEditView::KeySearchCore( const CNativeW* pcmemCurText )
{
	int			nCmpLen = STRNCMP_MAX; // 2006.04.10 fon

	m_cTipWnd.m_cInfo.SetString( L"" );	/* tooltipバッファ初期化 */
	/* 1行目にキーワード表示の場合 */
	if(m_pTypeData->Help().ShowsKeyword()){	/* キーワードも表示する */	// 2006.04.10 fon
		m_cTipWnd.m_cInfo.AppendString( L"[ " );
		m_cTipWnd.m_cInfo.AppendString( pcmemCurText->GetStringPtr() );
		m_cTipWnd.m_cInfo.AppendString( L" ]" );
	}
	/* 途中まで一致を使う場合 */
	if(m_pTypeData->Help().PrefixMatch())
		nCmpLen = (int)wcslen( pcmemCurText->GetStringPtr() );	// 2006.04.10 fon
	m_cTipWnd.ClearSearch();
	for(int i =0 ; i < m_pTypeData->Help().DictionaryCount(); i++){	//最大数：MAX_KEYHELP_FILE
		if( m_pTypeData->Help().Dictionaries()[i].Enabled() ){
			CNativeW matchedKey;
			CNativeW meaning;
			int nLine = 0;
			if (CDicMgr::Search(pcmemCurText->GetStringPtr(), nCmpLen, matchedKey, meaning,
				m_pTypeData->Help().Dictionaries()[i].Path(), nLine)) {
				/* 有効になっている辞書を全部なめて、ヒットの都度説明の継ぎ増し */
				if(m_pTypeData->Help().SearchAll()){	/* ヒットした次の辞書も検索 */	// 2006.04.10 fon
					/* バッファに前のデータが詰まっていたらseparator挿入 */
					if(m_cTipWnd.m_cInfo.GetStringLength() != 0)
						m_cTipWnd.m_cInfo.AppendString( LS(STR_ERR_DLGEDITVW5) );
					else
						m_cTipWnd.m_cInfo.AppendString( LS(STR_ERR_DLGEDITVW6) );	/* 先頭の場合 */
					/* 辞書のパス挿入 */
					{
						WCHAR szFile[MAX_PATH];
						// 2013.05.08 表示するのはファイル名(拡張子なし)のみにする
						_wsplitpath_s( m_pTypeData->Help().Dictionaries()[i].Path(), nullptr, 0, nullptr, 0, szFile, std::size(szFile), nullptr, 0 );
						m_cTipWnd.m_cInfo.AppendString( szFile );
					}
					m_cTipWnd.m_cInfo.AppendString( L"\n" );
					/* 前方一致でヒットした単語を挿入 */
					if(m_pTypeData->Help().PrefixMatch()){	/* 選択範囲で前方一致検索 */
						m_cTipWnd.m_cInfo.AppendString( matchedKey.GetStringPtr() );
						m_cTipWnd.m_cInfo.AppendString( L" >>\n" );
					}

					/* 調査した「意味」を挿入 */
					m_cTipWnd.m_cInfo.AppendString( UnEscapeInfoText( meaning ) );

					/* タグジャンプ用の情報を残す */
					if(!m_cTipWnd.HasDictionaryHit()){
						m_cTipWnd.RememberDictionaryHit(i, nLine);	/* 辞書を開くとき最初にヒットした辞書を開く */
					}
				}
				else{	/* 最初のヒット項目のみ返す場合 */
					/* キーワードが入っていたらseparator挿入 */
					if(m_cTipWnd.m_cInfo.GetStringLength() != 0)
						m_cTipWnd.m_cInfo.AppendString( L"\n--------------------\n" );
					
					/* 前方一致でヒットした単語を挿入 */
					if(m_pTypeData->Help().PrefixMatch()){	/* 選択範囲で前方一致検索 */
						m_cTipWnd.m_cInfo.AppendString( matchedKey.GetStringPtr() );
						m_cTipWnd.m_cInfo.AppendString( L" >>\n" );
					}
					
					/* 調査した「意味」を挿入 */
					m_cTipWnd.m_cInfo.AppendString( UnEscapeInfoText( meaning ) );

					/* タグジャンプ用の情報を残す */
					m_cTipWnd.RememberDictionaryHit(i, nLine);
					return TRUE;
				}
			}
		}
	}
	if( m_cTipWnd.HasDictionaryHit() ){
			return TRUE;
	}
	/* 該当するキーがなかった場合 */
	return FALSE;
}

/* 現在カーソル位置単語または選択範囲より検索等のキーを取得 */
void CEditView::GetCurrentTextForSearch( CNativeW& cmemCurText, bool bStripMaxPath /* = true */, bool bTrimSpaceTab /* = false */ )
{
	int				i;
	CNativeW		cmemTopic{ L"" };
	CLogicInt		nLineLen;
	CLogicInt		nIdx;
	CLayoutRange	sRange;

	cmemCurText.SetString(L"");
	if( GetSelectionInfo().IsTextSelected() ){	/* テキストが選択されているか */
		/* 選択範囲のデータを取得 */
		if( GetSelectedDataOne( cmemCurText, INT_MAX ) ){
			/* 検索文字列を現在位置の単語で初期化 */
			if( bStripMaxPath ){
				LimitStringLengthW(cmemCurText.GetStringPtr(), cmemCurText.GetStringLength(), _MAX_PATH - 1, cmemTopic);
			}else{
				cmemTopic = cmemCurText;
			}
		}
	}else{
		const CLayout*	pcLayout;
		const auto* pLine = m_pcEditDoc->m_cLayoutMgr.GetLineStr( GetCaret().GetCaretLayoutPos().GetY2(), &nLineLen, &pcLayout );
		if( nullptr != pLine ){
			/* 指定された桁に対応する行のデータ内の位置を調べる */
			nIdx = LineColumnToIndex( pcLayout, GetCaret().GetCaretLayoutPos().GetX2() );

			/* 現在位置の単語の範囲を調べる */
			bool bWhere = m_pcEditDoc->m_cLayoutMgr.WhereCurrentWord(
				GetCaret().GetCaretLayoutPos().GetY2(),
				nIdx,
				&sRange,
				nullptr,
				nullptr
			);
			if( bWhere ){
				/* 選択範囲の変更 */
				GetSelectionInfo().SetSelectionAnchorRange(sRange);
				GetSelectionInfo().ReplaceSelectionRange(sRange);

				/* 選択範囲のデータを取得 */
				if( GetSelectedDataOne( cmemCurText, INT_MAX ) ){
					/* 検索文字列を現在位置の単語で初期化 */
					if( bStripMaxPath ){
						LimitStringLengthW(cmemCurText.GetStringPtr(), cmemCurText.GetStringLength(), _MAX_PATH - 1, cmemTopic);
					}else{
						cmemTopic = cmemCurText;
					}
				}
				/* 現在の選択範囲を非選択状態に戻す */
				GetSelectionInfo().DisableSelectArea( false );
			}
		}
	}

	const wchar_t* pTopic2 = cmemTopic.GetStringPtr();
	if( bTrimSpaceTab ){
		// 前のスペース・タブを取り除く
		while( L'\0' != *pTopic2 && ( ' ' == *pTopic2 || '\t' == *pTopic2 ) ){
			pTopic2++;
		}
	}
	int nTopic2Len = (int)wcslen( pTopic2 );
	/* 検索文字列は改行まで */
	const bool bExtEol = legacy::shareddata::OpenSharedDataCapabilities(*Frame().GetShareData()).SearchSettings().Snapshot().EnablesExtendedEol();
	for( i = 0; i < nTopic2Len; ++i ){
		if( WCODE::IsLineDelimiter(pTopic2[i], bExtEol) ){
			break;
		}
	}
	
	if( bTrimSpaceTab ){
		// 後ろのスペース・タブを取り除く
		int m = i - 1;
		while( 0 <= m &&
		    ( L' ' == pTopic2[m] || L'\t' == pTopic2[m] ) ){
			m--;
		}
		if( 0 <= m ){
			i = m + 1;
		}
	}
	cmemCurText.SetString( pTopic2, i );
}

/*!	現在カーソル位置単語または選択範囲より検索等のキーを取得（ダイアログ用）
	@return 値を設定したか
	@date 2006.08.23 ryoji 新規作成
	@date 2014.07.01 Moca bGetHistory追加、戻り値をboolに変更
*/
bool CEditView::GetCurrentTextForSearchDlg( CNativeW& cmemCurText, bool bGetHistory )
{
	bool bStripMaxPath = false;
	cmemCurText.SetString(L"");

	if( GetSelectionInfo().IsTextSelected() ){	// テキストが選択されている
		GetCurrentTextForSearch( cmemCurText, bStripMaxPath );
	}
	else{	// テキストが選択されていない
		bool bGet = false;
		if( ViewSettings().m_sSearch.m_bCaretTextForSearch ){
			GetCurrentTextForSearch( cmemCurText, bStripMaxPath );	// カーソル位置単語を取得
			if( cmemCurText.GetStringLength() == 0 && bGetHistory ){
				bGet = true;
			}
		}else{
			bGet = true;
		}
		if( bGet ){
			const auto& history = Frame().GetShareData()->SearchHistory().m_aSearchKeys;
			if( 0 < history.size()
					&& m_nCurSearchKeySequence < ViewSettings().m_sSearch.m_nSearchKeySequence ){
				cmemCurText.SetString( history[0] );	// 履歴からとってくる
				return true; // ""でもtrue
			}else{
				cmemCurText.SetString( m_strCurSearchKey.c_str() );
				return 0 <= m_nCurSearchKeySequence; // ""でもtrue.未設定のときはfalse
			}
		}
	}
	return 0 < cmemCurText.GetStringLength();
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        描画用判定                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

bool CEditView::CompileCurrentSearchPattern()
{
	return CompileSearchPattern(m_strCurSearchKey);
}

bool CEditView::CompileSearchPattern(const std::wstring& key)
{
	// SetPattern retains the text. Both the editable search box and the
	// temporary MIGEMO expansion can change before the next paint.
	m_compiledSearchKey = key;
	if (m_sSearchPattern.SetPattern(GetHwnd(), m_compiledSearchKey.c_str(),
			m_compiledSearchKey.size(), m_sCurSearchOption, &m_CurRegexp)) {
		return true;
	}
	// Do not expose a partially bound pattern after a load or syntax error.
	m_sSearchPattern.Reset();
	return false;
}

/* 現在位置が検索文字列に該当するか */
//2002.02.08 hor
//正規表現で検索したときの速度改善のため、マッチ先頭位置を引数に追加
//Jun. 26, 2001 genta	正規表現ライブラリの差し替え
/*
	@retval 0
		(パターン検索時) 指定位置以降にマッチはない。
		(それ以外) 指定位置は検索文字列の始まりではない。
	@retval 1,2,3,...
		(パターン検索時) 指定位置以降にマッチが見つかった。
		(単語検索時) 指定位置が検索文字列に含まれる何番目の単語の始まりであるか。
		(それ以外) 指定位置が検索文字列の始まりだった。
*/
int CEditView::MatchSearchHighlight(
	const CStringRef& cStr,
	CLogicInt nPos,
	CLogicInt& start,
	CLogicInt& endPos
)
{
	start = nPos;	// 2002.02.08 hor

	if (!m_sSearchPattern.GetKey()) return 0;
	const auto& options = m_sSearchPattern.GetSearchOption();
	if( options.UsesRegex() ){
		/* 行頭ではない? */
		/* 行頭検索チェックは、CBregexpクラス内部で実施するので不要 2003.11.01 かろと */

		/* 位置を0でMatchInfo呼び出すと、行頭文字検索時に、全て true　となり、
		** 画面全体が検索文字列扱いになる不具合修正
		** 対策として、行頭を MacthInfoに教えないといけないので、文字列の長さ・位置情報を与える形に変更
		** 2003.05.04 かろと
		*/
		if (!m_CurRegexp.Match(cStr.GetPtr(), cStr.GetLength(), nPos)) return 0;
		start = m_CurRegexp.GetIndex();
		endPos = m_CurRegexp.GetLastIndex();
		return 1;
	}
	else if( options.WholeWords() ) { // 単語検索
		/* 指定位置の単語の範囲を調べる */
		const bool extendedEol = legacy::shareddata::OpenSharedDataCapabilities(*Frame().GetShareData())
			.SearchSettings().Snapshot().EnablesExtendedEol();
		CLogicInt posWordHead, posWordEnd;
		if( ! CWordParse::WhereCurrentWord_2( cStr.GetPtr(), CLogicInt(cStr.GetLength()), nPos, extendedEol, &posWordHead, &posWordEnd, nullptr, nullptr ) ) {
			return 0; // 指定位置に単語が見つからなかった。
 		}
		if( nPos != posWordHead ) {
			return 0; // 指定位置は単語の始まりではなかった。
		}
		const CLogicInt wordLength = posWordEnd - posWordHead;
		const wchar_t *const pWordHead = cStr.GetPtr() + posWordHead;

		// 比較関数
		auto fcmp = options.MatchCase() ? wcsncmp : _wcsnicmp;

		// 検索語を単語に分割しながら指定位置の単語と照合する。
		int wordIndex = 0;
		const wchar_t* const searchKeyEnd = m_compiledSearchKey.data() + m_compiledSearchKey.size();
		for( const wchar_t* p = m_compiledSearchKey.data(); p < searchKeyEnd; ) {
			CLogicInt begin, end; // 検索語に含まれる単語?の位置。WhereCurrentWord_2()の仕様では空白文字列も単語に含まれる。
			if( CWordParse::WhereCurrentWord_2( p, CLogicInt(searchKeyEnd - p), CLogicInt(0), extendedEol, &begin, &end, nullptr, nullptr )
				&& begin == 0 && begin < end
			) {
				if( ! WCODE::IsWordDelimiter( *p ) ) {
					++wordIndex;
					// p...(p + end) が検索語に含まれる wordIndex番目の単語。(wordIndexの最初は 1)
					if( wordLength == end && 0 == fcmp( p, pWordHead, wordLength ) ) {
						start = posWordHead;
						endPos = posWordEnd;
						return wordIndex;
					}
				}
				p += end;
			} else {
				p += CNativeW::GetSizeOfChar( p, searchKeyEnd - p, 0 );
			}
		}
		return 0; // 指定位置の単語と検索文字列に含まれる単語は一致しなかった。
	}
	else {
		const wchar_t* pHit = CSearchAgent::SearchString(cStr.GetPtr(), cStr.GetLength(), nPos, m_sSearchPattern);
		if( pHit ){
			start = static_cast<int>(pHit - cStr.GetPtr());
			endPos = start + m_sSearchPattern.GetLen();
			return 1;
		}
		return 0; // この行はヒットしなかった
	}
}
