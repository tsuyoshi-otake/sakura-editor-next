/*!	@file
	@brief ファイルツリー設定ダイアログ

	@author Moca
	@date 2014.06.07
*/
/*
	Copyright (C) 2010, Uchi
	Copyright (C) 2014, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "outline/CDlgFileTree.h"
#include "outline/CDlgFuncList.h"
#include "dlg/CDlgOpenFile.h"
#include "dlg/CDlgInput1.h"
#include "env/CDocTypeManager.h"
#include "typeprop/CImpExpManager.h"
#include "env/CDataProfile.h"
#include "util/shell.h"
#include "util/window.h"
#include "util/os.h"
#include "apiwrap/StdControl.h"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "sakura.hh"
#include "config/app_constants.h"

const DWORD p_helpids[] = {	//13300
	IDC_CHECK_LOADINI,      HIDC_CHECK_FILETREE_LOADINI,
	IDC_EDIT_DEFINI,        HIDC_EDIT_FILETREE_DEFINI,
	IDC_BUTTON_REF1,        HIDC_BUTTON_FILETREE_REF1,
	IDC_BUTTON_LOAD,        HIDC_BUTTON_FILETREE_LOAD,
	IDC_RADIO_GREP,         HIDC_RADIO_FILETREE_GREP,
	IDC_RADIO_FILE,         HIDC_RADIO_FILETREE_FILE,
	IDC_RADIO_FOLDER,       HIDC_RADIO_FILETREE_FOLDER,
	IDC_STATIC_PATH,        HIDC_STATIC_FILETREE_PATH,
	IDC_EDIT_PATH,          HIDC_EDIT_FILETREE_PATH,
	IDC_BUTTON_REF2,        HIDC_BUTTON_FILETREE_REF2,
	IDC_BUTTON_PATH_MENU,   HIDC_BUTTON_FILETREE_PATH_MENU,
	IDC_EDIT_LABEL,         HIDC_EDIT_FILETREE_LABEL,
	IDC_STATIC_FILE,        HIDC_STATIC_FILETREE_FILE,
	IDC_EDIT_FILE,          HIDC_EDIT_FILETREE_FILE,
	IDC_CHECK_HIDDEN,       HIDC_CHECK_FILETREE_HIDDEN,
	IDC_CHECK_READONLY,     HIDC_CHECK_FILETREE_READONLY,
	IDC_CHECK_SYSTEM,       HIDC_CHECK_FILETREE_SYSTEM,
	IDC_BUTTON_DELETE,      HIDC_BUTTON_FILETREE_DELETE,
	IDC_BUTTON_INSERT,      HIDC_BUTTON_FILETREE_INSERT,
	IDC_BUTTON_INSERT_A,    HIDC_BUTTON_FILETREE_INSERT_A,
	IDC_BUTTON_ADD,         HIDC_BUTTON_FILETREE_ADD,
	IDC_BUTTON_UPDATE,      HIDC_BUTTON_FILETREE_UPDATE,
	IDC_BUTTON_FILEADD,     HIDC_BUTTON_FILETREE_FILEADD,
	IDC_BUTTON_REPLACE,     HIDC_BUTTON_FILETREE_REPLACE,
	IDC_BUTTON_UP,          HIDC_BUTTON_FILETREE_UP,
	IDC_BUTTON_DOWN,        HIDC_BUTTON_FILETREE_DOWN,
	IDC_BUTTON_RIGHT,       HIDC_BUTTON_FILETREE_RIGHT,
	IDC_BUTTON_LEFT,        HIDC_BUTTON_FILETREE_LEFT,
	IDC_TREE_FL,            HIDC_TREE_FILETREE_FL,
	IDC_BUTTON_IMPORT,      HIDC_BUTTON_FILETREE_IMPORT,
	HIDC_BUTTON_EXPORT,     HIDC_BUTTON_FILETREE_EXPORT,
	IDOK,                   HIDC_FILETREE_IDOK,
	IDCANCEL,               HIDC_FILETREE_IDCANCEL,
	IDC_BUTTON_HELP,        HIDC_BUTTON_FILETREE_HELP,
//	IDC_STATIC,				-1,
	0, 0
};

/*! 設定は表示時に読み込み、確定時に共通設定・タイプ別・設定ファイルへ書き込む。
	呼び出し元は再表示で変更を反映する。
*/
int CDlgFileTree::DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent, CDlgFuncList& source)
{
	if (GetHwnd()) return FALSE;
	SFilePath path;
	source.LoadFileTreeSetting(m_fileTreeSetting, path);
	return static_cast<int>(CDialog::DoModal(instance, parent, IDD_FILETREE));
}

