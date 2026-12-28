/*!	@file
	@brief 印刷設定ダイアログ

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, YAZAKI
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CDLGPRINTSETTING_CA277796_0DDF_4D2D_92A6_67ACAC460E10_H_
#define SAKURA_CDLGPRINTSETTING_CA277796_0DDF_4D2D_92A6_67ACAC460E10_H_
#pragma once

#include "dlg/CDialog.h"
#include <span>
#include <string_view>
#include "util/window.h"
#include "config/maxdata.h" // MAX_PRINTSETTINGARR
#include "print/CPrint.h" //PRINTSETTING

/*!	印刷設定ダイアログ

	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
*/
class CDlgPrintSetting final : public CDialog
{
public:
	/*
	||  Constructors
	*/

	/*
	||  Attributes & Operations
	*/
	//! Work on private copies. Publish both the selected index and settings only
	//! when the dialog accepted a printable configuration.
	bool DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent, int& current,
		std::span<PRINTSETTING, MAX_PRINTSETTINGARR> settings, int lineNumberColumns);

private:
	bool PopulateSettings();
	void RenameSelectedSetting(int index, std::wstring_view name);
	CFontAutoDeleter m_headerFont;
	CFontAutoDeleter m_footerFont;
	int				m_nCurrentPrintSetting{};
	PRINTSETTING	m_PrintSettingArr[MAX_PRINTSETTINGARR];
	int				m_nLineNumberColumns{};					// 行番号表示する場合の桁数
	bool m_bPrintableLinesAndColumnInvalid = false;

protected:
	/*
	||  実装ヘルパ関数
	*/
	void SetData( void ) override;	/* ダイアログデータの設定 */
	int GetData( void ) override;	/* ダイアログデータの取得 */
	BOOL OnInitDialog() override;
	BOOL OnCbnSelChange(ControlSource control) override;
	BOOL OnBnClicked(int wID) override;
	BOOL OnStnClicked(int wID) override;
	BOOL OnEnChange(ControlSource control) override;
	BOOL OnEnSetFocus(ControlSource control) override;
	BOOL OnEnKillFocus(ControlSource control) override;
	LPVOID GetHelpIdTable(void) override;	//@@@ 2002.01.18 add

	void OnChangeSettingType(BOOL bGetData);	/* 設定のタイプが変わった */
	static int DataCheckAndCorrect(int nCtrlId, int nData);	/* 入力値(数値)のエラーチェックをして正しい値を返す */
	BOOL CalcPrintableLineAndColumn();	/* 行数と桁数を計算 */
	void UpdatePrintableLineAndColumn();	/* 行数と桁数の計算要求 */
	void SetFontName( int idTxt, int idUse, LOGFONT& lf, int nPointSize );	// フォント名/使用ボタンの設定
};
#endif /* SAKURA_CDLGPRINTSETTING_CA277796_0DDF_4D2D_92A6_67ACAC460E10_H_ */
