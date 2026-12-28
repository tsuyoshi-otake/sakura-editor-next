/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include "workbench/editor/SenpReadonlyDocumentView.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include <span>
#include <sakura/foundation/CallbackBoundary.h>
#include "markdown/CMarkdownPreviewWnd.h"
#include "workbench/controls/CInputBoxGeometry.h"
#include "theme/CThemeService.h"
#include "CSelectLang.h"
#include <CommCtrl.h>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace workbench::editor {
using cxx::WindowMessage;
using platform::foundation::CallbackBoundary;
namespace {
std::wstring Localized(UINT id, const wchar_t* fallback)
{
	const auto text = CSelectLang::LoadStringW(id);
	return text.empty() ? std::wstring(fallback) : std::wstring(text);
}
// Capture the document and translations on the UI thread. The preview
// worker owns this callable until completion, even after the view closes.
class ReadonlyPreviewPreparation final {
public:
	ReadonlyPreviewPreparation(std::shared_ptr<const senp::effect::PublishDocument> content,
		const std::optional<SenpStructuredSectionRange>& range)
		: m_content(std::move(content)), m_range(range),
		  m_field(Localized(STR_WORKBENCH_DOCUMENT_FIELD, L"Field")),
		  m_value(Localized(STR_WORKBENCH_DOCUMENT_VALUE, L"Value")) {}

