/*!	@file
	@brief アプリケーションノードマネージャ

	@author kobake
*/
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2009, syat
	Copyright (C) 2011, syat
	Copyright (C) 2012, syat, Uchi
	Copyright (C) 2013, Moca, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <algorithm>
#include <array>
#include <new>
#include <tuple>
#include <unordered_map>
#include "env/CAppNodeManager.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include "env/CShareData.h"
#include "env/DLLSHAREDATA.h"
#include "env/SharedDataWin32Adapter.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "env/CSakuraEnvironment.h"
#include "recent/CRecentEditNode.h"
#include "util/window.h"
#include "_main/CMutex.h"
#include "config/system_constants.h"
#include "config/app_constants.h"


/*! @brief CShareData::m_pEditArr保護用Mutex

	複数のエディタが非同期に一斉動作しているときでも、CShareData::m_pEditArrを
	安全に操作できるよう操作中はMutexをLock()する。

	@par（非同期一斉動作の例）
		多数のウィンドウを表示していてグループ化を有効にしたタスクバーで「グループを閉じる」操作をしたとき

	@par（保護する箇所の例）
		CShareData::AddEditWndList(): エントリの追加／並び替え
		CShareData::DeleteEditWndList(): エントリの削除
		CShareData::GetOpenedWindowArr(): 配列のコピー作成

	下手にどこにでも入れるとデッドロックする危険があるので入れるときは慎重に。
	（Lock()期間中にSendMessage()などで他ウィンドウの操作をすると危険性大）
	CShareData::m_pEditArrを直接参照したり変更するような箇所には潜在的な危険があるが、
	対話型で順次操作している範囲であればまず問題は起きない。

	@date 2007.07.05 ryoji 新規導入
	@date 2007.07.07 genta CShareDataのメンバへ移動
*/
static CMutex g_cEditArrMutex( FALSE, GSTR_MUTEX_SAKURA_EDITARR );

bool EditNode::UpdateTabDetails(std::wstring_view caption, std::wstring_view path, bool isGrep)
{
	// Compare the truncated values, so a long caption does not repeatedly
	// trigger a tab refresh when only the discarded suffix differs.
	const SFilePath boundedCaption{ caption };
	const SFilePath boundedPath{ path };
	const bool captionChanged = wcscmp(boundedCaption.c_str(), m_szTabCaption) != 0;
	const bool pathChanged = wcscmp(boundedPath.c_str(), m_szFilePath.c_str()) != 0;
	if (captionChanged) wcscpy_s(m_szTabCaption, boundedCaption.c_str());
	if (pathChanged) m_szFilePath = boundedPath;
	m_bIsGrep = isGrep;
	return captionChanged || pathChanged;
}


// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                         グループ                            //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/** 指定位置の編集ウィンドウ情報を取得する

	@date 2007.06.20 ryoji
*/
EditNode* CAppNodeGroupHandle::GetEditNodeAt( int nIndex )
{
	LockGuard<CMutex> guard(g_cEditArrMutex);
	CRecentEditNode list;
	const int count = list.GetItemCount();
	for (int i = 0; i < count; ++i) {
		auto* const node = list.GetItem(i);
		if (!node || (m_nGroup != 0 && node->m_nGroup != m_nGroup)) continue;
		if (!IsSakuraMainWindow(node->m_hWnd)) continue;
		if (nIndex == 0) return node;
		if (nIndex < 0) return nullptr;
		--nIndex;
	}
	return nullptr;
}

