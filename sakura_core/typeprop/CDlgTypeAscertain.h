/*!	@file
	@brief タイプ別設定インポート確認ダイアログ

	@author Uchi
	@date 2010/4/17 新規作成
*/
/*
	Copyright (C) 2010, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CDLGTYPEASCERTAIN_7000A035_D26C_4FB2_AE75_6A63F3F806B9_H_
#define SAKURA_CDLGTYPEASCERTAIN_7000A035_D26C_4FB2_AE75_6A63F3F806B9_H_
#pragma once

#include <optional>
#include <string>
#include <utility>

#include "dlg/CDialog.h"
/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/
/*!
	@brief ファイルタイプ一覧ダイアログ
*/
class CDlgTypeAscertain final : public CDialog
{
public:
	class Selection final {
	public:
		Selection(int colorType, std::wstring colorFile, bool addType)
			: m_colorType(colorType), m_colorFile(std::move(colorFile)), m_addType(addType) {}
		[[nodiscard]] int ColorType() const noexcept { return m_colorType; }
		[[nodiscard]] const std::wstring& ColorFile() const noexcept { return m_colorFile; }
		[[nodiscard]] bool AddType() const noexcept { return m_addType; }

	private:
		int m_colorType;           //!< 文書種類(カラーコピー用)
		std::wstring m_colorFile;  //!< 色設定ファイル名
		bool m_addType;            //!< タイプを追加する
	};

	CDlgTypeAscertain(std::wstring importFile, std::wstring targetName, std::wstring fileTypeName);
	[[nodiscard]] std::optional<Selection> DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent);

protected:
	// 実装ヘルパ関数
	BOOL OnBnClicked(int wID) override;
	void SetData() override;	/* ダイアログデータの設定 */
	LPVOID GetHelpIdTable(void) override;

private:
	const std::wstring m_importFile;
	const std::wstring m_targetName;
	const std::wstring m_fileTypeName;
	std::optional<Selection> m_selection;
};
#endif /* SAKURA_CDLGTYPEASCERTAIN_7000A035_D26C_4FB2_AE75_6A63F3F806B9_H_ */
