/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include "remote/presentation/RemotePickerDialog.h"
#include <numeric>
#include <sakura/foundation/CallbackBoundary.h>
#include "util/WindowTimer.h"
#include "remote/presentation/RemoteConnectionDialog.h"

#include "CSelectLang.h"
#include "remote/identity/RemoteIdentity.h"
#include "theme/CThemeService.h"
#include "apiwrap/DarkMode.h"

#include <algorithm>
#include <memory>
#include <utility>
#include <variant>

namespace remote::window {
namespace {
using Value = platform::serialization::JsoncValue;

template<class T>
const T* Field(const RemoteObject& row, std::wstring_view key)
{
	const auto found = row.find(key);
	return found == row.end() ? nullptr : std::get_if<T>(&found->second.Value());
}

} // namespace

std::optional<RemoteDirectoryPage> RemoteDirectoryPage::Decode(std::wstring folder, const RemoteObject& reply)
{
	const auto* rows = Field<Value::Array>(reply, L"entries");
	const auto* unsupported = Field<std::int64_t>(reply, L"unsupportedNames");
	if (!IsRemoteWorkspaceValid(folder) || !rows || !unsupported ||
		*unsupported < 0 || rows->size() > Limit || static_cast<std::uint64_t>(*unsupported) > Limit - rows->size()) {
		return std::nullopt;
	}
	RemoteDirectoryPage page;
	page.m_folder = std::move(folder);
	page.m_unsupported = *unsupported != 0;
	if (const auto* cursor = Field<std::wstring>(reply, L"nextCursor")) {
		if (cursor->empty() || cursor->size() > 256 || cursor->find(L'\0') != cursor->npos) return std::nullopt;
		page.m_cursor = *cursor;
	} else if (!Field<std::monostate>(reply, L"nextCursor")) {
		return std::nullopt;
	}
	for (const auto& row : *rows) {
		const auto* item = std::get_if<RemoteObject>(&row.Value());
		if (!item) return std::nullopt;
		const auto* kind = Field<std::wstring>(*item, L"type");
		const auto* name = Field<std::wstring>(*item, L"name");
		if (!kind || !name || name->empty() || *name == L"." || *name == L".." ||
			name->find(L'/') != name->npos || name->find(L'\0') != name->npos) return std::nullopt;
		if (*kind == L"file" || *kind == L"symlink" || *kind == L"other") continue;
		if (*kind != L"directory") return std::nullopt;
		if (std::any_of(name->begin(), name->end(), [](wchar_t ch) { return ch < 0x20 || ch == 0x7f; })) {
			page.m_unsupported = true;
			continue;
		}
		page.m_names.push_back(*name);
		if (!page.Child(page.m_names.size() - 1)) return std::nullopt;
	}
	std::sort(page.m_names.begin(), page.m_names.end());
	if (std::adjacent_find(page.m_names.begin(), page.m_names.end()) != page.m_names.end()) return std::nullopt;
	return page;
}

std::optional<std::wstring> RemoteDirectoryPage::Parent(std::wstring_view folder)
{
	if (folder == L"/" || !IsRemoteWorkspaceValid(folder)) return std::nullopt;
	const auto slash = folder.rfind(L'/');
	return std::wstring(folder.substr(0, slash ? slash : 1));
}

std::optional<std::wstring> RemoteDirectoryPage::Child(std::size_t index) const
{
	if (index >= m_names.size()) return std::nullopt;
	auto path = m_folder;
	if (path != L"/") path += L'/';
	path += m_names[index];
	if (!IsRemoteWorkspaceValid(path)) return std::nullopt;
	return path;
}

namespace {
using State = RemoteSessionState;
constexpr UINT_PTR kPoll = 1;
enum Id {
	Kind = 101, Target, Path, Browse, Home, Up, Reload, Next, Folders, Status, Change,
	KindLabel, TargetLabel, PathLabel
};

enum class Phase { Editing, Connecting, Browsing, Listing, Opening, Changing, Cancelling };

std::wstring Read(cxx::WindowMessage::Handle control)
{
	std::wstring value(static_cast<std::size_t>(::GetWindowTextLengthW(control)) + 1, L'\0');
	value.resize(::GetWindowTextW(control, value.data(), static_cast<int>(value.size())));
	return value;
}

// A stack-owned modal controller. The asynchronous callback owns only a
// result slot. No worker retains an HWND, the dialog or the caller's model.
class Picker final {
public:
	Picker(RemoteSession& session, RemoteConnectionOptions options, bool fixed)
		: m_session(session), m_initial(std::move(options)), m_fixed(fixed) {}