/** 編集ウィンドウリストへの登録

	@param hWnd   [in] 登録する編集ウィンドウのハンドル

	@date 2003.06.28 MIK CRecent利用で書き換え
	@date 2007.06.20 ryoji 新規ウィンドウにはグループIDを付与する
*/
BOOL CAppNodeGroupHandle::AddEditWndList( cxx::WindowMessage::Handle hWnd )
{
	int		nSubCommand = TWNT_ADD;
	EditNode	sMyEditNode{};

	sMyEditNode.m_hWnd = hWnd;

	{	// 2007.07.07 genta Lock領域
		LockGuard<CMutex> guard( g_cEditArrMutex );

		CRecentEditNode	cRecentEditNode;
		auto& nodes = cRecentEditNode.GetShareData()->WindowNodes();

		//登録済みか？
		const int nIndex = cRecentEditNode.FindItemByHwnd( hWnd );
		if( -1 != nIndex )
		{
			//もうこれ以上登録できないか？
			if( cRecentEditNode.GetItemCount() >= cRecentEditNode.GetArrayCount() )
			{
				return FALSE;
			}
			nSubCommand = TWNT_ORDER;

			//以前の情報をコピーする。
			const auto* p = cRecentEditNode.GetItem( nIndex );
			if( p )
			{
				sMyEditNode = *p;
			}
		}

		/* ウィンドウ連番 */
		constexpr auto MY_GWLP_SEQUENCE = sizeof(LONG_PTR) * 0; // 1個目の拡張領域。
		if( 0 == ::GetWindowLongPtr( hWnd, MY_GWLP_SEQUENCE ) )
		{
			nodes.m_nSequences++;
			::SetWindowLongPtr( hWnd, MY_GWLP_SEQUENCE, static_cast<LONG_PTR>(nodes.m_nSequences) );

			//連番を更新する。
			sMyEditNode.m_nIndex = nodes.m_nSequences;
			sMyEditNode.m_nId = -1;

			/* タブグループ連番 */
			if( m_nGroup > 0 )
			{
				sMyEditNode.m_nGroup = m_nGroup;	// 指定のグループ
				if (nodes.m_nGroupSequences < m_nGroup ) {
					// 指定グループが現在のGroup Sequencesを超えていた場合の補正
					nodes.m_nGroupSequences = m_nGroup;
				}
			}
			else
			{
				const auto* p = cRecentEditNode.GetItem( 0 );
				if( nullptr == p )
					sMyEditNode.m_nGroup = ++nodes.m_nGroupSequences;	// 新規グループ
				else
					sMyEditNode.m_nGroup = p->m_nGroup;	// 最近アクティブのグループ
			}

			sMyEditNode.RememberRestoreCommand();
			sMyEditNode.m_bClosing = FALSE;
		}

		//追加または先頭に移動する。
		cRecentEditNode.AppendItem( &sMyEditNode );
	}	// 2007.07.07 genta Lock領域終わり

	//ウインドウ登録メッセージをブロードキャストする。
	CAppNodeGroupHandle(sMyEditNode.m_nGroup).PostMessageToAllEditors(
		MYWM_TAB_WINDOW_NOTIFY, cxx::WindowMessage::ToWord(nSubCommand), cxx::WindowMessage::ToLong(hWnd), hWnd);

	return TRUE;
}

/** 編集ウィンドウリストからの削除

	@date 2003.06.28 MIK CRecent利用で書き換え
	@date 2007.07.05 ryoji mutexで保護
*/
void CAppNodeGroupHandle::DeleteEditWndList( cxx::WindowMessage::Handle hWnd )
{
	//ウインドウをリストから削除する。
	{	// 2007.07.07 genta Lock領域
		LockGuard<CMutex> guard( g_cEditArrMutex );

		CRecentEditNode	cRecentEditNode;
		cRecentEditNode.DeleteItemByHwnd( hWnd );
		cRecentEditNode.Terminate();
	}

	//ウインドウ削除メッセージをブロードキャストする。
	PostMessageToAllEditors(MYWM_TAB_WINDOW_NOTIFY,
		cxx::WindowMessage::ToWord(TWNT_DEL), cxx::WindowMessage::ToLong(hWnd), hWnd);
}

std::vector<cxx::WindowMessage::Handle> CAppNodeManager::OpenFileCandidates(const SShare_Nodes& nodes)
{
	if (!g_cEditArrMutex.Lock()) return {};
	cxx::ResourceHolder<&::ReleaseMutex> lock{ g_cEditArrMutex };
	const int count = nodes.m_nEditArrNum;
	if (count <= 0 || count > MAX_EDITWINDOWS) return {};

	std::vector<cxx::WindowMessage::Handle> result;
	result.reserve(count);
	bool hasOpenEditor = false;
	for (int i = 0; i < count; ++i) {
		const auto& node = nodes.m_pEditArr[i];
		if (!IsSakuraMainWindow(node.m_hWnd)) continue;
		result.push_back(node.m_hWnd);
		if (!node.m_bClosing) hasOpenEditor = true;
	}
	if (!hasOpenEditor) result.clear();
	return result;
}

