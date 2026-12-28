/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include <sakura/foundation/CallbackBoundary.h>
#include "util/WindowTimer.h"
#include "tex/TexPreview.h"

#include "CSelectLang.h"
#include "sakura_rc.h"
#include "tex/TexDocument.h"
#include "workbench/rendering/CGdiBackBuffer.h"

#include <windowsx.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <future>
#include <utility>

namespace tex {
namespace {

constexpr wchar_t kClass[] = L"SakuraTeXPdfPreview";
constexpr UINT_PTR kPoll = 1;
constexpr int kPrevious = 101, kNext = 102, kExport = 103, kSmaller = 104, kLarger = 105;

std::wstring Text(UINT id) { return std::wstring(CSelectLang::LoadStringW(id)); }

UINT Message(Status status)
{
	switch (status) {
	case Status::InvalidSource: return STR_WORKBENCH_TEX_SOURCE;
	case Status::EngineMissing: return STR_WORKBENCH_TEX_MISSING;
	case Status::BuildFailed: return STR_WORKBENCH_TEX_FAILED;
	case Status::TimedOut: return STR_WORKBENCH_TEX_TIMEOUT;
	case Status::Cancelled: return STR_WORKBENCH_TEX_CANCEL;
	case Status::PdfUnavailable: return STR_WORKBENCH_TEX_UNAVAILABLE;
	case Status::RendererUnavailable: return STR_WORKBENCH_TEX_RENDERER;
	default: return STR_WORKBENCH_TEX_INVALID;
	}
}

void Export(cxx::WindowMessage::Handle owner, const Pdf& document)
{
	std::array<wchar_t, MAX_PATH> path{};
	OPENFILENAMEW dialog{};
	dialog.lStructSize = sizeof(dialog);
	dialog.hwndOwner = owner;
	dialog.lpstrFile = path.data();
	dialog.nMaxFile = static_cast<DWORD>(path.size());
	dialog.lpstrFilter = L"PDF (*.pdf)\0*.pdf\0";
	dialog.lpstrDefExt = L"pdf";
	dialog.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
	if (!::GetSaveFileNameW(&dialog)) return;
	const auto file = ::CreateFileW(path.data(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file != INVALID_HANDLE_VALUE) {
		DWORD written = 0;
		const auto size = static_cast<DWORD>(document.bytes.size());
		const bool saved = ::WriteFile(file, document.bytes.data(), size, &written, nullptr)
			&& written == size && ::FlushFileBuffers(file);
		if (!saved) {
			FILE_DISPOSITION_INFO disposition{ TRUE };
			(void)::SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition));
		}
		::CloseHandle(file);
		if (saved) return;
	}
	::MessageBoxW(owner, Text(STR_WORKBENCH_TEX_SAVE_FAILED).c_str(), L"PDF", MB_OK | MB_ICONWARNING);
}

struct Completed {
	std::shared_ptr<const Pdf> document{};
	Page page{};
};

} // namespace

class PreviewWindow final : public std::enable_shared_from_this<PreviewWindow> {
public:
	~PreviewWindow()
	{
		if (m_window) ::DestroyWindow(m_window);
		if (m_cancel) {
			::SetEvent(m_cancel);
			if (m_pending.valid()) m_pending.wait();
			::CloseHandle(m_cancel);
		}
	}

	bool Busy() const { return m_window && (m_pending.valid() || m_exporting); }

