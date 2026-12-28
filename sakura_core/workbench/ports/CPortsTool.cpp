/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include "workbench/ports/CPortsTool.h"
#include "CSelectLang.h"

#include <CommCtrl.h>
#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

namespace workbench::ports {
namespace {

enum Control : UINT_PTR { RemoteLabel = 1, Remote, LocalLabel, Local, Forward, Stop, Table, Message };

std::uint16_t ReadPort(cxx::WindowMessage::Handle input)
{
	wchar_t value[8]{};
	const int count = ::GetWindowTextW(input, value, 8);
	if (count < 1 || count > 5) return 0;
	unsigned int number = 0;
	for (int i = 0; i < count; ++i) {
		if (value[i] < L'0' || value[i] > L'9') return 0;
		number = number * 10 + (value[i] - L'0');
	}
	return number <= 65535 ? static_cast<std::uint16_t>(number) : 0;
}

int StateResource(const PortSnapshot& port)
{
	switch (port.State()) {
	case EPortForwardingState::Discovered:
	case EPortForwardingState::Forwarding: return STR_WORKBENCH_PORTS_STARTING;
	case EPortForwardingState::Forwarded: return STR_WORKBENCH_PORTS_FORWARDED;
	case EPortForwardingState::Stopping: return STR_WORKBENCH_PORTS_STOPPING;
	case EPortForwardingState::Stopped: return STR_WORKBENCH_PORTS_STOPPED;
	case EPortForwardingState::Failed:
		if (port.Error() && port.Error()->Code() == static_cast<std::uint32_t>(PortTunnelState::AddressUnavailable)) {
			return STR_WORKBENCH_PORTS_IN_USE;
		}
		return STR_WORKBENCH_PORTS_FAILED;
	}
	return STR_WORKBENCH_PORTS_FAILED;
}

} // namespace

struct CPortsTool::Impl {
	explicit Impl(PortForwardingController::Factory factory) : controller(std::move(factory)) {}
private:
	friend class CPortsTool;
	PortForwardingController controller;
	cxx::WindowMessage::Handle window = nullptr;
	std::array<cxx::WindowMessage::Handle, Message + 1> controls{};
	theme::ThemePalette palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	theme::CThemeFont font;
	cxx::ResourceHolder<&::DeleteObject, HBRUSH> background{ nullptr };
	cxx::ResourceHolder<&::DeleteObject, HBRUSH> inputBackground{ nullptr };
	std::vector<PortSnapshot> ports;
	bool updating = false;
public:

	int SelectedIndex() const
	{
		const int row = ListView_GetNextItem(controls[Table], -1, LVNI_SELECTED);
		return row >= 0 && static_cast<std::size_t>(row) < ports.size() ? row : -1;
	}

	void UpdateSelection()
	{
		const int row = SelectedIndex();
		const bool selected = row >= 0;
		const bool canStop = selected && (ports[row].State() == EPortForwardingState::Forwarded ||
			ports[row].State() == EPortForwardingState::Forwarding);
		::EnableWindow(controls[Stop], canStop);
		int resource = 0;
		if (!controller.IsConnected()) resource = STR_WORKBENCH_PORTS_DISCONNECTED;
		else if (ports.empty()) resource = STR_WORKBENCH_PORTS_EMPTY;
		else if (selected && ports[row].State() == EPortForwardingState::Failed) {
			resource = StateResource(ports[row]) == STR_WORKBENCH_PORTS_IN_USE ?
				STR_WORKBENCH_PORTS_IN_USE : STR_WORKBENCH_PORTS_UNREACHABLE;
		}
		::SetWindowTextW(controls[Message], resource ? LS(resource) : L"");
	}