// The tray repairs the entire shared MRU list in one transaction. Retain only
// value snapshots across unlock: a recipient may remove or reorder other nodes.
int CAppNodeManager::RemoveInvalidEditWindows(SShare_Nodes& nodes)
{
	using Message = cxx::WindowMessage;
	std::vector<std::pair<int, Message::Handle>> stale;
	std::unordered_map<int, size_t> groupRanks;
	std::vector<std::vector<Message::Handle>> recipients;
	try {
		if (!g_cEditArrMutex.Lock()) return -1;
		cxx::ResourceHolder<&::ReleaseMutex> lock{ g_cEditArrMutex };
		const int count = nodes.m_nEditArrNum;
		if (count < 0 || count > MAX_EDITWINDOWS) return -1;

		std::array<int, MAX_EDITWINDOWS> retained{};
		int kept = 0;
		for (int i = 0; i < count; ++i) {
			const auto& node = nodes.m_pEditArr[i];
			if (IsSakuraMainWindow(node.m_hWnd)) retained[kept++] = i;
			else stale.emplace_back(node.m_nGroup, node.m_hWnd);
		}
		if (stale.empty()) return 0;

		// Match GetOpenedWindowArr(false) without sorting or copying EditNode:
		// group order is first appearance, and recipients keep MRU order.
		for (int i = 0; i < kept; ++i) {
			const auto& node = nodes.m_pEditArr[retained[i]];
			const auto [rank, inserted] = groupRanks.try_emplace(node.m_nGroup, recipients.size());
			if (inserted) recipients.emplace_back();
			recipients[rank->second].push_back(node.m_hWnd);
		}

		// Complete the allocation phase before writing shared data. Clear the
		// vacated slots just as CRecentEditNode::DeleteItemByHwnd does.
		for (int i = 0; i < kept; ++i) {
			if (retained[i] != i) nodes.m_pEditArr[i] = nodes.m_pEditArr[retained[i]];
		}
		for (int i = kept; i < count; ++i) {
			memset_raw(&nodes.m_pEditArr[i], 0, sizeof(EditNode));
		}
		nodes.m_nEditArrNum = kept;
	} catch (const std::bad_alloc&) {
		return -1;
	}

	// Each stale node still produces one TWNT_DEL per matching recipient.
	for (const auto& [group, window] : stale) {
		const auto notify = [window](const auto& targets) {
			for (const auto target : targets) {
				if (IsSakuraMainWindow(target)) {
					::PostMessageW(target, MYWM_TAB_WINDOW_NOTIFY, TWNT_DEL, Message::ToLong(window));
				}
			}
		};
		if (group == 0) {
			for (const auto& targets : recipients) notify(targets);
		} else if (const auto rank = groupRanks.find(group); rank != groupRanks.end()) {
			notify(recipients[rank->second]);
		}
	}
	return static_cast<int>(stale.size());
}

