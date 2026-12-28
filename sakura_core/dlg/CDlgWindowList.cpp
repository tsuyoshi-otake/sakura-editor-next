/*!	@file
	@brief ウィンドウ一覧ダイアログボックス

	@author Moca
	@date 2015.03.07 Moca CDlgWindowList.cppを元に作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2001, Stonee, genta, JEPRO, YAZAKI
	Copyright (C) 2002, aroka, MIK, Moca
	Copyright (C) 2003, MIK, genta
	Copyright (C) 2004, MIK, genta, じゅうじ
	Copyright (C) 2006, ryoji
	Copyright (C) 2009, ryoji
	Copyright (C) 2015, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include "dlg/CDlgWindowList.h"
#include "Funccode_enum.h"
#include "util/shell.h"
#include "util/window.h"
#include "apiwrap/StdApi.h"
#include "debug/Debug2.h"
#include "util/string_ex.h"
#include "env/CAppNodeManager.h"
#include "env/DLLSHAREDATA.h"
#include "sakura_rc.h"
#include "sakura.hh"
#include "config/system_constants.h"

struct EditInfo;

const DWORD p_helpids[] = {
	IDC_LIST_WINDOW,			HIDC_WINLIST_LIST_WINDOW,
	IDC_BUTTON_SAVE,			HIDC_WINLIST_BUTTTN_SAVE,
	IDC_BUTTON_CLOSE,			HIDC_WINLIST_BUTTTN_CLOSE,
	IDOK,						HIDC_WINLIST_IDOK,
	0, 0
};

static const SAnchorList anchorList[] = {
	{IDC_LIST_WINDOW,			ANCHOR_ALL},
	{IDC_BUTTON_SAVE,			ANCHOR_BOTTOM},
	{IDC_BUTTON_CLOSE,			ANCHOR_BOTTOM},
	{IDOK,                      ANCHOR_BOTTOM},
	{IDC_BUTTON_HELP,           ANCHOR_BOTTOM},
};

CDlgWindowList::CDlgWindowList()
	: CDialog(true)
{
	/* サイズ変更時に位置を制御するコントロール数 */
	static_assert(int(std::size(anchorList)) == int(std::size(m_rcItems)));
	m_ptDefaultSize.x = -1;
	m_ptDefaultSize.y = -1;
	return;
}

/* モーダルダイアログの表示 */
int CDlgWindowList::DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent)
{
	return (int)CDialog::DoModal(hInstance, hwndParent, IDD_WINLIST);
}

BOOL CDlgWindowList::OnBnClicked(int wID)
{
	switch(wID){
	case IDC_BUTTON_HELP:
		/* ヘルプ */
		MyWinHelp(GetHwnd(), HELP_CONTEXT, ::FuncID_To_HelpContextID(F_DLGWINLIST));
		return TRUE;
	case IDC_BUTTON_SAVE:
		ApplyToChecked(Action::Save);
		return TRUE;
	case IDC_BUTTON_CLOSE:
		ApplyToChecked(Action::Close);
		return TRUE;
	case IDOK:
		::EndDialog(GetHwnd(), TRUE);
		return TRUE;
	case IDCANCEL:
		::EndDialog(GetHwnd(), FALSE);
		return TRUE;
	default:
		break;
	}
	return CDialog::OnBnClicked(wID);
}

void CDlgWindowList::ApplyToChecked(Action action)
{
	const auto list = GetItemHwnd(IDC_LIST_WINDOW);
	if (!list) return;
	// Activation may rebuild the list during Save or Close. Snapshot all checked
	// entries first and recheck the recipient before each synchronous message.
	std::vector<dialog::ListedEditor> checked;
	const int count = ListView_GetItemCount(list);
	for (int row = 0; row < count; ++row) {
		if (!ListView_GetCheckState(list, row)) continue;
		LVITEMW item{};
		item.mask = LVIF_PARAM;
		item.iItem = row;
		if (!ListView_GetItem(list, &item)) continue;
		const auto index = static_cast<size_t>(item.lParam);
		if (index > 0 && index <= m_editors.size()) checked.push_back(m_editors[index - 1]);
	}
	for (const auto& editor : checked) {
		const auto window = editor.Resolve();
		if (!window) continue;
		::AllowSetForegroundWindow(editor.Process());
		if (action == Action::Save) cxx::WindowMessage::Send(window, WM_COMMAND, F_FILESAVE);
		else cxx::WindowMessage::Send(window, MYWM_CLOSE);
	}
	if (GetHwnd()) SetData();
}

