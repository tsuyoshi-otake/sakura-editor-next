/*!	@file
	@brief キャンセルボタンダイアログボックス

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2008, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#include "StdAfx.h"
#include "dlg/CDlgCancel.h"

#include "apiwrap/StdApi.h"

INT_PTR CDlgCancel::DispatchEvent(cxx::WindowMessage::Handle hWnd, UINT wMsg,
	cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	if (m_deferredClose && (wMsg == WM_CLOSE || (m_closeOnPaint && wMsg == WM_PAINT))) {
		// DestroyWindow が同期的に WM_NCDESTROY を送るので、以降は this に触れない。
		::DestroyWindow(hWnd);
		return TRUE;
	}
	if (wMsg == WM_NCDESTROY && m_deferredClose) {
		auto owner = std::move(m_deferredClose);
		CDialog::DispatchEvent(hWnd, wMsg, wParam, lParam);
		return TRUE;
	}
	return CDialog::DispatchEvent(hWnd, wMsg, wParam, lParam);
}

// 生成失敗または既に閉じた場合はここで解放する。表示中なら終端通知まで所有する。
void CDlgCancel::CloseAfterEdit(std::unique_ptr<CDlgCancel> dialog) noexcept
{
	if (!dialog || !dialog->GetHwnd()) return;
	const auto hwnd = dialog->GetHwnd();
	auto* target = dialog.get();
	target->m_deferredClose = std::move(dialog);
	if (!::PostMessageAny(hwnd, WM_CLOSE, 0, 0)) {
		// キューに空きがない場合も、編集が戻った後の再描画で閉じる。
		target->m_closeOnPaint = true;
		::InvalidateRect(hwnd, nullptr, FALSE);
	}
}

cxx::WindowMessage::Handle CDlgCancel::DoModeless(HINSTANCE instance,
	cxx::WindowMessage::Handle parent, int resource)
{
	if (GetHwnd() || m_deferredClose) return nullptr;
	m_cancelRequested = false;
	m_closeOnPaint = false;
	return CDialog::DoModeless(instance, parent, resource, SW_SHOW);
}

BOOL CDlgCancel::OnInitDialog()
{
	const auto icon = ::LoadIconW(nullptr, IDI_ASTERISK);
	cxx::WindowMessage::Send(GetHwnd(), WM_SETICON, ICON_SMALL, icon);
	cxx::WindowMessage::Send(GetHwnd(), WM_SETICON, ICON_BIG, icon);
	return CDialog::OnInitDialog();
}

BOOL CDlgCancel::OnBnClicked(int id)
{
	if (id != IDCANCEL) return FALSE;
	m_cancelRequested = true;
	return TRUE;
}
