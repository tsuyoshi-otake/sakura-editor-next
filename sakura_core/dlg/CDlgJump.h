/*!	@file
	@brief 指定行へのジャンプダイアログボックス

	@author Norio Nakatani
	@date 1998/05/31 作成
	@date 1999/12/05 再作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000, jepro
	Copyright (C) 2002, YAZAKI
	Copyright (C) 2018-2026, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#ifndef SAKURA_CDLGJUMP_13AD9DC8_92E0_43AB_81D4_A0FBA28EE2D8_H_
#define SAKURA_CDLGJUMP_13AD9DC8_92E0_43AB_81D4_A0FBA28EE2D8_H_
#pragma once

#include <optional>
#include "dlg/CDialog.h"
#include "cxx/WindowMessage.hpp"

class CEditDoc;
class CEditView;

//! 指定行へのジャンプダイアログボックス
class CDlgJump final : public CDialog
{
public:
	/*
	||  Constructors
	*/
	CDlgJump();
	/*
	||  Attributes & Operations
	*/
	int DoModal(HINSTANCE hInstance, CEditView& source);	/* モーダルダイアログの表示 */

	int			m_nLineNum;		/*!< 行番号 */
	BOOL		m_bPLSQL;		/*!< PL/SQLソースの有効行か */
	int			m_nPLSQL_E1;
	int			m_nPLSQL_E2;
protected:
	/*
	||  実装ヘルパ関数
	*/
	BOOL OnCbnSelChange(ControlSource control) override;
	BOOL OnBnClicked(int wID) override;
	BOOL OnEnSetFocus(ControlSource control) override;
	BOOL OnEnKillFocus(ControlSource control) override;

	LPVOID GetHelpIdTable(void) override;	//@@@ 2002.01.18 add
	void SetData( void ) override;	/* ダイアログデータの設定 */
	int GetData( void ) override;	/* ダイアログデータの取得 */
private:
	// The dialog owns the invocation until the modal call returns. The view
	// pointer is an identity only and must still be resolved by the document.
	struct Invocation final {
		Invocation(CEditDoc& doc, const CEditView& view) noexcept : document(doc), source(&view) {}
		CEditDoc& document;
		const CEditView* const source;
	};
	std::optional<Invocation> m_invocation;
	BOOL m_imeOpenBeforeFocus{};
};

#endif /* SAKURA_CDLGJUMP_13AD9DC8_92E0_43AB_81D4_A0FBA28EE2D8_H_ */