// LS()を使用しているのですぐ使うこと
static WCHAR* GetFileTreeLabel( const SFileTreeItem& item )
{
	const WCHAR* pszLabel;
	if( item.Type() != EFileTreeItemType_Folder ){
		pszLabel = item.Label();
		if( item.Label()[0] == L'\0' ){
			pszLabel = item.Target();
			if( 0 == wcscmp(pszLabel, L".")
			  || 0 == wcscmp(pszLabel, L".\\") 
			  || 0 == wcscmp(pszLabel, L"./") ){
				pszLabel = LS(STR_FILETREE_CURDIR);
			}
		}
	}else{
		pszLabel = item.Label();
		if( pszLabel[0] == L'\0' ){
			pszLabel = L"Folder";
		}
	}
	return const_cast<WCHAR*>(pszLabel);
}

/* ダイアログデータの設定 */
void CDlgFileTree::SetData()
{
	const auto hwndTree = GetItemHwnd(IDC_TREE_FL);
	std::vector<HTREEITEM> hParentTree;
	hParentTree.push_back(TVI_ROOT);
	HTREEITEM hSelect = nullptr;
	m_aItemRemoveList.clear();
	// Previous nodes refer to the old settings, never to the freshly loaded ones.
	m_rebuildingTree = true;
	TreeView_DeleteAllItems(hwndTree);
	m_rebuildingTree = false;
	bool bSaveShareData = (m_fileTreeSetting.m_szLoadProjectIni[0] == L'\0');
	for( int i = 0; i < (int)m_fileTreeSetting.m_aItems.size(); i++ ){
		const auto nMaxCount = SFileTree::MaxItems;
		if( bSaveShareData && nMaxCount < i + 1 ){
			::InfoMessage(GetHwnd(), LS(STR_FILETREE_MAXCOUNT), nMaxCount);
		}
		const SFileTreeItem& item = m_fileTreeSetting.m_aItems[i];
		while( hParentTree.size() > 1 && item.Depth() < (int)hParentTree.size() - 1 ){
			hParentTree.resize(hParentTree.size() - 1);
		}
		TVINSERTSTRUCT tvis{};
		tvis.hInsertAfter = TVI_LAST;
		tvis.hParent      = hParentTree.back();
		tvis.item.mask    = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
		tvis.item.lParam  = i;
		tvis.item.pszText = GetFileTreeLabel(item);
		tvis.item.cChildren = (item.Type() == EFileTreeItemType_Folder) ? 1 : 0;
		HTREEITEM hParent = TreeView_InsertItem(hwndTree, &tvis);
		if( item.Type() == EFileTreeItemType_Folder ){
			hParentTree.push_back(hParent);
		}
		if( hSelect == nullptr ){
			hSelect = hParent;
		}
	}
	if( hSelect != nullptr ){
		TreeView_SelectItem(hwndTree, hSelect);
	}
	SetDataItem(hSelect);
	ChangeEnableAddInsert();
	return;
}

std::optional<std::size_t> CDlgFileTree::TreeItemIndex(HTREEITEM node) const
{
	if (!node) return std::nullopt;
	TVITEMW item{};
	item.hItem = node;
	item.mask = TVIF_PARAM;
	if (!TreeView_GetItem(GetItemHwnd(IDC_TREE_FL), &item)
		|| item.lParam < 0 || item.lParam >= std::ssize(m_fileTreeSetting.m_aItems)) {
		return std::nullopt;
	}
	return static_cast<std::size_t>(item.lParam);
}

void CDlgFileTree::SetDataItem(HTREEITEM node)
{
	const auto hwndDlg = GetHwnd();
	const auto index = TreeItemIndex(node);
	const auto itemDummy = SFileTreeItem::Grep(L"", L"", L"*.*");
	const auto& item = index ? m_fileTreeSetting.m_aItems[*index] : itemDummy;
	int nIDs[] ={IDC_RADIO_GREP, IDC_RADIO_FILE, IDC_RADIO_FOLDER};
	int nID1 = 0;
	int nID2 = 0;
	int nID3 = 0;
	switch( item.Type() ){
	case EFileTreeItemType_Grep:   nID1 = 0; nID2 = 1; nID3 = 2; break;
	case EFileTreeItemType_File:   nID1 = 1; nID2 = 0; nID3 = 2; break;
	case EFileTreeItemType_Folder: nID1 = 2; nID2 = 0; nID3 = 1; break;
	}
	::CheckDlgButton(hwndDlg, nIDs[nID1], TRUE);
	::CheckDlgButton(hwndDlg, nIDs[nID2], FALSE);
	::CheckDlgButton(hwndDlg, nIDs[nID3], FALSE);
	ApiWrap::DlgItem_SetText(hwndDlg, IDC_EDIT_PATH, item.Target());
	ApiWrap::DlgItem_SetText(hwndDlg, IDC_EDIT_LABEL, item.Label());
	ApiWrap::DlgItem_SetText(hwndDlg, IDC_EDIT_FILE, item.Pattern());
	::CheckDlgButtonBool(hwndDlg, IDC_CHECK_HIDDEN, item.IgnoreHidden());
	::CheckDlgButtonBool(hwndDlg, IDC_CHECK_READONLY, item.IgnoreReadOnly());
	::CheckDlgButtonBool(hwndDlg, IDC_CHECK_SYSTEM, item.IgnoreSystem());
	ChangeEnableItemType();
	return;
}

