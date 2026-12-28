/*!	@file
	@brief 共通設定ダイアログボックス、「全般」ページ

	@author Norio Nakatani
	@date 1998/12/24 新規作成
*/
/*
	Copyright (C) 1998-2002, Norio Nakatani
	Copyright (C) 2000-2001, jepro
	Copyright (C) 2001, genta, MIK, hor, Stonee, YAZAKI
	Copyright (C) 2002, YAZAKI, aroka, MIK, Moca, こおり
	Copyright (C) 2003, MIK, KEITA
	Copyright (C) 2006, ryoji
	Copyright (C) 2007, genta, ryoji
	Copyright (C) 2009, nasukoji
	Copyright (C) 2010, Uchi
	Copyright (C) 2013, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "prop/CPropCommon.h"
#include "env/CShareData.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include <algorithm>
#include <unordered_map>
#include "env/DLLSHAREDATA.h"
#include "env/CDocTypeManager.h"
#include "CEditApp.h"
#include "util/shell.h"
#include "util/window.h"
#include "apiwrap/StdControl.h"
#include "sakura_rc.h"
#include "apiwrap/DarkMode.h"

void CommonSettingsPage::StartPageRefresh(cxx::WindowMessage::Handle page, sakura::win32::WindowTimer& timer)
{
	if (timer.Arm(page, 1, 300)) return;
	timer.Stop();
	// Initialize the button state once even if periodic refresh is unavailable.
	::SendMessageW(page, WM_TIMER, 1, 0);
	WarningMessage(page, LS(STR_VIEW_TIMER));
}

CPropCommon::CPropCommon() = default;
CPropCommon::~CPropCommon() = default;

/* 初期化 */
//@@@ 2002.01.03 YAZAKI m_tbMyButtonなどをCShareDataからCMenuDrawerへ移動したことによる修正。
void CPropCommon::Create( cxx::WindowMessage::Handle hwndParent, CImageListMgr* pcIcons, CMenuDrawer* pMenuDrawer )
{
	m_hwndParent = hwndParent;	/* オーナーウィンドウのハンドル */
	m_pcIcons = pcIcons;

	// 2007.11.02 ryoji マクロ設定を変更したあと、画面を閉じないでカスタムメニュー、ツールバー、
	//                  キー割り当ての画面に切り替えた時に各画面でマクロ設定の変更が反映されるよう、
	//                  m_Common.m_sMacro.m_MacroTable（ローカルメンバ）でm_cLookupを初期化する
	m_cLookup.Bind(m_Common);	//	機能名・番号resolveクラス．

//@@@ 2002.01.03 YAZAKI m_tbMyButtonなどをCShareDataからCMenuDrawerへ移動したことによる修正。
	m_pcMenuDrawer = pMenuDrawer;

	return;
}

//	キーワード：共通設定タブ順序(プロパティシート)
/*! プロパティシートの作成
	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
*/
INT_PTR CPropCommon::DoPropertySheet( int nPageNum, bool bTrayProc )
{
	m_bTrayProc = bTrayProc;
	CPropGeneral generalPage(*this);
	CPropWin winPage(*this);
	CPropMainMenu mainMenuPage(*this);
	CPropToolbar toolbarPage(*this);
	CPropTab tabPage(*this);
	CPropStatusbar statusbarPage(*this);
	CPropEdit editPage(*this);
	CPropFile filePage(*this);
	CPropFileName fileNamePage(*this);
	CPropBackup backupPage(*this);
	CPropFormat formatPage(*this);
	CPropGrep grepPage(*this);
	CPropKeybind keybindPage(*this);
	CPropCustmenu custmenuPage(*this);
	CPropKeyword keywordPage(*this);
	CPropHelper helperPage(*this);
	CPropMacro macroPage(*this);
	CPropPlugin pluginPage(*this);
	const PROPSHEETPAGE pages[] = {
		generalPage.Describe(STR_PROPCOMMON_GENERAL, IDD_PROP_GENERAL),
		winPage.Describe(STR_PROPCOMMON_WINDOW, IDD_PROP_WIN),
		mainMenuPage.Describe(STR_PROPCOMMON_MAINMENU, IDD_PROP_MAINMENU),
		toolbarPage.Describe(STR_PROPCOMMON_TOOLBAR, IDD_PROP_TOOLBAR),
		tabPage.Describe(STR_PROPCOMMON_TABS, IDD_PROP_TAB),
		statusbarPage.Describe(STR_PROPCOMMON_STATBAR, IDD_PROP_STATUSBAR),
		editPage.Describe(STR_PROPCOMMON_EDITING, IDD_PROP_EDIT),
		filePage.Describe(STR_PROPCOMMON_FILE, IDD_PROP_FILE),
		fileNamePage.Describe(STR_PROPCOMMON_FILENAME, IDD_PROP_FNAME),
		backupPage.Describe(STR_PROPCOMMON_BACKUP, IDD_PROP_BACKUP),
		formatPage.Describe(STR_PROPCOMMON_FORMAT, IDD_PROP_FORMAT),
		grepPage.Describe(STR_PROPCOMMON_SEARCH, IDD_PROP_GREP),
		keybindPage.Describe(STR_PROPCOMMON_KEYS, IDD_PROP_KEYBIND),
		custmenuPage.Describe(STR_PROPCOMMON_CUSTMENU, IDD_PROP_CUSTMENU),
		keywordPage.Describe(STR_PROPCOMMON_KEYWORD, IDD_PROP_KEYWORD),
		helperPage.Describe(STR_PROPCOMMON_SUPPORT, IDD_PROP_HELPER),
		macroPage.Describe(STR_PROPCOMMON_MACRO, IDD_PROP_MACRO),
		pluginPage.Describe(STR_PROPCOMMON_PLUGIN, IDD_PROP_PLUGIN),
	};
	static_assert(std::size(pages) == ID_PROPCOM_PAGENUM_MAX);
	return PropertyPage::ShowSheet(m_hwndParent, STR_PROPCOMMON, STR_ERR_DLGPROPCOMMON24, pages,
		nPageNum == -1 ? static_cast<int>(m_nPageNum) : nPageNum);
}

