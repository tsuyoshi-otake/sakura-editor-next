/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CAPPNODEMANAGER_CAE7A323_DEA3_47E4_91DE_C99A88C32683_H_
#define SAKURA_CAPPNODEMANAGER_CAE7A323_DEA3_47E4_91DE_C99A88C32683_H_
#pragma once

#include <span>
#include <string_view>
#include <type_traits>
#include <vector>
#include "basis/CMyString.h"
#include "cxx/WindowMessage.hpp"
#include "config/maxdata.h"
#include "env/CSakuraEnvironment.h"	//env::ShareDataClient
#include "util/design_template.h"

class CAppNodeGroupHandle;

//! 編集ウィンドウノード
struct EditNode {
private:
	// The field types and order are the shared-memory ABI. Only registration,
	// numbering and tab reordering change identity or group membership.
	friend class CAppNodeManager;
	friend class CAppNodeGroupHandle;
	int				m_nIndex{};
	int				m_nGroup{};					//!< グループID								//@@@ 2007.06.20 ryoji
	cxx::WindowMessage::Handle m_hWnd{};
	int				m_nId{};						//!< 無題Id
	WCHAR			m_szTabCaption[_MAX_PATH]{}; //!< タブウインドウ用：キャプション名		//@@@ 2003.05.31 MIK
	SFilePath		m_szFilePath;				//!< タブウインドウ用：ファイル名			//@@@ 2006.01.28 ryoji
	bool			m_bIsGrep{};					//!< Grepのウィンドウか						//@@@ 2006.01.28 ryoji
	UINT			m_showCmdRestore{};			//!< 元のサイズに戻すときのサイズ種別		//@@@ 2007.06.20 ryoji
	BOOL			m_bClosing{};					//!< 終了中か（「最後のファイルを閉じても(無題)を残す」用）	//@@@ 2007.06.20 ryoji

public:
	[[nodiscard]] cxx::WindowMessage::Handle GetHwnd() const noexcept { return m_hWnd; }
	[[nodiscard]] static cxx::WindowMessage::Handle GetSafeHwnd(const EditNode* node) noexcept { return node ? node->GetHwnd() : nullptr; }
	[[nodiscard]] int GetId() const noexcept { return m_nId; }
	[[nodiscard]] static int GetSafeId(const EditNode* node) noexcept { return node ? node->GetId() : 0; }
	[[nodiscard]] int GroupId() const noexcept { return m_nGroup; }
	//! GetOpenedWindowArr records the original MRU position here on its copy.
	[[nodiscard]] int Index() const noexcept { return m_nIndex; }
	[[nodiscard]] bool IsClosing() const noexcept { return m_bClosing != FALSE; }
	void MarkClosing() noexcept { m_bClosing = TRUE; }

	[[nodiscard]] UINT RestoreCommand() const noexcept { return m_showCmdRestore; }
	void RememberRestoreCommand() noexcept { m_showCmdRestore = ::IsZoomed(m_hWnd) ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL; }

	[[nodiscard]] const WCHAR* TabCaption() const noexcept { return m_szTabCaption; }
	[[nodiscard]] const WCHAR* FilePath() const noexcept { return m_szFilePath.c_str(); }
	[[nodiscard]] bool IsGrep() const noexcept { return m_bIsGrep; }
	//! File-name notifications depend on the stored (bounded) caption and path only.
	[[nodiscard]] bool UpdateTabDetails(std::wstring_view caption, std::wstring_view path, bool isGrep);

	CAppNodeGroupHandle GetGroup() const;
	static CAppNodeGroupHandle GetGroup_Safe(const EditNode* node);
	bool IsTopInGroup() const;
	static bool IsTopInGroup_Safe(const EditNode* node);
};


//! 共有メモリ内構造体
struct SShare_Nodes {
	[[nodiscard]] int Count() const noexcept { return m_nEditArrNum; }
	[[nodiscard]] LONG GroupSequence() const noexcept { return m_nGroupSequences; }

	//! The returned record is borrowed until the next edit-array mutation.
	//! A message can reorder or remove it, so take a value before dispatch.
	[[nodiscard]] const EditNode* At(int index) const noexcept
	{
		return index >= 0 && index < MAX_EDITWINDOWS && index < Count() ? &m_pEditArr[index] : nullptr;
	}

private:
	friend class CAppNodeManager;
	friend class CAppNodeGroupHandle;
	friend class CRecentEditNode;
	friend class CShareData;

	int					m_nEditArrNum{};	//short->intに修正	//@@@ 2003.05.31 MIK
	EditNode			m_pEditArr[MAX_EDITWINDOWS]{};	//最大値修正	@@@ 2003.05.31 MIK
	LONG				m_nSequences{};	/* ウィンドウ連番 */
	LONG				m_nNonameSequences{};	/* 無題連番 */
	LONG				m_nGroupSequences{};	// タブグループ連番	// 2007.06.20 ryoji
};

static_assert(std::is_standard_layout_v<EditNode> && std::is_trivially_copyable_v<EditNode>);
static_assert(std::is_standard_layout_v<SShare_Nodes> && std::is_trivially_copyable_v<SShare_Nodes>);

//! グループアクセサ
class CAppNodeGroupHandle{
public:
	explicit CAppNodeGroupHandle(int nGroupId) : m_nGroup(nGroupId) { }
	explicit CAppNodeGroupHandle(cxx::WindowMessage::Handle hwnd);