void CDlgFileTree::ChangeEnableItemType()
{
	const auto hwndDlg = GetHwnd();
	BOOL bGrepEnable = FALSE;
	BOOL bPathEnable = FALSE;
	if( IsDlgButtonCheckedBool(hwndDlg, IDC_RADIO_GREP) ){ 
		bGrepEnable = TRUE;
		bPathEnable = TRUE;
	}else if( IsDlgButtonCheckedBool(hwndDlg, IDC_RADIO_FILE) ){ 
		bPathEnable = TRUE;
	}
	::EnableWindow(GetItemHwnd(IDC_STATIC_PATH), bPathEnable);
	::EnableWindow(GetItemHwnd(IDC_EDIT_PATH), bPathEnable);
	::EnableWindow(GetItemHwnd(IDC_BUTTON_REF2), bPathEnable);
	::EnableWindow(GetItemHwnd(IDC_BUTTON_PATH_MENU), bPathEnable);
	::EnableWindow(GetItemHwnd(IDC_STATIC_FILE), bGrepEnable);
	::EnableWindow(GetItemHwnd(IDC_EDIT_FILE), bGrepEnable);
	::EnableWindow(GetItemHwnd(IDC_CHECK_HIDDEN), bGrepEnable);
	::EnableWindow(GetItemHwnd(IDC_CHECK_READONLY), bGrepEnable);
	::EnableWindow(GetItemHwnd(IDC_CHECK_SYSTEM), bGrepEnable);
}

void CDlgFileTree::ChangeEnableAddInsert()
{
	bool bSaveShareData = (m_fileTreeSetting.m_szLoadProjectIni[0] == L'\0');
	if( bSaveShareData ){
		int nCount = TreeView_GetCount(GetItemHwnd(IDC_TREE_FL));
		bool bEnable = true;
		const auto nMaxCount = SFileTree::MaxItems;
		if( nMaxCount < nCount ){
			bEnable = false;
		}
		::EnableWindow(GetItemHwnd(IDC_BUTTON_ADD), bEnable);
		::EnableWindow(GetItemHwnd(IDC_BUTTON_INSERT), bEnable);
		::EnableWindow(GetItemHwnd(IDC_BUTTON_INSERT_A), bEnable);
	}
}

/* ダイアログデータの取得 */
/* TRUE==正常  FALSE==入力エラー */
int CDlgFileTree::GetData()
{
	const auto hwndDlg = GetHwnd();
	STypeConfig type;
	SFileTree* pFileTree = nullptr;
	if (m_fileTreeSetting.m_eFileTreeSettingOrgType == EFileTreeSettingFrom_Common) {
		pFileTree = &m_pShareData->EditCommonSettings().m_sOutline.EditFileTree();
	} else if (CDocTypeManager().GetTypeConfig(CTypeConfig(m_fileTreeSetting.m_docType), type)) {
		pFileTree = &type.EditFileTree();
	}
	bool bSaveShareData = (m_fileTreeSetting.m_szLoadProjectIni[0] == L'\0');
	std::vector<SFileTreeItem> items;
	if (!GetDataTree(items, TreeView_GetRoot(GetItemHwnd(IDC_TREE_FL)), 0)) return FALSE;
	if (bSaveShareData && std::ssize(items) > SFileTree::MaxItems) {
		items.resize(SFileTree::MaxItems);
		InfoMessage(GetHwnd(), LS(STR_FILETREE_MAXCOUNT), SFileTree::MaxItems);
	}
	if( pFileTree ){
		SFilePath ini;
		ApiWrap::DlgItem_GetText(hwndDlg, IDC_EDIT_DEFINI, ini, ini.GetBufferCount());
		pFileTree->ConfigureProject(IsDlgButtonCheckedBool(hwndDlg, IDC_CHECK_LOADINI), ini);
		if (bSaveShareData && !pFileTree->ReplaceItems(items)) return FALSE;
		if( m_fileTreeSetting.m_eFileTreeSettingOrgType == EFileTreeSettingFrom_Type ){
			CDocTypeManager().SetTypeConfig(CTypeConfig(m_fileTreeSetting.m_docType), type);
		}
	}
	if( false == bSaveShareData ){
		// 元のiniに保存
		CImpExpFileTree cImpExp(items);
		std::wstring strIni = m_fileTreeSetting.m_szLoadProjectIni.c_str();
		std::wstring strError;
		if( false == cImpExp.Export(strIni, strError) ){
			ErrorMessage(hwndDlg, L"%ls", strError.c_str());
		}
	}
	return TRUE;
}

bool CDlgFileTree::GetDataTree(std::vector<SFileTreeItem>& data, HTREEITEM hItem, int nLevel)
{
	const auto tree = GetItemHwnd(IDC_TREE_FL);
	if (!tree) return false;
	for (auto node = hItem; node; node = TreeView_GetNextSibling(tree, node)) {
		const auto index = TreeItemIndex(node);
		if (!index) return false;
		data.push_back(m_fileTreeSetting.m_aItems[*index].AtDepth(nLevel));
		if (const auto child = TreeView_GetChild(tree, node)) {
			if (!GetDataTree(data, child, nLevel + 1)) return false;
		}
	}
	return true;
}