/** いくつかのウィンドウへ終了要求を出す

	@param pWndArr [in] EditNodeの配列。m_hWndがNULLの要素は処理しない
	@param bExit [in] TRUE: 編集の全終了 / FALSE: すべて閉じる
	@param bCheckConfirm [in] FALSE:複数ウィンドウを閉じるときの警告を出さない / TRUE:警告を出す（設定による）
	@param hWndFrom [in] 終了要求元のウィンドウ（警告メッセージの親となる）

	@date 2007.02.13 ryoji 「編集の全終了」を示す引数(bExit)を追加
	@date 2007.06.22 ryoji nGroup引数を追加
	@date 2008.11.22 syat 全て→いくつかに変更。複数ウィンドウを閉じる時の警告メッセージを追加
*/
BOOL CAppNodeGroupHandle::RequestCloseEditor(
	std::span<const EditNode> pWndArr, BOOL bExit, BOOL bCheckConfirm, cxx::WindowMessage::Handle hWndFrom)
{
	const auto nArrCnt = pWndArr.size();
	/* クローズ対象ウィンドウを調べる */
	int iGroup = -1;
	cxx::WindowMessage::Handle hWndLast = nullptr;
	int nCloseCount = 0;
	for( size_t i = 0; i < nArrCnt; i++ ){
		if( m_nGroup == 0 || m_nGroup == pWndArr[i].m_nGroup ){
			if( IsSakuraMainWindow(pWndArr[i].m_hWnd) ){
				nCloseCount++;
				if( iGroup == -1 ){
					iGroup = pWndArr[i].m_nGroup;	// 最初に閉じるグループ
					hWndLast = pWndArr[i].m_hWnd;
				}
				else if( iGroup == pWndArr[i].m_nGroup ){
					hWndLast = pWndArr[i].m_hWnd;	// 最初に閉じるグループの最後のウィンドウ
				}
			}
		}
	}

	const auto settings = legacy::shareddata::RequireSharedDataCapabilities().Settings();
	if( bCheckConfirm && settings.ConfirmCloseAll() ){	//[すべて閉じる]で他に編集用のウィンドウがあれば確認する
		if( 1 < nCloseCount ){
			if( IDYES != ::MYMESSAGEBOX(
				hWndFrom,
				MB_YESNO | MB_APPLMODAL | MB_ICONQUESTION,
				GSTR_APPNAME,
				LS(STR_ERR_CSHAREDATA19)
			) ){
				return FALSE;
			}
		}
	}

	// アクティブ化制御ウィンドウを決める
	// ・メッセージを表示していない間はこの制御ウィンドウをアクティブに保つようにする
	// ・閉じられるエディタが保存確認のメッセージを表示する場合は、この制御ウィンドウにアクティブ化要求（MYWM_ALLOWACTIVATE）を出してアクティブにしてもらう
	// ・タブグループ表示かどうかなどの条件に応じて、ちらつきを最小限にするのに都合の良いウィンドウをここで選択しておく
	cxx::WindowMessage::Handle hWndActive;
	const bool bTabGroup = settings.GroupsTabsInOneWindow();
	if( bTabGroup ){
		hWndActive = hWndLast;	// 最後に閉じるウィンドウが担当
		ActivateFrameWindow(hWndActive);	// エディタウィンドウ
	}else{
		hWndActive = nullptr;
		legacy::shareddata::win32::ActivateRequiredTrayWindow();	// タスクトレイが担当
	}

	// エディタへの終了要求
	for( size_t i = 0; i < nArrCnt; i++ ){
		if( m_nGroup == 0 || m_nGroup == pWndArr[i].m_nGroup ){
			if( IsSakuraMainWindow(pWndArr[i].m_hWnd) ){
				// タブグループ表示で次に閉じるのがアクティブ化制御ウィンドウの場合、
				// アクティブ化制御ウィンドウを次のグループの最後のウィンドウに切替える
				if( bTabGroup && pWndArr[i].m_hWnd == hWndActive ){
					iGroup = -1;
					hWndActive = ( IsSakuraMainWindow(hWndFrom) )? hWndFrom: nullptr;	// 一番最後用
					for( size_t j = i + 1; j < nArrCnt; j++ ){
						if( m_nGroup == 0 || m_nGroup == pWndArr[j].m_nGroup ){
							if( IsSakuraMainWindow(pWndArr[j].m_hWnd) ){
								if( iGroup == -1 ){
									iGroup = pWndArr[j].m_nGroup;	// 次に閉じるグループ
									hWndActive = pWndArr[j].m_hWnd;
								}
								else if( iGroup == pWndArr[j].m_nGroup ){
									hWndActive = pWndArr[j].m_hWnd;	// 次に閉じるグループの最後のウィンドウ
								}
								else{
									break;
								}
							}
						}
					}
				}
				DWORD dwPid{};
				::GetWindowThreadProcessId(pWndArr[i].m_hWnd, &dwPid);
				cxx::WindowMessage::Send<void>(hWndActive, MYWM_ALLOWACTIVATE, dwPid);	// アクティブ化の許可を依頼する
				if( !cxx::WindowMessage::Send<bool>(pWndArr[i].GetHwnd(), MYWM_CLOSE, bExit ? PM_CLOSE_EXIT : 0, hWndActive) ){	// 2007.02.13 ryoji bExitを引き継ぐ
					return FALSE;
				}
			}
		}
	}

	return TRUE;
}