	static INT_PTR CALLBACK Procedure(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wp, cxx::WindowMessage::Long lp)
	{
		auto* self = reinterpret_cast<Picker*>(::GetWindowLongPtrW(window, DWLP_USER));
		if (message == WM_INITDIALOG) {
			self = reinterpret_cast<Picker*>(lp);
			self->m_window = window;
			::SetWindowLongPtrW(window, DWLP_USER, lp);
		}
		if (!self) return FALSE;
		return platform::foundation::CallbackBoundary::Invoke([&]() -> INT_PTR {
			switch (message) {
			case WM_INITDIALOG:
				if (!self->Create()) ::EndDialog(window, IDCANCEL);
				return FALSE;
			case WM_TIMER:
				if (!self->m_poll.Matches(wp)) break;
				self->Poll();
				return TRUE;
			case WM_CLOSE:
				self->Disconnect(true);
				return TRUE;
			case WM_COMMAND:
				self->Command(LOWORD(wp), HIWORD(wp));
				return TRUE;
			case WM_DESTROY:
				self->m_poll.Stop();
				::SetWindowLongPtrW(window, DWLP_USER, 0);
				break;
			}
			return FALSE;
		}, [&]() -> INT_PTR {
			// DoModal owns cleanup even if an allocation or a control callback failed.
			::EndDialog(window, IDCANCEL);
			return TRUE;
		});
	}

private:
	cxx::WindowMessage::Handle Item(int id) const { return ::GetDlgItem(m_window, id); }
	void Report(std::wstring_view message) const
	{
		const std::wstring owned(message);
		::SetWindowTextW(Item(Status), owned.c_str());
	}