SFileTreeItem CDlgFileTree::GetDataItem() const
{
	const auto hwndDlg = GetHwnd();
	SFilePath label{};
	ApiWrap::DlgItem_GetText(hwndDlg, IDC_EDIT_LABEL, label, label.GetBufferCount());
	const bool grep = IsDlgButtonCheckedBool(hwndDlg, IDC_RADIO_GREP);
	if (!grep && !IsDlgButtonCheckedBool(hwndDlg, IDC_RADIO_FILE)) return SFileTreeItem::Folder(label);
	SFilePath path{};
	ApiWrap::DlgItem_GetText(hwndDlg, IDC_EDIT_PATH, path, path.GetBufferCount());
	if (!grep) return SFileTreeItem::File(path, label);

	SFilePath pattern{};
	ApiWrap::DlgItem_GetText(hwndDlg, IDC_EDIT_FILE, pattern, pattern.GetBufferCount());
	return SFileTreeItem::Grep(path, label, pattern,
		IsDlgButtonCheckedBool(hwndDlg, IDC_CHECK_HIDDEN),
		IsDlgButtonCheckedBool(hwndDlg, IDC_CHECK_READONLY),
		IsDlgButtonCheckedBool(hwndDlg, IDC_CHECK_SYSTEM));
}

BOOL CDlgFileTree::OnInitDialog()
{
	ApiWrap::EditCtl_LimitText(GetItemHwnd(IDC_EDIT_DEFINI), m_fileTreeSetting.m_szDefaultProjectIni.GetBufferCount() -1);
	for (const auto id : {IDC_EDIT_PATH, IDC_EDIT_LABEL, IDC_EDIT_FILE}) {
		ApiWrap::EditCtl_LimitText(GetItemHwnd(id), SFileTreeItem::TextCapacity - 1);
	}

	SetDataInit();

	/* 基底クラスメンバ */
	return CDialog::OnInitDialog();
}

void CDlgFileTree::SetDataInit()
{
	const auto hwndDlg = GetHwnd();
	BOOL bEnableDefIni = TRUE;
	if( m_fileTreeSetting.m_eFileTreeSettingLoadType != EFileTreeSettingFrom_File ){
		int id;
		if( m_fileTreeSetting.m_eFileTreeSettingLoadType == EFileTreeSettingFrom_Common ){
			id = STR_FILETREE_FROM_COMMON;
		}else{
			id = STR_FILETREE_FROM_TYPE;
		}
		std::wstring str = LS(id);
		if( m_fileTreeSetting.m_szLoadProjectIni[0] != L'\0' ){
			str += L"+";
			str += LS(F_FILE_TOPMENU);
		}
		::SetWindowText(GetItemHwnd(IDC_STATIC_SETTFING_FROM), str.c_str() );
	}else{
		WCHAR szMsg[_MAX_PATH+200];
		const WCHAR* pFile = m_fileTreeSetting.m_szLoadProjectIni;
		WCHAR szFilePath[_MAX_PATH];
		CTextWidthCalc calc(GetHwnd(), IDC_STATIC_SETTFING_FROM);
		RECT rc;
		GetWindowRect( GetItemHwnd(IDC_STATIC_SETTFING_FROM), &rc);
		const int xWidth = calc.GetTextWidth(L"x");
		const int ctrlWidth = rc.right - rc.left;
		int nMaxCch = ctrlWidth / xWidth;
		CFileNameManager::getInstance()->GetTransformFileNameFast(pFile, szFilePath, int(std::size(szFilePath)), calc.GetDC(), true, nMaxCch);
		::swprintf_s(szMsg, LS(STR_FILETREE_FROM_FILE), szFilePath);
		::SetWindowText(GetItemHwnd(IDC_STATIC_SETTFING_FROM), szMsg);
		bEnableDefIni = FALSE;
	}
	::EnableWindow(GetItemHwnd(IDC_BUTTON_LOAD), bEnableDefIni);
	CheckDlgButtonBool(hwndDlg, IDC_CHECK_LOADINI, m_fileTreeSetting.m_bProject);
	ApiWrap::DlgItem_SetText(hwndDlg, IDC_EDIT_DEFINI, m_fileTreeSetting.m_szDefaultProjectIni); 
}

HTREEITEM CDlgFileTree::InsertTreeItem(const SFileTreeItem& item, HTREEITEM htiParent, HTREEITEM htiInsert )
{
	const auto index = m_aItemRemoveList.empty()
		? m_fileTreeSetting.m_aItems.size() : m_aItemRemoveList.back();
	TV_INSERTSTRUCT tvis{};
	tvis.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
	tvis.hParent = htiParent;
	tvis.hInsertAfter = htiInsert;
	tvis.item.pszText = GetFileTreeLabel(item);
	tvis.item.lParam = cxx::WindowMessage::ToLong(index);
	tvis.item.cChildren = (item.Type() == EFileTreeItemType_Folder) ? 1 : 0;
	const bool append = m_aItemRemoveList.empty();
	if (append) m_fileTreeSetting.m_aItems.push_back(item);
	else m_fileTreeSetting.m_aItems[index] = item;
	const auto node = TreeView_InsertItem(GetItemHwnd(IDC_TREE_FL), &tvis);
	if (node && !append) m_aItemRemoveList.pop_back();
	if (!node && append) m_fileTreeSetting.m_aItems.pop_back();
	return node;
}

