/*!	@file
	@brief 文字コードセット設定ダイアログボックス

	@author Uchi
	@date 2010/6/14  新規作成
*/
/*
	Copyright (C) 2010, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CDLGSETCHARSET_82E8A81C_64D0_45DE_BECC_4721CCC93FEB_H_
#define SAKURA_CDLGSETCHARSET_82E8A81C_64D0_45DE_BECC_4721CCC93FEB_H_
#pragma once

#include "dlg/CDialog.h"

enum ECodeType : int;

//! 文字コードセット設定ダイアログボックス
class CDlgSetCharSet final : public CDialog
{
public:
	//! Publish the encoding and BOM together only after a confirmed selection.
	bool DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent, ECodeType& code, bool& bom);

private:
	ECodeType m_code{};
	bool m_bom = false;

	BOOL	OnInitDialog() override;
	BOOL	OnBnClicked(int wID) override;
	BOOL	OnCbnSelChange(ControlSource control) override;
	LPVOID	GetHelpIdTable( void ) override;

	void	SetData( void ) override;	/* ダイアログデータの設定 */
	int 	GetData( void ) override;	/* ダイアログデータの取得 */

};
#endif /* SAKURA_CDLGSETCHARSET_82E8A81C_64D0_45DE_BECC_4721CCC93FEB_H_ */
