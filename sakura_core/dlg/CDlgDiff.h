/*!	@file
	@brief DIFF差分表示ダイアログボックス

	@author MIK
	@date 2002.5.27
*/
/*
	Copyright (C) 2002, MIK
	Copyright (C) 2004, genta
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CDLGDIFF_57739DBD_0797_4F83_9DB0_F4D51A54157F_H_
#define SAKURA_CDLGDIFF_57739DBD_0797_4F83_9DB0_F4D51A54157F_H_
#pragma once

#include "dlg/CDialog.h"
#include "dlg/ComparisonTargets.h"
#include "basis/CMyString.h"
#include "charset/charset.h"

class CDlgDiff;

/*!
	@brief DIFF差分表示ダイアログボックス
*/
//	Feb. 28, 2004 genta 最後に選択されていた番号を保存する
class CDlgDiff final : public CDialog
{
public:
	/*
	||  Constructors
	*/
	CDlgDiff();

	/*
	||  Attributes & Operations
	*/
	int DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent, const WCHAR* pszPath);	/* モーダルダイアログの表示 */

	[[nodiscard]] const EditInfo& Destination() const noexcept { return m_destination; }
	[[nodiscard]] cxx::WindowMessage::Handle DestinationWindow() const noexcept { return m_window; }
	[[nodiscard]] int Options() const noexcept { return m_nDiffFlgOpt; }

protected:
	/*
	||  実装ヘルパ関数
	*/
	BOOL	OnBnClicked(int wID) override;
	BOOL	OnLbnSelChange(ControlSource control) override;
	BOOL	OnLbnDblclk( int wID ) override;
	BOOL	OnEnChange(ControlSource control) override;
	LPVOID	GetHelpIdTable(void) override;
	BOOL OnInitDialog() override;
	BOOL OnDestroy( void ) override;
	BOOL OnSize(bool maximized) override;
	BOOL OnMinMaxInfo(MINMAXINFO& limits) override;

	void	SetData( void ) override;	/* ダイアログデータの設定 */
	int		GetData( void ) override;	/* ダイアログデータの取得 */

private:
	[[nodiscard]] bool CommitSelectedEditor(cxx::WindowMessage::Handle list,
		cxx::WindowMessage::Handle window, const EditInfo& info);

	int			m_nIndexSave = 0;		// 最後に選択されていた番号
	POINT		m_ptDefaultSize = {-1, -1};
	RECT		m_rcItems[22];

	dialog::ComparisonTargets m_targets;
	SFilePath m_szFile1;
	SFilePath m_szFile2;
	EditInfo m_destination;
	cxx::WindowMessage::Handle m_window = nullptr;
	int m_nDiffFlgOpt = 0;
};
#endif /* SAKURA_CDLGDIFF_57739DBD_0797_4F83_9DB0_F4D51A54157F_H_ */
