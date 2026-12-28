/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/quickinput/CQuickInputDialog.h"
#include "CSelectLang.h"
#include "sakura_rc.h"

#include <algorithm>
#include <string>
#include <vector>

using platform::foundation::CallbackBoundary;

namespace {

constexpr wchar_t kWindowClass[] = L"SakuraQuickInput";
constexpr int kInputControl = 100;

int Scale(cxx::WindowMessage::Handle window, int value) noexcept
{
	const UINT dpi = window ? ::GetDpiForWindow(window) : USER_DEFAULT_SCREEN_DPI;
	return ::MulDiv(value, static_cast<int>(dpi ? dpi : USER_DEFAULT_SCREEN_DPI), USER_DEFAULT_SCREEN_DPI);
}

void SetControlFont(cxx::WindowMessage::Handle control) noexcept
{
	if (control) cxx::WindowMessage::Send<void>(control, WM_SETFONT, ::GetStockObject(DEFAULT_GUI_FONT), TRUE);
}

bool EnsureWindowClass(HINSTANCE instance) noexcept
{
	WNDCLASSEXW existing{};
	existing.cbSize = sizeof(existing);
	if (::GetClassInfoExW(instance, kWindowClass, &existing)) return true;
	WNDCLASSEXW windowClass{};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.style = CS_DBLCLKS;
	windowClass.lpfnWndProc = CQuickInputDialog::WindowProcedure;
	windowClass.hInstance = instance;
	windowClass.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
	windowClass.lpszClassName = kWindowClass;
	return ::RegisterClassExW(&windowClass) != 0 || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

} // namespace

CQuickInputDialog::CQuickInputDialog(SQuickInputRequest request) noexcept
	: m_request(std::move(request))
{
}

SQuickInputCompletion CQuickInputDialog::DoModal(cxx::WindowMessage::Handle parent) noexcept
{
	if (!parent || !::IsWindow(parent)) return SQuickInputCompletion::HostLost();
	if (m_running) return SQuickInputCompletion::Overloaded();
	m_running = true;
	m_completion.reset();
	if (!Create(parent)) {
		m_running = false;
		return SQuickInputCompletion::Overloaded();
	}
	const BOOL parentWasEnabled = ::IsWindowEnabled(parent);
	if (parentWasEnabled) ::EnableWindow(parent, FALSE);
	::ShowWindow(m_window, SW_SHOW);
	MSG message{};
	bool sawQuit = false;
	while (m_window && ::IsWindow(m_window)) {
		const BOOL read = ::GetMessageW(&message, nullptr, 0, 0);
		if (read <= 0) {
			sawQuit = read == 0;
			break;
		}
		if (!m_window || !::IsDialogMessageW(m_window, &message)) {
			::TranslateMessage(&message);
			::DispatchMessageW(&message);
		}
	}
	// WM_QUIT and GetMessage errors also leave the modal loop. No HWND may
	// retain a pointer to this stack-owned dialog once DoModal returns.
	if (m_window) Complete(SQuickInputCompletion::Cancelled());
	if (parentWasEnabled && ::IsWindow(parent)) {
		::EnableWindow(parent, TRUE);
		::SetActiveWindow(parent);
	}
	if (sawQuit) ::PostQuitMessage(static_cast<int>(message.wParam));
	m_running = false;
	return m_completion ? std::move(*m_completion) : SQuickInputCompletion::Cancelled();
}

bool CQuickInputDialog::Create(cxx::WindowMessage::Handle parent) noexcept
{
	const auto instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(parent, GWLP_HINSTANCE));
	if (!EnsureWindowClass(instance)) return false;
	RECT parentRect{};
	::GetWindowRect(parent, &parentRect);
	const int width = Scale(parent, 560);
	const int height = Scale(parent, m_request.IsPicker() ? 410 : 190);
	const int x = parentRect.left + std::max(0L, (parentRect.right - parentRect.left - width) / 2);
	const int y = parentRect.top + std::max(0L, (parentRect.bottom - parentRect.top - height) / 3);
	const wchar_t* title = m_request.Title().empty() ? L"Sakura Editor NEXT" : m_request.Title().c_str();
	const auto created = ::CreateWindowExW(
		WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT,
		kWindowClass, title, WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
		x, y, width, height, parent, nullptr, instance, this);
	return created && created == m_window;
}

