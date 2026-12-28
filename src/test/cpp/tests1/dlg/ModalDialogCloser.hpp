/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include "util/design_template.h"

#include <functional>
#include <memory>

namespace dialog {

/*!
 * モーダルダイアログテスト用のクラス
 *
 * WindowsHookを使ってダイアログの初期表示を検出して閉じるようにするもの。
 */
class ModalDialogCloser final : public TSingleInstance<ModalDialogCloser> {
public:
	using Action = std::function<void(cxx::WindowMessage::Handle)>;

	//! ダイアログボックスのウインドウクラス名
	static constexpr auto DIALOG_CLASS = 32770;
	static void CloseDialogByCancel(cxx::WindowMessage::Handle dialog);

	ModalDialogCloser();
	explicit ModalDialogCloser(Action action);
	ModalDialogCloser(const ModalDialogCloser&) = delete;
	ModalDialogCloser& operator=(const ModalDialogCloser&) = delete;
	~ModalDialogCloser() noexcept override = default;

private:
	static LRESULT CALLBACK CBTProc(int code, cxx::WindowMessage::Word word, cxx::WindowMessage::Long param);
	void Observe(int code, cxx::WindowMessage::Handle window, cxx::WindowMessage::Long param);

	// A callback may end this scope. Unhook first and pin the current action
	// across delivery, including any nested destruction or activation.
	std::shared_ptr<const Action> m_action;
	cxx::WindowMessage::Handle m_pending = nullptr;
	cxx::ResourceHolder<&::UnhookWindowsHookEx> m_hook;
};

} // namespace dialog