	EditNode* GetTopEditNode(){ return GetEditNodeAt(0); }	//
	//! The returned slot is borrowed until the next edit-array change. Do not
	//! retain it across window messages or callbacks.
	EditNode* GetEditNodeAt( int nIndex );					//!< 指定位置の編集ウィンドウ情報を取得する
	BOOL AddEditWndList(cxx::WindowMessage::Handle hWnd);							//!< 編集ウィンドウの登録	// 2007.06.26 ryoji nGroup引数追加
	void DeleteEditWndList(cxx::WindowMessage::Handle hWnd);							//!< 編集ウィンドウリストからの削除
	BOOL RequestCloseEditor(std::span<const EditNode> editors, BOOL exitAll, BOOL checkConfirm, cxx::WindowMessage::Handle requester);
															//!< いくつかのウィンドウへ終了要求を出す	// 2007.02.13 ryoji 「編集の全終了」を示す引数(bExit)を追加	// 2007.06.20 ryoji nGroup引数追加

	int GetEditorWindowsNum( bool bExcludeClosing = true );				/* 現在の編集ウィンドウの数を調べる */	// 2007.06.20 ryoji nGroup引数追加	// 2008.04.19 ryoji bExcludeClosing引数追加

	//全ウィンドウ一括操作
	BOOL PostMessageToAllEditors( UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, cxx::WindowMessage::Handle hWndLast );	/* 全編集ウィンドウへメッセージをポストする */	// 2007.06.20 ryoji nGroup引数追加
	BOOL SendMessageToAllEditors( UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, cxx::WindowMessage::Handle hWndLast );	/* 全編集ウィンドウへメッセージを送るする */	// 2007.06.20 ryoji nGroup引数追加

public:
	bool operator==(const CAppNodeGroupHandle& rhs) const{ return m_nGroup==rhs.m_nGroup; }
	bool IsValidGroup() const{ return m_nGroup>=0; }
	operator int() const{ return m_nGroup; }

private:
	int m_nGroup;
};

class CAppNodeManager final : public TSakuraSingleton<CAppNodeManager>, private env::ShareDataClient {
public:
	CAppNodeManager() = default;

	//! Keep original array order including closing windows if any editor is still open.
	//! The caller owns the handles snapshot and sends requests only after unlocking.
	[[nodiscard]] static std::vector<cxx::WindowMessage::Handle> OpenFileCandidates(const SShare_Nodes& nodes);

	//! Stable cleanup under the edit-array mutex, with per-window tab notifications
	//! after unlocking. Return the number removed or -1 if no repair could run.
	[[nodiscard]] static int RemoveInvalidEditWindows(SShare_Nodes& nodes);

	//グループ
	void ResetGroupId();									/* グループをIDリセットする */

	//ウィンドウハンドル → ノード　変換
	EditNode* GetEditNode( cxx::WindowMessage::Handle hWnd );							/* 編集ウィンドウ情報を取得する */
	int GetNoNameNumber(cxx::WindowMessage::Handle hWnd);
	//! Call with a stable array. Only untitled nodes other than the requester own numbers.
	[[nodiscard]] static bool IsUntitledNumberFree(const SShare_Nodes& nodes, int number, const EditNode* exclude);
	[[nodiscard]] static int LowestFreeUntitledNumber(const SShare_Nodes& nodes, const EditNode* exclude);

	//タブ
	bool ReorderTab( cxx::WindowMessage::Handle hSrcTab, cxx::WindowMessage::Handle hDstTab );				/* タブ移動に伴うウィンドウの並び替え 2007.07.07 genta */
	cxx::WindowMessage::Handle SeparateGroup( cxx::WindowMessage::Handle hwndSrc, cxx::WindowMessage::Handle hwndDst, bool bSrcIsTop, int notifygroups[] );/* タブ分離に伴うウィンドウ処理 2007.07.07 genta */

	//総合情報
	[[nodiscard]] std::vector<EditNode> GetOpenedWindowArr(bool bSort, bool bGSort = false);				/* 現在開いている編集ウィンドウの配列を返す */

private:
	[[nodiscard]] std::vector<EditNode> _GetOpenedWindowArrCore(const SShare_Nodes& nodes, bool bSort, bool bGSort = false);			/* 現在開いている編集ウィンドウの配列を返す（コア処理部） */

public:
	static bool IsSameGroup( cxx::WindowMessage::Handle hWnd1, cxx::WindowMessage::Handle hWnd2 );					/* 同一グループかどうかを調べる */
	int GetFreeGroupId( void );											/* 空いているグループ番号を取得する */
	cxx::WindowMessage::Handle GetNextTab(cxx::WindowMessage::Handle hWndCur);										// Close した時の次のWindowを取得する(タブまとめ表示の場合)	2013/4/10 Uchi
};

inline CAppNodeGroupHandle EditNode::GetGroup() const { return CAppNodeGroupHandle(GroupId()); }
inline CAppNodeGroupHandle EditNode::GetGroup_Safe(const EditNode* node)
{
	return CAppNodeGroupHandle(node ? node->GroupId() : 0);
}

inline bool EditNode::IsTopInGroup() const { return GetGroup().GetTopEditNode() == this; }
inline bool EditNode::IsTopInGroup_Safe(const EditNode* node)
{
	if (node)
		return node->IsTopInGroup();
	return false;
}

inline CAppNodeGroupHandle::CAppNodeGroupHandle(cxx::WindowMessage::Handle hwnd)
	: m_nGroup(EditNode::GetGroup_Safe(CAppNodeManager::getInstance()->GetEditNode(hwnd)))
{
}
#endif /* SAKURA_CAPPNODEMANAGER_CAE7A323_DEA3_47E4_91DE_C99A88C32683_H_ */
