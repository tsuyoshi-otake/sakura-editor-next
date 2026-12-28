/*!	@file
	@brief プロファイルマネージャ

	@author Moca
	@date 2013.12.31
*/
/*
	Copyright (C) 2013, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "dlg/CDlgProfileMgr.h"
#include "dlg/CDlgInput1.h"
#include "env/CDataProfile.h"
#include <algorithm>
#include <utility>
#include "util/file.h"
#include "util/shell.h"
#include "util/window.h"
#include "apiwrap/StdControl.h"
#include "CSelectLang.h"
#include "func/Funccode.h"
#include "sakura_rc.h"
#include "sakura.hh"

const DWORD p_helpids[] = {
	IDC_LIST_PROFILE,				HIDC_LIST_PROFILE,				//プロファイル一覧
	IDC_CHECK_PROF_DEFSTART,		HIDC_CHECK_PROF_DEFSTART,		//デフォルト設定にして起動
	IDOK,							HIDOK_PROFILEMGR,				//起動
	IDCANCEL,						HIDCANCEL_PROFILEMGR,			//キャンセル
	IDC_BUTTON_HELP,				HIDC_PROFILEMGR_BUTTON_HELP,	//ヘルプ
	IDC_BUTTON_PROF_CREATE,			HIDC_BUTTON_PROF_CREATE,		//新規作成
	IDC_BUTTON_PROF_RENAME,			HIDC_BUTTON_PROF_RENAME,		//名前変更
	IDC_BUTTON_PROF_DELETE,			HIDC_BUTTON_PROF_DELETE,		//削除
	IDC_BUTTON_PROF_DEFSET,			HIDC_BUTTON_PROF_DEFSET,		//デフォルト設定
	IDC_BUTTON_PROF_DEFCLEAR,		HIDC_BUTTON_PROF_DEFCLEAR,		//デフォルト解除
	0, 0
};

//! コマンドラインだけでプロファイルが確定するか調べる
bool CDlgProfileMgr::TrySelectProfile( CCommandLine* pcCommandLine ) noexcept
{
	Settings settings;
	const bool bSettingLoaded = TransferSettings(settings, false);

	bool bDialog;
	if( pcCommandLine->IsProfileMgr() ){		// コマンドラインでプロファイルマネージャの表示が指定されている
		bDialog = true;
	}else if( pcCommandLine->IsSetProfile() ){	// コマンドラインでプロファイル名が指定されている
		bDialog = false;
	}else if( !bSettingLoaded ){				// プロファイル設定がなかった
		bDialog = false;
	}else if( 0 < settings.m_nDefaultIndex && settings.m_nDefaultIndex <= static_cast<int>(settings.m_vProfList.size()) ){
		// プロファイル設定のデフォルトインデックス値から該当のプロファイル名が指定されたものとして動作する
		pcCommandLine->SetProfileName( settings.m_vProfList[settings.m_nDefaultIndex - 1].c_str() );
		bDialog = false;
	}else{
		// プロファイル設定のデフォルトインデックス値が不正なのでプロファイルマネージャを表示して設定更新を促す
		bDialog = true;
	}
	if( bDialog ){
		if( bSettingLoaded ){
			// 設定が読めた場合のみ、日本語以外の設定言語を適用する
			CSelectLang::ChangeLang( settings.m_szDllLanguage );
		}
	}
	return !bDialog;
}

CDlgProfileMgr::CDlgProfileMgr()
: CDialog(false, false)
{
	return;
}

/*! モーダルダイアログの表示 */
int CDlgProfileMgr::DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent)
{
	if (GetHwnd()) return FALSE;
	m_strProfileName.clear();
	return CDialog::DoModal(hInstance, hwndParent, IDD_PROFILEMGR) == TRUE;
}

/*!
	@brief プロファイルマネージャ設定ファイルパスを取得する
 */
std::filesystem::path GetProfileMgrFileName()
{
	auto privateIniPath = GetIniFileName();
	if (const auto* pCommandLine = CCommandLine::getInstance(); pCommandLine->IsSetProfile() && *pCommandLine->GetProfileName()) {
		auto filename = privateIniPath.filename();
		privateIniPath = privateIniPath.parent_path().parent_path().append(filename.c_str());
	}
	return privateIniPath.replace_extension().concat(L"_prof.ini");
}