// Moving a node is a copy/delete operation in a Win32 tree. Keep the source
// until all descendants have been inserted, and discard a partial copy.
HTREEITEM CDlgFileTree::CopySubtree(HTREEITEM node, HTREEITEM parent, HTREEITEM after)
{
	const auto tree = GetItemHwnd(IDC_TREE_FL);
	if (!TreeItemIndex(node)) return nullptr;
	WCHAR label[_MAX_PATH]{};
	TVINSERTSTRUCTW copy{};
	copy.hParent = parent;
	copy.hInsertAfter = after;
	auto& item = copy.item;
	item.hItem = node;
	item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN | TVIF_STATE;
	item.stateMask = TVIS_EXPANDEDONCE;
	item.pszText = label;
	item.cchTextMax = static_cast<int>(std::size(label));
	if (!TreeView_GetItem(tree, &item)) return nullptr;
	const bool expand = (item.state & TVIS_EXPANDEDONCE) != 0;
	item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
	const auto inserted = TreeView_InsertItem(tree, &copy);
	if (!inserted) return nullptr;
	for (auto child = TreeView_GetChild(tree, node); child; child = TreeView_GetNextSibling(tree, child)) {
		if (!CopySubtree(child, inserted, TVI_LAST)) {
			TreeView_DeleteItem(tree, inserted);
			return nullptr;
		}
	}
	if (expand) TreeView_Expand(tree, inserted, TVE_EXPAND);
	return inserted;
}

void CDlgFileTree::MoveSubtree(HTREEITEM node, HTREEITEM parent, HTREEITEM after, bool select)
{
	if (m_rebuildingTree || !node || !after) return;
	const auto tree = GetItemHwnd(IDC_TREE_FL);
	m_rebuildingTree = true;
	const auto copy = CopySubtree(node, parent, after);
	const bool moved = copy && TreeView_DeleteItem(tree, node);
	if (copy && !moved) TreeView_DeleteItem(tree, copy);
	m_rebuildingTree = false;
	if (moved && select) TreeView_SelectItem(tree, copy);
}

