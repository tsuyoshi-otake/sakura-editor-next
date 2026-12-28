/*!	@file
	@brief タグジャンプリストダイアログボックス

	@author MIK
	@date 2003.4.13
*/
/*
	Copyright (C) 2003, MIK
	Copyright (C) 2005, MIK
	Copyright (C) 2010, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CDLGTAGJUMPLIST_D44C3C98_9BF7_4B99_923B_9005CD54872F_H_
#define SAKURA_CDLGTAGJUMPLIST_D44C3C98_9BF7_4B99_923B_9005CD54872F_H_
#pragma once
#include <memory>
#include "util/WindowTimer.h"
#include "cxx/WindowMessage.hpp"

#include "dlg/CDialog.h"
#include "recent/CRecentTagjumpKeyword.h"
#include "mem/CNativeW.h"

//タグファイル名	//	@@ 2005.03.31 MIK 定数化
#define TAG_FILENAME_T        L"tags"

// 2010.07.22 いくつかcppへ移動

class CSortedTagJumpList;

/*!	@brief ダイレクトタグジャンプ候補一覧ダイアログ

	ダイレクトタグジャンプで複数の候補がある場合及び
	キーワード指定タグジャンプのためのダイアログボックス制御
*/
class CDlgTagJumpList final : public CDialog
{
public:
	/*
	||  Constructors
	*/
	explicit CDlgTagJumpList(bool bDirectTagJump);
	~CDlgTagJumpList() override;

	/*
	||  Attributes & Operations
	*/
	int DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent);	/* モーダルダイアログの表示 */

	//	@@ 2005.03.31 MIK 階層パラメータを追加
//	bool AddParamA( const ACHAR*, const ACHAR*, int, const ACHAR*, const ACHAR*, int depth, int baseDirId );	//登録
	void SetFileName( const WCHAR *pszFileName );
	void SetKeyword( const wchar_t *pszKeyword );	//	@@ 2005.03.31 MIK
	int  FindDirectTagJump();

	bool GetSelectedFullPathAndLine( WCHAR* fullPath, int count, int* lineNum, int* depth );

protected:
	/*
	||  実装ヘルパ関数
	*/
	BOOL	OnInitDialog() override;
	BOOL	OnDestroy( void ) override;
	BOOL	OnBnClicked(int wID) override;
	BOOL	OnSize(bool maximized) override;
	BOOL	OnMinMaxInfo(MINMAXINFO& limits) override;
	BOOL	OnNotify(NMHDR* pNMHDR) override;
	//	@@ 2005.03.31 MIK キーワード入力エリアのイベント処理
	BOOL	OnCbnSelChange(ControlSource control) override;
	BOOL	OnCbnEditChange(ControlSource control) override;
	BOOL	OnTimer(UINT_PTR timerId) override;
	LPVOID	GetHelpIdTable( void ) override;