/*!
	指定したプロファイルの設定保存先ディレクトリを取得する
 */
std::filesystem::path GetProfileDirectory(std::wstring_view name)
{
	auto privateIniDir = GetIniFileName().parent_path();
	if (const auto profileName = GetProfileName(); *profileName) {
		privateIniDir = privateIniDir.parent_path();
	}
	return privateIniDir.append(name).append(L"a.txt").remove_filename();
}

/*!
	既存コード互換用関数
	指定したプロファイルの設定保存先ディレクトリを返す。
 */
[[nodiscard]] std::wstring GetProfileMgrFileName(std::wstring_view name)
{
	return GetProfileDirectory(name);
}

/*! ダイアログデータの設定 */
void CDlgProfileMgr::SetData()
{
	SetData( -1 );
}

void CDlgProfileMgr::SetData( int nSelIndex )
{
	const auto list = GetItemHwnd(IDC_LIST_PROFILE);
	if (!list) return;
	ApiWrap::List_ResetContent(list);
	m_profiles = {};
	TransferSettings(m_profiles, false);
	CTextWidthCalc width(list);
	width.SetDefaultExtend(CTextWidthCalc::WIDTH_MARGIN_SCROLLBER);
	// Keep the marker and the default entry out of persisted names.
	const int count = static_cast<int>(m_profiles.m_vProfList.size());
	for (int index = 0; index <= count; ++index) {
		std::wstring label = index ? m_profiles.m_vProfList[index - 1] : L"(default)";
		if (m_profiles.m_nDefaultIndex == index) label += L"*";
		if (ApiWrap::List_AddString(list, label.c_str()) != index) {
			CloseDialog(FALSE);
			return;
		}
		width.SetTextWidthIfMax(label.c_str());
	}
	ApiWrap::List_SetHorizontalExtent(list, width.GetCx());
	if (nSelIndex == -1) nSelIndex = m_profiles.m_nDefaultIndex;
	if (nSelIndex < 0 || nSelIndex > count) nSelIndex = 0;
	ApiWrap::List_SetCurSel(list, nSelIndex);
	DlgItem_Enable(GetHwnd(), IDC_BUTTON_PROF_DELETE, nSelIndex > 0);
	DlgItem_Enable(GetHwnd(), IDC_BUTTON_PROF_RENAME, nSelIndex > 0);
	DlgItem_Enable(GetHwnd(), IDC_BUTTON_PROF_DEFCLEAR, m_profiles.m_nDefaultIndex != -1);
	CheckDlgButtonBool(GetHwnd(), IDC_CHECK_PROF_DEFSTART, m_profiles.m_bDefaultSelect);
}

int CDlgProfileMgr::SelectedIndex() const
{
	const auto list = GetItemHwnd(IDC_LIST_PROFILE);
	if (!list) return LB_ERR;
	const int row = ApiWrap::List_GetCurSel(list);
	const int count = static_cast<int>(m_profiles.m_vProfList.size());
	if (row < 0 || row > count || ApiWrap::List_GetCount(list) != count + 1) return LB_ERR;
	return row;
}

int CDlgProfileMgr::GetData()
{
	return GetData(true);
}

int CDlgProfileMgr::GetData(bool start)
{
	const int row = SelectedIndex();
	if (row == LB_ERR) return FALSE;
	if (start) {
		if (row && m_profiles.m_vProfList[row - 1].size() >= _MAX_PATH) return FALSE;
		m_strProfileName = row ? m_profiles.m_vProfList[row - 1] : L"";
	}
	const bool select = IsDlgButtonCheckedBool(GetHwnd(), IDC_CHECK_PROF_DEFSTART);
	if (m_profiles.m_bDefaultSelect != select || (select && start)) {
		auto next = m_profiles;
		if (select && start) next.m_nDefaultIndex = row;
		Commit(std::move(next), row);
	}
	return TRUE;
}

