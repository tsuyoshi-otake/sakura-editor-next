/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"
#include "dlg/ModalDialogCloser.hpp"
#include <sakura/foundation/CallbackBoundary.h>

#include <stdexcept>
#include <system_error>
#include <utility>

namespace dialog {

/*!
 * CBTフックプロシージャ
 *
 * CBT(Computer-Based Training)フックを使ってウインドウイベントを捕捉する。
 */
LRESULT CALLBACK ModalDialogCloser::CBTProc(
	int code, cxx::WindowMessage::Word word, cxx::WindowMessage::Long param)
{
	if (code == HCBT_CREATEWND || code == HCBT_ACTIVATE || code == HCBT_DESTROYWND) {
		if (auto* closer = getInstance()) closer->Observe(code, cxx::WindowMessage::Sender(word), param);
	}
	// CallNextHookEx ignores its hook argument. The action may have unhooked.
	return ::CallNextHookEx(nullptr, code, word, param);
}

void ModalDialogCloser::Observe(
	int code, cxx::WindowMessage::Handle window, cxx::WindowMessage::Long param)
{
	if (!window) return;
	if (code == HCBT_CREATEWND) {
		const auto* created = reinterpret_cast<const CBT_CREATEWNDW*>(param);
		if (created && created->lpcs && IS_INTRESOURCE(created->lpcs->lpszClass)
			&& DIALOG_CLASS == LOWORD(created->lpcs->lpszClass)) {
			m_pending = window;
		}
		return;
	}
	if (window != m_pending) return;
	m_pending = nullptr;
	if (code == HCBT_DESTROYWND) return;
	const auto action = m_action;
	if (!platform::foundation::CallbackBoundary::Try([&] { (*action)(window); })) {
		if (::IsWindow(window)) CloseDialogByCancel(window);
		ADD_FAILURE() << "The modal dialog action threw during activation.";
	}
}

void ModalDialogCloser::CloseDialogByCancel(cxx::WindowMessage::Handle dialog)
{
	cxx::WindowMessage::Send(dialog, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED));
}

ModalDialogCloser::ModalDialogCloser(Action action)
	: m_action(std::make_shared<const Action>(std::move(action)))
{
	if (!*m_action) throw std::invalid_argument("Missing modal dialog action");
	m_hook.reset(::SetWindowsHookExW(WH_CBT, &CBTProc, nullptr, ::GetCurrentThreadId()));
	if (!m_hook) {
		throw std::system_error(static_cast<int>(::GetLastError()), std::system_category(), "SetWindowsHookExW");
	}
}

ModalDialogCloser::ModalDialogCloser()
	: ModalDialogCloser(&CloseDialogByCancel)
{
}

} // namespace dialog