CPropCommon::KeywordAssignments::KeywordAssignments(int typeId, const int* indices)
	: m_typeId(typeId)
{
	std::copy_n(indices, m_indices.size(), m_indices.begin());
}

bool CPropCommon::KeywordAssignments::Uses(int set) const noexcept
{
	return std::ranges::find(m_indices, set) != m_indices.end();
}

void CPropCommon::KeywordAssignments::Remove(int set) noexcept
{
	for (auto& index : m_indices) {
		if (index == set) index = -1;
		else if (index > set) --index;
	}
}

void CPropCommon::KeywordAssignments::CopyTo(int* indices) const noexcept
{
	std::ranges::copy(m_indices, indices);
}

bool CPropCommon::AppliedTabsGrouped() const noexcept
{
	return legacy::shareddata::OpenSharedDataCapabilities(*m_pShareData).Settings().GroupsTabsInOneWindow();
}

/*!	ShareDataから一時領域へ設定をコピーする
	@param[in] tempTypeKeywordSet キーワードセット
	@param[in] name	タイプ属性：名称
	@param[in] exts	タイプ属性：拡張子リスト

	@date 2002.12.11 Moca CEditDoc::OpenPropertySheetから移動
*/
bool CPropCommon::InitData(const int* tempTypeKeywordSet, const WCHAR* name, const WCHAR* exts)
{
	m_initialized = false;
	m_keywordAssignments.clear();
	m_nKeywordSet1 = -1;
	m_tempTypeName[0] = L'\0';
	m_tempTypeExts[0] = L'\0';

	const int count = m_pShareData->TypeCount();
	if (count < 0 || count > MAX_TYPES) return false;
	m_Common = m_pShareData->CommonSettings();
	m_keywordAssignments.reserve(count + (tempTypeKeywordSet ? 1 : 0));
	if (tempTypeKeywordSet) {
		m_nKeywordSet1 = tempTypeKeywordSet[0];
		if (name) wcsncpy_s(m_tempTypeName, name, _TRUNCATE);
		if (exts) wcsncpy_s(m_tempTypeExts, exts, _TRUNCATE);
		m_keywordAssignments.emplace_back(-1, tempTypeKeywordSet);
	}

	// 全タイプの設定本体は保持せず、対象 ID とキーワード割り当てを対で保存する。
	CDocTypeManager types;
	for (int i = 0; i < count; ++i) {
		STypeConfig type;
		// -1 はタイプ別画面の一時選択専用。保存済みの型として受け付けない。
		if (!types.GetTypeConfig(CTypeConfig(i), type) || type.Id() == -1) return false;
		m_keywordAssignments.emplace_back(type.Id(), type.Syntax().KeywordSets());
	}
	m_initialized = true;
	return true;
}