	bool Create()
	{
		::SetWindowTextW(m_window, LS(STR_WORKBENCH_REMOTE_PICKER_TITLE));
		(void)m_font.RecreateForWindow(theme::ThemeFontKind::Chrome, m_window);
		const auto instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(m_window, GWLP_HINSTANCE));
		auto add = [&](int id, LPCWSTR type, LPCWSTR label, DWORD style, int x, int y, int width, int height,
			DWORD extra = 0) {
			RECT rect{ x, y, x + width, y + height };
			::MapDialogRect(m_window, &rect);
			const auto control = ::CreateWindowExW(extra, type, label, WS_CHILD | WS_VISIBLE | style,
				rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, m_window,
				reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
			if (!control) return false;
			::SendMessageW(control, WM_SETFONT, cxx::WindowMessage::ToWord(m_font.Get()), TRUE);
			return true;
		};
		constexpr DWORD edit = WS_TABSTOP | ES_AUTOHSCROLL;
		if (!add(KindLabel, L"STATIC", LS(STR_WORKBENCH_REMOTE_PICKER_CONNECTION), SS_NOPREFIX, 8, 8, 80, 10)
			|| !add(Kind, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 8, 18, 76, 66)
			|| !add(TargetLabel, L"STATIC", L"", SS_NOPREFIX, 90, 8, 218, 10)
			|| !add(Target, L"EDIT", m_initial.target.c_str(), edit, 90, 18, 222, 12, WS_EX_CLIENTEDGE)
			|| !add(PathLabel, L"STATIC", LS(STR_WORKBENCH_REMOTE_PICKER_FOLDER), SS_NOPREFIX, 8, 35, 302, 10)
			|| !add(Path, L"EDIT", m_initial.workspace.c_str(), edit, 8, 45, 235, 12, WS_EX_CLIENTEDGE)
			|| !add(Browse, L"BUTTON", LS(STR_WORKBENCH_REMOTE_PICKER_BROWSE), WS_TABSTOP, 247, 43, 65, 16)
			|| !add(Home, L"BUTTON", LS(STR_WORKBENCH_REMOTE_PICKER_HOME), WS_TABSTOP, 8, 63, 70, 16)
			|| !add(Up, L"BUTTON", LS(STR_WORKBENCH_REMOTE_PICKER_PARENT), WS_TABSTOP, 82, 63, 74, 16)
			|| !add(Reload, L"BUTTON", LS(STR_WORKBENCH_REMOTE_PICKER_RELOAD), WS_TABSTOP, 160, 63, 74, 16)
			|| !add(Next, L"BUTTON", LS(STR_WORKBENCH_REMOTE_PICKER_NEXT), WS_TABSTOP, 238, 63, 74, 16)
			|| !add(Folders, L"LISTBOX", L"", WS_TABSTOP | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL |
				WS_HSCROLL, 8, 83, 304, 104, WS_EX_CLIENTEDGE)
			|| !add(Status, L"STATIC", L"", SS_NOPREFIX | SS_EDITCONTROL, 8, 191, 304, 23)
			|| !add(Change, L"BUTTON", LS(STR_WORKBENCH_REMOTE_PICKER_CHANGE), WS_TABSTOP, 8, 217, 78, 17)
			|| !add(IDOK, L"BUTTON", LS(STR_WORKBENCH_REMOTE_PICKER_OPEN), WS_TABSTOP | BS_DEFPUSHBUTTON,
				146, 217, 85, 17)
			|| !add(IDCANCEL, L"BUTTON", LS(STR_WORKBENCH_QUICK_INPUT_CANCEL), WS_TABSTOP, 235, 217, 77, 17)) {
			return false;
		}
		::SendMessageW(Item(Kind), CB_ADDSTRING, 0, cxx::WindowMessage::ToLong(L"WSL"));
		::SendMessageW(Item(Kind), CB_ADDSTRING, 0, cxx::WindowMessage::ToLong(L"SSH"));
		::SendMessageW(Item(Kind), CB_SETCURSEL, m_initial.kind == RemoteKind::Ssh ? 1 : 0, 0);
		::SendMessageW(Item(Target), EM_SETLIMITTEXT, 256, 0);
		::SendMessageW(Item(Path), EM_SETLIMITTEXT, 4097, 0);
		if (!theme::CThemeService::IsHighContrastActive()) {
			DarkMode::setDarkWndNotifySafeEx(m_window, true, true);
			DarkMode::setWindowEraseBgSubclass(m_window);
		}
		RECT spacing{ 0, 0, 3, 11 };
		::MapDialogRect(m_window, &spacing);
		::SendMessageW(Item(Folders), LB_SETITEMHEIGHT, 0, spacing.bottom);
		// Match the adjacent edit, including its DPI-scaled frame.
		RECT target{};
		if (::GetClientRect(Item(Target), &target)) {
			(void)ComboBox_SetItemHeight(Item(Kind), -1, target.bottom - 2 * ::GetSystemMetrics(SM_CYBORDER));
		}
		for (const int id : { Target, Path }) {
			::SendMessageW(Item(id), EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
				MAKELPARAM(spacing.right, spacing.right));
		}
		if (m_fixed) ::ShowWindow(Item(Change), SW_HIDE);
		m_initialized = true;
		Label();
		UpdateControls();
		Report(LS(STR_WORKBENCH_REMOTE_PICKER_PROMPT));
		::SetFocus(Item(m_fixed ? Path : Target));
		return true;
	}

	RemoteKind SelectedKind() const
	{
		return ::SendMessageW(Item(Kind), CB_GETCURSEL, 0, 0) == 1 ? RemoteKind::Ssh : RemoteKind::Wsl;
	}

	void Label() const
	{
		::SetWindowTextW(Item(TargetLabel), LS(SelectedKind() == RemoteKind::Ssh
			? STR_WORKBENCH_REMOTE_PICKER_HOST : STR_WORKBENCH_REMOTE_PICKER_DISTRIBUTION));
	}