	bool Open(cxx::WindowMessage::Handle owner, const std::wstring& name)
	{
		if (!m_cancel) return false;
		WNDCLASSW type{};
		type.hInstance = ::GetModuleHandleW(nullptr);
		type.lpszClassName = kClass;
		type.lpfnWndProc = Procedure;
		type.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
		if (!::RegisterClassW(&type) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
		const auto title = L"PDF - " + name;
		const UINT dpi = ::GetDpiForWindow(owner);
		RECT work{};
		MONITORINFO screen{ sizeof(screen) };
		if (!::GetMonitorInfoW(::MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &screen)) return false;
		work = screen.rcWork;
		const int width = std::min<int>(::MulDiv(740, dpi, 96), work.right - work.left);
		const int height = std::min<int>(::MulDiv(920, dpi, 96), work.bottom - work.top);
		const auto window = ::CreateWindowExW(0, kClass, title.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
			work.right - width, work.top, width, height, owner, nullptr, type.hInstance, this);
		if (!window) return false;
		const auto button = [&](int id, const std::wstring& label) {
			const auto control = ::CreateWindowExW(0, L"BUTTON", label.c_str(),
				WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED, 0, 0, 1, 1, window,
				reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), type.hInstance, nullptr);
			if (control) ::SendMessageW(control, WM_SETFONT, cxx::WindowMessage::ToWord(::GetStockObject(DEFAULT_GUI_FONT)), 0);
			return control != nullptr;
		};
		if (!button(kPrevious, Text(STR_WORKBENCH_TEX_PREV)) || !button(kNext, Text(STR_WORKBENCH_TEX_NEXT))
			|| !button(kExport, Text(STR_WORKBENCH_TEX_EXPORT))
			|| !button(kSmaller, L"-") || !button(kLarger, L"+")) return false;
		Layout();
		::ShowWindow(window, SW_SHOW);
		return true;
	}

	bool Start(unsigned number, std::wstring source = {}, bool build = false, std::shared_ptr<const Pdf> pdf = {})
	{
		if (!m_window || Busy()) return false;
		m_status = Text(STR_WORKBENCH_TEX_WAIT);
		m_page = {};
		Controls();
		if (!m_poll.Arm(m_window, kPoll, 60)) return false;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			m_pending = std::async(std::launch::async, [number, pdf = std::move(pdf), cancel = m_cancel,
				source = std::move(source), build]() -> Completed {
				try {
					const auto document = pdf ? pdf : std::make_shared<Pdf>(LoadLocal(source, build, cancel));
					if (document->status != Status::Ready) return { document, { document->status } };
					return { document, RenderPage(document->bytes, number, cancel) };
				} catch (const std::exception&) {
					return { {}, { build ? Status::BuildFailed : Status::PdfUnavailable } };
				}
			});
		})) {
			m_poll.Stop();
			return false;
		}
		return true;
	}

