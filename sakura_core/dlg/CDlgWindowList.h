/*!	@file
	@brief ファイル一覧ダイアログボックス

	@author Moca
	@date 2015.03.07
*/
/*
	Copyright (C) 2015, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CDLGWINDOWLIST_EBED03A4_1BD8_4EEE_93D0_32E8C3A1F5FD_H_
#define SAKURA_CDLGWINDOWLIST_EBED03A4_1BD8_4EEE_93D0_32E8C3A1F5FD_H_
#pragma once

#include "dlg/CDialog.h"
#include "dlg/ComparisonTargets.h"
class CDlgWindowList final : public CDialog
{
public:
	CDlgWindowList();

	int DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent);
protected:
	BOOL	OnBnClicked(int wID) override;
	LPVOID	GetHelpIdTable() override;
	BOOL OnInitDialog() override;
	BOOL OnDestroy( void ) override;
	BOOL OnSize(bool maximized) override;
	BOOL OnMinMaxInfo(MINMAXINFO& limits) override;
	BOOL OnActivate(bool active) override;

	void SetData() override;
	int  GetData() override;

private:
	enum class Action { Save, Close };
	void ApplyToChecked(Action action);
	std::vector<dialog::ListedEditor> m_editors;
	POINT		m_ptDefaultSize;
	RECT		m_rcItems[5];
};
#endif /* SAKURA_CDLGWINDOWLIST_EBED03A4_1BD8_4EEE_93D0_32E8C3A1F5FD_H_ */