BOOL CDlgFileTree::OnBnClicked( int wID )
{
	switch( wID )
	{
	case IDC_BUTTON_REF1:
		{
			CDlgOpenFile::SelectFile( GetHwnd(), GetItemHwnd(IDC_EDIT_DEFINI), L"*.ini", true, EFITER_NONE );
		}
		return TRUE;
	case IDC_BUTTON_LOAD:
		{
			ApiWrap::DlgItem_GetText( GetHwnd(), IDC_EDIT_DEFINI, m_fileTreeSetting.m_szDefaultProjectIni, m_fileTreeSetting.m_szDefaultProjectIni.GetBufferCount() );
			if( m_fileTreeSetting.m_szDefaultProjectIni[0] != L'\0' ){
				CDataProfile cProfile;
				cProfile.SetReadingMode();
				const WCHAR* pszIniFileName;
				WCHAR szDir[_MAX_PATH * 2];
				if( _IS_REL_PATH( m_fileTreeSetting.m_szDefaultProjectIni ) ){
					// sakura.iniからの相対パス
					GetInidirOrExedir( szDir, m_fileTreeSetting.m_szDefaultProjectIni );
					pszIniFileName = szDir;
				}else{
					pszIniFileName = m_fileTreeSetting.m_szDefaultProjectIni;
				}
				if( cProfile.ReadProfile(pszIniFileName) ){
					CImpExpFileTree::IO_FileTreeIni(cProfile, m_fileTreeSetting.m_aItems);
					m_fileTreeSetting.m_szLoadProjectIni = pszIniFileName;
				}
			}
			SetDataInit();
			SetData();
		}
		return TRUE;
	case IDC_RADIO_GREP:
	case IDC_RADIO_FILE:
	case IDC_RADIO_FOLDER:
		{
			ChangeEnableItemType();
			const auto hwndTree = GetItemHwnd(IDC_TREE_FL);
			HTREEITEM htiItem = TreeView_GetSelection(hwndTree);
			BOOL bEnableUpdate = TRUE;
			if( htiItem != nullptr && !IsDlgButtonCheckedBool(GetHwnd(), IDC_RADIO_FOLDER) ){
				const auto index = TreeItemIndex(htiItem);
				if( index && m_fileTreeSetting.m_aItems[*index].Type() == EFileTreeItemType_Folder
				  && nullptr != TreeView_GetChild(hwndTree, htiItem) ){
					// [Folder]以外を子がいるFolderに上書きするの禁止
					bEnableUpdate = FALSE;
				}
			}
			EnableWindow( GetItemHwnd(IDC_BUTTON_UPDATE), bEnableUpdate );
		}
		return TRUE;
	case IDC_BUTTON_REF2:
		{
			const auto hwndDlg = GetHwnd();
			if( IsDlgButtonCheckedBool(hwndDlg, IDC_RADIO_GREP) ){
				// RADIO_GREP == folder
				WCHAR szDir[MAX_PATH];
				ApiWrap::DlgItem_GetText(GetHwnd(), IDC_EDIT_PATH, szDir, int(std::size(szDir)) );
				if( SelectDir(hwndDlg, LS(STR_DLGGREP1), szDir, szDir) ){
					ApiWrap::DlgItem_SetText(GetHwnd(), IDC_EDIT_PATH, szDir );
				}
			}else{
				// RADIO_FILE == file
				CDlgOpenFile dlg;
				WCHAR szDir[_MAX_PATH];
				GetInidir(szDir);
				dlg.Create(hwndDlg, L"*.*", szDir);
				WCHAR szFile[_MAX_PATH]{};
				if( dlg.DoModal_GetOpenFileName(szFile) ){
					CNativeW cmemFile{ szFile };
					cmemFile.Replace(L"%", L"%%");
					ApiWrap::DlgItem_SetText( GetHwnd(), IDC_EDIT_PATH, cmemFile.GetStringPtr() );
				}
			}
		}
		return TRUE;
	case IDC_BUTTON_PATH_MENU:
		{
			const int MENU_ROOT = 0x100;
			const int MENU_MYDOC = 0x101;
			const int MENU_MYMUSIC = 0x102;
			const int MENU_MYVIDEO = 0x103;
			const int MENU_DESK = 0x104;
			const int MENU_TEMP = 0x105;
			const int MENU_SAKURA = 0x106;
			const int MENU_SAKURADATA = 0x107;
			HMENU hMenu = ::CreatePopupMenu();
			int iPos = 0;
			::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING, MENU_ROOT, LS(STR_FILETREE_MENU_ROOT) );
			::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING, MENU_MYDOC, LS(STR_FILETREE_MENU_MYDOC) );
			::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING, MENU_MYMUSIC, LS(STR_FILETREE_MENU_MYMUSIC) );
			::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING, MENU_MYVIDEO, LS(STR_FILETREE_MENU_MYVIDEO) );
			::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING, MENU_DESK, LS(STR_FILETREE_MENU_DESK) );
			::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING, MENU_TEMP, LS(STR_FILETREE_MENU_TEMP) );
			::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING, MENU_SAKURA, LS(STR_FILETREE_MENU_SAKURA) );
			::InsertMenu( hMenu, iPos++, MF_BYPOSITION | MF_STRING, MENU_SAKURADATA, LS(STR_FILETREE_MENU_SAKURADATA) );
			POINT pt;
			RECT rc;
			::GetWindowRect( GetItemHwnd(IDC_BUTTON_PATH_MENU), &rc );
			pt.x = rc.left;
			pt.y = rc.bottom;
			RECT rcWork;
			GetMonitorWorkRect( pt, &rcWork );	// モニタのワークエリア
			int nId = ::TrackPopupMenu( hMenu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_LEFTBUTTON | TPM_RETURNCMD,
										( pt.x > rcWork.left )? pt.x: rcWork.left,
										( pt.y < rcWork.bottom )? pt.y: rcWork.bottom,
										0, GetHwnd(), nullptr);
			::DestroyMenu( hMenu );
			if( nId != 0 ){
				int index = nId - MENU_ROOT;
				const WCHAR* pszPaths[] = { L"<iniroot>", L"%MYDOC%", L"%MYMUSIC%", L"%MYVIDEO%",
					L"%DESKTOP%", L"%TEMP%", L"%SAKURA%", L"%SAKURADATA%" };
				ApiWrap::EditCtl_ReplaceSel(GetItemHwnd(IDC_EDIT_PATH), pszPaths[index]);
			}
		}
		return TRUE;
	case IDC_BUTTON_DELETE:
		{
			const auto hwndTree = GetItemHwnd(IDC_TREE_FL);
			HTREEITEM htiItem = TreeView_GetSelection(hwndTree);
			if( htiItem != nullptr ){
				if( TreeView_GetChild(hwndTree, htiItem) != nullptr
				  && IDCANCEL == ::MYMESSAGEBOX(GetHwnd(), MB_OKCANCEL | MB_ICONQUESTION, GSTR_APPNAME,
					LS(STR_PROPCOMMAINMENU_DEL)) ){
					return TRUE;
				}
				HTREEITEM htiTemp = TreeView_GetNextSibling(hwndTree, htiItem);
				if( htiTemp == nullptr ){
					// 末尾ならば、前を取る
					htiTemp = TreeView_GetPrevSibling(hwndTree, htiItem);
				}
				TreeView_DeleteItem(hwndTree, htiItem);
				if( htiTemp != nullptr ){
					TreeView_SelectItem(hwndTree, htiTemp);
				}
			}
			ChangeEnableAddInsert();
		}
		return TRUE;
	case IDC_BUTTON_INSERT:
	case IDC_BUTTON_INSERT_A:
	case IDC_BUTTON_ADD:
		{
			const auto hwndTree = GetItemHwnd(IDC_TREE_FL);
			HTREEITEM htiInsert = nullptr;
			HTREEITEM htiParent = nullptr;
			// 挿入位置検索
			HTREEITEM htiTemp = TreeView_GetSelection(hwndTree);
			if (htiTemp && wID != IDC_BUTTON_INSERT) {
				const auto index = TreeItemIndex(htiTemp);
				if (!index) return TRUE;
				const bool folder = m_fileTreeSetting.m_aItems[*index].Type() == EFileTreeItemType_Folder;
				htiParent = folder ? htiTemp : TreeView_GetParent(hwndTree, htiTemp);
				if (wID == IDC_BUTTON_INSERT_A) htiInsert = folder ? TVI_FIRST : htiTemp;
			} else if (htiTemp) {
				assert(wID == IDC_BUTTON_INSERT);
				// 挿入(上)
				// 挿入先を探る
				htiParent = TreeView_GetParent(hwndTree, htiTemp);
				if( htiParent == nullptr ){
					htiInsert = TVI_FIRST;
				}else{
					htiInsert = TreeView_GetPrevSibling(hwndTree, htiTemp);
					if( htiInsert == nullptr ){
						htiInsert = TVI_FIRST;
					}
				}
			}
			if( htiParent == nullptr ){
				htiParent = TVI_ROOT;
			}
			if( htiInsert == nullptr ){
				htiInsert = TVI_LAST;
			}
			const auto item = GetDataItem();
			HTREEITEM htiItem = InsertTreeItem(item, htiParent, htiInsert);
			if (!htiItem) return TRUE;
			// 展開
			if( htiParent != TVI_ROOT ){
				TreeView_Expand(hwndTree, htiParent, TVE_EXPAND);
			}
			TreeView_SelectItem(hwndTree, htiItem);
			ChangeEnableAddInsert();
		}
		return TRUE;
	case IDC_BUTTON_UPDATE:
		{
			const auto hwndTree = GetItemHwnd(IDC_TREE_FL);
			HTREEITEM htiSelect = TreeView_GetSelection(hwndTree);
			if (const auto index = TreeItemIndex(htiSelect)) {
				const auto item = GetDataItem();
				m_fileTreeSetting.m_aItems[*index] = item;
				TVITEMW tvi{};
				tvi.mask = TVIF_HANDLE | TVIF_TEXT;
				tvi.hItem = htiSelect;
				tvi.pszText = GetFileTreeLabel(item);
				TreeView_SetItem(hwndTree, &tvi);
			}
		}
		return TRUE;
	case IDC_BUTTON_FILEADD:
		{
			CDlgOpenFile dlg;
			SLoadInfo sLoadInfo;
			std::vector<std::wstring> aFileNames;
			dlg.Create(GetHwnd(), L"*.*", L".");
			if( dlg.DoModalOpenDlg(&sLoadInfo, &aFileNames, false) ){
				if( 0 < aFileNames.size() ){
					const auto hwndTree = GetItemHwnd(IDC_TREE_FL);
					HTREEITEM htiInsert = nullptr;
					HTREEITEM htiParent = nullptr;
					// 挿入位置検索
					HTREEITEM htiTemp = TreeView_GetSelection(hwndTree);
					if (htiTemp) {
						const auto index = TreeItemIndex(htiTemp);
						if (!index) return TRUE;
						if (m_fileTreeSetting.m_aItems[*index].Type() == EFileTreeItemType_Folder) {
							htiParent = htiTemp;
							htiInsert = TVI_FIRST;
						} else {
							htiParent = TreeView_GetParent(hwndTree, htiTemp);
						}
					}
					if( htiParent == nullptr ){
						htiParent = TVI_ROOT;
					}
					if( htiInsert == nullptr ){
						htiInsert = TVI_LAST;
					}
					HTREEITEM htiItemFirst = nullptr;
					for( int i = 0; i < (int)aFileNames.size(); i++ ){
						CNativeW cmemFile{ aFileNames[i].c_str() };
						cmemFile.Replace(L"%", L"%%");
						const auto item = SFileTreeItem::File(cmemFile.GetStringPtr(), GetFileTitlePointer(aFileNames[i].c_str()));
						htiInsert = InsertTreeItem(item, htiParent, htiInsert);
						if (!htiInsert) break;
						if( htiItemFirst == nullptr ){
							htiItemFirst = htiInsert;
						}
					}
					// 展開
					if( htiParent != TVI_ROOT ){
						TreeView_Expand(hwndTree, htiParent, TVE_EXPAND);
					}
					TreeView_SelectItem(hwndTree, htiItemFirst);
				}
			}
		}
		return TRUE;
	case IDC_BUTTON_REPLACE:
		{
			CDlgInput1 dlgInput;
			std::wstring strMsg = LS(STR_FILETREE_REPLACE_PATH_FROM);
			std::wstring strTitle = LS(STR_DLGREPLC_STR);
			WCHAR szPathFrom[_MAX_PATH];
			szPathFrom[0] = L'\0';
			if( dlgInput.DoModal(G_AppInstance(), GetHwnd(), strTitle.c_str(), strMsg.c_str(), int(std::size(szPathFrom)) - 1, szPathFrom) ){
				WCHAR szPathTo[_MAX_PATH];
				szPathTo[0] = L'\0';
				strMsg = LS(STR_FILETREE_REPLACE_PATH_TO);
				if( dlgInput.DoModal( G_AppInstance(), GetHwnd(), strTitle.c_str(), strMsg.c_str(), int(std::size(szPathTo)) - 1, szPathTo) ){
					int nItemsCount = (int)m_fileTreeSetting.m_aItems.size();
					for( int i = 0; i < nItemsCount; i++ ){
						SFileTreeItem& item =  m_fileTreeSetting.m_aItems[i];
						CNativeW str(item.Target());
						str.Replace(szPathFrom, szPathTo);
						if (const auto* text = str.GetStringPtr()) item.ReplacePath(text);
					}
				}
				if (const auto selected = TreeView_GetSelection(GetItemHwnd(IDC_TREE_FL))) {
					SetDataItem(selected);
				}
			}
		}
		return TRUE;
	case IDC_BUTTON_UP:
	case IDC_BUTTON_DOWN:
	case IDC_BUTTON_RIGHT:
	case IDC_BUTTON_LEFT:
		{
			const auto tree = GetItemHwnd(IDC_TREE_FL);
			const auto selected = TreeView_GetSelection(tree);
			if (!selected) break;
			const auto parent = TreeView_GetParent(tree, selected);
			if (wID == IDC_BUTTON_LEFT) {
				if (!parent) break;
				MoveSubtree(selected, TreeView_GetParent(tree, parent), parent, true);
			} else if (wID == IDC_BUTTON_DOWN) {
				const auto next = TreeView_GetNextSibling(tree, selected);
				if (!next) break;
				MoveSubtree(selected, parent, next, true);
			} else {
				const auto previous = TreeView_GetPrevSibling(tree, selected);
				if (!previous) break;
				if (wID == IDC_BUTTON_UP) {
					MoveSubtree(previous, parent, selected, false);
				} else if (const auto index = TreeItemIndex(previous)) {
					if (m_fileTreeSetting.m_aItems[*index].Type() == EFileTreeItemType_Folder) {
						MoveSubtree(selected, previous, TVI_LAST, true);
					}
				}
			}
		}
		return TRUE;
	case IDC_BUTTON_IMPORT:
		{
			CImpExpFileTree cImpExp(m_fileTreeSetting.m_aItems);
			cImpExp.ImportUI(G_AppInstance(), GetHwnd());
			SetData();
		}
		return TRUE;
	case IDC_BUTTON_EXPORT:
		{
			std::vector<SFileTreeItem> items;
			if (!GetDataTree(items, TreeView_GetRoot(GetItemHwnd(IDC_TREE_FL)), 0)) return TRUE;
			CImpExpFileTree cImpExp(items);
			cImpExp.ExportUI(G_AppInstance(), GetHwnd());
		}
		return TRUE;

	case IDC_BUTTON_HELP:
		/* ヘルプ */
		MyWinHelp( GetHwnd(), HELP_CONTEXT, ::FuncID_To_HelpContextID(F_FILETREE) );
		return TRUE;

	case IDOK:
		::EndDialog( GetHwnd(), GetData() );
		return TRUE;

	case IDCANCEL:
		::EndDialog( GetHwnd(), FALSE );
		return TRUE;
	default:
		break;
	}

	/* 基底クラスメンバ */
	return CDialog::OnBnClicked( wID );
}

BOOL CDlgFileTree::OnNotify(NMHDR* notice)
{
	const auto tree = GetItemHwnd(IDC_TREE_FL);
	if (tree && !m_rebuildingTree && notice->hwndFrom == tree && notice->idFrom == IDC_TREE_FL) {
		if (notice->code == TVN_DELETEITEM) {
			// Selection may already have advanced. Only the deleted node's old
			// parameter identifies a slot which can safely be reused.
			const auto index = reinterpret_cast<const NMTREEVIEWW*>(notice)->itemOld.lParam;
			if (index >= 0 && index < std::ssize(m_fileTreeSetting.m_aItems)) {
				m_aItemRemoveList.push_back(static_cast<std::size_t>(index));
			}
		} else if (notice->code == TVN_SELCHANGED) {
			SetDataItem(TreeView_GetSelection(tree));
		}
	}
	return CDialog::OnNotify(notice);
}

LPVOID CDlgFileTree::GetHelpIdTable( void )
{
	return (LPVOID)p_helpids;
}