	void Refresh(std::uint16_t select = 0)
	{
		if (!window) return;
		const auto selected = SelectedIndex();
		if (!select && selected >= 0) select = ports[selected].RemoteEndpoint().Port();
		ports = controller.Snapshot().TakePorts();
		for (auto id : { Remote, Local, Forward }) ::EnableWindow(controls[id], controller.IsConnected());
		const auto table = controls[Table];
		updating = true;
		ListView_DeleteAllItems(table);
		for (int i = 0; i < static_cast<int>(ports.size()); ++i) {
			const auto& port = ports[i];
			auto remote = L"127.0.0.1:" + std::to_wstring(port.RemoteEndpoint().Port());
			LVITEMW item{};
			item.mask = LVIF_TEXT;
			item.iItem = i;
			item.pszText = remote.data();
			const int row = ListView_InsertItem(table, &item);
			if (row < 0) continue;
			if (port.State() == EPortForwardingState::Forwarded && port.LocalPort()) {
				auto local = L"127.0.0.1:" + std::to_wstring(*port.LocalPort());
				ListView_SetItemText(table, row, 1, local.data());
			}
			auto status = std::wstring(LS(StateResource(port)));
			ListView_SetItemText(table, row, 2, status.data());
			if (select == port.RemoteEndpoint().Port()) {
				ListView_SetItemState(table, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
				ListView_EnsureVisible(table, row, FALSE);
			}
		}
		updating = false;
		UpdateSelection();
	}

	void StartForward()
	{
		if (!controller.IsConnected()) return;
		const auto remote = ReadPort(controls[Remote]);
		const auto local = ::GetWindowTextLengthW(controls[Local]) ? ReadPort(controls[Local]) : remote;
		if (!remote || !local) {
			::SetWindowTextW(controls[Message], LS(STR_WORKBENCH_PORTS_INVALID));
			::SetFocus(controls[remote ? Local : Remote]);
			return;
		}
		const bool accepted = controller.Forward(remote, local);
		Refresh(remote);
		if (accepted) {
			::SetWindowTextW(controls[Remote], L"");
			::SetWindowTextW(controls[Local], L"");
			::SetFocus(controls[Table]);
		} else if (SelectedIndex() < 0) {
			::SetWindowTextW(controls[Message], LS(STR_WORKBENCH_PORTS_LIMIT));
		}
	}

	void StopSelected()
	{
		const auto row = SelectedIndex();
		if (row < 0) return;
		const auto port = ports[row].RemoteEndpoint().Port();
		if (controller.Stop(port)) Refresh(port);
	}

	void ApplyPalette()
	{
		background.reset(::CreateSolidBrush(palette.Color(theme::ColorRole::Panel).ToColorRef()));
		inputBackground.reset(::CreateSolidBrush(palette.Color(theme::ColorRole::InputBackground).ToColorRef()));
		if (!window) return;
		ListView_SetBkColor(controls[Table], palette.Color(theme::ColorRole::Panel).ToColorRef());
		ListView_SetTextBkColor(controls[Table], palette.Color(theme::ColorRole::Panel).ToColorRef());
		ListView_SetTextColor(controls[Table], palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
		::RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
	}

	void DrawButton(const DRAWITEMSTRUCT& item) const
	{
		const bool disabled = (item.itemState & ODS_DISABLED) != 0;
		const auto color = disabled ? palette.Color(theme::ColorRole::Raised) :
			(item.itemState & ODS_SELECTED) ? palette.Color(theme::ColorRole::ButtonHoverBackground) : palette.Color(theme::ColorRole::ButtonBackground);
		::SetDCBrushColor(item.hDC, color.ToColorRef());
		::FillRect(item.hDC, &item.rcItem, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
		::SetTextColor(item.hDC, (disabled ? palette.Color(theme::ColorRole::DisabledText) : palette.Color(theme::ColorRole::ButtonForeground)).ToColorRef());
		::SetBkMode(item.hDC, TRANSPARENT);
		RECT bounds = item.rcItem;
		wchar_t text[128]{};
		::GetWindowTextW(item.hwndItem, text, 128);
		::DrawTextW(item.hDC, text, -1, &bounds, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
		if (item.itemState & ODS_FOCUS) ::DrawFocusRect(item.hDC, &bounds);
	}

	static LRESULT CALLBACK Procedure(cxx::WindowMessage::Handle hwnd, UINT msg, cxx::WindowMessage::Word wp, cxx::WindowMessage::Long lp, UINT_PTR id, DWORD_PTR data)
	{
		auto& self = *reinterpret_cast<Impl*>(data);
		switch (msg) {
		case WM_COMMAND:
			if (LOWORD(wp) == Remote && HIWORD(wp) == EN_CHANGE) {
				wchar_t text[8]{};
				::GetWindowTextW(self.controls[Remote], text, 8);
				::SendMessageW(self.controls[Local], EM_SETCUEBANNER, FALSE, cxx::WindowMessage::ToLong(text));
			}
			if (HIWORD(wp) == BN_CLICKED) {
				if (LOWORD(wp) == Forward) self.StartForward();
				if (LOWORD(wp) == Stop) self.StopSelected();
			}
			break;
		case WM_NOTIFY: {
			const auto& header = *reinterpret_cast<const NMHDR*>(lp);
			if (header.hwndFrom == self.controls[Table] && header.code == LVN_ITEMCHANGED && !self.updating)
				self.UpdateSelection();
			break;
		}
		case WM_DRAWITEM:
			self.DrawButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
			return TRUE;
		case WM_CTLCOLORSTATIC:
		case WM_CTLCOLOREDIT: {
			const auto dc = reinterpret_cast<HDC>(wp);
			const bool input = msg == WM_CTLCOLOREDIT;
			::SetTextColor(dc, self.palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
			::SetBkColor(dc, (input ? self.palette.Color(theme::ColorRole::InputBackground) : self.palette.Color(theme::ColorRole::Panel)).ToColorRef());
			return reinterpret_cast<LRESULT>(input ? self.inputBackground.get() : self.background.get());
		}
		case WM_ERASEBKGND:
		case WM_PAINT: {
			PAINTSTRUCT paint{};
			const auto dc = msg == WM_PAINT ? ::BeginPaint(hwnd, &paint) : reinterpret_cast<HDC>(wp);
			RECT bounds{};
			::GetClientRect(hwnd, &bounds);
			::FillRect(dc, &bounds, self.background.get());
			if (msg == WM_PAINT) ::EndPaint(hwnd, &paint);
			return TRUE;
		}
		case WM_NCDESTROY:
			::RemoveWindowSubclass(hwnd, Procedure, id);
			self.window = nullptr;
			self.controls.fill(nullptr);
			break;
		}
		return ::DefSubclassProc(hwnd, msg, wp, lp);
	}

	bool CreateControls(cxx::WindowMessage::Handle parent)
	{
		ApplyPalette();
		const auto instance = ::GetModuleHandleW(nullptr);
		window = ::CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_CLIPCHILDREN |
			WS_CLIPSIBLINGS, 0, 0, 0, 0, parent, nullptr, instance, nullptr);
		if (!window || !::SetWindowSubclass(window, Procedure, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
		const auto add = [this, instance](Control id, const wchar_t* type, int resource, DWORD style) {
			controls[id] = ::CreateWindowExW(0, type, resource ? LS(resource) : L"", style | WS_CHILD | WS_VISIBLE,
				0, 0, 0, 0, window, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), instance, nullptr);
			return controls[id] != nullptr;
		};
		if (!add(RemoteLabel, L"STATIC", STR_WORKBENCH_PORTS_REMOTE, SS_CENTERIMAGE) ||
			!add(Remote, L"EDIT", 0, WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL | WS_BORDER) ||
			!add(LocalLabel, L"STATIC", STR_WORKBENCH_PORTS_LOCAL, SS_CENTERIMAGE) ||
			!add(Local, L"EDIT", 0, WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL | WS_BORDER) ||
			!add(Forward, L"BUTTON", STR_WORKBENCH_PORTS_FORWARD, WS_TABSTOP | BS_OWNERDRAW) ||
			!add(Stop, L"BUTTON", STR_WORKBENCH_PORTS_STOP, WS_TABSTOP | BS_OWNERDRAW) ||
			!add(Table, WC_LISTVIEWW, 0, WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER) ||
			!add(Message, L"STATIC", 0, SS_CENTERIMAGE | SS_ENDELLIPSIS)) return false;
		for (auto id : { Remote, Local }) ::SendMessageW(controls[id], EM_SETLIMITTEXT, 5, 0);
		ListView_SetExtendedListViewStyle(controls[Table], LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
		int index = 0;
		for (int label : { STR_WORKBENCH_PORTS_REMOTE, STR_WORKBENCH_PORTS_ADDRESS, STR_WORKBENCH_PORTS_STATE }) {
			auto text = std::wstring(LS(label));
			LVCOLUMNW column{};
			column.mask = LVCF_TEXT | LVCF_WIDTH;
			column.pszText = text.data();
			column.cx = 150;
			if (ListView_InsertColumn(controls[Table], index, &column) < 0) return false;
			++index;
		}
		ApplyPalette();
		Refresh();
		return true;
	}
};

CPortsTool::CPortsTool(PortForwardingController::Factory factory) : m_impl(std::make_unique<Impl>(std::move(factory))) {}
CPortsTool::~CPortsTool() { Close(); }

bool CPortsTool::Create(cxx::WindowMessage::Handle parent)
{
	if (m_impl->window) return ::GetParent(m_impl->window) == parent;
	if (parent && m_impl->CreateControls(parent)) return true;
	if (m_impl->window) ::DestroyWindow(m_impl->window);
	m_impl->window = nullptr;
	return false;
}

void CPortsTool::Layout(const RECT& rect, unsigned int dpi)
{
	auto& impl = *m_impl;
	if (!impl.window) return;
	if (!dpi) dpi = 96;
	if (impl.font.Dpi() != dpi && impl.font.Recreate(theme::ThemeFontKind::Chrome, dpi)) {
		for (const auto hwnd : impl.controls) {
			if (hwnd) ::SendMessageW(hwnd, WM_SETFONT, cxx::WindowMessage::ToWord(impl.font.Get()), TRUE);
		}
	}
	const auto px = [dpi](int n) { return ::MulDiv(n, static_cast<int>(dpi), 96); };
	const int width = (std::max)(0L, rect.right - rect.left);
	const int height = (std::max)(0L, rect.bottom - rect.top);
	const int pad = px(6), row = px(25);
	::MoveWindow(impl.window, rect.left, rect.top, width, height, TRUE);
	const bool compact = width < px(690);
	const int field = (std::max)(0, (std::min)(px(176), (width - 3 * pad) / 2));
	const int input = (std::min)(px(66), field / 2);
	const auto place = [&impl](Control id, int x, int y, int w, int h) {
		::MoveWindow(impl.controls[id], x, y, (std::max)(w, 0), (std::max)(h, 0), TRUE);
	};
	place(RemoteLabel, pad, pad, field - input, row);
	place(Remote, pad + field - input, pad, input, row);
	place(LocalLabel, 2 * pad + field, pad, field - input, row);
	place(Local, 2 * pad + 2 * field - input, pad, input, row);
	const int x = compact ? pad : 3 * pad + 2 * field;
	const int y = compact ? 2 * pad + row : pad;
	const int button = (std::min)(px(160), (width - x - 2 * pad) / 2);
	place(Forward, x, y, button, row);
	place(Stop, x + button + pad, y, button, row);
	const int top = y + row + pad;
	place(Table, pad, top, width - 2 * pad, height - top - row);
	place(Message, pad, height - row, width - 2 * pad, row);
	const int column = (std::max)(px(130), (width - 2 * pad - px(20)) / 3);
	for (int index = 0; index < 3; ++index) ListView_SetColumnWidth(impl.controls[Table], index, column);
}

void CPortsTool::Activate()
{
	if (!m_impl->window) return;
	::ShowWindow(m_impl->window, SW_SHOWNA);
	::SetFocus(m_impl->controls[IsConnected() ? Remote : Table]);
}

void CPortsTool::Deactivate()
{
	// The panel controls page visibility. Moving focus back to the editor
	// neither hides the selected page nor changes the live forwarding leases.
}

bool CPortsTool::PreTranslateMessage(MSG& message)
{
	auto& impl = *m_impl;
	if (!impl.window || message.message != WM_KEYDOWN || !::IsChild(impl.window, message.hwnd)) return false;
	if (message.wParam == VK_RETURN && (message.hwnd == impl.controls[Remote] || message.hwnd == impl.controls[Local])) {
		impl.StartForward();
		return true;
	}
	if (message.wParam == VK_DELETE && message.hwnd == impl.controls[Table]) {
		impl.StopSelected();
		return true;
	}
	return message.wParam == VK_TAB && (::GetKeyState(VK_CONTROL) & 0x8000) == 0 && ::IsDialogMessageW(impl.window, &message);
}

void CPortsTool::Close()
{
	Disconnect();
	if (m_impl->window) ::DestroyWindow(m_impl->window);
}

void CPortsTool::SetPalette(const theme::ThemePalette& palette)
{
	m_impl->palette = palette;
	m_impl->ApplyPalette();
}

cxx::WindowMessage::Handle CPortsTool::GetHwnd() const noexcept { return m_impl->window; }
bool CPortsTool::IsConnected() const noexcept { return m_impl->controller.IsConnected(); }

std::optional<std::uint16_t> CPortsTool::ForwardedLocalPort(std::uint16_t remote) const
{
	return m_impl->controller.ForwardedLocalPort(remote);
}

bool CPortsTool::SetConnection(PortConnection connection)
{
	const auto accepted = m_impl->controller.SetConnection(std::move(connection));
	m_impl->Refresh();
	return accepted;
}

void CPortsTool::Disconnect()
{
	m_impl->controller.Disconnect();
	m_impl->Refresh();
}

void CPortsTool::Poll()
{
	if (m_impl->controller.Poll()) m_impl->Refresh();
}

} // namespace workbench::ports
