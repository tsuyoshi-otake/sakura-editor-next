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
#ifndef SAKURA_CDLGPROFILEMGR_E77A329C_4D06_436A_84E3_01B4D8F34A9A_H_
#define SAKURA_CDLGPROFILEMGR_E77A329C_4D06_436A_84E3_01B4D8F34A9A_H_
#pragma once

#include "dlg/CDialog.h"
#include "_main/CCommandLine.h"
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

class CDlgProfileMgr final : public CDialog
{
public:
	//! コマンドラインだけでプロファイルが確定するか調べる
	static bool TrySelectProfile( CCommandLine* pcCommandLine ) noexcept;

	/*
	||  Constructors
	*/
	CDlgProfileMgr();
	/*
	||  Attributes & Operations
	*/
	int DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent);	/* モーダルダイアログの表示 */

	[[nodiscard]] const wchar_t* SelectedName() const noexcept { return m_strProfileName.c_str(); }

private:
	class Settings {
		friend class CDlgProfileMgr;
		WCHAR m_szDllLanguage[_MAX_PATH]{};
		int m_nDefaultIndex = 0;
		std::vector<std::wstring> m_vProfList;
		bool m_bDefaultSelect = false;
	};
	Settings m_profiles;
	std::wstring m_strProfileName;

	BOOL	OnBnClicked(int wID) override;
	BOOL OnLbnSelChange(ControlSource control) override;

	void	SetData() override;	/* ダイアログデータの設定 */
	void	SetData(int nSelIndex);	/* ダイアログデータの設定 */
	int		GetData() override;	/* ダイアログデータの取得 */
	int		GetData(bool bStart);	/* ダイアログデータの取得 */
	LPVOID	GetHelpIdTable(void) override;

	static bool TransferSettings(Settings& settings, bool write);
	void Commit(Settings next, int selected);
	[[nodiscard]] int SelectedIndex() const;
	[[nodiscard]] bool CanUseName(const wchar_t* name, int skipIndex) const;
	void CreateProf();
	void DeleteProf();
	void RenameProf();
	void CommitRename(int row, const std::wstring& previous, const wchar_t* szText);
};

std::filesystem::path GetProfileMgrFileName();
std::filesystem::path GetProfileDirectory(std::wstring_view name);

[[nodiscard]] std::wstring GetProfileMgrFileName(std::wstring_view name);

#endif /* SAKURA_CDLGPROFILEMGR_E77A329C_4D06_436A_84E3_01B4D8F34A9A_H_ */