LRESULT CALLBACK CQuickInputDialog::WindowProcedure(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam) noexcept
{
	auto* self = reinterpret_cast<CQuickInputDialog*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
	if (message == WM_NCCREATE) {
		const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
		self = create ? static_cast<CQuickInputDialog*>(create->lpCreateParams) : nullptr;
		if (!self || !self->m_running || self->m_window) return FALSE;
		::SetLastError(ERROR_SUCCESS);
		if (!::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self))
			&& ::GetLastError() != ERROR_SUCCESS) return FALSE;
		self->m_window = window;
	}
	if (!self) return ::DefWindowProcW(window, message, wParam, lParam);
	if (message == WM_NCDESTROY) {
		::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
		self->m_window = self->m_prompt = self->m_input = self->m_ok = self->m_cancel = nullptr;
		return ::DefWindowProcW(window, message, wParam, lParam);
	}
	return CallbackBoundary::Invoke(
		[&] { return self->HandleMessage(message, wParam, lParam); },
		[&]() noexcept -> LRESULT {
			if (message == WM_CREATE) return -1;
			self->Complete(SQuickInputCompletion::Overloaded());
			return 0;
		});
}

LRESULT CQuickInputDialog::HandleMessage(UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	switch (message) {
	case WM_CREATE: {
		const auto instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(m_window, GWLP_HINSTANCE));
		m_prompt = ::CreateWindowExW(0, L"STATIC", m_request.Placeholder().c_str(), WS_CHILD | WS_VISIBLE,
			0, 0, 0, 0, m_window, nullptr, instance, nullptr);
		if (m_request.IsPicker()) {
			DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOINTEGRALHEIGHT | LBS_NOTIFY;
			if (m_request.CanPickMany()) style |= LBS_EXTENDEDSEL;
			m_input = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"", style,
				0, 0, 0, 0, m_window, cxx::WindowMessage::ChildId(kInputControl), instance, nullptr);
			if (!m_input) return -1;
			for (std::size_t index = 0; index < m_request.Items().size(); ++index) {
				const auto& item = m_request.Items()[index];
				std::wstring text = item.label;
				if (!item.description.empty()) text += L"  —  " + item.description;
				const auto added = cxx::WindowMessage::Send(m_input, LB_ADDSTRING, 0, text.c_str());
				// Row positions are the answer. A partial list could select another item.
				if (added < 0 || static_cast<std::size_t>(added) != index) return -1;
				if (item.picked) {
					const auto selected = m_request.CanPickMany()
						? cxx::WindowMessage::Send(m_input, LB_SETSEL, TRUE, index)
						: cxx::WindowMessage::Send(m_input, LB_SETCURSEL, index);
					if (selected == LB_ERR) return -1;
				}
			}
			if (!m_request.CanPickMany() && !m_request.Items().empty()
				&& cxx::WindowMessage::Send(m_input, LB_GETCURSEL) == LB_ERR
				&& cxx::WindowMessage::Send(m_input, LB_SETCURSEL, 0) == LB_ERR) return -1;
		} else {
			DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL;
			if (m_request.Password()) style |= ES_PASSWORD;
			m_input = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", m_request.Value().c_str(), style,
				0, 0, 0, 0, m_window, cxx::WindowMessage::ChildId(kInputControl), instance, nullptr);
			if (!m_input) return -1;
			cxx::WindowMessage::Send<void>(m_input, EM_SETLIMITTEXT, 1024 * 1024);
			cxx::WindowMessage::Send<void>(m_input, EM_SETSEL, 0, -1);
		}
		const auto okText = CSelectLang::LoadStringW(STR_WORKBENCH_QUICK_INPUT_OK);
		const auto cancelText = CSelectLang::LoadStringW(STR_WORKBENCH_QUICK_INPUT_CANCEL);
		m_ok = ::CreateWindowExW(0, L"BUTTON", okText.empty() ? L"OK" : okText.data(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
			0, 0, 0, 0, m_window, cxx::WindowMessage::ChildId(IDOK), instance, nullptr);
		m_cancel = ::CreateWindowExW(0, L"BUTTON", cancelText.empty() ? L"Cancel" : cancelText.data(), WS_CHILD | WS_VISIBLE | WS_TABSTOP,
			0, 0, 0, 0, m_window, cxx::WindowMessage::ChildId(IDCANCEL), instance, nullptr);
		if (!m_prompt || !m_ok || !m_cancel) return -1;
		SetControlFont(m_prompt);
		SetControlFont(m_input);
		SetControlFont(m_ok);
		SetControlFont(m_cancel);
		RECT client{};
		::GetClientRect(m_window, &client);
		Layout(client.right, client.bottom);
		::SetFocus(m_input);
		return 0;
	}
	case WM_SIZE:
		Layout(LOWORD(lParam), HIWORD(lParam));
		return 0;
	case WM_COMMAND:
		if (LOWORD(wParam) == IDOK ||
			(LOWORD(wParam) == kInputControl && HIWORD(wParam) == LBN_DBLCLK
				&& cxx::WindowMessage::Sender(lParam) == m_input && !m_request.CanPickMany())) {
			if (auto answer = ReadAnswer()) Complete(std::move(*answer));
			return 0;
		}
		if (LOWORD(wParam) == IDCANCEL) {
			Complete(SQuickInputCompletion::Cancelled());
			return 0;
		}
		break;
	case WM_CLOSE:
		Complete(SQuickInputCompletion::Cancelled());
		return 0;
	}
	return ::DefWindowProcW(m_window, message, wParam, lParam);
}