private:
	class STagFindState {
		friend class CDlgTagJumpList;
		int   m_nDepth{};
		int   m_nMatchAll{};
		int   m_nNextMode{};
		int   m_nLoop{};
		bool  m_bJumpPath{};	// 親以外のパスの移動先指定
		WCHAR m_szCurPath[1024]{};
	};

	struct STagSearchRule {
		const bool bTagJumpExactMatch;
		const bool bTagJumpPartialMatch;
		const bool bTagJumpICase;
		const int baseDirId;
		const int nTop;
	};

	void	StopTimer( void );
	void	StartTimer(int nDelay);

	void	SetData( void ) override;	/* ダイアログデータの設定 */
	int		GetData( void ) override;	/* ダイアログデータの取得 */
	void	UpdateData(bool bInit);	//	@@ 2005.03.31 MIK

	std::wstring GetNameByType(WCHAR type, const WCHAR* name);	//タイプを名前に変換する。
	int		SearchBestTag( void );	//もっとも確率の高そうなインデックスを返す。
	//	@@ 2005.03.31 MIK
	const WCHAR *GetFileName( void );
	const WCHAR *GetFilePath( void ){ return m_pszFileName != nullptr ? m_pszFileName : L""; }
	void Empty( void );
	void SetTextDir();
	void FindNext(bool bNewFind);
	void find_key( const wchar_t* keyword );
	int find_key_core(int  nTop, const wchar_t* keyword, bool bTagJumpPartialMatch, bool bTagJumpExactMatch, bool bTagJumpICase, bool bTagJumpICaseByTags, int  nDefaultNextMode);
	bool parseTagsLine(ACHAR s[][1024], ACHAR* szLineData, int* n2, int nTagFormat);
	bool ReadTagsParameter(FILE* fp, bool bTagJumpICaseByTags, STagFindState* state, CSortedTagJumpList& cList, int* nTagFormat, bool* bSorted, bool* bFoldcase, bool* bTagJumpICase, WCHAR (&szNextPath)[1024], int* baseDirId);
	void find_key_for_BinarySearch( FILE* fp, const ACHAR* paszKeyword, int nTagFormat, STagFindState* state, const STagSearchRule& rule );
	void find_key_for_LinearSearch( FILE* fp, const ACHAR* paszKeyword, int nTagFormat, STagFindState* state, const STagSearchRule& rule, bool bSorted, bool bFoldcase, int length );

	bool IsDirectTagJump();

	void ClearPrevFindInfo();
	bool GetFullPathAndLine( int index, WCHAR *fullPath, int count, int *lineNum, int *depth );

	//! depthから完全パス名(相対パス/絶対パス)を作成する
	static WCHAR* GetFullPathFromDepth(WCHAR* pszOutput, int count, WCHAR* basePath, const WCHAR* fileName, int depth);

public:
	static int CalcMaxUpDirectory(const WCHAR* p);
	static WCHAR* DirUp( WCHAR* dir );

private:
	bool	m_bDirectTagJump;

	int		m_nIndex = -1;		//!< 選択された要素番号
	WCHAR	*m_pszFileName = nullptr;	//!< 編集中のファイル名
	wchar_t	*m_pszKeyword = nullptr;	//!< キーワード(DoModalのlParam!=0を指定した場合に指定できる)
	int		m_nLoop = -1;		//!< さかのぼれる階層数
	std::unique_ptr<CSortedTagJumpList> m_pcList;	//!< タグジャンプ情報
	sakura::win32::WindowTimer m_searchTimer;
	BOOL	m_bTagJumpICase = FALSE;	//!< 大文字小文字を同一視
	BOOL	m_bTagJumpPartialMatch = FALSE;	//!< 文字列の途中にマッチ
	BOOL	m_bTagJumpExactMatch = FALSE; //!< 完全一致(画面無し)

	int 	m_nTop = 0;			//!< ページめくりの表示の先頭(0開始)
	bool	m_bNextItem = false;	//!< まだ次にヒットするものがある

	// 絞り込み検索用
	std::unique_ptr<STagFindState> m_psFindPrev; //!< 前回の最後に検索した状態
	std::unique_ptr<STagFindState> m_psFind0Match; //!< 前回の1つもHitしなかった最後のtags

	CNativeW	m_strOldKeyword{ L"" };	//!< 前回のキーワード
	BOOL	m_bOldTagJumpICase = FALSE;	//!< 前回の大文字小文字を同一視
	BOOL	m_bOldTagJumpPartialMatch = FALSE;	//!< 前回の文字列の途中にマッチ

	CRecentTagjumpKeyword	m_cRecentKeyword;

	POINT	m_ptDefaultSize;
	RECT	m_rcItems[11];

	DISALLOW_COPY_AND_ASSIGN(CDlgTagJumpList);
};
#endif /* SAKURA_CDLGTAGJUMPLIST_D44C3C98_9BF7_4B99_923B_9005CD54872F_H_ */
