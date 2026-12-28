/*! @file
	@brief Native modal quick-pick and input-box UI
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "cxx/WindowMessage.hpp"
#include "workbench/quickinput/QuickInputTypes.h"

#include <Windows.h>

class CQuickInputDialog final {
public:
	explicit CQuickInputDialog(SQuickInputRequest request) noexcept;
	CQuickInputDialog(const CQuickInputDialog&) = delete;
	CQuickInputDialog& operator=(const CQuickInputDialog&) = delete;
	[[nodiscard]] SQuickInputCompletion DoModal(cxx::WindowMessage::Handle parent) noexcept;
	static LRESULT CALLBACK WindowProcedure(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam) noexcept;

private:
	LRESULT HandleMessage(UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);
	bool Create(cxx::WindowMessage::Handle parent) noexcept;
	void Layout(int width, int height) noexcept;
	[[nodiscard]] std::optional<SQuickInputCompletion> ReadAnswer() const;
	void Complete(SQuickInputCompletion result) noexcept;

	const SQuickInputRequest m_request;
	std::optional<SQuickInputCompletion> m_completion;
	bool m_running = false;
	cxx::WindowMessage::Handle m_window = nullptr;
	cxx::WindowMessage::Handle m_prompt = nullptr;
	cxx::WindowMessage::Handle m_input = nullptr;
	cxx::WindowMessage::Handle m_ok = nullptr;
	cxx::WindowMessage::Handle m_cancel = nullptr;
};