/** 現在の編集ウィンドウの数を調べる

	@param bExcludeClosing [in] 終了中の編集ウィンドウはカウントしない

	@date 2007.06.22 ryoji nGroup引数を追加
	@date 2008.04.19 ryoji bExcludeClosing引数を追加
*/
int CAppNodeGroupHandle::GetEditorWindowsNum( bool bExcludeClosing/* = true */ )
{
	// Count members from one stable array instead of looking up each window
	// again in the same array. No cross-window messages are sent under lock.
	LockGuard<CMutex> guard(g_cEditArrMutex);
	CRecentEditNode list;
	const int count = list.GetItemCount();
	int matching = 0;
	for (int i = 0; i < count; ++i) {
		const auto* const node = list.GetItem(i);
		if (!node || (m_nGroup != 0 && node->m_nGroup != m_nGroup)) continue;
		if (bExcludeClosing && node->m_bClosing) continue;
		if (IsSakuraMainWindow(node->m_hWnd)) ++matching;
	}
	return matching;
}

namespace {

// The owning snapshot outlives reentrant synchronous sends. The requested
// last window may be missing, and a null target must never skip delivery.
template<class Dispatch>
void VisitEditorWindows(int group, cxx::WindowMessage::Handle last, Dispatch dispatch)
{
	const auto editors = CAppNodeManager::getInstance()->GetOpenedWindowArr(false);
	const auto visit = [&](const EditNode& node) {
		if ((group == 0 || node.GroupId() == group) && IsSakuraMainWindow(node.GetHwnd())) {
			dispatch(node.GetHwnd());
		}
	};
	for (const auto& node : editors) {
		if (node.GetHwnd() != last) visit(node);
	}
	if (last) {
		for (const auto& node : editors) {
			if (node.GetHwnd() == last) visit(node);
		}
	}
}

} // namespace

BOOL CAppNodeGroupHandle::PostMessageToAllEditors(UINT message, cxx::WindowMessage::Word word,
	cxx::WindowMessage::Long param, cxx::WindowMessage::Handle last)
{
	VisitEditorWindows(m_nGroup, last, [=](auto window) {
		::PostMessageW(window, message, word, param);
	});
	return TRUE;
}

