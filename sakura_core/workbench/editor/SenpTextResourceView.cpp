/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include "util/os.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/editor/SenpTextResourceView.h"
#include "workbench/controls/COverlayScrollbar.h"
#include "theme/CThemeService.h"
#include "CSelectLang.h"
#include <CommCtrl.h>
#include <Richedit.h>
#include <algorithm>
#include <cwchar>
#include <optional>
#include <stdexcept>

namespace workbench::editor {
using cxx::WindowMessage;
using platform::foundation::CallbackBoundary;
namespace {
using namespace senp;
std::wstring Localized(UINT id, const wchar_t* fallback)
{
	const auto text = CSelectLang::LoadStringW(id);
	return text.empty() ? std::wstring(fallback) : std::wstring(text);
}
bool ValidEnd(const TextResourceChunk& chunk) noexcept
{
	const bool failure = chunk.End() == TextResourceEnd::Failed || chunk.End() == TextResourceEnd::Cancelled || chunk.End() == TextResourceEnd::LimitExceeded;
	switch (chunk.State()) {
	case TextResourceState::Loading: return chunk.End() == TextResourceEnd::None;
	case TextResourceState::Complete: return chunk.End() == TextResourceEnd::Complete;
	case TextResourceState::Partial: return failure && chunk.Length() > 0;
	case TextResourceState::Failed: return failure && chunk.Length() == 0;
	default: return false;
	}
}
}
struct SenpTextResourceView::Impl {
private:
	friend class SenpTextResourceView;
	const TextResourceScope scope{};
	const std::wstring handle;
	const std::wstring snapshotTitle;
	CopySink copy;
	SenpTextResourceDecoder decoder;
	// Keep the module loaded until all native windows and subclass calls retire.
	cxx::ResourceHolder<&::FreeLibrary> richEdit;
	cxx::ResourceHolder<&::DestroyWindow> root;
	WindowMessage::Handle text{}, status{}, query{};
	bool findVisible{}, nativeFailure{}, updatingScrollbars{}, appending{};
	controls::COverlayScrollbar verticalScrollbar;
	controls::COverlayScrollbar horizontalScrollbar{controls::OverlayScrollbarOrientation::Horizontal};
	SIZE contentExtent{};
	unsigned int dpi{ 96 };
	std::size_t characters{}, knownLength{};
	TextResourceState state{ TextResourceState::Loading };
	TextResourceEnd end{ TextResourceEnd::None };
	UINT feedbackResource{};
	class SourceEnd final {
	public:
		explicit SourceEnd(const TextResourceChunk& chunk) noexcept
			: m_state(chunk.State()), m_end(chunk.End()), m_length(chunk.Length()) {}
		[[nodiscard]] bool Matches(const TextResourceChunk& chunk) const noexcept
		{
			return m_state == chunk.State() && m_end == chunk.End() && m_length == chunk.Length();
		}