void CQuickInputDialog::Layout(int width, int height) noexcept
{
	if (!m_window) return;
	const int margin = Scale(m_window, 14);
	const int promptHeight = Scale(m_window, 24);
	const int buttonWidth = Scale(m_window, 88);
	const int buttonHeight = Scale(m_window, 28);
	const int gap = Scale(m_window, 8);
	struct Placement {
		const cxx::WindowMessage::Handle window{};
		const int left{};
		const int top{};
		const int width{};
		const int height{};
	};
	const int inputTop = margin + promptHeight;
	const int inputBottom = height - margin - buttonHeight - gap;
	const Placement allPlacements[] = {
		{ m_prompt, margin, margin, std::max(0, width - margin * 2), promptHeight },
		{ m_input, margin, inputTop, std::max(0, width - margin * 2),
			std::max(Scale(m_window, 26), inputBottom - inputTop) },
		{ m_cancel, width - margin - buttonWidth, height - margin - buttonHeight,
			buttonWidth, buttonHeight },
		{ m_ok, width - margin * 2 - buttonWidth * 2, height - margin - buttonHeight,
			buttonWidth, buttonHeight },
	};
	HDWP transaction = ::BeginDeferWindowPos(static_cast<int>(sizeof(allPlacements) / sizeof(allPlacements[0])));
	bool positioned = transaction != nullptr;
	if (positioned) {
		for (const auto& placement : allPlacements) {
			if (placement.window == nullptr) continue;
			transaction = ::DeferWindowPos(transaction, placement.window, nullptr,
				placement.left, placement.top, placement.width, placement.height,
				SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW);
			if (transaction == nullptr) {
				positioned = false;
				break;
			}
		}
	}
	if (positioned) {
		positioned = ::EndDeferWindowPos(transaction) != FALSE;
	}
	if (!positioned) {
		// Resource pressure can reject the HDWP transaction.  Keep the fallback
		// redraw-suppressed so it cannot reintroduce four synchronous child paints.
		for (const auto& placement : allPlacements) {
			if (placement.window == nullptr) continue;
			::SetWindowPos(placement.window, nullptr, placement.left, placement.top,
				placement.width, placement.height,
				SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW);
		}
	}
	::RedrawWindow(m_window, nullptr, nullptr,
		RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
}

std::optional<SQuickInputCompletion> CQuickInputDialog::ReadAnswer() const
{
	if (!m_window || !m_input || m_completion) return std::nullopt;
	if (m_request.IsPicker()) {
		if (!m_request.CanPickMany()) {
			const auto selected = cxx::WindowMessage::Send(m_input, LB_GETCURSEL);
			if (selected == LB_ERR) return std::nullopt;
			const auto index = static_cast<std::size_t>(selected);
			if (index >= m_request.Items().size()) return SQuickInputCompletion::Overloaded();
			return SQuickInputCompletion::Picked({ index });
		}
		const int count = cxx::WindowMessage::Send<int>(m_input, LB_GETSELCOUNT);
		if (count < 0 || static_cast<std::size_t>(count) > m_request.Items().size()) {
			return SQuickInputCompletion::Overloaded();
		}
		std::vector<int> selected(static_cast<std::size_t>(count));
		if (count && cxx::WindowMessage::Send<int>(m_input, LB_GETSELITEMS, count, selected.data()) != count) {
			return SQuickInputCompletion::Overloaded();
		}
		std::vector<std::size_t> indices;
		indices.reserve(selected.size());
		for (const auto index : selected) {
			if (index < 0 || static_cast<std::size_t>(index) >= m_request.Items().size()) {
				return SQuickInputCompletion::Overloaded();
			}
			indices.push_back(static_cast<std::size_t>(index));
		}
		return SQuickInputCompletion::Picked(std::move(indices));
	}
	const int length = ::GetWindowTextLengthW(m_input);
	std::wstring value(static_cast<std::size_t>(std::max(0, length)) + 1, L'\0');
	const int copied = ::GetWindowTextW(m_input, value.data(), static_cast<int>(value.size()));
	value.resize(static_cast<std::size_t>(std::max(0, copied)));
	return SQuickInputCompletion::Entered(std::move(value));
}

void CQuickInputDialog::Complete(SQuickInputCompletion result) noexcept
{
	if (m_completion) return;
	m_completion.emplace(std::move(result));
	if (m_window) ::DestroyWindow(m_window);
}
