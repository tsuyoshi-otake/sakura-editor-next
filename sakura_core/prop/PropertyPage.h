/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "cxx/WindowMessage.hpp"
#include <prsht.h>
#include <span>
#include <string>

//! A sheet borrows each page until the modal call returns. The dialog never owns the page.
class PropertyPage {
public:
	PropertyPage() = default;
	PropertyPage(const PropertyPage&) = delete;
	PropertyPage& operator=(const PropertyPage&) = delete;
	virtual ~PropertyPage() = default;

	[[nodiscard]] PROPSHEETPAGE Describe(UINT title, UINT dialog);
	[[nodiscard]] static INT_PTR ShowSheet(cxx::WindowMessage::Handle parent,
		UINT caption, UINT error, std::span<const PROPSHEETPAGE> pages, int startPage);

protected:
	struct Event final {
		constexpr Event(cxx::WindowMessage::Handle target, UINT code, cxx::WindowMessage::Word wParam,
			cxx::WindowMessage::Long lParam) noexcept
			: window(target), message(code), word(wParam), param(lParam) {}
		const cxx::WindowMessage::Handle window;
		const UINT message;
		const cxx::WindowMessage::Word word;
		const cxx::WindowMessage::Long param;

		//! The bridge rejects a missing notification payload before dispatch.
		[[nodiscard]] const NMHDR* Notification() const noexcept;
		[[nodiscard]] INT_PTR ShowHelp(const DWORD* ids) const;
	};
	//! Returns the font selected into the control. The page releases it at WM_DESTROY.
	[[nodiscard]] static HFONT SetFontLabel(cxx::WindowMessage::Handle dialog, int control,
		const LOGFONT& font, int pointSize, bool enabled = true);
	[[nodiscard]] INT_PTR ShowStandalone(cxx::WindowMessage::Handle parent, UINT dialog);

private:
	virtual INT_PTR DispatchEvent(const Event& event) = 0;
	static INT_PTR CALLBACK SheetProc(cxx::WindowMessage::Handle window, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long param);
	static INT_PTR CALLBACK DialogProc(cxx::WindowMessage::Handle window, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long param);
	static INT_PTR Dispatch(const Event& event);

	std::wstring m_title;
	cxx::WindowMessage::Handle m_window = nullptr;
};