private:
	void Poll()
	{
		if (!m_pending.valid() || m_pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
		m_poll.Stop();
		auto completed = m_pending.get();
		m_document = std::move(completed.document);
		m_page = std::move(completed.page);
		m_offset = {};
		if (m_page.status != Status::Ready) {
			m_status = Text(Message(m_page.status));
			if (m_document && !m_document->detail.empty()) m_status += L"\n\n" + m_document->detail;
		}
		Controls();
	}

	void ChangePage(bool next)
	{
		if (Busy() || !m_document || m_page.status != Status::Ready
			|| (next ? m_page.number + 1 >= m_page.count : m_page.number == 0)) return;
		if (!Start(next ? m_page.number + 1 : m_page.number - 1, {}, false, m_document)) {
			m_status = Text(STR_WORKBENCH_TEX_INVALID);
			Controls();
		}
	}

	void Controls()
	{
		const bool ready = m_page.status == Status::Ready;
		::EnableWindow(::GetDlgItem(m_window, kPrevious), ready && m_page.number > 0);
		::EnableWindow(::GetDlgItem(m_window, kNext), ready && m_page.number + 1 < m_page.count);
		::EnableWindow(::GetDlgItem(m_window, kExport), ready);
		::EnableWindow(::GetDlgItem(m_window, kSmaller), ready && m_zoom > 100);
		::EnableWindow(::GetDlgItem(m_window, kLarger), ready && m_zoom < 300);
		if (ready) {
			m_status = std::to_wstring(m_page.number + 1) + L" / " + std::to_wstring(m_page.count)
				+ L"    " + std::to_wstring(m_zoom) + L"%";
		}
		::InvalidateRect(m_window, nullptr, FALSE);
	}

	void Zoom(int delta)
	{
		if (m_page.status != Status::Ready) return;
		m_zoom = std::clamp(m_zoom + delta, 100, 300);
		if (m_zoom == 100) m_offset = {};
		Controls();
	}

	int Dip(int value) const { return ::MulDiv(value, ::GetDpiForWindow(m_window), 96); }
	void Layout()
	{
		for (int id : { kPrevious, kNext, kExport }) {
			if (auto control = ::GetDlgItem(m_window, id))
				::MoveWindow(control, Dip(8 + 110 * (id - kPrevious)), Dip(7), Dip(104), Dip(27), TRUE);
		}
		for (int id : { kSmaller, kLarger }) {
			if (auto control = ::GetDlgItem(m_window, id))
				::MoveWindow(control, Dip(338 + 38 * (id - kSmaller)), Dip(7), Dip(32), Dip(27), TRUE);
		}
		::InvalidateRect(m_window, nullptr, FALSE);
	}

	void Paint()
	{
		PAINTSTRUCT paint{};
		const auto target = ::BeginPaint(m_window, &paint);
		RECT rect{};
		::GetClientRect(m_window, &rect);
		// Scaling a page can outlast a compositor sample. Present the
		// background, toolbar and clipped page in one completed transfer.
		const bool buffered = m_buffer.Ensure(target, rect.right, rect.bottom);
		const auto dc = buffered ? m_buffer.Dc() : target;
		::FillRect(dc, &rect, ::GetSysColorBrush(COLOR_BTNFACE));
		const bool ready = m_page.status == Status::Ready;
		RECT label{ Dip(ready ? 420 : 20), Dip(ready ? 12 : 60), rect.right - Dip(10), rect.bottom };
		const auto font = ::SelectObject(dc, ::GetStockObject(DEFAULT_GUI_FONT));
		::SetBkMode(dc, TRANSPARENT);
		::SetTextColor(dc, ::GetSysColor(COLOR_BTNTEXT));
		::DrawTextW(dc, m_status.c_str(), -1, &label, DT_WORDBREAK | DT_NOPREFIX);
		::SelectObject(dc, font);
		const int top = Dip(42);
		if (ready && rect.bottom > top && rect.right > 0) {
			const double scale = std::min(double(rect.right) / m_page.width, double(rect.bottom - top) / m_page.height)
				* m_zoom / 100.0;
			const int width = static_cast<int>(scale * m_page.width), height = static_cast<int>(scale * m_page.height);
			BITMAPINFO info{};
			info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
			info.bmiHeader.biWidth = static_cast<LONG>(m_page.width);
			info.bmiHeader.biHeight = -static_cast<LONG>(m_page.height);
			info.bmiHeader.biPlanes = 1;
			info.bmiHeader.biBitCount = 32;
			info.bmiHeader.biCompression = BI_RGB;
			::SetStretchBltMode(dc, HALFTONE);
			::SetBrushOrgEx(dc, 0, 0, nullptr);
			const int overflow = std::max<int>(0, width - rect.right);
			m_offset.x = std::clamp<LONG>(m_offset.x, -overflow / 2, overflow / 2);
			m_offset.y = std::clamp<LONG>(m_offset.y, std::min<LONG>(0, rect.bottom - top - height), 0);
			const int saved = ::SaveDC(dc);
			if (saved) {
				::IntersectClipRect(dc, 0, top, rect.right, rect.bottom);
				::StretchDIBits(dc, (rect.right - width) / 2 + m_offset.x, top + m_offset.y, width, height, 0, 0,
					m_page.width, m_page.height, m_page.bgra.data(), &info, DIB_RGB_COLORS, SRCCOPY);
				::RestoreDC(dc, saved);
			}
		}
		if (buffered) (void)m_buffer.Present(target, paint.rcPaint);
		::EndPaint(m_window, &paint);
	}

	static LRESULT CALLBACK Procedure(cxx::WindowMessage::Handle window, UINT msg, cxx::WindowMessage::Word wp, cxx::WindowMessage::Long lp) noexcept
	{
		if (msg == WM_NCCREATE) {
			auto* self = static_cast<PreviewWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
			self->m_window = window;
			::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
		}
		auto* self = reinterpret_cast<PreviewWindow*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
		if (!self) return ::DefWindowProcW(window, msg, wp, lp);
		if (msg == WM_NCDESTROY) {
			::SetEvent(self->m_cancel);
			self->m_poll.Stop();
			self->m_window = nullptr;
			::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
			return ::DefWindowProcW(window, msg, wp, lp);
		}
		return platform::foundation::CallbackBoundary::Invoke([&]() -> LRESULT {
			const auto lifetime = self->weak_from_this().lock();
			switch (msg) {
			case WM_TIMER:
				if (self->m_poll.Matches(wp)) self->Poll();
				return 0;
			case WM_COMMAND:
				if (LOWORD(wp) == kPrevious || LOWORD(wp) == kNext) self->ChangePage(LOWORD(wp) == kNext);
				else if (LOWORD(wp) == kSmaller || LOWORD(wp) == kLarger)
					self->Zoom(LOWORD(wp) == kSmaller ? -25 : 25);
				else if (LOWORD(wp) == kExport && !self->Busy() && self->m_document && self->m_page.status == Status::Ready) {
					self->m_exporting = true;
					Export(window, *self->m_document);
					self->m_exporting = false;
				}
				return 0;
			case WM_MOUSEWHEEL: {
				const int delta = GET_WHEEL_DELTA_WPARAM(wp);
				if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) self->Zoom(delta < 0 ? -25 : 25);
				else if (self->m_zoom == 100) self->ChangePage(delta < 0);
				else {
					self->m_offset.y += self->Dip(delta / 2);
					::InvalidateRect(window, nullptr, FALSE);
				}
				return 0;
			}
			case WM_LBUTTONDOWN:
				if (self->m_zoom > 100) {
					self->m_drag = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
					::SetCapture(window);
				}
				return 0;
			case WM_MOUSEMOVE:
				if (::GetCapture() == window && (wp & MK_LBUTTON)) {
					POINT current{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
					self->m_offset.x += current.x - self->m_drag.x;
					self->m_offset.y += current.y - self->m_drag.y;
					self->m_drag = current;
					::InvalidateRect(window, nullptr, FALSE);
				}
				return 0;
			case WM_LBUTTONUP:
			case WM_CANCELMODE:
				if (::GetCapture() == window) ::ReleaseCapture();
				return 0;
			case WM_KEYDOWN:
				if (wp == VK_ESCAPE) ::DestroyWindow(window);
				else if (wp == VK_PRIOR || wp == VK_NEXT) self->ChangePage(wp == VK_NEXT);
				return 0;
			case WM_SIZE: self->Layout(); return 0;
			case WM_DPICHANGED: {
				const auto& area = *reinterpret_cast<RECT*>(lp);
				::SetWindowPos(window, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top,
					SWP_NOZORDER | SWP_NOACTIVATE);
				self->Layout();
				return 0;
			}
			case WM_GETMINMAXINFO:
				reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = { self->Dip(560), self->Dip(260) };
				return 0;
			case WM_PAINT: self->Paint(); return 0;
			}
			return ::DefWindowProcW(window, msg, wp, lp);
		}, [&]() -> LRESULT {
			self->m_poll.Stop();
			::PostMessageW(window, WM_CLOSE, 0, 0);
			return 0;
		});
	}

	workbench::rendering::CGdiBackBuffer m_buffer;
	cxx::WindowMessage::Handle m_window{};
	sakura::win32::WindowTimer m_poll;
	HANDLE m_cancel = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	std::future<Completed> m_pending;
	std::shared_ptr<const Pdf> m_document;
	Page m_page;
	std::wstring m_status;
	int m_zoom = 100;
	POINT m_offset{}, m_drag{};
	bool m_exporting{};
};

PreviewResult PreviewLocal(std::shared_ptr<PreviewWindow>& window, cxx::WindowMessage::Handle parent, std::wstring source, bool build)
{
	if (window && window->Busy()) return PreviewResult::Busy;
	auto preview = std::make_shared<PreviewWindow>();
	if (!preview->Open(parent, source) || !preview->Start(0, std::move(source), build)) return PreviewResult::Failed;
	window = std::move(preview);
	return PreviewResult::Started;
}

PreviewResult PreviewRemote(std::shared_ptr<PreviewWindow>& window, cxx::WindowMessage::Handle parent, const std::wstring& resourceUri,
	std::vector<std::uint8_t> bytes)
{
	if (window && window->Busy()) return PreviewResult::Busy;
	auto preview = std::make_shared<PreviewWindow>();
	auto document = std::make_shared<Pdf>(Pdf{ Status::Ready, std::move(bytes) });
	if (!preview->Open(parent, resourceUri) || !preview->Start(0, {}, false, document)) return PreviewResult::Failed;
	window = std::move(preview);
	return PreviewResult::Started;
}

} // namespace tex