	void UpdateControls() const
	{
		const bool editing = m_phase == Phase::Editing && m_session.Snapshot().localCleanupConfirmed;
		const bool browsing = m_phase == Phase::Browsing;
		auto enable = [&](int id, bool value) { ::EnableWindow(Item(id), value); };
		enable(Kind, editing && !m_fixed);
		enable(Target, editing && !m_fixed);
		enable(Path, editing || browsing);
		enable(Browse, editing || browsing);
		enable(IDOK, editing || browsing);
		enable(Home, browsing);
		enable(Up, browsing && RemoteDirectoryPage::Parent(Read(Item(Path))).has_value());
		enable(Reload, browsing);
		enable(Next, browsing && m_page && !m_page->NextCursor().empty());
		enable(Folders, browsing && m_page && !m_page->Names().empty());
		enable(Change, browsing && !m_fixed);
		enable(IDCANCEL, m_phase != Phase::Cancelling);
	}

	void ResetPage()
	{
		m_page.reset();
		::SendMessageW(Item(Folders), LB_RESETCONTENT, 0, 0);
		::SendMessageW(Item(Folders), LB_SETHORIZONTALEXTENT, 0, 0);
	}

	void ShowFailure(std::wstring_view code, std::wstring_view reason)
	{
		if (code == L"permission_denied") Report(LS(STR_WORKBENCH_REMOTE_PICKER_DENIED));
		else if (!reason.empty()) Report(reason);
		else Report(LS(STR_WORKBENCH_REMOTE_PICKER_FAILED));
	}

	void Begin(bool browse)
	{
		RemoteConnectionOptions options{ SelectedKind(), Read(Item(Target)), Read(Item(Path)) };
		if (m_fixed) {
			options.kind = m_initial.kind;
			options.target = m_initial.target;
		}
		if (!IsValidRemoteTarget(options.kind, options.target)) {
			Report(LS(STR_WORKBENCH_REMOTE_PICKER_BAD_TARGET));
			::SetFocus(Item(Target));
			return;
		}
		if (!(browse && options.workspace.empty()) && !IsRemoteWorkspaceValid(options.workspace)) {
			Report(LS(STR_WORKBENCH_REMOTE_PICKER_BAD_PATH));
			::SetFocus(Item(Path));
			return;
		}
		if (!m_poll.Arm(m_window, kPoll, 50)) {
			Report(LS(STR_WORKBENCH_REMOTE_PICKER_FAILED));
			return;
		}
		m_directory = options.workspace;
		if (!(browse ? m_session.BeginBrowse(options) : m_session.Connect(options))) {
			m_poll.Stop();
			const auto& failed = m_session.Snapshot();
			ShowFailure(failed.errorCode, failed.diagnostic);
			return;
		}
		m_phase = browse ? Phase::Connecting : Phase::Opening;
		Report(LS(STR_WORKBENCH_REMOTE_PICKER_CONNECTING));
		UpdateControls();
	}

	void Disconnect(bool cancel)
	{
		if (m_phase == Phase::Cancelling) return;
		if (m_phase == Phase::Editing && cancel) {
			::EndDialog(m_window, IDCANCEL);
			return;
		}
		m_phase = cancel ? Phase::Cancelling : Phase::Changing;
		m_reply.reset();
		ResetPage();
		Report(LS(STR_WORKBENCH_REMOTE_PICKER_CLOSING));
		UpdateControls();
		m_session.Disconnect();
	}

	void List(std::wstring directory, std::wstring cursor = {})
	{
		if (!IsRemoteWorkspaceValid(directory)) {
			Report(LS(STR_WORKBENCH_REMOTE_PICKER_BAD_PATH));
			return;
		}
		ResetPage();
		m_directory = std::move(directory);
		::SetWindowTextW(Item(Path), m_directory.c_str());
		RemoteObject params{
			{ L"path", Value(m_directory.substr(1)) },
			{ L"limit", Value(static_cast<std::int64_t>(RemoteDirectoryPage::Limit)) },
		};
		if (!cursor.empty()) params.emplace(L"cursor", std::move(cursor));
		auto slot = std::make_shared<std::optional<RemoteReply>>();
		if (!m_session.Send(L"list", std::move(params), [slot](RemoteReply reply) {
			slot->emplace(std::move(reply));
		})) {
			Report(LS(STR_WORKBENCH_REMOTE_PICKER_FAILED));
			UpdateControls();
			return;
		}
		m_reply = std::move(slot);
		m_phase = Phase::Listing;
		Report(LS(STR_WORKBENCH_REMOTE_PICKER_LOADING));
		UpdateControls();
	}