	[[nodiscard]] markdown::Document operator()() const
	{
		auto result = PrepareSenpReadonlyDocument(*m_content, m_range, m_field, m_value);
		// WorkerState::Prepare converts an exception to a failed preparation.
		// An empty document would incorrectly commit a successful generation.
		if (result.result != SenpDocumentResult::Accepted) throw std::runtime_error("SENP document preparation failed.");
		return std::move(result).TakeDocument();
	}

private:
	std::shared_ptr<const senp::effect::PublishDocument> m_content;
	std::optional<SenpStructuredSectionRange> m_range;
	std::wstring m_field;
	std::wstring m_value;
};

markdown::Document Notice(std::wstring text)
{
	return markdown::Document::PlainText(std::move(text));
}
std::wstring StatusText(SenpDocumentState state)
{
	switch (state) {
	case SenpDocumentState::Dormant: return Localized(STR_WORKBENCH_DOCUMENT_NO_CONTENT, L"No content has been requested.");
	case SenpDocumentState::Loading: return Localized(STR_WORKBENCH_DOCUMENT_LOADING, L"Loading...");
	case SenpDocumentState::Failed: return Localized(STR_WORKBENCH_DOCUMENT_LOAD_FAILED, L"The document could not be loaded. Refresh to try again.");
	case SenpDocumentState::Expired: return Localized(STR_WORKBENCH_DOCUMENT_EXPIRED, L"This document is no longer available.");
	case SenpDocumentState::Closed: return Localized(STR_WORKBENCH_DOCUMENT_CLOSED, L"The document is closed.");
	default: return Localized(STR_WORKBENCH_DOCUMENT_UNAVAILABLE, L"The document is unavailable.");
	}
}
}
class SenpReadonlyDocumentView::Impl {
	friend class SenpReadonlyDocumentView;
	const std::optional<SenpStructuredSectionRange> sectionRange;
	SenpReadonlyDocument& model;
	markdown::CMarkdownPreviewWnd preview;
	cxx::ResourceHolder<&::DestroyWindow> root;
	WindowMessage::Handle query{}, status{};
	bool findVisible{}, statusVisible{};
	theme::ThemePalette palette{ theme::CThemeService::PaletteFor(theme::ThemeMode::Dark) };
	theme::CThemeFont chromeFont;
	RECT inputFrame{};
	int inputLineHeight{};
	unsigned int dpi{ 96 };
	SenpDocumentViewState state{ SenpDocumentViewState::Unavailable };
	std::optional<markdown::PreviewRenderKey> queued;
	std::uint64_t prepared{};
	UINT feedbackResource{};
public:
	Impl(SenpReadonlyDocument& value, rendering::FrameSurfaceId surfaceId, std::optional<SenpStructuredSectionRange> range)
		: sectionRange(range), model(value), preview({}, surfaceId)
	{
		if (!surfaceId) throw std::invalid_argument("A SENP document needs a distinct surface identity.");
	}
private:
	template<class Action, class Result>
	Result Invoke(Action&& action, Result unavailable) noexcept {
		if (state == SenpDocumentViewState::Closed) return unavailable;
		return CallbackBoundary::Invoke(action, [&]() noexcept { Close(); return unavailable; });
	}
	template<class Action>
	void Project(Action&& update) noexcept {
		if (state != SenpDocumentViewState::Closed && !CallbackBoundary::Try(update)) Close();
	}
	bool Current() const noexcept {
		return state == SenpDocumentViewState::Prepared && model.State() == SenpDocumentState::Ready
			&& queued && queued->Generation() == model.Generation();
	}
	bool Current(const std::optional<markdown::PreviewRenderKey>& expected) const noexcept {
		return Current() && queued == expected;
	}
	bool SetText(WindowMessage::Handle target, const wchar_t* text) noexcept {
		if (state == SenpDocumentViewState::Closed) return false;
		if (!target || !::SetWindowTextW(target, text)) { Close(); return false; }
		return state != SenpDocumentViewState::Closed;
	}
	bool HasLayoutTargets() const noexcept {
		return root && preview.IsCreated() && query && status;
	}
	void LayoutChild() {
		if (!HasLayoutTargets()) return;
		RECT bounds{};
		if (!::GetClientRect(root, &bounds)) { Close(); return; }
		const int findHeight = findVisible ? std::min<int>(bounds.bottom, ::MulDiv(30, dpi, 96)) : 0;
		const int statusHeight = statusVisible ? std::min<int>(bounds.bottom - findHeight, ::MulDiv(22, dpi, 96)) : 0;
		const int inset = ::MulDiv(6, dpi, 96), padding = ::MulDiv(3, dpi, 96);
		inputFrame = { inset, padding, std::max<int>(inset, bounds.right - inset), std::max(padding, findHeight - padding) };
		const auto editor = controls::CenterSingleLineEditor(inputFrame, inputLineHeight, ::MulDiv(4, dpi, 96), ::MulDiv(14, dpi, 96));
		constexpr auto flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS | SWP_NOREDRAW;
		if (!::SetWindowPos(query, nullptr, editor.left, editor.top, editor.right - editor.left, editor.bottom - editor.top, flags)
			|| !HasLayoutTargets() || !::SetWindowPos(status, nullptr, inset, bounds.bottom - statusHeight,
				std::max<int>(0, bounds.right - 2 * inset), statusHeight, flags)) { Close(); return; }
		if (!HasLayoutTargets()) return;
		bounds.top += findHeight; bounds.bottom -= statusHeight; preview.Layout(bounds, dpi);
		// Commit moved chrome and the preview together. Pending child paints can
		// otherwise expose the old heading/query position for a composited frame.
		if (HasLayoutTargets()) ::RedrawWindow(root, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
	}
	void Status(UINT resource) {
		if (!status) return;
		const auto text = resource ? Localized(resource, L"") : std::wstring{};
		if (!SetText(status, text.c_str())) return;
		feedbackResource = resource;
		statusVisible = !text.empty();
		::ShowWindow(status, statusVisible ? SW_SHOWNA : SW_HIDE);
		LayoutChild();
	}
	void SetFindCue() {
		if (!query) return;
		const auto text = Localized(STR_WORKBENCH_DOCUMENT_FIND_PLACEHOLDER, L"Find in document (Enter / Shift+Enter)");
		::SendMessageW(query, EM_SETCUEBANNER, FALSE, WindowMessage::ToLong(text.c_str()));
	}
	bool HasMetadataSection() const noexcept {
		const auto content = model.Content();
		if (!content) return false;
		const std::size_t first = sectionRange ? sectionRange->First() : 0;
		const std::size_t count = sectionRange ? sectionRange->Count() : content->sections.size();
		if (first > content->sections.size() || count > content->sections.size() - first) return false;
		const auto sections = std::span(content->sections).subspan(first, count);
		return std::ranges::any_of(sections, [](const auto& section) {
			return std::holds_alternative<senp::effect::MetadataSection>(section);
		});
	}
	void ShowFind(bool visible, bool focus = true) {
		if (!query || state == SenpDocumentViewState::Closed) return;
		findVisible = visible; ::ShowWindow(query, visible ? SW_SHOWNA : SW_HIDE); LayoutChild();
		if (!query) return;
		if (visible) {
			if (focus) ::SetFocus(query);
			if (query) ::SendMessageW(query, EM_SETSEL, 0, -1);
		}
		else {
			Status(0);
			if (focus && preview.IsCreated()) ::SetFocus(preview.GetHwnd());
		}
	}
	markdown::PreviewFindResult Find(std::wstring_view value, bool previous, bool matchCase) {
		if (!Current()) return markdown::PreviewFindResult::Unavailable;
		const auto key = queued;
		const auto result = preview.FindText(value, previous, matchCase);
		if (!Current(key)) return markdown::PreviewFindResult::Unavailable;
		if (value.size() <= 1024 && value.find(L'\0') == std::wstring_view::npos
			&& !SetText(query, std::wstring(value).c_str())) return markdown::PreviewFindResult::Unavailable;
		if (!Current(key)) return markdown::PreviewFindResult::Unavailable;
		switch (result) {
		case markdown::PreviewFindResult::Found: Status(STR_WORKBENCH_DOCUMENT_FIND_MATCH); break;
		case markdown::PreviewFindResult::Wrapped: Status(STR_WORKBENCH_DOCUMENT_FIND_WRAPPED); break;
		case markdown::PreviewFindResult::NotFound: Status(STR_WORKBENCH_DOCUMENT_FIND_NO_RESULTS); break;
		case markdown::PreviewFindResult::Invalid: Status(STR_WORKBENCH_DOCUMENT_FIND_INVALID); break;
		default: Status(STR_WORKBENCH_DOCUMENT_FIND_UNAVAILABLE); break;
		}
		return Current(key) ? result : markdown::PreviewFindResult::Unavailable;
	}
	bool Copy() noexcept {
		if (!Current()) return false;
		const auto key = queued;
		return Invoke([&] {
			const bool copied = preview.CopySelection();
			// A sink can synchronously close or replace the displayed document.
			// Its result belongs to this call, the feedback only to the original key.
			if (Current(key))
				Status(copied ? STR_WORKBENCH_DOCUMENT_SELECTION_COPIED : STR_WORKBENCH_DOCUMENT_SELECTION_COPY_FAILED);
			return copied;
		}, false);
	}
	void FindCurrent(bool previous) {
		wchar_t value[1025]{}; ::GetWindowTextW(query, value, 1025);
		if (!*value) ShowFind(true); else (void)Find(value, previous, false);
	}
	static LRESULT CALLBACK ChromeProcedure(WindowMessage::Handle window, UINT message, WindowMessage::Word wParam,
		WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR context) noexcept {
		auto& self = *reinterpret_cast<Impl*>(context);
		if (message == WM_NCDESTROY) {
			::RemoveWindowSubclass(window, ChromeProcedure, id);
			if (window == self.query) self.query = nullptr;
			if (window == self.status) self.status = nullptr;
			const auto result = ::DefSubclassProc(window, message, wParam, lParam);
			self.Close();
			return result;
		}
		if (window != self.query) return ::DefSubclassProc(window, message, wParam, lParam);
		return self.Invoke([&]() -> LRESULT {
			if (message == WM_SETFOCUS || message == WM_KILLFOCUS) {
				const auto result = ::DefSubclassProc(window, message, wParam, lParam);
				if (self.root) ::RedrawWindow(self.root, &self.inputFrame, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
				return result;
			}
			if (message == WM_GETDLGCODE) return DLGC_WANTALLKEYS | DLGC_WANTCHARS;
			if (message == WM_KEYDOWN && (wParam == VK_RETURN || wParam == VK_F3)) { self.FindCurrent((::GetKeyState(VK_SHIFT) & 0x8000) != 0); return 0; }
			if (message == WM_KEYDOWN && wParam == VK_ESCAPE) { self.ShowFind(false); return 0; }
			if (message == WM_CHAR && (wParam == VK_RETURN || wParam == VK_ESCAPE)) return 0;
			return ::DefSubclassProc(window, message, wParam, lParam);
		}, LRESULT{});
	}
	static LRESULT CALLBACK Procedure(WindowMessage::Handle window, UINT message, WindowMessage::Word wParam,
		WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR context) noexcept {
		auto& self = *reinterpret_cast<Impl*>(context);
		if (message == WM_DESTROY || message == WM_NCDESTROY) {
			// During external destruction Windows owns the remaining child teardown.
			// Revoke callbacks now, before it can notify a child subclass.
			(void)self.root.release();
			self.Revoke();
			if (message == WM_NCDESTROY) ::RemoveWindowSubclass(window, Procedure, id);
			return ::DefSubclassProc(window, message, wParam, lParam);
		}
		if (self.state == SenpDocumentViewState::Closed) return ::DefSubclassProc(window, message, wParam, lParam);
		return self.Invoke([&]() -> LRESULT {
			switch (message) {
			case WM_SIZE: self.LayoutChild(); return 0;
			case WM_SETFOCUS: if (self.preview.IsCreated()) ::SetFocus(self.preview.GetHwnd()); return 0;
			case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: {
				const auto background = message == WM_CTLCOLOREDIT ? self.palette.Color(theme::ColorRole::InputBackground).ToColorRef() : self.palette.Color(theme::ColorRole::Canvas).ToColorRef();
				::SetBkColor(reinterpret_cast<HDC>(wParam), background);
				::SetTextColor(reinterpret_cast<HDC>(wParam), self.palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
				::SetDCBrushColor(reinterpret_cast<HDC>(wParam), background);
				return reinterpret_cast<LRESULT>(::GetStockObject(DC_BRUSH));
			}
			case WM_ERASEBKGND: {
				RECT bounds{}; ::GetClientRect(window, &bounds);
				::SetDCBrushColor(reinterpret_cast<HDC>(wParam), self.palette.Color(theme::ColorRole::Canvas).ToColorRef());
				::FillRect(reinterpret_cast<HDC>(wParam), &bounds, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH))); return 1;
			}
			case WM_PAINT: {
				PAINTSTRUCT paint{}; const auto dc = ::BeginPaint(window, &paint);
				::SetDCBrushColor(dc, self.palette.Color(theme::ColorRole::Canvas).ToColorRef());
				::FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
				if (self.findVisible) {
					const auto brush = static_cast<HBRUSH>(::GetStockObject(DC_BRUSH));
					::SetDCBrushColor(dc, self.palette.Color(theme::ColorRole::InputBackground).ToColorRef());
					::FillRect(dc, &self.inputFrame, brush);
					::SetDCBrushColor(dc, (::GetFocus() == self.query ? self.palette.Color(theme::ColorRole::Accent) : self.palette.Color(theme::ColorRole::InputBorder)).ToColorRef());
					::FrameRect(dc, &self.inputFrame, brush);
				}
				::EndPaint(window, &paint); return 0;
			}
			default: return ::DefSubclassProc(window, message, wParam, lParam);
			}
		}, LRESULT{});
	}
	void Revoke() noexcept {
		if (state == SenpDocumentViewState::Closed) return;
		state = SenpDocumentViewState::Closed;
		queued.reset();
		query = status = nullptr;
		preview.SetPreparationCallback({});
		preview.SetFindCallback({});
		preview.SetCopyCommand({});
		preview.SetCopySink({});
	}
	void Close() noexcept {
		if (state == SenpDocumentViewState::Closed) return;
		Revoke();
		preview.Close();
		root.reset(nullptr);
	}
	void RenderFailure() {
		const auto text = Localized(STR_WORKBENCH_DOCUMENT_RENDER_FAILED, L"The document could not be rendered. Refresh to try again.");
		preview.SetDocument(Notice(text));
		SetText(preview.GetHwnd(), text.c_str());
	}
	void Complete(markdown::PreviewRenderKey key, bool succeeded) noexcept {
		if (state != SenpDocumentViewState::Preparing || queued != key || model.Generation() != key.Generation()) return;
		prepared = key.Generation();
		state = succeeded ? SenpDocumentViewState::Prepared : SenpDocumentViewState::Failed;
		// A failed worker generation owns one terminal notice, never an automatic retry.
		if (!succeeded) Project([&] { RenderFailure(); });
	}
	bool Queue(markdown::PreviewRenderKey key) {
		const auto content = model.State() == SenpDocumentState::Ready ? model.Content() : nullptr;
		const auto statusText = content ? std::wstring{} : StatusText(model.State());
		std::function<markdown::Document()> prepare;
		if (content) prepare = ReadonlyPreviewPreparation(content, sectionRange);
		else prepare = [statusText] { return Notice(statusText); };
		if (!preview.QueuePreparedDocument(std::move(prepare), key)) { Close(); return false; }
		if (state == SenpDocumentViewState::Closed) return false;
		queued = key;
		state = SenpDocumentViewState::Preparing;
		if (key.Revision() == 0) {
			if (!content) {
				if (!SetText(query, L"")) return false;
				ShowFind(false, false);
			}
			else if (feedbackResource) Status(0);
		}
		if (queued != key) return false;
		return SetText(preview.GetHwnd(), content ? content->title.c_str() : statusText.c_str());
	}
	bool Sync() {
		if (!root || state == SenpDocumentViewState::Closed) return false;
		if (!preview.IsCreated()) { Close(); return false; }
		const auto generation = model.Generation();
		if (queued && queued->Generation() == generation) return state != SenpDocumentViewState::Failed;
		// Generation is a separate key field. Never narrow an int64 wire revision.
		return Queue({ generation, 0 });
	}
	void RefreshStrings() {
		SetFindCue();
		if (!queued || queued->Generation() != model.Generation()) return;
		if (state == SenpDocumentViewState::Failed) RenderFailure();
		else if (model.State() != SenpDocumentState::Ready || HasMetadataSection()) {
			if (queued->Revision() == (std::numeric_limits<int>::max)()) { Close(); return; }
			if (!Queue({ queued->Generation(), queued->Revision() + 1 })) return;
		}
		if (feedbackResource) Status(feedbackResource);
	}
};

SenpReadonlyDocumentView::SenpReadonlyDocumentView(SenpReadonlyDocument& model, rendering::FrameSurfaceId id,
	SenpStructuredSectionRange range) : m_impl(std::make_unique<Impl>(model, id, range)) {}
SenpReadonlyDocumentView::SenpReadonlyDocumentView(SenpReadonlyDocument& model, rendering::FrameSurfaceId id)
	: m_impl(std::make_unique<Impl>(model, id, std::nullopt)) {}
SenpReadonlyDocumentView::~SenpReadonlyDocumentView() { m_impl->Close(); }
bool SenpReadonlyDocumentView::Create(WindowMessage::Handle parent)
{
	auto& self = *m_impl;
	if (self.root || self.state == SenpDocumentViewState::Closed || !::IsWindow(parent)) return false;
	return self.Invoke([&] {
		self.root = ::CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
			0, 0, 1, 1, parent, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		if (!self.root || !::SetWindowSubclass(self.root, Impl::Procedure, 1, reinterpret_cast<DWORD_PTR>(&self))
			|| !self.preview.Create(self.root)) { self.Close(); return false; }
		self.query = ::CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL,
			0, 0, 1, 1, self.root, nullptr, nullptr, nullptr);
		self.status = ::CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_LEFTNOWORDWRAP,
			0, 0, 1, 1, self.root, nullptr, nullptr, nullptr);
		if (!self.query || !self.status
			|| !::SetWindowSubclass(self.query, Impl::ChromeProcedure, 1, reinterpret_cast<DWORD_PTR>(&self))
			|| !::SetWindowSubclass(self.status, Impl::ChromeProcedure, 1, reinterpret_cast<DWORD_PTR>(&self))) {
			self.Close();
			return false;
		}
		::SendMessageW(self.query, EM_LIMITTEXT, 1024, 0);
		self.SetFindCue();
		self.preview.SetCopyCommand([&self] { (void)self.Copy(); });
		self.preview.SetFindCallback([&self](markdown::PreviewFindAction action) noexcept {
			self.Project([&] {
				if (action == markdown::PreviewFindAction::Show) self.ShowFind(true);
				else self.FindCurrent(action == markdown::PreviewFindAction::Previous);
			});
		});
		self.preview.SetPreparationCallback([&self](markdown::PreviewRenderKey key, bool succeeded) noexcept {
			self.Complete(key, succeeded);
		});
		self.preview.Show(true);
		self.LayoutChild();
		return self.Sync();
	}, false);
}
bool SenpReadonlyDocumentView::Sync()
{
	return m_impl->Invoke([&] { return m_impl->Sync(); }, false);
}
void SenpReadonlyDocumentView::SetStyle(const theme::ThemePalette& palette, const LOGFONT& font, unsigned int dpi)
{
	auto& self = *m_impl;
	self.Project([&] {
		self.dpi = dpi ? dpi : 96;
		self.palette = palette;
		if (!self.chromeFont.Recreate(theme::ThemeFontKind::Chrome, self.dpi)) { self.Close(); return; }
		for (auto child : { self.query, self.status }) {
			if (child) ::SendMessageW(child, WM_SETFONT, WindowMessage::ToWord(self.chromeFont.Get()), FALSE);
			if (self.state == SenpDocumentViewState::Closed) return;
		}
		self.inputLineHeight = controls::MeasureTextLineHeight(self.root, self.chromeFont.Get());
		self.preview.SetPalette(palette); self.preview.SetEditorFont(font, self.dpi); self.LayoutChild();
	});
}
void SenpReadonlyDocumentView::RefreshStrings() noexcept
{
	m_impl->Project([&] { m_impl->RefreshStrings(); });
}
void SenpReadonlyDocumentView::Layout(const RECT& bounds, unsigned int dpi)
{
	auto& self = *m_impl;
	if (!self.root || bounds.right < bounds.left || bounds.bottom < bounds.top) return;
	self.Project([&] {
		const auto width = bounds.right - static_cast<std::int64_t>(bounds.left);
		const auto height = bounds.bottom - static_cast<std::int64_t>(bounds.top);
		self.dpi = dpi ? dpi : 96;
		if (width > (std::numeric_limits<int>::max)() || height > (std::numeric_limits<int>::max)()
			|| !::SetWindowPos(self.root, nullptr, bounds.left, bounds.top, static_cast<int>(width), static_cast<int>(height),
				SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS)) { self.Close(); return; }
		self.LayoutChild();
	});
}
void SenpReadonlyDocumentView::Show(bool visible) noexcept { if (m_impl->root) ::ShowWindow(m_impl->root, visible ? SW_SHOWNA : SW_HIDE); }
void SenpReadonlyDocumentView::Close() noexcept { m_impl->Close(); }
void SenpReadonlyDocumentView::SelectAll() noexcept { if (m_impl->Current()) m_impl->preview.SelectAllText(); }
std::wstring SenpReadonlyDocumentView::SelectedText() const { return m_impl->Current() ? m_impl->preview.SelectedText() : std::wstring{}; }
bool SenpReadonlyDocumentView::Copy() { return m_impl->Copy(); }
void SenpReadonlyDocumentView::SetCopySink(std::function<bool(std::wstring_view)> sink) {
	if (m_impl->state != SenpDocumentViewState::Closed) m_impl->preview.SetCopySink(std::move(sink));
}
void SenpReadonlyDocumentView::ShowFind(bool visible) { m_impl->Project([&] { m_impl->ShowFind(visible); }); }
markdown::PreviewFindResult SenpReadonlyDocumentView::Find(std::wstring_view query, bool previous, bool matchCase) {
	return m_impl->Invoke([&] { return m_impl->Find(query, previous, matchCase); }, markdown::PreviewFindResult::Unavailable);
}
WindowMessage::Handle SenpReadonlyDocumentView::Window() const noexcept { return m_impl->root.get(); }
WindowMessage::Handle SenpReadonlyDocumentView::FocusWindow() const noexcept { return m_impl->preview.GetHwnd(); }
SenpDocumentViewState SenpReadonlyDocumentView::State() const noexcept { return m_impl->state; }
std::uint64_t SenpReadonlyDocumentView::PreparedGeneration() const noexcept { return m_impl->prepared; }
markdown::PreviewViewportSnapshot SenpReadonlyDocumentView::ViewportSnapshot() const noexcept { return m_impl->preview.ViewportSnapshot(); }

} // namespace workbench::editor