BOOL CAppNodeGroupHandle::SendMessageToAllEditors(UINT message, cxx::WindowMessage::Word word,
	cxx::WindowMessage::Long param, cxx::WindowMessage::Handle last)
{
	VisitEditorWindows(m_nGroup, last, [=](auto window) {
		cxx::WindowMessage::Send<void>(window, message, word, param);
	});
	return TRUE;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        マネージャ                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/** グループをIDリセットする

	@date 2007.06.20 ryoji
*/
void CAppNodeManager::ResetGroupId()
{
	auto* const pShare = m_pShareData;

	int nGroup = ++pShare->WindowNodes().m_nGroupSequences;
	for( int i = 0; i < pShare->WindowNodes().m_nEditArrNum && i < MAX_EDITWINDOWS; i++ )
	{
		if( IsSakuraMainWindow( pShare->WindowNodes().m_pEditArr[i].m_hWnd ) )
		{
			pShare->WindowNodes().m_pEditArr[i].m_nGroup = nGroup;
		}
	}
}

/** 編集ウィンドウ情報を取得する

	@date 2007.06.20 ryoji

	@warning この関数はm_pEditArr内の要素へのポインタを返す．
	m_pEditArrが変更された後ではアクセスしないよう注意が必要．

	@note NULLを返す場合があるので戻り値のチェックが必要です
*/
_Check_return_
_Ret_maybenull_
EditNode* CAppNodeManager::GetEditNode( cxx::WindowMessage::Handle hWnd )
{
	auto* const pShare = m_pShareData;

	for( int i = 0; i < pShare->WindowNodes().m_nEditArrNum && i < MAX_EDITWINDOWS; i++ )
	{
		if( hWnd == pShare->WindowNodes().m_pEditArr[i].m_hWnd )
		{
			if( IsSakuraMainWindow( pShare->WindowNodes().m_pEditArr[i].m_hWnd ) )
				return &pShare->WindowNodes().m_pEditArr[i];
		}
	}

	return nullptr;
}

//! 無題番号取得
int CAppNodeManager::GetNoNameNumber( cxx::WindowMessage::Handle hWnd )
{
	// The borrowed slot and the number reservation must refer to the same
	// array generation. No editor messages are sent under the edit-array lock.
	LockGuard<CMutex> guard(g_cEditArrMutex);
	const auto& nodes = m_pShareData->WindowNodes();
	EditNode* editNode = GetEditNode( hWnd );
	if( nullptr == editNode ){
		return -1;
	}
	//	VS Code takes the lowest number no open untitled editor is using:
	//		let counter = 1;
	//		do { resource = URI.from({scheme: untitled, path: `Untitled-${counter}`}); counter++; }
	//		while (this.get(resource));
	//	so closing Untitled-1 frees the name for the next new file. A monotonic
	//	sequence would hand out Untitled-2 there instead. An editor that already
	//	holds a free number keeps it: upstream never renames an open editor.
	if( 0 < editNode->m_nId && IsUntitledNumberFree(nodes, editNode->m_nId, editNode) ){
		return editNode->m_nId;
	}
	editNode->m_nId = LowestFreeUntitledNumber(nodes, editNode);
	return editNode->m_nId;
}

/*!	その番号を名乗っている「無題」ウィンドウが他にないか

	保存済みのウィンドウは数えない。VS Code は untitled エディタを保存した時点で
	その名前を解放するので、パスを持つノードが握ったままの番号は再利用してよい。
*/
bool CAppNodeManager::IsUntitledNumberFree(const SShare_Nodes& nodes, int number, const EditNode* exclude)
{
	const int count = std::clamp(nodes.m_nEditArrNum, 0, int(MAX_EDITWINDOWS));
	for (int i = 0; i < count; ++i) {
		const auto& node = nodes.m_pEditArr[i];
		if (&node != exclude && node.m_szFilePath[0] == 0 && node.m_nId == number) return false;
	}
	return true;
}

int CAppNodeManager::LowestFreeUntitledNumber(const SShare_Nodes& nodes, const EditNode* exclude)
{
	// At most count numbers can be occupied. Larger ids do not affect the
	// first gap, so no repeated scans or allocation are needed.
	std::array<bool, MAX_EDITWINDOWS + 1> occupied{};
	const int count = std::clamp(nodes.m_nEditArrNum, 0, int(MAX_EDITWINDOWS));
	for (int i = 0; i < count; ++i) {
		const auto& node = nodes.m_pEditArr[i];
		if (&node == exclude || node.m_szFilePath[0] != 0) continue;
		if (node.m_nId > 0 && node.m_nId <= count) occupied[node.m_nId] = true;
	}
	const auto gap = std::find(occupied.begin() + 1, occupied.begin() + count + 1, false);
	return static_cast<int>(gap - occupied.begin());
}

/** 現在開いている編集ウィンドウの配列を返す

	@param[in] bSort TRUE: ソートあり / FALSE: ソート無し
	@param[in]bGSort TRUE: グループソートあり / FALSE: グループソート無し

	もとの編集ウィンドウリストはソートしなければウィンドウのMRU順に並んでいる
	-------------------------------------------------
	bSort	bGSort	処理結果
	-------------------------------------------------
	FALSE	FALSE	グループMRU順－ウィンドウMRU順
	TRUE	FALSE	グループMRU順－ウィンドウ番号順
	FALSE	TRUE	グループ番号順－ウィンドウMRU順
	TRUE	TRUE	グループ番号順－ウィンドウ番号順
	-------------------------------------------------

	@return 呼び出し側が所有するスナップショット。該当なしなら空。

	@date 2003.06.28 MIK CRecent利用で書き換え
	@date 2007.06.20 ryoji bGroup引数追加、ソート処理を自前のものからqsortに変更
*/
std::vector<EditNode> CAppNodeManager::GetOpenedWindowArr(bool bSort, bool bGSort)
{
	LockGuard<CMutex> guard(g_cEditArrMutex);
	return _GetOpenedWindowArrCore(m_pShareData->WindowNodes(), bSort, bGSort);
}

// ロックを保持した呼び出し元にだけ、並び替え前の共有配列インデックスを返す。
std::vector<EditNode> CAppNodeManager::_GetOpenedWindowArrCore(const SShare_Nodes& nodes, bool bSort, bool bGSort)
{
	if (nodes.m_nEditArrNum <= 0 || nodes.m_nEditArrNum > MAX_EDITWINDOWS) return {};

	// 並べ替えるのは軽量な索引だけ。グループの初出順を一回の走査で決める。
	// グループ順、ウィンドウ順、元配列の添字の順で比較する。
	using Row = std::tuple<int, int, int>;
	std::vector<Row> order;
	order.reserve(nodes.m_nEditArrNum);
	std::unordered_map<int, int> groupRanks;
	for (int i = 0; i < nodes.m_nEditArrNum; ++i) {
		const auto& node = nodes.m_pEditArr[i];
		if (!IsSakuraMainWindow(node.m_hWnd)) continue;
		const int groupOrder = bGSort ? node.m_nGroup
			: groupRanks.try_emplace(node.m_nGroup, static_cast<int>(groupRanks.size())).first->second;
		order.push_back({groupOrder, bSort ? node.m_nIndex : i, i});
	}
	std::sort(order.begin(), order.end());

	std::vector<EditNode> result;
	result.reserve(order.size());
	for (const auto& row : order) {
		const int index = std::get<2>(row);
		result.push_back(nodes.m_pEditArr[index]);
		result.back().m_nIndex = index;
	}
	return result;
}

/** ウィンドウの並び替え

	@param[in] hwndSrc 移動するウィンドウ
	@param[in] hwndDst 移動先ウィンドウ

	@author ryoji
	@date 2007.07.07 genta ウィンドウ配列操作部をCTabWndより移動
*/
bool CAppNodeManager::ReorderTab( cxx::WindowMessage::Handle hwndSrc, cxx::WindowMessage::Handle hwndDst )
{
	auto* const pShare = m_pShareData;

	int			nCount;
	int			i;

	int nSrcTab = -1;
	int nDstTab = -1;
	LockGuard<CMutex> guard( g_cEditArrMutex );
	auto p = _GetOpenedWindowArrCore(pShare->WindowNodes(), true);	// ロックは自分でやっているので直接コア部呼び出し
	nCount = static_cast<int>(p.size());
	for( i = 0; i < nCount; i++ )
	{
		if( hwndSrc == p[i].m_hWnd )
			nSrcTab = i;
		if( hwndDst == p[i].m_hWnd )
			nDstTab = i;
	}

	if( 0 > nSrcTab || 0 > nDstTab || nSrcTab == nDstTab )
	{
		return false;
	}

	// タブの順序を入れ替えるためにウィンドウのインデックスを入れ替える
	int nArr0, nArr1;
	int	nIndex;

	nArr0 = p[ nDstTab ].m_nIndex;
	nIndex = pShare->WindowNodes().m_pEditArr[ nArr0 ].m_nIndex;
	if( nSrcTab < nDstTab )
	{
		// タブ左方向ローテート
		for( i = nDstTab - 1; i >= nSrcTab; i-- )
		{
			nArr1 = p[ i ].m_nIndex;
			pShare->WindowNodes().m_pEditArr[ nArr0 ].m_nIndex = pShare->WindowNodes().m_pEditArr[ nArr1 ].m_nIndex;
			nArr0 = nArr1;
		}
	}
	else
	{
		// タブ右方向ローテート
		for( i = nDstTab + 1; i <= nSrcTab; i++ )
		{
			nArr1 = p[ i ].m_nIndex;
			pShare->WindowNodes().m_pEditArr[ nArr0 ].m_nIndex = pShare->WindowNodes().m_pEditArr[ nArr1 ].m_nIndex;
			nArr0 = nArr1;
		}
	}
	pShare->WindowNodes().m_pEditArr[ nArr0 ].m_nIndex = nIndex;

	return true;
}

/** タブ移動に伴うウィンドウ処理

	@param[in] hwndSrc 移動するウィンドウ
	@param[in] hwndDst 移動先ウィンドウ．新規独立時はNULL．
	@param[in] bSrcIsTop 移動するウィンドウが可視ウィンドウならtrue
	@param[in] notifygroups タブの更新が必要なグループのグループID．int[2]を呼び出し元で用意する．

	@return 更新されたhwndDst (移動先が既に閉じられた場合などにNULLに変更されることがある)

	@author ryoji
	@date 2007.07.07 genta CTabWnd::SeparateGroup()より独立
*/
cxx::WindowMessage::Handle CAppNodeManager::SeparateGroup( cxx::WindowMessage::Handle hwndSrc, cxx::WindowMessage::Handle hwndDst, bool bSrcIsTop, int notifygroups[] )
{
	auto* const pShare = m_pShareData;

	LockGuard<CMutex> guard( g_cEditArrMutex );

	EditNode* pSrcEditNode = GetEditNode( hwndSrc );
	EditNode* pDstEditNode = GetEditNode( hwndDst );
	if (!pSrcEditNode) {
		notifygroups[0] = notifygroups[1] = 0;
		return nullptr;
	}
	int nSrcGroup = pSrcEditNode->m_nGroup;
	int nDstGroup;
	if( pDstEditNode == nullptr )
	{
		hwndDst = nullptr;
		nDstGroup = ++pShare->WindowNodes().m_nGroupSequences;	// 新規グループ
	}
	else
	{
		nDstGroup = pDstEditNode->m_nGroup;	// 既存グループ
	}

	pSrcEditNode->m_nGroup = nDstGroup;
	pSrcEditNode->m_nIndex = ++pShare->WindowNodes().m_nSequences;	// タブ並びの最後（起動順の最後）にもっていく

	// 非表示のタブを既存グループに移動するときは非表示のままにするので
	// 内部情報も先頭にはならないよう、必要なら先頭ウィンドウと位置を交換する。
	if( !bSrcIsTop && pDstEditNode != nullptr )
	{
		if( pSrcEditNode < pDstEditNode )
		{
			EditNode en = *pDstEditNode;
			*pDstEditNode = *pSrcEditNode;
			*pSrcEditNode = en;
		}
	}
	
	notifygroups[0] = nSrcGroup;
	notifygroups[1] = nDstGroup;
	
	return hwndDst;
}

/** 同一グループかどうかを調べる

	@param[in] hWnd1 比較するウィンドウ1
	@param[in] hWnd2 比較するウィンドウ2
	
	@return 2つのウィンドウが同一グループに属していればtrue

	@date 2007.06.20 ryoji
*/
bool CAppNodeManager::IsSameGroup( cxx::WindowMessage::Handle hWnd1, cxx::WindowMessage::Handle hWnd2 )
{
	if( hWnd1 == hWnd2 )
		return true;

	CAppNodeGroupHandle cGroup1(hWnd1);
	CAppNodeGroupHandle cGroup2(hWnd2);
	if(cGroup1.IsValidGroup() && cGroup1==cGroup2){
		return true;
	}

	return false;
}

/* 空いているグループ番号を取得する */
int CAppNodeManager::GetFreeGroupId( void )
{
	return ++m_pShareData->WindowNodes().m_nGroupSequences;	// 新規グループ
}

// Close した時の次のWindowを取得する
//  (タブまとめ表示の場合)
//
//	@param hWndCur [in] Close対象のウィンドウハンドル
//	@retval クローズ後移動するウィンドウ
//			NULLはタブまとめ表示で無いかグループに他にウィンドウが無い場合
//
//	@date 2013.04.10 Uchi
//	@date 2013.10.25 Moca 次のウィンドウは「1つ前のアクティブなタブ」にする
//
cxx::WindowMessage::Handle CAppNodeManager::GetNextTab(cxx::WindowMessage::Handle hWndCur)
{
	const auto& tabs = m_pShareData->CommonSettings().m_sTabBar;
	if (!tabs.m_bDispTabWnd || tabs.m_bDispTabWndMultiWin) return nullptr;

	const auto windows = GetOpenedWindowArr(false, false);
	if (windows.size() <= 1) return nullptr;
	// Search Group No. A window already removed from the list used group zero.
	const auto current = std::ranges::find(windows, hWndCur, &EditNode::GetHwnd);
	const int group = current == windows.end() ? 0 : current->GroupId();
	// Search Next Window, wrapping to the first other window in the same group.
	cxx::WindowMessage::Handle first = nullptr;
	for (auto it = windows.begin(); it != windows.end(); ++it) {
		if (it->GroupId() != group || it->GetHwnd() == hWndCur) continue;
		if (it > current) return it->GetHwnd();
		if (!first) first = it->GetHwnd();
	}
	return first;
}
