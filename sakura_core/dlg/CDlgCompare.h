/*!	@file
	@brief ファイル比較ダイアログボックス

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000, jepro
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CDLGCOMPARE_58A610D8_1E87_4096_96E2_724BEAC310F1_H_
#define SAKURA_CDLGCOMPARE_58A610D8_1E87_4096_96E2_724BEAC310F1_H_
#pragma once

class CDlgCompare;

#include "dlg/CDialog.h"
#include "dlg/ComparisonTargets.h"
/*!
	@brief ファイル比較ダイアログボックス
*/
class CDlgCompare final : public CDialog
{
public:
	/*
	||  Constructors
	*/
	explicit CDlgCompare(bool tile = true);

	/*
	||  Attributes & Operations
	*/
	int DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent, const WCHAR* pszPath,
		cxx::WindowMessage::Handle& selected);	/* モーダルダイアログの表示 */

	[[nodiscard]] bool TileHorizontally() const noexcept { return m_bCompareAndTileHorz; }

protected:
	/*
	||  実装ヘルパ関数
	*/
	BOOL OnBnClicked(int wID) override;
	LPVOID GetHelpIdTable(void) override;	//@@@ 2002.01.18 add

	BOOL OnInitDialog() override;
	BOOL OnDestroy( void ) override;
	BOOL OnSize(bool maximized) override;
	BOOL OnMinMaxInfo(MINMAXINFO& limits) override;

	void SetData( void ) override;	/* ダイアログデータの設定 */
	int GetData( void ) override;	/* ダイアログデータの取得 */

private:
	dialog::ComparisonTargets m_targets;
	std::wstring m_sourcePath;
	cxx::WindowMessage::Handle m_selectedWindow = nullptr;
	bool m_bCompareAndTileHorz;
	POINT			m_ptDefaultSize;
	RECT			m_rcItems[6];
};
#endif /* SAKURA_CDLGCOMPARE_58A610D8_1E87_4096_96E2_724BEAC310F1_H_ */
