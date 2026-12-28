/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include "remote/presentation/RemotePickerDialog.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "remote/presentation/RemoteSaveAsDialog.h"

#include "CSelectLang.h"
#include "apiwrap/DarkMode.h"
#include "remote/identity/RemoteIdentity.h"
#include "theme/CThemeService.h"

#include <algorithm>
#include <memory>
#include <utility>
#include <variant>
#include <vector>

namespace remote::window {
namespace {

enum Control { FolderLabel = 101, Folder, Up, Reload, Next, Entries, NameLabel, Name, Status };
constexpr UINT kReceived = WM_APP + 1;

std::wstring Parent(std::wstring_view path)
{
	const auto slash = path.rfind(L'/');
	return slash == path.npos ? std::wstring{} : std::wstring(path.substr(0, slash));
}

bool HasWindowsPrefix(std::wstring_view path)
{
	// A backslash inside a Linux filename stays literal. Do not interpret
	// pasted Windows drive, rooted or UNC paths as Linux resources.
	return path.starts_with(L'\\') || path.starts_with(L".\\") || path.starts_with(L"..\\")
		|| (path.size() >= 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')
			&& ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')));
}

bool IsLinuxName(std::wstring_view name)
{
	return name.find(L'/') == name.npos && !HasWindowsPrefix(name) && RemoteFiles::ValidPath(name);
}

// Only the dialog keeps a strong reference. The owner dispatches RemoteSession
// on its existing timer. A posted completion unwinds Poll before a prompt can
// start another modal message loop.
struct Pending {
	cxx::WindowMessage::Handle window{};
	std::variant<std::monostate, RemotePage, RemoteMetadata> result{};
};

enum class Purpose { Open, SaveAs };

class FilePicker final {
public:
	FilePicker(RemoteSession& session, RemoteFiles& files, std::wstring_view current, Purpose purpose)
		: m_session(session), m_files(files), m_options(session.Snapshot().options),
		  m_epoch(session.Snapshot().epoch), m_folder(Parent(current)), m_open(purpose == Purpose::Open),
		  m_initialName(m_open ? std::wstring_view{} : current.substr(current.rfind(L'/') + 1)) {}

	std::optional<RemoteSaveAsTarget> Show(cxx::WindowMessage::Handle owner)
	{
		if (!Current() || !m_epoch || !m_session.CanSend(L"list") || !m_session.CanSend(L"stat")
			|| (m_open && !m_session.CanSend(L"read"))) return std::nullopt;
		const auto result = RemotePickerDialog::Show(owner, 350, &Procedure, *this);
		m_pending.reset();
		if (m_operation) (void)m_files.Cancel(m_operation);
		if (result != IDOK || !Current()) return std::nullopt;
		return std::move(m_result);
	}

private:
	static INT_PTR CALLBACK Procedure(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wp, cxx::WindowMessage::Long lp)
	{
		auto* self = reinterpret_cast<FilePicker*>(::GetWindowLongPtrW(window, DWLP_USER));
		if (message == WM_INITDIALOG) {
			self = reinterpret_cast<FilePicker*>(lp);
			self->m_window = window;
			::SetWindowLongPtrW(window, DWLP_USER, lp);
		}
		if (!self) return FALSE;
		return platform::foundation::CallbackBoundary::Invoke([&]() -> INT_PTR {
			switch (message) {
			case WM_INITDIALOG:
				if (!self->Create()) ::EndDialog(window, IDCANCEL);
				return FALSE;
			case WM_COMMAND:
				self->Command(LOWORD(wp), HIWORD(wp));
				return TRUE;
			case kReceived:
				self->Complete();
				return TRUE;
			case WM_CLOSE:
				::EndDialog(window, IDCANCEL);
				return TRUE;
			case WM_DESTROY:
				self->m_pending.reset();
				self->m_window = nullptr;
				::SetWindowLongPtrW(window, DWLP_USER, 0);
				break;
			}
			return FALSE;
		}, [&]() -> INT_PTR {
			::EndDialog(window, IDCANCEL);
			return TRUE;
		});
	}

	bool Current() const
	{
		const auto& state = m_session.Snapshot();
		return m_session.IsConnected() && state.epoch == m_epoch && state.options.kind == m_options.kind
			&& state.options.target == m_options.target && state.options.workspace == m_options.workspace
			&& state.canonicalPath == m_options.workspace;
	}

	cxx::WindowMessage::Handle Item(int id) const { return ::GetDlgItem(m_window, id); }

	bool Create()
	{
		std::wstring title = m_open ? LS(STR_WORKBENCH_REMOTE_OPEN_FILE_TITLE) : LS(STR_WORKBENCH_REMOTE_SAVE_AS_TITLE);
		title += m_options.kind == RemoteKind::Wsl ? L"  [WSL: " : L"  [SSH: ";
		title += m_options.target + L"]";
		::SetWindowTextW(m_window, title.c_str());
		(void)m_font.RecreateForWindow(theme::ThemeFontKind::Chrome, m_window);
		auto add = [&](int id, LPCWSTR type, LPCWSTR text, DWORD style,
			int x, int y, int width, int height, DWORD extra = 0) {
			RECT rect{ x, y, x + width, y + height };
			::MapDialogRect(m_window, &rect);
			const auto control = ::CreateWindowExW(extra, type, text, WS_CHILD | WS_VISIBLE | style,
				rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, m_window,
				reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), ::GetModuleHandleW(nullptr), nullptr);
			if (!control) return false;
			::SendMessageW(control, WM_SETFONT, cxx::WindowMessage::ToWord(m_font.Get()), TRUE);
			return true;
		};
		constexpr DWORD edit = WS_TABSTOP | ES_AUTOHSCROLL;
		if (!add(FolderLabel, L"STATIC", LS(STR_WORKBENCH_REMOTE_PICKER_FOLDER), SS_NOPREFIX, 8, 8, 334, 10)
			|| !add(Folder, L"EDIT", L"", edit | ES_READONLY, 8, 18, 334, 12, WS_EX_CLIENTEDGE)
			|| !add(Up, L"BUTTON", LS(STR_WORKBENCH_REMOTE_PICKER_PARENT), WS_TABSTOP, 8, 34, 90, 16)
			|| !add(Reload, L"BUTTON", LS(STR_WORKBENCH_REMOTE_PICKER_RELOAD), WS_TABSTOP, 102, 34, 90, 16)
			|| !add(Next, L"BUTTON", LS(STR_WORKBENCH_REMOTE_PICKER_NEXT), WS_TABSTOP, 252, 34, 90, 16)
			|| !add(Entries, L"LISTBOX", L"", WS_TABSTOP | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL |
				WS_HSCROLL, 8, 54, 334, 104, WS_EX_CLIENTEDGE)
			|| !add(NameLabel, L"STATIC", m_open ? LS(STR_WORKBENCH_REMOTE_OPEN_FILE_PATH) : LS(STR_WORKBENCH_REMOTE_SAVE_AS_NAME), SS_NOPREFIX, 8, 163, 334, 10)
			|| !add(Name, L"EDIT", m_initialName.c_str(), edit, 8, 173, 334, 12, WS_EX_CLIENTEDGE)
			|| !add(Status, L"STATIC", L"", SS_NOPREFIX | SS_EDITCONTROL, 8, 189, 334, 25)
			|| !add(IDOK, L"BUTTON", m_open ? LS(STR_WORKBENCH_REMOTE_OPEN_FILE_OK) : LS(STR_WORKBENCH_COMMAND_SAVE), WS_TABSTOP | BS_DEFPUSHBUTTON, 172, 217, 83, 17)
			|| !add(IDCANCEL, L"BUTTON", LS(STR_WORKBENCH_QUICK_INPUT_CANCEL), WS_TABSTOP, 259, 217, 83, 17)) return false;

		// Use the same native control renderer as CDialog after creating the
		// dynamic children. Keep the standard list's keyboard and UIA support.
		if (!theme::CThemeService::IsHighContrastActive()) {
			DarkMode::setDarkWndNotifySafeEx(m_window, true, true);
			DarkMode::setWindowEraseBgSubclass(m_window);
		}
		RECT spacing{ 0, 0, 3, 11 };
		::MapDialogRect(m_window, &spacing);
		::SendMessageW(Item(Entries), LB_SETITEMHEIGHT, 0, spacing.bottom);
		for (const int id : { Folder, Name }) {
			::SendMessageW(Item(id), EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
				MAKELPARAM(spacing.right, spacing.right));
		}
		m_initialized = true;
		List(m_folder);
		::SetFocus(Item(Name));
		::SendMessageW(Item(Name), EM_SETSEL, 0, -1);
		return true;
	}

	void Update(UINT message)
	{
		const bool idle = !m_pending && !m_confirming;
		::EnableWindow(Item(Up), idle && !m_folder.empty());
		::EnableWindow(Item(Reload), idle);
		::EnableWindow(Item(Next), idle && m_page.nextCursor.has_value());
		::EnableWindow(Item(Entries), idle && !m_visible.empty());
		::EnableWindow(Item(Name), !m_confirming && m_checking.empty());
		::EnableWindow(Item(IDOK), idle && m_page.Succeeded());
		::SetWindowTextW(Item(Status), LS(message));
		// Disabling the active edit or list while the request is pending can
		// leave the modal dialog without a keyboard target on completion.
		if (idle && !::GetFocus()) ::SetFocus(Item(m_restoreListFocus && !m_visible.empty() ? Entries : Name));
	}

	auto Receiver()
	{
		m_pending = std::make_shared<Pending>();
		m_pending->window = m_window;
		return [weak = std::weak_ptr<Pending>(m_pending)](auto reply) {
			if (auto slot = weak.lock()) {
				slot->result = std::move(reply);
				if (!::PostMessageW(slot->window, kReceived, 0, 0)) ::EndDialog(slot->window, IDCANCEL);
			}
		};
	}

	void List(std::wstring folder, std::optional<RemoteCursor> cursor = {})
	{
		m_restoreListFocus = ::GetFocus() == Item(Entries);
		if (folder != m_folder || (m_open && !cursor)) m_selected.reset();
		if (m_open && folder != m_folder) ::SetWindowTextW(Item(Name), L"");
		m_folder = std::move(folder);
		auto path = m_options.workspace;
		if (!m_folder.empty()) {
			if (path != L"/") path += L'/';
			path += m_folder;
		}
		::SetWindowTextW(Item(Folder), path.c_str());
		::SendMessageW(Item(Entries), LB_RESETCONTENT, 0, 0);
		m_page = {};
		m_visible.clear();
		auto receive = Receiver();
		Update(STR_WORKBENCH_REMOTE_PICKER_LOADING);
		m_operation = m_files.List(m_folder, std::move(cursor), std::move(receive));
	}

	bool Supported(const RemoteEntry& entry) const
	{
		return (entry.type == L"directory" || (entry.type == L"file" && entry.links == 1))
			&& entry.version.Matches(m_session.Snapshot(), entry.path)
			&& !HasWindowsPrefix(entry.path) && IsLinuxName(entry.name)
			&& RemoteFileUri(m_options, entry.path).has_value();
	}

	void Display(RemotePage page)
	{
		if (!page.Succeeded() || page.epoch != m_epoch) {
			Update(page.errorCode == L"permission_denied" ? STR_WORKBENCH_REMOTE_PICKER_DENIED
				: STR_WORKBENCH_REMOTE_PICKER_FAILED);
			return;
		}
		m_page = std::move(page);
		std::sort(m_page.entries.begin(), m_page.entries.end(), [](const auto& a, const auto& b) {
			const bool folder = a.type == L"directory";
			return folder != (b.type == L"directory") ? folder : a.name < b.name;
		});
		const auto list = Item(Entries);
		for (std::size_t i = 0; i < m_page.entries.size(); ++i) {
			const auto& entry = m_page.entries[i];
			if (!Supported(entry)) continue;
			const auto label = entry.type == L"directory" ? entry.name + L"/" : entry.name;
			if (::SendMessageW(list, LB_ADDSTRING, 0, cxx::WindowMessage::ToLong(label.c_str())) < 0) {
				::EndDialog(m_window, IDCANCEL);
				return;
			}
			m_visible.push_back(i);
		}
		if (const auto dc = ::GetDC(list)) {
			const auto old = ::SelectObject(dc, m_font.Get());
			LONG extent = 0;
			for (const auto i : m_visible) {
				const auto& name = m_page.entries[i].name;
				SIZE size{};
				if (::GetTextExtentPoint32W(dc, name.data(), static_cast<int>(name.size()), &size)) {
					extent = (std::max)(extent, size.cx);
				}
			}
			if (old) ::SelectObject(dc, old);
			::ReleaseDC(list, dc);
			::SendMessageW(list, LB_SETHORIZONTALEXTENT, extent + 24, 0);
		}
		Update(m_page.unsupportedNames || m_visible.size() < m_page.entries.size()
			? STR_WORKBENCH_EXPLORER_REMOTE_UNSUPPORTED
			: m_open ? STR_WORKBENCH_REMOTE_OPEN_FILE_HINT : STR_WORKBENCH_REMOTE_SAVE_AS_HINT);
	}

	void Accept(std::wstring path, std::optional<RemoteVersion> expected)
	{
		if (m_open && !expected) {
			Update(STR_WORKBENCH_REMOTE_OPEN_FILE_MISSING);
			return;
		}
		if (!m_open && expected) {
			const auto uri = RemoteFileUri(m_options, path);
			if (!uri || !expected->Matches(m_session.Snapshot(), path)) {
				Update(STR_WORKBENCH_REMOTE_SAVE_AS_FAILED);
				return;
			}
			m_confirming = true;
			std::wstring prompt = LS(STR_WORKBENCH_REMOTE_SAVE_AS_REPLACE);
			prompt += L"\n\n" + uri->ToString();
			const auto answer = ::MessageBoxW(m_window, prompt.c_str(), LS(STR_WORKBENCH_REMOTE_SAVE_AS_TITLE),
				MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
			m_confirming = false;
			if (!m_window) return;
			if (answer != IDYES) {
				Update(STR_WORKBENCH_REMOTE_SAVE_AS_HINT);
				return;
			}
		}
		if (!Current() || (expected && !expected->Matches(m_session.Snapshot(), path))) {
			::EndDialog(m_window, IDCANCEL);
			return;
		}
		m_result.emplace(RemoteSaveAsTarget{ std::move(path), std::move(expected) });
		::EndDialog(m_window, IDOK);
	}

	void Choose(const RemoteEntry& entry, bool directoryOnly = false)
	{
		if (!Supported(entry)) Update(m_open ? STR_WORKBENCH_REMOTE_OPEN_FILE_UNSUPPORTED : STR_WORKBENCH_REMOTE_SAVE_AS_UNSUPPORTED);
		else if (entry.type == L"directory") List(entry.path);
		else if (directoryOnly) Update(STR_WORKBENCH_REMOTE_OPEN_FILE_INVALID);
		else Accept(entry.path, entry.version);
	}

	void Complete()
	{
		if (!m_pending || std::holds_alternative<std::monostate>(m_pending->result)) return;
		auto slot = std::move(m_pending);
		m_operation = 0;
		if (!Current()) {
			::EndDialog(m_window, IDCANCEL);
			return;
		}
		if (auto* page = std::get_if<RemotePage>(&slot->result)) {
			Display(std::move(*page));
			return;
		}
		auto path = std::exchange(m_checking, {});
		const auto& stat = std::get<RemoteMetadata>(slot->result);
		if (stat.epoch == m_epoch && stat.errorCode == L"not_found") {
			Accept(std::move(path), std::nullopt);
		} else if (stat.epoch == m_epoch && stat.Succeeded() && stat.entry.path == path) {
			Choose(stat.entry, m_checkDirectory);
		} else {
			Update(stat.errorCode == L"permission_denied" ? STR_WORKBENCH_EXPLORER_REMOTE_PERMISSION
				: STR_WORKBENCH_REMOTE_SAVE_AS_FAILED);
		}
	}

	std::optional<std::wstring> TypedPath(bool& directoryOnly) const
	{
		const int length = ::GetWindowTextLengthW(Item(Name));
		if (length <= 0 || length > (m_open ? 4095 : 255)) return std::nullopt;
		std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
		if (::GetWindowTextW(Item(Name), text.data(), length + 1) != length) return std::nullopt;
		text.resize(length);
		if (!m_open && !IsLinuxName(text)) return std::nullopt;
		if (HasWindowsPrefix(text)) return std::nullopt;
		// Resolve exactly once against the displayed Linux folder. Never
		// normalize a parent traversal, a drive path or a URI into this root.
		if (text.front() == L'/') {
			if (text == m_options.workspace) return std::wstring{};
			auto prefix = m_options.workspace;
			if (prefix != L"/") prefix.push_back(L'/');
			if (!text.starts_with(prefix)) return std::nullopt;
			text.erase(0, prefix.size());
			if (text.empty()) return text;
		} else if (!m_folder.empty()) text = m_folder + L"/" + text;
		directoryOnly = m_open && text.ends_with(L'/');
		if (directoryOnly) text.pop_back();
		if (HasWindowsPrefix(text) || !RemoteFiles::ValidPath(text) || !RemoteFileUri(m_options, text)) return std::nullopt;
		return text;
	}

	void Submit()
	{
		bool directoryOnly = false;
		const auto typed = TypedPath(directoryOnly);
		if (!typed) {
			Update(m_open ? STR_WORKBENCH_REMOTE_OPEN_FILE_INVALID : STR_WORKBENCH_REMOTE_SAVE_AS_INVALID);
			return;
		}
		const auto& path = *typed;
		if (path.empty()) return List({});
		// Preserve the selected version across pagination. A later Stat must
		// never silently upgrade the version the user chose to replace.
		if (m_selected && m_selected->path == path) return Choose(*m_selected, directoryOnly);
		const auto selected = std::find_if(m_page.entries.begin(), m_page.entries.end(),
			[&path](const auto& entry) { return entry.path == path; });
		if (selected != m_page.entries.end()) return Choose(*selected, directoryOnly);
		// A typed name may exist on another page. Only an explicit not_found
		// permits exclusive creation, never a denied or failed lookup.
		m_restoreListFocus = false;
		m_checkDirectory = directoryOnly;
		m_checking = path;
		auto receive = Receiver();
		Update(STR_WORKBENCH_REMOTE_SAVE_AS_CHECKING);
		m_operation = m_files.Stat(path, std::move(receive));
	}

	void Command(WORD id, WORD code)
	{
		if (!m_initialized) return;
		if (id == IDCANCEL || !Current()) {
			::EndDialog(m_window, IDCANCEL);
			return;
		}
		if (m_pending || m_confirming) return;
		if (id == Up && !m_folder.empty()) List(Parent(m_folder));
		else if (id == Reload) List(m_folder);
		else if (id == Next && m_page.nextCursor) List(m_folder, std::move(m_page.nextCursor));
		else if (id == Name && code == EN_CHANGE) {
			m_selected.reset();
			::SendMessageW(Item(Entries), LB_SETCURSEL, cxx::WindowMessage::ToWord(-1), 0);
		} else if (id == Entries && (code == LBN_SELCHANGE || code == LBN_DBLCLK)) {
			const auto index = static_cast<std::size_t>(::SendMessageW(Item(Entries), LB_GETCURSEL, 0, 0));
			if (index >= m_visible.size()) return;
			const auto& entry = m_page.entries[m_visible[index]];
			if (code == LBN_DBLCLK) Choose(entry);
			else if (entry.type == L"file") {
				::SetWindowTextW(Item(Name), entry.name.c_str());
				m_selected = entry;
				::SendMessageW(Item(Entries), LB_SETCURSEL, index, 0);
			}
		} else if (id == IDOK && m_page.Succeeded()) {
			const auto index = static_cast<std::size_t>(::SendMessageW(Item(Entries), LB_GETCURSEL, 0, 0));
			if (index < m_visible.size() && m_page.entries[m_visible[index]].type == L"directory") {
				Choose(m_page.entries[m_visible[index]]);
			} else Submit();
		}
	}

	RemoteSession& m_session;
	RemoteFiles& m_files;
	RemoteConnectionOptions m_options;
	std::uint64_t m_epoch;
	std::wstring m_folder;
	const bool m_open;
	std::wstring m_initialName;
	cxx::WindowMessage::Handle m_window{};
	theme::CThemeFont m_font;
	bool m_initialized{};
	bool m_confirming{};
	bool m_restoreListFocus{};
	bool m_checkDirectory{};
	std::shared_ptr<Pending> m_pending;
	RemoteFiles::Id m_operation{};
	std::wstring m_checking;
	RemotePage m_page;
	std::vector<std::size_t> m_visible;
	std::optional<RemoteEntry> m_selected;
	std::optional<RemoteSaveAsTarget> m_result;
};

std::optional<RemoteSaveAsTarget> Pick(const RemoteFileDialog& dialog, std::wstring_view currentPath, Purpose purpose)
{
	if (HasWindowsPrefix(currentPath) || !RemoteFileUri(dialog.session.Snapshot().options, currentPath))
		return std::nullopt;
	return FilePicker(dialog.session, dialog.files, currentPath, purpose).Show(dialog.owner);
}

} // namespace

std::optional<RemoteOpenFileTarget> RemoteFileDialog::Open(std::wstring_view currentPath) const
{
	auto choice = Pick(*this, currentPath, Purpose::Open);
	if (!choice || !choice->expected) return std::nullopt;
	return RemoteOpenFileTarget{ std::move(choice->path), std::move(*choice->expected) };
}

std::optional<RemoteSaveAsTarget> RemoteFileDialog::SaveAs(std::wstring_view currentPath) const
{
	return Pick(*this, currentPath, Purpose::SaveAs);
}

} // namespace remote::window