void CDlgWindowList::SetData()
{
	const auto list = GetItemHwnd(IDC_LIST_WINDOW);
	if (!list) return;
	const auto editors = CAppNodeManager::getInstance()->GetOpenedWindowArr(true);
	CTextWidthCalc width(list);
	m_editors.clear();
	m_editors.reserve(editors.size());
	ListView_DeleteAllItems(list);
	for (int i = 0; i < static_cast<int>(editors.size()); ++i) {
		const auto window = editors[i].GetHwnd();
		const dialog::ListedEditor editor(window);
		if (!editor.Captured()) continue;
		const auto info = legacy::shareddata::win32::ReadWindowEditInfo(window);
		if (!editor.Resolve()) continue;
		WCHAR label[512]{};
		CFileNameManager::getInstance()->GetMenuFullLabel_WinListNoEscape(
			label, int(std::size(label)), &info, editors[i].GetId(), i, width.GetDC());
		LVITEMW item{};
		item.mask = LVIF_TEXT | LVIF_PARAM;
		item.pszText = label;
		item.iItem = i;
		item.lParam = cxx::WindowMessage::ToLong(m_editors.size() + 1);
		if (ListView_InsertItem(list, &item) >= 0) m_editors.push_back(editor);
	}
}

int CDlgWindowList::GetData()
{
	return TRUE;
}

LPVOID CDlgWindowList::GetHelpIdTable()
{
	return (LPVOID)p_helpids;
}

BOOL CDlgWindowList::OnInitDialog()
{
	const auto hwndDlg = GetHwnd();
	CreateSizeBox();

	RECT rc;
	::GetWindowRect(hwndDlg, &rc);
	m_ptDefaultSize.x = rc.right - rc.left;
	m_ptDefaultSize.y = rc.bottom - rc.top;

	for (int i = 0; i < int(std::size(anchorList)); i++) {
		GetItemClientRect(anchorList[i].id, m_rcItems[i]);
	}

	RestoreSavedBounds(m_pShareData->CommonSettings().m_sOthers.m_rcWindowListDialog);
	SetDialogPosSize();
	OnSize(false);

	const auto hwndList = GetItemHwnd(IDC_LIST_WINDOW);
	RECT rcListView{};
	GetItemClientRect(IDC_LIST_WINDOW, rcListView);

	LV_COLUMN	col;
	col.mask     = LVCF_FMT | LVCF_WIDTH | LVCF_TEXT | LVCF_SUBITEM;
	col.fmt      = LVCFMT_LEFT;
	col.cx       = rcListView.right - rcListView.left - ::GetSystemMetrics(SM_CXVSCROLL) - 10;
	WCHAR szNull[] = L"";
	col.pszText  = szNull;
	col.iSubItem = 0;
	ListView_InsertColumn(hwndList, 0, &col);
	constexpr DWORD styles = LVS_EX_FULLROWSELECT | LVS_EX_CHECKBOXES;
	ListView_SetExtendedListViewStyleEx(hwndList, styles, styles);

	::SetForegroundWindow(hwndDlg);
	::BringWindowToTop(hwndDlg);
	return CDialog::OnInitDialog();
}

BOOL CDlgWindowList::OnDestroy( void )
{
	CDialog::OnDestroy();
	SaveBounds(m_pShareData->EditCommonSettings().m_sOthers.m_rcWindowListDialog);
	return TRUE;
}

BOOL CDlgWindowList::OnSize(bool maximized)
{
	CDialog::OnSize(maximized);

	RECT  rc;
	POINT ptNew;
	::GetWindowRect(GetHwnd(), &rc);
	ptNew.x = rc.right - rc.left;
	ptNew.y = rc.bottom - rc.top;

	for (int i = 0; i < int(std::size(anchorList)); i++) {
		ResizeItem(anchorList[i], m_ptDefaultSize, ptNew, m_rcItems[i]);
	}
	::InvalidateRect(GetHwnd(), nullptr, TRUE);
	return TRUE;
}

BOOL CDlgWindowList::OnMinMaxInfo(MINMAXINFO& limits)
{
	return LimitResize(limits, m_ptDefaultSize, { 3, 3 });
}

BOOL CDlgWindowList::OnActivate(bool active)
{
	if (!active) return FALSE;
	SetData();
	return TRUE;
}