	void BrowseHome()
	{
		const auto* home = Field<std::wstring>(m_session.Snapshot().hello, L"home");
		if (!home || !IsRemoteWorkspaceValid(*home)) {
			Report(LS(STR_WORKBENCH_REMOTE_PICKER_NO_HOME));
			return;
		}
		List(*home);
	}

	void DisplayPage(RemoteReply reply)
	{
		if (!reply.Succeeded() || reply.epoch != m_session.Snapshot().epoch) {
			ShowFailure(reply.errorCode, reply.message);
			return;
		}
		m_page = RemoteDirectoryPage::Decode(m_directory, reply.result);
		if (!m_page) {
			Report(LS(STR_WORKBENCH_REMOTE_PICKER_FAILED));
			return;
		}
		const auto list = Item(Folders);
		const auto& names = m_page->Names();
		// The list index must follow page order. Do not send further items
		// after the first failure, even if the control accepts later names.
		const bool inserted = std::accumulate(names.begin(), names.end(), true, [list](bool ok, const auto& name) {
			return ok && ::SendMessageW(list, LB_ADDSTRING, 0, cxx::WindowMessage::ToLong(name.c_str())) >= 0;
		});
		if (!inserted) {
			ResetPage();
			Report(LS(STR_WORKBENCH_REMOTE_PICKER_FAILED));
			return;
		}
		if (const auto dc = ::GetDC(list)) {
			const auto previous = ::SelectObject(dc, m_font.Get());
			LONG extent = 0;
			for (const auto& name : m_page->Names()) {
				SIZE size{};
				if (::GetTextExtentPoint32W(dc, name.data(), static_cast<int>(name.size()), &size)) {
					extent = (std::max)(extent, size.cx);
				}
			}
			if (previous) ::SelectObject(dc, previous);
			::ReleaseDC(list, dc);
			::SendMessageW(list, LB_SETHORIZONTALEXTENT, extent + 6, 0);
		}
		std::wstring message = LS(m_page->Names().empty() ? STR_WORKBENCH_REMOTE_PICKER_EMPTY
			: STR_WORKBENCH_REMOTE_PICKER_PICK);
		if (m_page->HasUnsupportedNames()) {
			message += L" ";
			message += LS(STR_WORKBENCH_REMOTE_PICKER_SKIPPED);
		}
		Report(message);
	}

	void Poll()
	{
		if (!m_session.Poll() && m_phase != Phase::Cancelling && m_phase != Phase::Changing) return;
		const auto& state = m_session.Snapshot();
		if (m_phase == Phase::Cancelling || m_phase == Phase::Changing) {
			if (state.state != State::Disconnected && state.state != State::Failed) return;
			m_poll.Stop();
			if (m_phase == Phase::Cancelling) {
				::EndDialog(m_window, IDCANCEL);
				return;
			}
			m_phase = Phase::Editing;
			UpdateControls();
			Report(LS(state.localCleanupConfirmed ? STR_WORKBENCH_REMOTE_PICKER_PROMPT : STR_WORKBENCH_REMOTE_PICKER_CLEANUP));
			return;
		}
		if (state.state == State::Failed || state.state == State::Disconnected) {
			m_poll.Stop();
			m_phase = Phase::Editing;
			m_reply.reset();
			ResetPage();
			if (state.localCleanupConfirmed) ShowFailure(state.errorCode, state.diagnostic);
			else Report(LS(STR_WORKBENCH_REMOTE_PICKER_CLEANUP));
			UpdateControls();
			return;
		}
		if (state.state == State::Bootstrapping) {
			Report(LS(STR_WORKBENCH_REMOTE_PICKER_STARTING));
			return;
		}
		if (state.state != State::Ready) return;
		if (m_phase == Phase::Opening) {
			if (m_session.IsConnected() && !state.browsing && state.canonicalPath == m_directory) {
				::EndDialog(m_window, IDOK);
			} else {
				Disconnect(false);
			}
		} else if (m_phase == Phase::Connecting) {
			if (!state.browsing) {
				Disconnect(false);
				return;
			}
			m_phase = Phase::Browsing;
			if (m_directory.empty()) BrowseHome();
			else List(m_directory);
			UpdateControls();
		} else if (m_phase == Phase::Listing && m_reply && m_reply->has_value()) {
			auto slot = std::move(m_reply);
			m_phase = Phase::Browsing;
			DisplayPage(std::move(**slot));
			UpdateControls();
		}
	}