BOOL CDlgProfileMgr::OnBnClicked( int wID )
{
	switch( wID ){
	case IDC_BUTTON_PROF_CREATE:
		CreateProf();
		break;

	case IDC_BUTTON_PROF_RENAME:
		RenameProf();
		break;

	case IDC_BUTTON_PROF_DELETE:
		DeleteProf();
		break;

	case IDC_BUTTON_PROF_DEFSET:
	case IDC_BUTTON_PROF_DEFCLEAR: {
		const int row = SelectedIndex();
		if (row == LB_ERR) return TRUE;
		auto next = m_profiles;
		next.m_nDefaultIndex = wID == IDC_BUTTON_PROF_DEFSET ? row : -1;
		Commit(std::move(next), row);
		return TRUE;
	}

	case IDC_BUTTON_HELP:
		/* 「検索」のヘルプ */
		MyWinHelp( GetHwnd(), HELP_CONTEXT, ::FuncID_To_HelpContextID(F_PROFILEMGR) );
		break;

	case IDOK:
		CloseDialog(GetData());
		return TRUE;
	case IDCANCEL:
		GetData(false);
		CloseDialog( 0 );
		return TRUE;
	default:
		break;
	}
	return FALSE;
}

BOOL CDlgProfileMgr::OnLbnSelChange(ControlSource control)
{
	if (control.id != IDC_LIST_PROFILE || control.sender != GetItemHwnd(control.id)) return FALSE;
	const bool editable = SelectedIndex() > 0;
	DlgItem_Enable(GetHwnd(), IDC_BUTTON_PROF_DELETE, editable);
	DlgItem_Enable(GetHwnd(), IDC_BUTTON_PROF_RENAME, editable);
	return TRUE;
}

void CDlgProfileMgr::Commit(Settings next, int selected)
{
	next.m_bDefaultSelect = IsDlgButtonCheckedBool(GetHwnd(), IDC_CHECK_PROF_DEFSTART);
	if (!TransferSettings(next, true)) ErrorMessage(GetHwnd(), LS(STR_DLGPROFILE_ERR_WRITE));
	// Always redisplay the persisted values, including after a write failure.
	SetData(selected);
}

bool CDlgProfileMgr::CanUseName(const wchar_t* name, int skipIndex) const
{
	const std::wstring_view candidate(name);
	if (candidate.empty()) return false;
	if (candidate == L".." || candidate.find_first_of(L"/\\*?<>&|:\"'\t") != candidate.npos) {
		ErrorMessage(GetHwnd(), LS(STR_DLGPROFILE_ERR_INVALID_CHAR));
		return false;
	}
	const int count = static_cast<int>(m_profiles.m_vProfList.size());
	for (int i = 0; i <= count; ++i) {
		if (i == skipIndex) continue;
		const auto* existing = i ? m_profiles.m_vProfList[i - 1].c_str() : L"(default)";
		if (wmemicmp(name, existing) == 0) {
			ErrorMessage(GetHwnd(), LS(STR_DLGPROFILE_ERR_ALREADY));
			return false;
		}
	}
	return true;
}

void CDlgProfileMgr::CreateProf()
{
	CDlgInput1 cDlgInput1;
	int max_size = _MAX_PATH;
	WCHAR szText[_MAX_PATH];
	std::wstring strTitle = LS(STR_DLGPROFILE_NEW_PROF_TITLE);
	std::wstring strMessage = LS(STR_DLGPROFILE_NEW_PROF_MSG);
	szText[0] = L'\0';
	if( !cDlgInput1.DoModal(::GetModuleHandle(nullptr), GetHwnd(), strTitle.c_str(), strMessage.c_str(), max_size - 1, szText) ){
		return;
	}
	const int selected = SelectedIndex();
	if (selected == LB_ERR || !CanUseName(szText, -1)) return;
	std::wstring strProfDir = GetProfileMgrFileName(szText);
	if( IsFileExists(strProfDir.c_str(), true) ){
		ErrorMessage( GetHwnd(), LS(STR_DLGPROFILE_ERR_FILE) );
		return;
	}

	auto next = m_profiles;
	next.m_vProfList.emplace_back(szText);
	Commit(std::move(next), selected);
}

void CDlgProfileMgr::DeleteProf()
{
	const int row = SelectedIndex();
	if (row <= 0) return;
	auto next = m_profiles;
	next.m_vProfList.erase(next.m_vProfList.begin() + row - 1);
	if (next.m_nDefaultIndex == row) next.m_nDefaultIndex = -1;
	else if (next.m_nDefaultIndex > row) --next.m_nDefaultIndex;
	const int selected = std::min(row, static_cast<int>(next.m_vProfList.size()));
	Commit(std::move(next), selected);
}

