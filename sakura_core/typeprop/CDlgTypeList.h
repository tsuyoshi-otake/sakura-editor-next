/*!	@file
	@brief ファイルタイプ一覧ダイアログ

	@author Norio Nakatani
	@date 1998/12/23 新規作成
	@date 1999/12/05 再作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CDLGTYPELIST_BF7E3CFF_28C8_4424_ACC3_068C04462C86_H_
#define SAKURA_CDLGTYPELIST_BF7E3CFF_28C8_4424_ACC3_068C04462C86_H_
#pragma once

#include <optional>

#include "dlg/CDialog.h"

/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/
/*!
	@brief ファイルタイプ一覧ダイアログ
*/
class CDlgTypeList final : public CDialog
{
public:
	class Selection final {
	public:
		Selection(CTypeConfig type, bool temporary) noexcept : m_type(type), m_temporary(temporary) {}
		[[nodiscard]] CTypeConfig Type() const noexcept { return m_type; }
		[[nodiscard]] bool Temporary() const noexcept { return m_temporary; }

	private:
		CTypeConfig m_type;
		bool m_temporary;
	};

	//! ダイアログの初期値と確定した結果を分け、キャンセル時には結果を返さない。
	[[nodiscard]] std::optional<Selection> DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent,
		CTypeConfig initialType, bool allowTemporary);

protected:
	// 実装ヘルパ関数
	BOOL OnLbnDblclk(int wID) override;
	BOOL OnBnClicked(int wID) override;
	BOOL OnActivate(bool active) override;
	BOOL OnLbnSelChange(ControlSource control) override;
	void SetData() override;	/* ダイアログデータの設定 */
	void SetData(int selIdx);	/* ダイアログデータの設定 */
	LPVOID GetHelpIdTable(void) override;	//@@@ 2002.01.18 add
	bool Import( void );			// 2010/4/12 Uchi
	bool Export( void );			// 2010/4/12 Uchi
	bool InitializeType( void );	// 2010/4/12 Uchi
	bool CopyType();
	bool MoveType(int offset);
	int AppendType();
	bool DelType();
	bool AlertFileAssociation();	// 2011/8/20 syat

private:
	[[nodiscard]] int TypeCount() const noexcept;
	[[nodiscard]] int SelectedType();
	void ChangeFileAssociation(int wID);
	CTypeConfig				m_nSettingType;
	// 関連付け状態
	bool m_bRegistryChecked[ MAX_TYPES ]{};	//レジストリ確認 未／済
	bool m_bExtRMenu[ MAX_TYPES ]{};			//右クリック登録 未／済
	bool m_bExtDblClick[ MAX_TYPES ]{};		//ダブルクリック 未／済
	bool m_bAlertFileAssociation = true;			//関連付け警告の表示フラグ
	bool m_bEnableTempChange = false;				//一時適用の有効化
};
#endif /* SAKURA_CDLGTYPELIST_BF7E3CFF_28C8_4424_ACC3_068C04462C86_H_ */