	void Command(WORD id, WORD code)
	{
		if (!m_initialized) return;
		if (id == IDCANCEL) {
			Disconnect(true);
			return;
		}
		if (m_phase == Phase::Editing) {
			if (!m_session.Snapshot().localCleanupConfirmed) return;
			if (id == Kind && code == CBN_SELCHANGE) Label();
			if (id == IDOK || id == Browse) Begin(id == Browse);
			return;
		}
		if (m_phase != Phase::Browsing) return;
		const auto path = Read(Item(Path));
		if (id == Path && code == EN_CHANGE) {
			ResetPage();
			UpdateControls();
			Report(LS(STR_WORKBENCH_REMOTE_PICKER_PROMPT));
		} else if (id == Change && !m_fixed) Disconnect(false);
		else if (id == Home) BrowseHome();
		else if (id == Up) {
			if (auto parent = RemoteDirectoryPage::Parent(path)) List(*parent);
		} else if (id == Browse || id == Reload) List(path);
		else if (id == Next && m_page && !m_page->NextCursor().empty()) {
			List(m_page->Folder(), m_page->NextCursor());
		} else if (id == IDOK || (id == Folders && code == LBN_DBLCLK)) {
			auto selected = path;
			const auto index = ::SendMessageW(Item(Folders), LB_GETCURSEL, 0, 0);
			if (m_page && index != LB_ERR) {
				const auto child = m_page->Child(static_cast<std::size_t>(index));
				if (!child) return;
				selected = *child;
			}
			if (id == Folders) {
				if (index != LB_ERR) List(selected);
				return;
			}
			if (!IsRemoteWorkspaceValid(selected)) {
				Report(LS(STR_WORKBENCH_REMOTE_PICKER_BAD_PATH));
			} else if (m_session.OpenBrowsedFolder(selected)) {
				m_directory = std::move(selected);
				m_phase = Phase::Opening;
				Report(LS(STR_WORKBENCH_REMOTE_PICKER_STARTING));
				UpdateControls();
			} else {
				Report(LS(STR_WORKBENCH_REMOTE_PICKER_FAILED));
			}
		}
	}

	RemoteSession& m_session;
	RemoteConnectionOptions m_initial;
	bool m_fixed;
	cxx::WindowMessage::Handle m_window{};
	sakura::win32::WindowTimer m_poll;
	theme::CThemeFont m_font;
	bool m_initialized = false;
	Phase m_phase = Phase::Editing;
	std::wstring m_directory;
	std::optional<RemoteDirectoryPage> m_page;
	std::shared_ptr<std::optional<RemoteReply>> m_reply;
};
} // namespace

bool RemoteConnectionDialog::DoModal(cxx::WindowMessage::Handle owner, RemoteSession& session, RemoteConnectionOptions initial, bool lockTarget)
{
	const auto state = session.Snapshot().state;
	if ((state != State::Disconnected && state != State::Failed)
		|| !session.Snapshot().localCleanupConfirmed || initial.workspace.find(L'\0') != std::wstring::npos
		|| initial.target.find(L'\0') != std::wstring::npos
		|| (lockTarget && !IsValidRemoteTarget(initial.kind, initial.target))) return false;
	// The system dialog manager owns the modal pump, keyboard navigation,
	// owner re-enabling and window destruction, including a WM_QUIT exit.
	Picker picker(session, std::move(initial), lockTarget);
	const auto result = RemotePickerDialog::Show(owner, 320, &Picker::Procedure, picker);
	if (result == IDOK && session.IsConnected()) return true;
	if (session.Snapshot().state != State::Disconnected && session.Snapshot().state != State::Failed) {
		session.Disconnect();
	}
	return false;
}

} // namespace remote::window