void CDlgProfileMgr::RenameProf()
{
	const int row = SelectedIndex();
	if (row <= 0) return;
	const auto previous = m_profiles.m_vProfList[row - 1];
	WCHAR szText[_MAX_PATH]{};
	if (previous.size() >= std::size(szText)) return;
	wcscpy_s(szText, previous.c_str());
	const std::wstring title = LS(STR_DLGPROFILE_RENAME_TITLE);
	const std::wstring message = LS(STR_DLGPROFILE_RENAME_MSG);
	CDlgInput1 input;
	if (!input.DoModal(::GetModuleHandle(nullptr), GetHwnd(), title.c_str(), message.c_str(),
		std::size(szText) - 1, szText)) return;
	CommitRename(row, previous, szText);
}

void CDlgProfileMgr::CommitRename(int row, const std::wstring& previous, const wchar_t* szText)
{
	// 名前入力中に対象が変わっていないことを確認してからディレクトリを変更する。
	if (row != SelectedIndex() || previous != m_profiles.m_vProfList[row - 1]
		|| previous == szText || !CanUseName(szText, row)) return;
	std::wstring strProfDirOld = GetProfileMgrFileName(previous);
	std::wstring strProfDir = GetProfileMgrFileName(szText);
	if( IsFileExists(strProfDirOld.c_str(), false) ){
		if( !IsFileExists(strProfDirOld.c_str(), true) ){
			// プロファイル名はディレクトリ
			if( FALSE == ::MoveFile( strProfDirOld.c_str(), strProfDir.c_str() ) ){
				ErrorMessage( GetHwnd(), LS(STR_DLGPROFILE_ERR_RENAME) );
				return;
			}
		}else{
			// 旧プロファイル名はファイルだったので新規プロファイルとして作成確認
			if( IsFileExists(strProfDir.c_str(), true) ){
				ErrorMessage( GetHwnd(), LS(STR_DLGPROFILE_ERR_FILE) );
				return;
			}
		}
	}
	auto next = m_profiles;
	next.m_vProfList[row - 1] = szText;
	Commit(std::move(next), row);
}

bool CDlgProfileMgr::TransferSettings(Settings& settings, bool bWrite)
{
	CDataProfile cProf;
	if( bWrite ){
		cProf.SetWritingMode();
	}else{
		cProf.SetReadingMode();
	}
	std::wstring strIniName = GetProfileMgrFileName();
	if( !bWrite ){
		if( !cProf.ReadProfile( strIniName.c_str() ) ){
			return false;
		}
	}
	int nCount = (int)settings.m_vProfList.size();
	const wchar_t* const pSection = L"Profile";
	cProf.IOProfileData(pSection , L"nCount", nCount );
	for(int i = 0; i < nCount; i++){
		wchar_t szKey[64];
		std::wstring strProfName;
		_swprintf( szKey, L"P[%d]", i + 1 ); // 1開始
		if( bWrite ){
			strProfName = settings.m_vProfList[i];
			cProf.IOProfileData( pSection, szKey, strProfName );
		}else{
			cProf.IOProfileData( pSection, szKey, strProfName );
			settings.m_vProfList.push_back( strProfName );
		}
	}
	cProf.IOProfileData( pSection, L"nDefaultIndex", settings.m_nDefaultIndex );
	if( nCount < settings.m_nDefaultIndex ){
		settings.m_nDefaultIndex = -1;
	}
	if( settings.m_nDefaultIndex < -1 ){
		settings.m_nDefaultIndex = -1;
	}
	cProf.IOProfileData(pSection, L"szDllLanguage", StringBufferW(settings.m_szDllLanguage));
	cProf.IOProfileData( pSection, L"bDefaultSelect", settings.m_bDefaultSelect );

	if( bWrite ){
		if( !cProf.WriteProfile( strIniName.c_str(), L"Sakura Profile ini" ) ){
			return false;
		}
	}
	return true;
}

LPVOID CDlgProfileMgr::GetHelpIdTable(void)
{
	return (LPVOID)p_helpids;
}