/*!	ShareData に 設定を適用・コピーする
	@param[out] tempTypeKeywordSet キーワードセット
	@note ShareDataにコピーするだけなので，更新要求などは，利用する側で処理してもらう
	@date 2002.12.11 Moca CEditDoc::OpenPropertySheetから移動
*/
bool CPropCommon::ApplyData(int* tempTypeKeywordSet)
{
	if (!m_initialized) return false;
	const bool hasTemporary = !m_keywordAssignments.empty() && m_keywordAssignments.front().IsTemporary();
	if (hasTemporary != (tempTypeKeywordSet != nullptr)) return false;

	// 編集中に並び替えられた型にも ID で追従する。削除された型は更新しない。
	const int count = m_pShareData->TypeCount();
	if (count < 0 || count > MAX_TYPES) return false;
	CDocTypeManager types;
	std::unordered_map<int, int> positions;
	positions.reserve(count);
	for (int i = 0; i < count; ++i) {
		const STypeConfigMini* mini = nullptr;
		if (!types.GetTypeConfigMini(CTypeConfig(i), &mini)) return false;
		positions.try_emplace(mini->Id(), i);
	}

	m_initialized = false;
	// トレイとの同期通信中に再初期化されても、今回の割り当てを借用し続けない。
	const auto assignments = std::move(m_keywordAssignments);
	m_pShareData->EditCommonSettings() = m_Common;
	bool complete = true;
	for (const auto& assignment : assignments) {
		if (assignment.IsTemporary()) {
			assignment.CopyTo(tempTypeKeywordSet);
			continue;
		}
		const auto current = positions.find(assignment.TypeId());
		if (current == positions.end()) continue;
		const CTypeConfig index(current->second);
		STypeConfig type;
		if (!types.GetTypeConfig(index, type) || type.Id() != assignment.TypeId()) {
			// トレイへの問い合わせ中に設定が変わった場合も別の型を上書きしない。
			complete = false;
			continue;
		}
		std::array<int, MAX_KEYWORDSET_PER_TYPE> indices{};
		assignment.CopyTo(indices.data());
		type.SetKeywordSets(indices);
		if (!types.SetTypeConfig(index, type)) complete = false;
	}
	return complete;
}

/* ヘルプ */
//Stonee, 2001/05/18 機能番号からヘルプトピック番号を調べるようにした
void CommonSettingsPage::OnHelp( cxx::WindowMessage::Handle hwndParent, int nPageID )
{
	int		nContextID;
	switch( nPageID ){
	case IDD_PROP_GENERAL:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_GENERAL);
		break;
	case IDD_PROP_FORMAT:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_FORMAT);
		break;
	case IDD_PROP_FILE:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_FILE);
		break;
//	Sept. 10, 2000 JEPRO ID名を実際の名前に変更するため以下の行はコメントアウト
//	変更は少し後の行(Sept. 9, 2000)で行っている
//	case IDD_PROP1P5:
//		nContextID = 84;
//		break;
	case IDD_PROP_TOOLBAR:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_TOOLBAR);
		break;
	case IDD_PROP_KEYWORD:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_KEYWORD);
		break;
	case IDD_PROP_CUSTMENU:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_CUSTMENU);
		break;
	case IDD_PROP_HELPER:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_HELPER);
		break;

	// From Here Sept. 9, 2000 JEPRO 共通設定のヘルプボタンが効かなくなっていた部分を以下の追加によって修正
	case IDD_PROP_EDIT:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_EDIT);
		break;
	case IDD_PROP_BACKUP:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_BACKUP);
		break;
	case IDD_PROP_WIN:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_WINDOW);
		break;
	case IDD_PROP_TAB:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_TAB);
		break;
	case IDD_PROP_STATUSBAR:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_STATUSBAR);
		break;
	case IDD_PROP_GREP:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_GREP);
		break;
	case IDD_PROP_KEYBIND:
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_KEYBIND);
		break;
	// To Here Sept. 9, 2000
	case IDD_PROP_MACRO:	//@@@ 2002.01.02
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_MACRO);
		break;
	case IDD_PROP_FNAME:	// 2002.12.09 Moca FNAME追加
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_FNAME);
		break;
	case IDD_PROP_PLUGIN:	//@@@ 2002.01.02
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_PLUGIN);
		break;
	case IDD_PROP_MAINMENU:	//@@@ 2010/6/2 Uchi
		nContextID = ::FuncID_To_HelpContextID(F_OPTION_MAINMENU);
		break;

	default:
		nContextID = -1;
		break;
	}
	if( -1 != nContextID ){
		MyWinHelp( hwndParent, HELP_CONTEXT, nContextID );	// 2006.10.10 ryoji MyWinHelpに変更に変更
	}
	return;
}
