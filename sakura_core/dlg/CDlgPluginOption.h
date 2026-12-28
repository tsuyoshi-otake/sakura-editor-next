/*!	@file
	@brief プラグイン設定ダイアログボックス

	@author Uchi
	@date 2010/3/22
*/
/*
	Copyright (C) 2010, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CDLGPLUGINOPTION_AF75E03E_99DB_4AEF_93AF_BFF669310DE6_H_
#define SAKURA_CDLGPLUGINOPTION_AF75E03E_99DB_4AEF_93AF_BFF669310DE6_H_
#pragma once

#include "dlg/CDialog.h"
#include "plugin/CPluginManager.h"

class CDataProfile;
class CPropPlugin;

/*!	@brief 「プラグイン設定」ダイアログ

	共通設定のプラグイン設定で，指定プラグインのオプションを設定するために
	使用されるダイアログボックス
*/

class CDlgPluginOption final : public CDialog
{
public:
	//! The property page outlives the modal dialog. The plugin itself may be
	//! unloaded while processing window messages, so option definitions are copied.
	explicit CDlgPluginOption(CPropPlugin& owner) noexcept : m_owner(owner) {}
	bool EditPluginOptions(HINSTANCE instance, cxx::WindowMessage::Handle parent, int pluginId);

private:
	using CDialog::DoModal;
	bool CanSave() const;
	bool WriteOptionsIfCurrent(CDataProfile& profile) const;
	bool HasRow(int row) const noexcept;
	void ShowEditor(int id, bool show);
	[[nodiscard]] int EditorFor(int row) const;
	BOOL	OnInitDialog() override;
	BOOL	OnBnClicked(int wID) override;
	BOOL	OnNotify(NMHDR* pNMHDR) override;
	BOOL	OnCbnSelChange(ControlSource control) override;
	BOOL	OnEnChange(ControlSource control) override;
	BOOL	OnActivate(bool active) override;
	LPVOID	GetHelpIdTable( void ) override;

	void	SetData( void ) override;	/* ダイアログデータの設定 */
	int		GetData( void ) override;	/* ダイアログデータの取得 */

	void	ChangeListPosition( void );					// 編集領域をリストビューに合せて切替える
	void	MoveFocusToEdit( void );					// 編集領域にフォーカスを移す
	void	SetToEdit(int iLine);
	void	SetFromEdit(int iLine);
	void	SelectEdit(int IDCenable);							// 編集領域の切り替え
	static void SepSelect(const std::wstring& sTrg, std::wstring* spView, std::wstring* spValue);	// 選択用文字列分解
	void	SelectDirectory( int iLine );				// ディレクトリを選択する

	CPropPlugin& m_owner;
	std::vector<CPluginOption> m_options;
	std::wstring m_pluginName;
	std::wstring m_pluginKey;
	std::wstring m_optionPath;
	std::wstring m_sReadMeName;
	int m_pluginId = -1;
	int m_Line = -1;
};
#endif /* SAKURA_CDLGPLUGINOPTION_AF75E03E_99DB_4AEF_93AF_BFF669310DE6_H_ */
