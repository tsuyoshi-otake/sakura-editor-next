/*!	@file
	@brief キャンセルボタンダイアログ

	@author Norio Nakatani
	@date 1998/09/09 作成
    @date 1999/12/02 再作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2008, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CDLGCANCEL_D62561A1_41F6_4904_99B0_18EE33734269_H_
#define SAKURA_CDLGCANCEL_D62561A1_41F6_4904_99B0_18EE33734269_H_
#pragma once

#include <memory>
#include "cxx/WindowMessage.hpp"
#include "dlg/CDialog.h"

/*!
	@brief キャンセルボタンダイアログ
*/
class CDlgCancel : public CDialog
{
public:
	cxx::WindowMessage::Handle DoModeless(HINSTANCE instance, cxx::WindowMessage::Handle parent, int resource);
	[[nodiscard]] bool IsCanceled() const noexcept { return m_cancelRequested; }
	INT_PTR DispatchEvent(cxx::WindowMessage::Handle dialog, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long value) override;
	static void CloseAfterEdit(std::unique_ptr<CDlgCancel> dialog) noexcept;

private:
	// Cancellation signals the running operation. It owns the close decision.
	bool m_cancelRequested = false;
	std::unique_ptr<CDlgCancel> m_deferredClose;
	bool m_closeOnPaint = false;

protected:
	/*
	||  実装ヘルパ関数
	*/
	BOOL OnInitDialog() override;
	BOOL OnBnClicked(int wID) override;
};
#endif /* SAKURA_CDLGCANCEL_D62561A1_41F6_4904_99B0_18EE33734269_H_ */