	private:
		const TextResourceState m_state;
		const TextResourceEnd m_end;
		const std::size_t m_length;
	};
	std::optional<SourceEnd> sourceEnd;
	theme::ThemePalette palette{ theme::CThemeService::PaletteFor(theme::ThemeMode::Dark) };
	theme::CThemeFont editorFont, chromeFont;
public:
	Impl(TextResourceScope scopeValue, std::wstring handleValue, CopySink copyValue)
		: scope(std::move(scopeValue)), handle(std::move(handleValue)), copy(std::move(copyValue)) {
		if (handle.empty() || handle.size() > 512) throw std::invalid_argument("A text view requires a bounded resource handle.");
	}
	Impl(std::wstring title, CopySink copyValue) : snapshotTitle(std::move(title)), copy(std::move(copyValue)) {
		if (snapshotTitle.empty()) throw std::invalid_argument("A snapshot requires a title.");
	}
	Impl(const Impl&) = delete;
	Impl& operator=(const Impl&) = delete;
	~Impl() { Close(); }
private:
	bool Closed() const noexcept { return state == TextResourceState::Closed; }
	bool Readable() const noexcept { return text && !Closed() && state != TextResourceState::Expired; }
	template<class Action, class Result>
	Result Invoke(Action&& action, Result failed) noexcept {
		return CallbackBoundary::Invoke(action, [&]() noexcept { Close(); return failed; });
	}
	template<class Action>
	void Project(Action&& update) noexcept {
		if (!Closed() && !CallbackBoundary::Try(update)) Close();
	}
	std::wstring Title() const {
		return snapshotTitle.empty() ? Localized(STR_WORKBENCH_LOG_READ_ONLY, L"Read-only log") : snapshotTitle;
	}
	std::wstring Placeholder() const {
		return snapshotTitle.empty()
			? Localized(STR_WORKBENCH_LOG_FIND_PLACEHOLDER, L"Find in log (Enter / Shift+Enter)")
			: Localized(STR_WORKBENCH_DOCUMENT_FIND_PLACEHOLDER, L"Find in document (Enter / Shift+Enter)");
	}
	int Scale(int value) const noexcept { return ::MulDiv(value, dpi, 96); }
	CHARRANGE Selection() const noexcept { CHARRANGE range{}; if (text) ::SendMessageW(text, EM_EXGETSEL, 0, WindowMessage::ToLong(&range)); return range; }
	void UpdateScrollbars() noexcept {
		if (Closed() || !text || appending || updatingScrollbars) return;
		// Hidden Rich Edit scrollbars stop updating SCROLLINFO. Its native
		// content-size notification and pixel position remain authoritative.
		updatingScrollbars = true;
		RECT client{}; ::GetClientRect(text, &client);
		POINT point{}; ::SendMessageW(text, EM_GETSCROLLPOS, 0, WindowMessage::ToLong(&point));
		verticalScrollbar.SetScrollModel({ contentExtent.cy, client.bottom, point.y });
		horizontalScrollbar.SetScrollModel({ contentExtent.cx, client.right, point.x });
		verticalScrollbar.Update(); horizontalScrollbar.Update();
		updatingScrollbars = false;
	}
	void ScrollTo(int position, bool horizontal) noexcept {
		if (Closed() || !text) return;
		POINT point{}; ::SendMessageW(text, EM_GETSCROLLPOS, 0, WindowMessage::ToLong(&point));
		if (horizontal) point.x = position; else point.y = position;
		// Rich Edit's pixel API preserves the full position. A thumb position
		// packed into WM_VSCROLL/WM_HSCROLL would truncate at 65,535 pixels.
		::SendMessageW(text, EM_SETSCROLLPOS, 0, WindowMessage::ToLong(&point));
		UpdateScrollbars();
	}
	void Status(UINT message = 0) {
		if (!status) return;
		if (message) feedbackResource = message;
		std::wstring sourceStatus;
		if (!snapshotTitle.empty()) sourceStatus = snapshotTitle;
		else switch (state) {
		case TextResourceState::Loading: sourceStatus = Localized(STR_WORKBENCH_LOG_LOADING, L"Loading log..."); break;
		case TextResourceState::Complete: sourceStatus = characters ? Localized(STR_WORKBENCH_LOG_READ_ONLY, L"Read-only log") : Localized(STR_WORKBENCH_LOG_EMPTY, L"The log is empty."); break;
		case TextResourceState::Partial: sourceStatus = end == TextResourceEnd::LimitExceeded ? Localized(STR_WORKBENCH_LOG_PARTIAL_LIMIT, L"Partial log: the size limit was reached.")
			: end == TextResourceEnd::Cancelled ? Localized(STR_WORKBENCH_LOG_PARTIAL_CANCELLED, L"Partial log: loading was cancelled.") : Localized(STR_WORKBENCH_LOG_PARTIAL_FAILED, L"Partial log: loading failed."); break;
		case TextResourceState::Failed: sourceStatus = Localized(STR_WORKBENCH_LOG_LOAD_FAILED, L"The log could not be loaded."); break;
		case TextResourceState::Expired: sourceStatus = Localized(STR_WORKBENCH_LOG_EXPIRED, L"This log is no longer available."); break;
		default: sourceStatus = Localized(STR_WORKBENCH_LOG_CLOSED, L"The log is closed."); break;
		}
		if (feedbackResource) {
			const auto feedback = Localized(feedbackResource, L"The selection could not be copied. Try again.");
			if (!feedback.empty()) sourceStatus += L"  " + feedback;
		}
		if (!::SetWindowTextW(status, sourceStatus.c_str())) Close();
	}
	void LayoutChildren() noexcept {
		if (!root || !text || !status || !query) return;
		RECT bounds{};
		if (!::GetClientRect(root, &bounds)) { Close(); return; }
		const int width = bounds.right, height = bounds.bottom;
		const int findHeight = findVisible ? (std::min)(height, Scale(30)) : 0;
		const int statusHeight = (std::min)(height - findHeight, Scale(22));
		constexpr UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS | SWP_NOREDRAW;
		if (!::SetWindowPos(query, nullptr, Scale(6), Scale(3), (std::max)(0, width - Scale(12)), (std::max)(0, findHeight - Scale(6)), flags)
			|| !::SetWindowPos(text, nullptr, 0, findHeight, width, (std::max)(0, height - statusHeight - findHeight), flags)
			|| !::SetWindowPos(status, nullptr, Scale(6), height - statusHeight, (std::max)(0, width - Scale(12)), statusHeight, flags)) { Close(); return; }
		UpdateScrollbars();
		if (root) ::RedrawWindow(root, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
	}
	void Revoke() noexcept {
		state = TextResourceState::Closed;
		decoder.Close();
		sourceEnd.reset();
		characters = feedbackResource = 0;
		findVisible = false;
		text = status = query = nullptr;
		copy = {};
	}
	void Close() noexcept {
		if (Closed()) return;
		Revoke();
		verticalScrollbar.Destroy();
		horizontalScrollbar.Destroy();
		root.reset(nullptr);
	}
	void Fail(TextResourceEnd reason) {
		if (state != TextResourceState::Loading) return;
		state = characters ? TextResourceState::Partial : TextResourceState::Failed;
		end = reason == TextResourceEnd::Cancelled || reason == TextResourceEnd::LimitExceeded ? reason : TextResourceEnd::Failed;
		decoder.Close(); feedbackResource = 0; Status();
	}
	void EraseRevokedText() noexcept {
		// An unconfirmed erase cannot leave private text in an accessible control.
		if ((text && (!::SetWindowTextW(text, L"") || ::GetWindowTextLengthW(text) != 0))
			|| (query && (!::SetWindowTextW(query, L"") || ::GetWindowTextLengthW(query) != 0))) Close();
	}
	void Expire() {
		if (Closed()) return;
		decoder.Close(); state = TextResourceState::Expired; end = TextResourceEnd::Revoked;
		characters = feedbackResource = 0;
		copy = {};
		EraseRevokedText();
		Status(); UpdateScrollbars();
	}
	std::wstring SelectedText(bool currentLine) const {
		if (!Readable()) return {};
		auto range = Selection(); bool lineCopy = false;
		if (range.cpMin == range.cpMax && currentLine) {
			const auto line = ::SendMessageW(text, EM_EXLINEFROMCHAR, 0, range.cpMin);
			range.cpMin = static_cast<LONG>(::SendMessageW(text, EM_LINEINDEX, line, 0));
			const auto next = ::SendMessageW(text, EM_LINEINDEX, line + 1, 0);
			range.cpMax = next >= 0 ? static_cast<LONG>(next) : static_cast<LONG>(characters); lineCopy = true;
		}
		if (range.cpMin < 0 || range.cpMax < range.cpMin || static_cast<std::size_t>(range.cpMax) > characters) return {};
		std::wstring result(static_cast<std::size_t>(range.cpMax - range.cpMin) + 1, L'\0');
		TEXTRANGEW request{ range, result.data() };
		const auto copied = ::SendMessageW(text, EM_GETTEXTRANGE, 0, WindowMessage::ToLong(&request));
		if (copied < 0 || static_cast<std::size_t>(copied) >= result.size()) return {};
		result.resize(static_cast<std::size_t>(copied));
		// Native text uses CR internally. Expose LF like the decoder and provider.
		std::replace(result.begin(), result.end(), L'\r', L'\n');
		if (lineCopy && (result.empty() || result.back() != L'\n')) result += L'\n';
		return result;
	}
	bool Copy() {
		// SelectedText checks admission before sending the native queries.
		// They can pump a close or revoke the document before publication.
		const auto value = SelectedText(true);
		if (value.empty() || !Readable()) return false;
		const auto sink = copy;
		const bool success = sink ? sink(value) : PublishUnicodeClipboardText(text, value);
		if (!success && Readable()) Status(STR_WORKBENCH_DOCUMENT_SELECTION_COPY_FAILED);
		return success;
	}
	void SelectAll() noexcept { if (Readable()) { CHARRANGE range{ 0, -1 }; ::SendMessageW(text, EM_EXSETSEL, 0, WindowMessage::ToLong(&range)); } }
	void ShowFind(bool visible) {
		if (!root || Closed()) return;
		findVisible = visible; ::ShowWindow(query, visible ? SW_SHOWNA : SW_HIDE); LayoutChildren();
		if (visible && query) { ::SetFocus(query); if (query) ::SendMessageW(query, EM_SETSEL, 0, -1); }
		else if (text) ::SetFocus(text);
	}
	SenpTextFindResult Find(std::wstring_view value, bool previous, bool matchCase) {
		if (!Readable()) return SenpTextFindResult::Closed;
		if (value.empty() || value.size() > 1024 || value.find_first_of(L"\r\n") != std::wstring_view::npos
			|| value.find(L'\0') != std::wstring_view::npos) return SenpTextFindResult::Invalid;
		const std::wstring queryValue(value); const auto selected = Selection();
		wchar_t currentQuery[1025]{}; ::GetWindowTextW(query, currentQuery, 1025);
		if (value != currentQuery && !::SetWindowTextW(query, queryValue.c_str())) Close();
		if (!Readable()) return SenpTextFindResult::Closed;
		FINDTEXTEXW request{}; request.lpstrText = queryValue.c_str();
		request.chrg = previous ? CHARRANGE{ selected.cpMin, 0 } : CHARRANGE{ selected.cpMax, -1 };
		const auto flags = (previous ? 0 : FR_DOWN) | (matchCase ? FR_MATCHCASE : 0);
		bool wrapped = false;
		if (::SendMessageW(text, EM_FINDTEXTEXW, flags, WindowMessage::ToLong(&request)) < 0) {
			request.chrg = previous ? CHARRANGE{ static_cast<LONG>(characters), selected.cpMin } : CHARRANGE{ 0, selected.cpMax };
			if (::SendMessageW(text, EM_FINDTEXTEXW, flags, WindowMessage::ToLong(&request)) < 0) {
				Status(snapshotTitle.empty() ? STR_WORKBENCH_LOG_FIND_NO_RESULTS : STR_WORKBENCH_DOCUMENT_FIND_NO_RESULTS);
				return Readable() ? SenpTextFindResult::NotFound : SenpTextFindResult::Closed;
			}
			wrapped = true;
		}
		::SendMessageW(text, EM_EXSETSEL, 0, WindowMessage::ToLong(&request.chrgText)); ::SendMessageW(text, EM_SCROLLCARET, 0, 0);
		UpdateScrollbars();
		if (snapshotTitle.empty()) Status(wrapped ? STR_WORKBENCH_LOG_FIND_WRAPPED : STR_WORKBENCH_LOG_FIND_MATCH);
		else Status(wrapped ? STR_WORKBENCH_DOCUMENT_FIND_WRAPPED : STR_WORKBENCH_DOCUMENT_FIND_MATCH);
		if (!Readable()) return SenpTextFindResult::Closed;
		return wrapped ? SenpTextFindResult::Wrapped : SenpTextFindResult::Found;
	}
	SenpTextFindResult FindCurrent(bool previous) {
		if (!Readable()) return SenpTextFindResult::Closed;
		wchar_t value[1025]{}; ::GetWindowTextW(query, value, 1025); return Find(value, previous, false);
	}
	static LRESULT CALLBACK ChildProcedure(WindowMessage::Handle window, UINT message, WindowMessage::Word wParam,
		WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR context) noexcept {
		auto& self = *reinterpret_cast<Impl*>(context);
		if (message == WM_NCDESTROY) {
			::RemoveWindowSubclass(window, ChildProcedure, id);
			const auto result = ::DefSubclassProc(window, message, wParam, lParam);
			self.Close();
			return result;
		}
		if (self.Closed() || window == self.status) return ::DefSubclassProc(window, message, wParam, lParam);
		return self.Invoke([&]() -> LRESULT {
			const bool body = window == self.text;
			if (body && (message == WM_PASTE || message == WM_CUT || message == WM_CLEAR || message == WM_UNDO || message == EM_REDO)) return 0;
			if (body && message == WM_COPY) return self.Copy() ? 1 : 0;
			if (message == WM_KEYDOWN) {
				const bool control = (::GetKeyState(VK_CONTROL) & 0x8000) != 0, shift = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
				if (body && control && wParam == 'A') { self.SelectAll(); return 0; }
				if (body && control && wParam == 'C') { (void)self.Copy(); return 0; }
				if (control && wParam == 'F') { self.ShowFind(true); return 0; }
				if (wParam == VK_F3 || (!body && wParam == VK_RETURN)) { self.FindCurrent(shift); return 0; }
				if (wParam == VK_ESCAPE && self.findVisible) { self.ShowFind(false); return 0; }
			}
			if (message == WM_CHAR && (body || wParam == VK_RETURN || wParam == VK_ESCAPE)) return 0;
			const auto result = ::DefSubclassProc(window, message, wParam, lParam);
			if (body && (message == WM_VSCROLL || message == WM_HSCROLL || message == WM_MOUSEWHEEL
				|| message == WM_MOUSEHWHEEL || message == WM_KEYDOWN || message == WM_SIZE || message == EM_SETSCROLLPOS)) self.UpdateScrollbars();
			return result;
		}, LRESULT{});
	}
	static LRESULT CALLBACK RootProcedure(WindowMessage::Handle window, UINT message, WindowMessage::Word wParam,
		WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR context) noexcept {
		auto& self = *reinterpret_cast<Impl*>(context);
		if (message == WM_DESTROY || message == WM_NCDESTROY) {
			(void)self.root.release();
			if (!self.Closed()) self.Revoke();
			if (message == WM_NCDESTROY) {
				self.verticalScrollbar.Detach();
				self.horizontalScrollbar.Detach();
				::RemoveWindowSubclass(window, RootProcedure, id);
			}
			return ::DefSubclassProc(window, message, wParam, lParam);
		}
		if (self.Closed()) return ::DefSubclassProc(window, message, wParam, lParam);
		switch (message) {
		case WM_SIZE: self.LayoutChildren(); return 0;
		case WM_SETFOCUS: if (self.text) ::SetFocus(self.text); return 0;
		case WM_COMMAND:
			if (WindowMessage::Sender(lParam) == self.text && (HIWORD(wParam) == EN_ERRSPACE || HIWORD(wParam) == EN_MAXTEXT)) self.nativeFailure = true;
			break;
		case WM_NOTIFY:
			if (const auto* notification = reinterpret_cast<const NMHDR*>(lParam);
				notification && notification->hwndFrom == self.text && notification->code == EN_REQUESTRESIZE) {
				const auto& bounds = reinterpret_cast<const REQRESIZE*>(lParam)->rc;
				const auto width = static_cast<std::int64_t>(bounds.right) - bounds.left, height = static_cast<std::int64_t>(bounds.bottom) - bounds.top;
				if (width < 0 || height < 0 || width > LONG_MAX || height > LONG_MAX) { self.Close(); return 0; }
				self.contentExtent = { static_cast<LONG>(width), static_cast<LONG>(height) }; self.UpdateScrollbars(); return 0;
			}
			break;
		case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC:
			::SetBkColor(reinterpret_cast<HDC>(wParam), self.palette.Color(theme::ColorRole::Canvas).ToColorRef());
			::SetTextColor(reinterpret_cast<HDC>(wParam), self.palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
			::SetDCBrushColor(reinterpret_cast<HDC>(wParam), self.palette.Color(theme::ColorRole::Canvas).ToColorRef());
			return reinterpret_cast<LRESULT>(::GetStockObject(DC_BRUSH));
		case WM_ERASEBKGND: {
			RECT bounds{}; ::GetClientRect(window, &bounds); ::SetDCBrushColor(reinterpret_cast<HDC>(wParam), self.palette.Color(theme::ColorRole::Canvas).ToColorRef());
			::FillRect(reinterpret_cast<HDC>(wParam), &bounds, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH))); return 1;
		}
		case WM_PAINT: {
			PAINTSTRUCT paint{}; const auto dc = ::BeginPaint(window, &paint);
			::SetDCBrushColor(dc, self.palette.Color(theme::ColorRole::Canvas).ToColorRef());
			::FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
			::EndPaint(window, &paint); return 0;
		}
		default: break;
		}
		return ::DefSubclassProc(window, message, wParam, lParam);
	}
	SenpTextViewResult Append(const std::wstring& value) {
		// WM_SETREDRAW changes the visibility bit independently of the containing
		// tab. One scope owns both redraw and the reentrant-append exclusion.
		class AppendScope final {
		public:
			explicit AppendScope(Impl& view) noexcept
				: m_view(view), m_redraw((::GetWindowLongPtrW(view.text, GWL_STYLE) & WS_VISIBLE) != 0) {
				m_view.appending = true;
			}
			void SuspendRedraw() const noexcept {
				if (m_redraw && m_view.text) ::SendMessageW(m_view.text, WM_SETREDRAW, FALSE, 0);
			}
			~AppendScope() {
				if (m_redraw && m_view.text) ::SendMessageW(m_view.text, WM_SETREDRAW, TRUE, 0);
				if (m_view.text) ::RedrawWindow(m_view.text, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
				m_view.appending = false;
				m_view.UpdateScrollbars();
			}
		private:
			Impl& m_view;
			const bool m_redraw;
		} restore(*this);
		const auto selection = Selection();
		POINT scroll{};
		::SendMessageW(text, EM_GETSCROLLPOS, 0, WindowMessage::ToLong(&scroll));
		restore.SuspendRedraw();
		CHARRANGE append{ static_cast<LONG>(characters), static_cast<LONG>(characters) };
		::SendMessageW(text, EM_EXSETSEL, 0, WindowMessage::ToLong(&append));
		if (state != TextResourceState::Loading) return Closed() ? SenpTextViewResult::Closed : SenpTextViewResult::Stale;
		nativeFailure = false;
		::SendMessageW(text, EM_REPLACESEL, FALSE, WindowMessage::ToLong(value.c_str()));
		if (Closed()) return SenpTextViewResult::Closed;
		if (state == TextResourceState::Expired) {
			// Expiry can run in an outer subclass before Rich Edit processes
			// the in-flight replacement. Erase again after native dispatch.
			EraseRevokedText();
			return Closed() ? SenpTextViewResult::Failed : SenpTextViewResult::Stale;
		}
		// EM_REPLACESEL has no reliable success result. Check the insertion
		// point without scanning the whole retained log after every chunk.
		const auto inserted = Selection();
		const auto expected = static_cast<LONG>(characters + value.size());
		if (nativeFailure || state != TextResourceState::Loading || inserted.cpMin != expected || inserted.cpMax != expected) {
			Close();
			return SenpTextViewResult::Failed;
		}
		characters += value.size();
		::SendMessageW(text, EM_EXSETSEL, 0, WindowMessage::ToLong(&selection));
		::SendMessageW(text, EM_SETSCROLLPOS, 0, WindowMessage::ToLong(&scroll));
		::SendMessageW(text, EM_SETMODIFY, FALSE, 0);
		return SenpTextViewResult::Applied;
	}
	SenpTextViewResult Apply(const TextResourceScope& current, const TextResourceChunk& chunk) {
		if (Closed() || !text) return SenpTextViewResult::Closed;
		if (!snapshotTitle.empty()) return SenpTextViewResult::Invalid;
		if (current != scope || chunk.Handle() != handle || chunk.Revision() != scope.Revision()) return SenpTextViewResult::Stale;
		if (chunk.Result() == TextResourceResult::Expired && chunk.State() == TextResourceState::Expired
			&& chunk.End() == TextResourceEnd::Revoked && chunk.Bytes().empty() && chunk.Length() == 0) {
			Expire();
			return Closed() ? SenpTextViewResult::Failed : SenpTextViewResult::Applied;
		}
		if (appending || state == TextResourceState::Expired || decoder.IsClosed()) return SenpTextViewResult::Stale;
		if (chunk.Result() != TextResourceResult::Accepted || !ValidEnd(chunk) || chunk.Length() > SenpTextResourceStore::kResourceBytes
			|| chunk.Bytes().size() > SenpTextResourceStore::kChunkBytes || chunk.Length() < knownLength || chunk.Offset() > chunk.Length()
			|| chunk.Bytes().size() > chunk.Length() - chunk.Offset() || (chunk.Bytes().empty() && chunk.Offset() < chunk.Length())) return SenpTextViewResult::Invalid;
		if (chunk.Offset() != decoder.Offset()) return SenpTextViewResult::Stale;
		if (sourceEnd && !sourceEnd->Matches(chunk)) return SenpTextViewResult::Stale;
		const bool terminal = chunk.State() != TextResourceState::Loading;
		const bool final = terminal && chunk.Offset() + chunk.Bytes().size() == chunk.Length();
		auto decoded = decoder.Decode(chunk.Offset(), chunk.Bytes(), final);
		if (decoded.result != TextDecodeResult::Accepted) { Fail(TextResourceEnd::Failed); Status(STR_WORKBENCH_LOG_DECODE_FAILED); return SenpTextViewResult::DecodeFailed; }
		if (terminal && !sourceEnd) sourceEnd.emplace(chunk);
		knownLength = chunk.Length();
		if (!decoded.text.empty()) {
			const auto appended = Append(decoded.text);
			if (appended != SenpTextViewResult::Applied) return appended;
		}
		if (Closed()) return SenpTextViewResult::Closed;
		if (state != TextResourceState::Loading) return SenpTextViewResult::Stale;
		state = final ? chunk.State() : TextResourceState::Loading;
		end = final ? chunk.End() : TextResourceEnd::None;
		feedbackResource = 0;
		Status();
		return Closed() ? SenpTextViewResult::Failed : SenpTextViewResult::Applied;
	}
};

SenpTextResourceView::SenpTextResourceView(TextResourceScope scope, std::wstring handle, CopySink copy)
	: m_impl(std::make_unique<Impl>(std::move(scope), std::move(handle), std::move(copy))) {}
SenpTextResourceView::SenpTextResourceView(std::wstring snapshotTitle, CopySink copy)
	: m_impl(std::make_unique<Impl>(std::move(snapshotTitle), std::move(copy))) {}
SenpTextResourceView::~SenpTextResourceView() = default;
bool SenpTextResourceView::Create(WindowMessage::Handle parent)
{
	auto& self = *m_impl;
	if (self.Closed() || self.root || !::IsWindow(parent)) return false;
	return self.Invoke([&] {
		self.richEdit = ::LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (!self.richEdit) { self.Close(); return false; }
		const auto title = self.Title();
		self.root = ::CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", title.c_str(), WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
			0, 0, 1, 1, parent, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		if (!self.root || !::SetWindowSubclass(self.root, Impl::RootProcedure, 1, reinterpret_cast<DWORD_PTR>(&self))) { self.Close(); return false; }
		// The shared scrollbar windows overlap this sibling's client area.
		// Clip them out of Rich Edit painting, including its scroll blits.
		self.text = ::CreateWindowExW(0, MSFTEDIT_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS | WS_VSCROLL | WS_HSCROLL
			| ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_READONLY | ES_NOHIDESEL, 0, 0, 1, 1, self.root, nullptr, self.richEdit, nullptr);
		self.status = ::CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP, 0, 0, 1, 1, self.root, nullptr, nullptr, nullptr);
		self.query = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 1, 1, self.root, nullptr, nullptr, nullptr);
		if (!self.text || !self.status || !self.query || !::SetWindowSubclass(self.text, Impl::ChildProcedure, 1, reinterpret_cast<DWORD_PTR>(&self))
			|| !::SetWindowSubclass(self.status, Impl::ChildProcedure, 1, reinterpret_cast<DWORD_PTR>(&self))
			|| !::SetWindowSubclass(self.query, Impl::ChildProcedure, 1, reinterpret_cast<DWORD_PTR>(&self))
			|| ::SendMessageW(self.text, EM_SETTEXTMODE, TM_PLAINTEXT | TM_MULTICODEPAGE, 0) != 0) { self.Close(); return false; }
		::SendMessageW(self.text, EM_EXLIMITTEXT, 0, WindowMessage::ToLong(SenpTextResourceStore::kResourceBytes));
		::SendMessageW(self.text, EM_SETUNDOLIMIT, 0, 0); ::SendMessageW(self.text, EM_AUTOURLDETECT, 0, 0);
		::SendMessageW(self.text, EM_SETEVENTMASK, 0, ENM_REQUESTRESIZE);
		::SendMessageW(self.text, EM_SHOWSCROLLBAR, SB_VERT, FALSE); ::SendMessageW(self.text, EM_SHOWSCROLLBAR, SB_HORZ, FALSE);
		::SendMessageW(self.query, EM_LIMITTEXT, 1024, 0);
		const auto placeholder = self.Placeholder();
		::SendMessageW(self.query, EM_SETCUEBANNER, FALSE, WindowMessage::ToLong(placeholder.c_str()));
		if (!self.verticalScrollbar.Create(self.root, self.text, [&self](int position) { self.ScrollTo(position, false); }, controls::OverlayScrollbarSource::ExplicitModel)
			|| !self.horizontalScrollbar.Create(self.root, self.text, [&self](int position) { self.ScrollTo(position, true); },
				controls::OverlayScrollbarSource::ExplicitModel)) { self.Close(); return false; }
		SetStyle(self.palette, self.dpi); self.Status(); self.LayoutChildren(); return !self.Closed();
	}, false);
}
bool SenpTextResourceView::LoadSnapshot(std::wstring_view value)
{
	auto& self = *m_impl;
	if (!self.text || self.Closed() || self.snapshotTitle.empty() || self.state != TextResourceState::Loading
		|| value.size() > SenpTextResourceStore::kResourceBytes || value.find(L'\0') != std::wstring_view::npos) return false;
	return self.Invoke([&] {
		// Rich Edit indexes a paragraph separator as one CR. Supply those indices
		// directly so mixed line endings cannot skew selection, search or copy.
		if (value.starts_with(L'\ufeff')) value.remove_prefix(1);
		std::wstring normalized;
		normalized.reserve(value.size());
		for (std::size_t i = 0; i < value.size(); ++i) {
			if (value[i] == L'\r' && i + 1 < value.size() && value[i + 1] == L'\n') ++i;
			normalized.push_back(value[i] == L'\n' ? L'\r' : value[i]);
		}
		self.nativeFailure = false;
		::SendMessageW(self.text, EM_REPLACESEL, FALSE, WindowMessage::ToLong(normalized.c_str()));
		GETTEXTLENGTHEX length{ GTL_NUMCHARS | GTL_PRECISE, 1200 };
		if (!self.text || self.state != TextResourceState::Loading || self.nativeFailure ||
			::SendMessageW(self.text, EM_GETTEXTLENGTHEX, WindowMessage::ToWord(&length), 0)
				!= static_cast<LRESULT>(normalized.size())) {
			self.Close();
			return false;
		}
		self.characters = normalized.size();
		self.state = TextResourceState::Complete;
		self.end = TextResourceEnd::Complete;
		::SendMessageW(self.text, EM_SETMODIFY, FALSE, 0);
		::SendMessageW(self.text, EM_SETSEL, 0, 0);
		::SendMessageW(self.text, EM_SCROLLCARET, 0, 0);
		::SendMessageW(self.text, EM_REQUESTRESIZE, 0, 0);
		self.UpdateScrollbars();
		return !self.Closed();
	}, false);
}
SenpTextViewResult SenpTextResourceView::Apply(const TextResourceScope& scope, const TextResourceChunk& chunk)
{
	return m_impl->Invoke([&] { return m_impl->Apply(scope, chunk); }, SenpTextViewResult::Failed);
}
void SenpTextResourceView::Fail(TextResourceEnd reason) noexcept { m_impl->Project([&] { m_impl->Fail(reason); }); }
void SenpTextResourceView::Expire() noexcept { m_impl->Project([&] { m_impl->Expire(); }); }
void SenpTextResourceView::Close() noexcept { m_impl->Close(); }
void SenpTextResourceView::Layout(const RECT& bounds, unsigned int dpi)
{
	auto& self = *m_impl; if (!self.root || bounds.right < bounds.left || bounds.bottom < bounds.top) return;
	self.dpi = dpi ? dpi : 96;
	const auto width = bounds.right - static_cast<std::int64_t>(bounds.left);
	const auto height = bounds.bottom - static_cast<std::int64_t>(bounds.top);
	if (width > INT_MAX || height > INT_MAX
		|| !::SetWindowPos(self.root, nullptr, bounds.left, bounds.top, static_cast<int>(width), static_cast<int>(height),
			SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS)) self.Close();
	else self.LayoutChildren();
}
void SenpTextResourceView::SetStyle(const theme::ThemePalette& palette, unsigned int dpi)
{
	auto& self = *m_impl; if (self.Closed()) return; self.palette = palette; self.dpi = dpi ? dpi : 96;
	for (auto* bar : { &self.verticalScrollbar, &self.horizontalScrollbar }) {
		bar->SetDpi(self.dpi); bar->SetColors(controls::ResolveOverlayScrollbarColors(palette, palette.Color(theme::ColorRole::Canvas)));
	}
	if (!self.editorFont.Recreate(theme::ThemeFontKind::Editor, self.dpi) || !self.chromeFont.Recreate(theme::ThemeFontKind::Chrome, self.dpi)) { self.Close(); return; }
	if (self.text) {
		::SendMessageW(self.text, WM_SETFONT, WindowMessage::ToWord(self.editorFont.Get()), FALSE);
		::SendMessageW(self.status, WM_SETFONT, WindowMessage::ToWord(self.chromeFont.Get()), FALSE);
		::SendMessageW(self.query, WM_SETFONT, WindowMessage::ToWord(self.chromeFont.Get()), FALSE);
		::SendMessageW(self.text, EM_SETBKGNDCOLOR, 0, palette.Color(theme::ColorRole::Canvas).ToColorRef());
		CHARFORMAT2W format{}; format.cbSize = sizeof(format); format.dwMask = CFM_COLOR; format.crTextColor = palette.Color(theme::ColorRole::PrimaryText).ToColorRef();
		::SendMessageW(self.text, EM_SETCHARFORMAT, SCF_ALL, WindowMessage::ToLong(&format));
		::SendMessageW(self.text, EM_SETMODIFY, FALSE, 0);
		::SendMessageW(self.text, EM_REQUESTRESIZE, 0, 0); self.LayoutChildren();
	}
}
void SenpTextResourceView::RefreshStrings() noexcept
{
	m_impl->Project([&] {
		const auto title = m_impl->Title();
		const auto placeholder = m_impl->Placeholder();
		if (m_impl->root && !::SetWindowTextW(m_impl->root, title.c_str())) { m_impl->Close(); return; }
		if (m_impl->query) ::SendMessageW(m_impl->query, EM_SETCUEBANNER, FALSE, WindowMessage::ToLong(placeholder.c_str()));
		m_impl->Status();
	});
}
void SenpTextResourceView::ShowFind(bool visible) { m_impl->Project([&] { m_impl->ShowFind(visible); }); }
SenpTextFindResult SenpTextResourceView::FindCurrent(bool previous)
{
	return m_impl->Invoke([&] { return m_impl->FindCurrent(previous); }, SenpTextFindResult::Closed);
}
SenpTextFindResult SenpTextResourceView::Find(std::wstring_view query, bool previous, bool matchCase)
{
	return m_impl->Invoke([&] { return m_impl->Find(query, previous, matchCase); }, SenpTextFindResult::Closed);
}
void SenpTextResourceView::SelectAll() noexcept { m_impl->SelectAll(); }
bool SenpTextResourceView::Copy() { return m_impl->Invoke([&] { return m_impl->Copy(); }, false); }
std::wstring SenpTextResourceView::SelectedText(bool currentLineIfEmpty) const { return m_impl->SelectedText(currentLineIfEmpty); }
WindowMessage::Handle SenpTextResourceView::Window() const noexcept { return m_impl->root.get(); }
WindowMessage::Handle SenpTextResourceView::FocusWindow() const noexcept { return m_impl->text; }
SenpTextViewport SenpTextResourceView::Viewport() const noexcept
{
	const auto& self = *m_impl; const auto range = self.Selection(); POINT scroll{};
	if (self.text) ::SendMessageW(self.text, EM_GETSCROLLPOS, 0, WindowMessage::ToLong(&scroll));
	return { self.state, self.end, self.decoder.Offset(), self.characters, range.cpMin, range.cpMax, scroll.x, scroll.y, self.findVisible };
}

} // namespace workbench::editor
