/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "cxx/WindowMessage.hpp"

#include <Windows.h>
#include <array>
#include <cstddef>

namespace remote::window {

// The system builds an empty modal dialog. Both remote pickers create their
// controls in WM_INITDIALOG, and use the same centering and keyboard behavior.
class RemotePickerDialog final {
public:
	//! Invoke the system modal pump with the controller borrowed for this call.
	//! The caller interprets IDOK, cancellation and creation failure.
	template<class Controller>
	[[nodiscard]] static auto Show(cxx::WindowMessage::Handle owner, short width,
		DLGPROC procedure, Controller& controller)
	{
		const RemotePickerDialog dialog(width);
		return ::DialogBoxIndirectParamW(::GetModuleHandleW(nullptr), dialog.Data(), owner,
			procedure, cxx::WindowMessage::ToLong(&controller));
	}

private:
	explicit RemotePickerDialog(short width) noexcept
	{
		m_dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER;
		m_dialog.cx = width;
		m_dialog.cy = 242;
	}

	[[nodiscard]] const DLGTEMPLATE* Data() const noexcept
	{
		// Word-aligned variable fields must immediately follow DLGTEMPLATE.
		static_assert(alignof(RemotePickerDialog) >= alignof(DWORD));
		static_assert(offsetof(RemotePickerDialog, m_fields) == sizeof(DLGTEMPLATE));
		static_assert(sizeof(m_fields) == 3 * sizeof(WORD));
		return &m_dialog;
	}

	alignas(DWORD) DLGTEMPLATE m_dialog{};
	// No menu, default dialog class, empty UTF-16 title.
	std::array<WORD, 3> m_fields{};
};

} // namespace remote::window
