/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "prop/PropertyPage.h"
#include "CSelectLang.h"
#include "apiwrap/DarkMode.h"
#include "apiwrap/StdControl.h"
#include "util/MessageBoxF.h"
#include "util/shell.h"
#include "util/window.h"
#include <algorithm>

PROPSHEETPAGE PropertyPage::Describe(UINT title, UINT dialog)
{
	m_title = LS(title);
	PROPSHEETPAGE page{};
	page.dwSize = sizeof(page);
	page.dwFlags = PSP_USETITLE | PSP_HASHELP;
	page.hInstance = CSelectLang::getLangRsrcInstance();
	page.pszTemplate = MAKEINTRESOURCE(dialog);
	page.pfnDlgProc = SheetProc;
	page.pszTitle = m_title.c_str();
	page.lParam = cxx::WindowMessage::ToLong(this);
	return page;
}

INT_PTR PropertyPage::ShowSheet(cxx::WindowMessage::Handle parent, UINT caption, UINT error,
	std::span<const PROPSHEETPAGE> pages, int startPage)
{
	if (pages.empty() || pages.size() > MAXPROPPAGES) return -1;
	PROPSHEETHEADER sheet{};
	sheet.dwSize = sizeof(sheet);
	sheet.dwFlags = PSH_NOAPPLYNOW | PSH_PROPSHEETPAGE | PSH_USEPAGELANG;
	sheet.hwndParent = parent;
	sheet.hInstance = CSelectLang::getLangRsrcInstance();
	sheet.pszCaption = LS(caption);
	sheet.nPages = static_cast<UINT>(pages.size());
	sheet.nStartPage = static_cast<UINT>(std::clamp(startPage, 0, static_cast<int>(pages.size()) - 1));
	sheet.ppsp = pages.data();
	const auto result = MyPropertySheet(&sheet);
	if (result == -1) {
		const auto code = ::GetLastError();
		WCHAR* message = nullptr;
		::FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
			nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), reinterpret_cast<LPWSTR>(&message), 0, nullptr);
		PleaseReportToAuthor(nullptr, LS(error), sheet.nStartPage, message ? message : L"");
		if (message) ::LocalFree(message);
	}
	return result;
}

INT_PTR PropertyPage::ShowStandalone(cxx::WindowMessage::Handle parent, UINT dialog)
{
	return ::DialogBoxParam(CSelectLang::getLangRsrcInstance(), MAKEINTRESOURCE(dialog),
		parent, DialogProc, cxx::WindowMessage::ToLong(this));
}

INT_PTR CALLBACK PropertyPage::SheetProc(cxx::WindowMessage::Handle window, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long param)
{
	if (message == WM_INITDIALOG) {
		const auto* descriptor = reinterpret_cast<const PROPSHEETPAGE*>(param);
		if (!descriptor || descriptor->pfnDlgProc != SheetProc) return FALSE;
		param = descriptor->lParam;
	}
	return Dispatch({ window, message, word, param });
}

INT_PTR CALLBACK PropertyPage::DialogProc(cxx::WindowMessage::Handle window, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long param)
{
	// The keyword editor distinguishes its standalone layout during initialization.
	return Dispatch({ window, message, message == WM_INITDIALOG ? IDOK : word, param });
}

INT_PTR PropertyPage::Dispatch(const Event& event)
{
	const auto& [window, message, word, param] = event;
	if (!window || ((message == WM_NOTIFY || message == WM_HELP) && !param)) return FALSE;
	if (message == WM_INITDIALOG) {
		auto* page = reinterpret_cast<PropertyPage*>(param);
		if (!page || page->m_window || ::GetWindowLongPtr(window, DWLP_USER)) return FALSE;
		UpdateDialogFont(window);
		DarkMode::setDarkWndSafe(window);
		::SetLastError(ERROR_SUCCESS);
		if (!::SetWindowLongPtr(window, DWLP_USER, param) && ::GetLastError() != ERROR_SUCCESS) return FALSE;
		page->m_window = window;
		return page->DispatchEvent(event);
	}

	auto* page = reinterpret_cast<PropertyPage*>(::GetWindowLongPtr(window, DWLP_USER));
	if (!page || page->m_window != window) return FALSE;
	if (message == WM_NCDESTROY) {
		::SetWindowLongPtr(window, DWLP_USER, 0);
		page->m_window = nullptr;
	}
	return page->DispatchEvent(event);
}

const NMHDR* PropertyPage::Event::Notification() const noexcept
{
	return message == WM_NOTIFY ? reinterpret_cast<const NMHDR*>(param) : nullptr;
}

INT_PTR PropertyPage::Event::ShowHelp(const DWORD* ids) const
{
	if (message == WM_HELP && param) {
		const auto& help = *reinterpret_cast<const HELPINFO*>(param);
		MyWinHelp(static_cast<cxx::WindowMessage::Handle>(help.hItemHandle),
			HELP_WM_HELP, reinterpret_cast<DWORD_PTR>(ids));
	} else if (message == WM_CONTEXTMENU) {
		MyWinHelp(window, HELP_CONTEXTMENU, reinterpret_cast<DWORD_PTR>(ids));
	} else {
		return FALSE;
	}
	return TRUE;
}

HFONT PropertyPage::SetFontLabel(cxx::WindowMessage::Handle dialog, int control,
	const LOGFONT& font, int pointSize, bool enabled)
{
	const auto label = ::GetDlgItem(dialog, control);
	if (!label) return nullptr;
	if (!enabled) {
		ApiWrap::DlgItem_SetText(dialog, control, L"");
		return nullptr;
	}

	auto preview = font;
	preview.lfHeight = std::max<LONG>(preview.lfHeight, -::DpiPointsToPixels(16));
	const auto handle = ::CreateFontIndirect(&preview);
	if (handle) ::SendMessage(label, WM_SETFONT, cxx::WindowMessage::ToWord(handle), MAKELPARAM(FALSE, 0));

	WCHAR name[80];
	auto_sprintf(name, pointSize % 10 ? L"%s(%.1fpt)" : L"%s(%.0fpt)", font.lfFaceName, double(pointSize) / 10);
	ApiWrap::DlgItem_SetText(dialog, control, name);
	return handle;
}
