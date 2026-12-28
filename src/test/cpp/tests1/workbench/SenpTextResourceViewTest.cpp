/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include "MessageDeadline.h"
#include "_os/OleTypes.h"
#include "cxx/ResourceHolder.hpp"
#include <sakura/foundation/CallbackBoundary.h>
#include "cxx/WindowMessage.hpp"
#include "platform/process/BoundedProcessRunner.h"
#include "workbench/editor/SenpTextResourceView.h"
#include "workbench/editor/SenpReadonlyWorkbench.h"
#include "workbench/editor/SenpEditorSurfaceSwitcher.h"
#include "theme/CThemeService.h"
#include "CSelectLang.h"
#include "ScopedLanguageSelection.h"
#include <Richedit.h>
#include <CommCtrl.h>
#include <UIAutomation.h>
#include <wrl/client.h>
#include <chrono>
#include <filesystem>
#include <sstream>

namespace {
using namespace senp;
using namespace workbench::editor;
using Microsoft::WRL::ComPtr;
using tests1::ScopedLanguageSelection;
std::wstring WindowText(cxx::WindowMessage::Handle window) {
	wchar_t text[512]{}; ::GetWindowTextW(window, text, _countof(text)); return text;
}
class SenpTextResourceViewTest : public ::testing::Test {
protected:
	HRESULT com{ ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED) };
	TextResourceScope scope{ "profile-1", "sakura.github-actions", std::string(64, 'a'), "grant:9", 1, 2, 3, 4 };
	SenpTextResourceStore store;
	std::wstring handle{ store.Create(scope).Handle() }, copied;
	std::size_t producerOffset{};
	bool copySucceeds{ true };
	EditorCoreService core;
	SenpReadonlyWorkbench inputs{ core };
	SenpReadonlyOpenResult opened{ inputs.Open({ scope.ExtensionId(), scope.OwnerGeneration(), scope.WorkspaceRevision(), scope.AccountGeneration() }, L"job/7/log", L"Job log") };
	cxx::ResourceHolder<&::DestroyWindow> parent;
	std::unique_ptr<SenpTextResourceView> view;
	std::unique_ptr<SenpEditorSurfaceSwitcher> switcher;
	bool probeDone{};
	bool probeFailed{};
	unsigned int probeDpi{}, probeTheme{ 3 };
	cxx::ResourceHolder<&::DeleteObject, HBRUSH> probeBrush;
	void CreateNative() {
		ASSERT_TRUE(SUCCEEDED(com));
		ASSERT_EQ(SenpReadonlyStatus::Succeeded, opened.status);
		ASSERT_FALSE(handle.empty());
		parent = ::CreateWindowExW(0, L"STATIC", L"SENP native text verification", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
			40, 40, 680, 430, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		ASSERT_NE(parent.get(), nullptr);
		view = std::make_unique<SenpTextResourceView>(scope, handle, [this](std::wstring_view text) { copied.assign(text); return copySucceeds; });
		ASSERT_TRUE(view->Create(parent));
		switcher = std::make_unique<SenpEditorSurfaceSwitcher>(inputs, parent);
		ASSERT_TRUE(switcher->Bind(opened.InputId(), { view->Window(), view->FocusWindow() }));
		ASSERT_EQ(switcher->Layout({ 0, 0, 640, 360 }), SenpSurfaceProjection::Empty);
		ASSERT_EQ(switcher->Show(opened.InputId(), false), SenpSurfaceProjection::Applied);
		::ShowWindow(parent, SW_SHOWNA); ::UpdateWindow(parent); Pump();
	}
	void Pump() {
		MSG message{}; for (int count = 0; count < 1000 && ::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++count) {
			::TranslateMessage(&message); ::DispatchMessageW(&message);
		}
	}
	void Append(std::string_view bytes, bool final = false) {
		if (!bytes.empty()) { ASSERT_EQ(store.Append(scope, handle, producerOffset, bytes), TextResourceResult::Accepted); producerOffset += bytes.size(); }
		if (final) ASSERT_EQ(store.Finish(scope, handle, TextResourceEnd::Complete), TextResourceResult::Accepted);
		ASSERT_EQ(view->Apply(scope, store.Read(scope, handle, view->Viewport().byteOffset, SenpTextResourceStore::kChunkBytes)), SenpTextViewResult::Applied); Pump();
	}
	std::wstring Text() {
		const auto before = view->Viewport(); view->SelectAll(); auto text = view->SelectedText();
		CHARRANGE range{ before.selectionStart, before.selectionEnd }; ::SendMessageW(view->FocusWindow(), EM_EXSETSEL, 0, cxx::WindowMessage::ToLong(&range));
		return text;
	}
	std::wstring LocalizedText(UINT id) const { return std::wstring(CSelectLang::LoadStringW(id)); }
	void Select(LONG start, LONG end) { CHARRANGE range{ start, end }; ::SendMessageW(view->FocusWindow(), EM_EXSETSEL, 0, cxx::WindowMessage::ToLong(&range)); }
	cxx::WindowMessage::Handle Scrollbar(bool horizontal) {
		for (auto child = ::GetWindow(view->Window(), GW_CHILD); child; child = ::GetWindow(child, GW_HWNDNEXT)) {
			wchar_t name[128]{}; ::GetClassNameW(child, name, 128);
			if (std::wstring_view(name) != L"SakuraWorkbenchOverlayScrollbar") continue;
			RECT bounds{}; ::GetWindowRect(child, &bounds);
			if ((bounds.right - bounds.left > bounds.bottom - bounds.top) == horizontal) return child;
		}
		return nullptr;
	}
	void TearDown() override {
		if (switcher) { switcher->Close(); switcher.reset(); }
		if (view) { view->Close(); view.reset(); }
		parent.reset(nullptr); store.Close(); Pump();
		probeBrush.reset(nullptr);
		EXPECT_EQ(inputs.Shutdown(), SenpReadonlyStatus::Succeeded);
		if (SUCCEEDED(com)) ::CoUninitialize();
	}
	LRESULT Fingerprint() const {
		const auto state = view->Viewport(); std::uint64_t hash = 2166136261;
		for (const auto value : { state.byteOffset, state.characters, static_cast<std::size_t>(state.scrollY),
			static_cast<std::size_t>(state.selectionStart), static_cast<std::size_t>(state.selectionEnd),
			static_cast<std::size_t>(state.findVisible), static_cast<std::size_t>(::IsWindowVisible(view->Window())) }) hash = (hash ^ value) * 16777619;
		return static_cast<LRESULT>((hash & 0x7fffffffffffffff) | 1);
	}
	static LRESULT CALLBACK ProbeProcedure(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR, DWORD_PTR context) {
		auto& self = *reinterpret_cast<SenpTextResourceViewTest*>(context);
		if (message == WM_ERASEBKGND && self.probeBrush) { RECT bounds{}; ::GetClientRect(window, &bounds); ::FillRect(reinterpret_cast<HDC>(wParam), &bounds, self.probeBrush); return 1; }
		if (message == WM_PAINT && self.probeBrush) { PAINTSTRUCT paint{}; const auto dc = ::BeginPaint(window, &paint); ::FillRect(dc, &paint.rcPaint, self.probeBrush); ::EndPaint(window, &paint); return 0; }
		if (message != WM_APP + 0x296) return ::DefSubclassProc(window, message, wParam, lParam);
		return platform::foundation::CallbackBoundary::Invoke([&]() -> LRESULT {
			switch (wParam) {
			case 0: return self.view && self.view->Window();
			case 1: {
				const int width = LOWORD(lParam); const unsigned int dpi = HIWORD(lParam) & 0x3ff, themeId = HIWORD(lParam) >> 10;
				if (width < 40 || width > 380 || dpi < 96 || dpi > 192 || themeId > 2) return 0;
				const bool changed = self.probeDpi != dpi || self.probeTheme != themeId;
				if (changed) {
					const auto palette = themeId == 2 ? theme::CThemeService::HighContrastPalette()
						: theme::CThemeService::PaletteFor(themeId == 1 ? theme::ThemeMode::Light : theme::ThemeMode::Dark);
					const auto brush = ::CreateSolidBrush(palette.Color(theme::ColorRole::Canvas).ToColorRef()); if (!brush) return 0;
					self.probeBrush.reset(brush);
					self.view->SetStyle(palette, dpi); self.probeDpi = dpi; self.probeTheme = themeId;
				}
				const auto result = self.switcher->Layout({ 0, 0, width + 200, 360 });
				if (changed) ::RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
				return result == SenpSurfaceProjection::Applied;
			}
			case 2: self.switcher->SetVisible(lParam == 0); return 1;
			case 3: ::SendMessageW(self.view->FocusWindow(), WM_VSCROLL, lParam ? SB_BOTTOM : SB_TOP, 0); return 1;
			case 4: self.probeDone = true; return 1;
			case 5: return reinterpret_cast<LRESULT>(self.view->Window());
			case 7: return reinterpret_cast<LRESULT>(self.view->FocusWindow());
			case 8: {
				const auto line = std::string(lParam ? "\nAppend: verification " : "\nAppend: retained selection ") + std::to_string(self.producerOffset) + "\n";
				if (self.store.Append(self.scope, self.handle, self.producerOffset, line) != TextResourceResult::Accepted) return 0;
				self.producerOffset += line.size();
				if (self.view->Apply(self.scope, self.store.Read(self.scope, self.handle, self.view->Viewport().byteOffset, SenpTextResourceStore::kChunkBytes)) != SenpTextViewResult::Applied) return 0;
				::SendMessageW(self.view->FocusWindow(), WM_VSCROLL, SB_BOTTOM, 0); return 1;
			}
			case 9: return self.Fingerprint();
			case 10: self.view->ShowFind(lParam != 0); if (lParam) (void)self.view->Find(L"verification"); ::SetFocus(window); return 1;
			default: return 0;
			}
		}, [&]() noexcept -> LRESULT {
			self.probeFailed = true;
			return 0;
		});
	}
};
TEST_F(SenpTextResourceViewTest, NativePlainTextRetainsSelectionAndScrollDuringIncrementalAppend)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative()); std::string first;
	for (int i = 0; i < 300; ++i) first += "line " + std::to_string(i) + " content\n";
	ASSERT_NO_FATAL_FAILURE(Append(first)); Select(3, 11);
	::SendMessageW(view->FocusWindow(), WM_VSCROLL, SB_BOTTOM, 0); Pump(); const auto before = view->Viewport();
	ASSERT_GT(before.scrollY, 0);
	ASSERT_NO_FATAL_FAILURE(Append("last \xe6\x97\xa5\xf0\x9f\x98\x80\n", true));
	const auto after = view->Viewport(); EXPECT_EQ(after.selectionStart, before.selectionStart); EXPECT_EQ(after.selectionEnd, before.selectionEnd);
	EXPECT_EQ(after.scrollY, before.scrollY); EXPECT_EQ(after.state, TextResourceState::Complete);
	EXPECT_EQ(Text().substr(first.size()), L"last \u65e5\xd83d\xde00\n");
	EXPECT_EQ(::SendMessageW(view->FocusWindow(), EM_GETMODIFY, 0, 0), 0);
	EXPECT_EQ(::SendMessageW(view->FocusWindow(), EM_CANUNDO, 0, 0), 0);
}
TEST_F(SenpTextResourceViewTest, NativeUnicodeSearchMovesForwardBackwardAndWrapsWithoutChangingContent)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Append("Alpha \xe6\x97\xa5 beta ALPHA \xe6\x97\xa5 omega", true));
	EXPECT_EQ(view->Find(L"alpha"), SenpTextFindResult::Found); EXPECT_EQ(view->SelectedText(), L"Alpha");
	EXPECT_EQ(view->Find(L"alpha"), SenpTextFindResult::Found); EXPECT_EQ(view->SelectedText(), L"ALPHA");
	EXPECT_EQ(view->Find(L"alpha"), SenpTextFindResult::Wrapped); EXPECT_EQ(view->SelectedText(), L"Alpha");
	EXPECT_EQ(view->Find(L"alpha", true), SenpTextFindResult::Wrapped); EXPECT_EQ(view->SelectedText(), L"ALPHA");
	EXPECT_EQ(view->Find(L"\u65e5", true), SenpTextFindResult::Found); EXPECT_EQ(view->SelectedText(), L"\u65e5");
	EXPECT_EQ(view->Find(L"alpha", false, true), SenpTextFindResult::NotFound);
	EXPECT_EQ(view->Find(L""), SenpTextFindResult::Invalid); EXPECT_EQ(view->Find(std::wstring(1025, L'x')), SenpTextFindResult::Invalid);
	const auto beforeRefresh = view->Viewport();
	view->RefreshStrings();
	const auto afterRefresh = view->Viewport();
	EXPECT_EQ(afterRefresh.selectionStart, beforeRefresh.selectionStart);
	EXPECT_EQ(afterRefresh.selectionEnd, beforeRefresh.selectionEnd);
	EXPECT_EQ(afterRefresh.scrollY, beforeRefresh.scrollY);
	EXPECT_EQ(afterRefresh.state, beforeRefresh.state);
	EXPECT_EQ(Text(), L"Alpha \u65e5 beta ALPHA \u65e5 omega");
}
TEST_F(SenpTextResourceViewTest, LocaleRefreshReprojectsLogStatusAndCueWithoutChangingSelectionOrScroll)
{
	ScopedLanguageSelection restoreLanguage;
	CSelectLang::InitializeLanguageEnvironment();
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	std::string bytes;
	for (int line = 0; line < 500; ++line) bytes += "line " + std::to_string(line) + " needle payload\n";
	ASSERT_NO_FATAL_FAILURE(Append(bytes, true));
	view->ShowFind(true);
	ASSERT_EQ(SenpTextFindResult::Found, view->Find(L"needle"));
	::SendMessageW(view->FocusWindow(), WM_VSCROLL, SB_BOTTOM, 0); Pump();
	const auto query = ::FindWindowExW(view->Window(), nullptr, L"EDIT", nullptr);
	ASSERT_NE(nullptr, query);
	const auto getCue = [&] {
		wchar_t cue[256]{};
		::SendMessageW(query, EM_GETCUEBANNER, cxx::WindowMessage::ToWord(cue), _countof(cue));
		return std::wstring(cue);
	};
	const auto getStatus = [&] {
		for (auto child = ::GetWindow(view->Window(), GW_CHILD); child; child = ::GetWindow(child, GW_HWNDNEXT)) {
			wchar_t kind[64]{}; ::GetClassNameW(child, kind, _countof(kind));
			if (::lstrcmpiW(kind, L"STATIC") == 0) return WindowText(child);
		}
		return std::wstring{};
	};
	const auto expectViewportRetained = [&](const SenpTextViewport& before) {
		const auto after = view->Viewport();
		EXPECT_EQ(before.selectionStart, after.selectionStart);
		EXPECT_EQ(before.selectionEnd, after.selectionEnd);
		EXPECT_EQ(before.scrollY, after.scrollY);
		EXPECT_EQ(before.characters, after.characters);
	};
	const auto before = view->Viewport();
	ASSERT_GT(before.scrollY, 0);

	CSelectLang::ChangeLang(L"sakura_lang_en_US.dll");
	view->RefreshStrings();
	EXPECT_EQ(L"Read-only log", WindowText(view->Window()));
	EXPECT_EQ(L"Find in log (Enter / Shift+Enter)", getCue());
	EXPECT_NE(std::wstring::npos, getStatus().find(L"Match in the loaded text."));
	expectViewportRetained(before);

	CSelectLang::ChangeLang(L"");
	view->RefreshStrings();
	EXPECT_EQ(L"読み取り専用ログ", WindowText(view->Window()));
	EXPECT_EQ(L"ログ内を検索 (Enter / Shift+Enter)", getCue());
	EXPECT_NE(std::wstring::npos, getStatus().find(L"読み込んだテキスト内で一致しました。"));
	expectViewportRetained(before);

	CSelectLang::ChangeLang(L"sakura_lang_zh_CN.dll");
	view->RefreshStrings();
	constexpr auto chineseTitle = L"只读日志";
	constexpr auto chineseCue = L"在日志中查找 (Enter / Shift+Enter)";
	constexpr auto chineseMatch = L"在已加载的文本中找到匹配项。";
	EXPECT_EQ(chineseTitle, WindowText(view->Window()));
	EXPECT_EQ(chineseCue, getCue());
	EXPECT_NE(std::wstring::npos, getStatus().find(chineseMatch));
	expectViewportRetained(before);
}
TEST_F(SenpTextResourceViewTest, NativeSharedScrollbarsTrackBothAxesAndDragBeyondSixteenBitPositions)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	const std::string line(100, 'x');
	for (int chunk = 0; chunk < 10; ++chunk) {
		std::string bytes; for (int row = 0; row < 600; ++row) bytes += line + "\n";
		ASSERT_NO_FATAL_FAILURE(Append(bytes));
	}
	const auto vertical = Scrollbar(false), horizontal = Scrollbar(true);
	ASSERT_NE(vertical, nullptr); ASSERT_NE(horizontal, nullptr);
	EXPECT_TRUE(::IsWindowVisible(vertical)); EXPECT_TRUE(::IsWindowVisible(horizontal));
	EXPECT_EQ(::GetWindowLongPtrW(view->FocusWindow(), GWL_STYLE) & (WS_HSCROLL | WS_VSCROLL), 0);
	::SendMessageW(view->FocusWindow(), WM_VSCROLL, SB_TOP, 0); Pump();
	RECT bounds{}; ::GetClientRect(vertical, &bounds);
	::SendMessageW(vertical, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(2, 2));
	::SendMessageW(vertical, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(2, bounds.bottom - 2));
	::SendMessageW(vertical, WM_LBUTTONUP, 0, MAKELPARAM(2, bounds.bottom - 2)); Pump();
	EXPECT_GT(view->Viewport().scrollY, 65535);
	EXPECT_GT(::SendMessageW(view->FocusWindow(), EM_GETFIRSTVISIBLELINE, 0, 0), 5900);
	EXPECT_EQ(::GetCapture(), nullptr);
	::GetClientRect(horizontal, &bounds);
	::SendMessageW(horizontal, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(2, 2));
	::SendMessageW(horizontal, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(bounds.right - 2, 2));
	::SendMessageW(horizontal, WM_LBUTTONUP, 0, MAKELPARAM(bounds.right - 2, 2)); Pump();
	EXPECT_GT(view->Viewport().scrollX, 0);
	const auto before = view->Viewport();
	ASSERT_NO_FATAL_FAILURE(Append("tail\n", true));
	EXPECT_EQ(view->Viewport().scrollY, before.scrollY); EXPECT_EQ(view->Viewport().scrollX, before.scrollX);
	EXPECT_EQ(::GetWindowLongPtrW(view->FocusWindow(), GWL_STYLE) & (WS_HSCROLL | WS_VSCROLL), 0);

	switcher->SetVisible(false);
	EXPECT_FALSE(::IsWindowVisible(vertical)); EXPECT_FALSE(::IsWindowVisible(horizontal));
	switcher->SetVisible(true); Pump();
	EXPECT_TRUE(::IsWindowVisible(vertical)); EXPECT_TRUE(::IsWindowVisible(horizontal));
	view->Expire(); Pump();
	EXPECT_FALSE(::IsWindowVisible(vertical)); EXPECT_FALSE(::IsWindowVisible(horizontal));
	view->Close(); EXPECT_FALSE(::IsWindow(vertical)); EXPECT_FALSE(::IsWindow(horizontal));
}
TEST_F(SenpTextResourceViewTest, NativeCopyUsesTheExactCharacterSelectionAndCurrentLineWhenEmpty)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Append("first\r\n\xe6\x97\xa5 second\nlast", true));
	Select(6, 7); ASSERT_TRUE(view->Copy()); EXPECT_EQ(copied, L"\u65e5");
	Select(8, 8); ASSERT_TRUE(view->Copy()); EXPECT_EQ(copied, L"\u65e5 second\n");
	EXPECT_EQ(view->Viewport().selectionStart, 8); EXPECT_EQ(view->Viewport().selectionEnd, 8);
	Select(15, 15); ASSERT_TRUE(view->Copy()); EXPECT_EQ(copied, L"last\n");
	view->SelectAll(); ASSERT_TRUE(view->Copy()); EXPECT_EQ(copied, L"first\n\u65e5 second\nlast");
	copySucceeds = false; EXPECT_FALSE(view->Copy()); EXPECT_EQ(view->Viewport().state, TextResourceState::Complete);
	view->Fail(TextResourceEnd::Cancelled); EXPECT_EQ(view->Viewport().state, TextResourceState::Complete);
}
TEST_F(SenpTextResourceViewTest, NativeEditPasteCutAndUndoMessagesCannotMutateTheLog)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Append("read only", true)); view->SelectAll();
	for (UINT message : { WM_PASTE, WM_CUT, WM_CLEAR, WM_UNDO, EM_REDO, WM_CHAR }) ::SendMessageW(view->FocusWindow(), message, 'X', 0);
	EXPECT_EQ(Text(), L"read only"); EXPECT_NE(::GetWindowLongPtrW(view->FocusWindow(), GWL_STYLE) & ES_READONLY, 0);
	EXPECT_EQ(::SendMessageW(view->FocusWindow(), EM_GETTEXTMODE, 0, 0) & TM_PLAINTEXT, TM_PLAINTEXT);
	EXPECT_EQ(::SendMessageW(view->FocusWindow(), EM_GETAUTOURLDETECT, 0, 0), 0);
}
TEST_F(SenpTextResourceViewTest, NativeLateForeignAndContradictoryChunksNeverReplaceAcceptedText)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Append("prefix"));
	ASSERT_EQ(store.Append(scope, handle, 6, "next"), TextResourceResult::Accepted);
	const auto chunk = store.Read(scope, handle, 6, 99);
	const TextResourceScope foreign{ scope.ProfileId(), scope.ExtensionId(), scope.PackageDigest(), scope.GrantId(),
		scope.OwnerGeneration(), scope.WorkspaceRevision(), scope.AccountGeneration() + 1, scope.Revision() };
	EXPECT_EQ(view->Apply(foreign, chunk), SenpTextViewResult::Stale);
	const auto apply = [&](std::wstring id, std::int64_t revision, std::size_t offset,
		TextResourceState state, std::string bytes) {
		return view->Apply(scope, { chunk.Result(), state, chunk.End(), std::move(id),
			revision, offset, chunk.Length(), std::move(bytes) });
	};
	EXPECT_EQ(apply(handle + L"-other", chunk.Revision(), chunk.Offset(), chunk.State(), chunk.Bytes()), SenpTextViewResult::Stale);
	EXPECT_EQ(apply(handle, chunk.Revision() + 1, chunk.Offset(), chunk.State(), chunk.Bytes()), SenpTextViewResult::Stale);
	EXPECT_EQ(apply(handle, chunk.Revision(), 0, chunk.State(), chunk.Bytes()), SenpTextViewResult::Stale);
	EXPECT_EQ(apply(handle, chunk.Revision(), chunk.Offset(), TextResourceState::Complete, chunk.Bytes()), SenpTextViewResult::Invalid);
	EXPECT_EQ(apply(handle, chunk.Revision(), chunk.Offset(), chunk.State(), {}), SenpTextViewResult::Invalid);
	EXPECT_EQ(Text(), L"prefix"); EXPECT_EQ(view->Apply(scope, chunk), SenpTextViewResult::Applied);
	EXPECT_EQ(Text(), L"prefixnext");
}
TEST_F(SenpTextResourceViewTest, NativeSourceTerminalIsFencedWhileItsAcceptedPrefixIsStillDraining)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative()); const std::string bytes(100, 'a');
	ASSERT_EQ(store.Append(scope, handle, 0, bytes), TextResourceResult::Accepted);
	ASSERT_EQ(store.Finish(scope, handle, TextResourceEnd::Failed), TextResourceResult::Accepted);
	ASSERT_EQ(view->Apply(scope, store.Read(scope, handle, 0, 50)), SenpTextViewResult::Applied);
	EXPECT_EQ(view->Viewport().state, TextResourceState::Loading);
	const auto remainder = store.Read(scope, handle, 50, 50);
	const TextResourceChunk contradictory{ remainder.Result(), TextResourceState::Complete, TextResourceEnd::Complete,
		remainder.Handle(), remainder.Revision(), remainder.Offset(), remainder.Length(), remainder.Bytes() };
	EXPECT_EQ(view->Apply(scope, contradictory), SenpTextViewResult::Stale);
	EXPECT_EQ(view->Apply(scope, remainder), SenpTextViewResult::Applied); EXPECT_EQ(view->Viewport().state, TextResourceState::Partial);
	EXPECT_EQ(view->Viewport().end, TextResourceEnd::Failed); EXPECT_EQ(Text(), std::wstring(100, L'a'));
}
TEST_F(SenpTextResourceViewTest, NativeDecoderFailureKeepsEarlierTextAndExpiryErasesTextAndSearch)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Append("private"));
	ASSERT_EQ(store.Append(scope, handle, 7, "\xe6"), TextResourceResult::Accepted);
	ASSERT_EQ(store.Finish(scope, handle, TextResourceEnd::Complete), TextResourceResult::Accepted);
	EXPECT_EQ(view->Apply(scope, store.Read(scope, handle, 7, 99)), SenpTextViewResult::DecodeFailed);
	EXPECT_EQ(view->Viewport().state, TextResourceState::Partial); EXPECT_EQ(Text(), L"private");
	EXPECT_EQ(view->Find(L"private"), SenpTextFindResult::Found);
	wchar_t statusText[512]{};
	::GetWindowTextW(::FindWindowExW(view->Window(), nullptr, L"STATIC", nullptr), statusText, 512);
	EXPECT_NE(std::wstring_view(statusText).find(LocalizedText(STR_WORKBENCH_LOG_PARTIAL_FAILED)), std::wstring_view::npos);
	EXPECT_NE(std::wstring_view(statusText).find(LocalizedText(STR_WORKBENCH_LOG_FIND_MATCH)), std::wstring_view::npos);
	copySucceeds = false; EXPECT_FALSE(view->Copy());
	::GetWindowTextW(::FindWindowExW(view->Window(), nullptr, L"STATIC", nullptr), statusText, 512);
	EXPECT_NE(std::wstring_view(statusText).find(LocalizedText(STR_WORKBENCH_LOG_PARTIAL_FAILED)), std::wstring_view::npos);
	view->ShowFind(true); EXPECT_TRUE(view->Viewport().findVisible);
	ASSERT_EQ(store.Expire(scope, handle), TextResourceResult::Expired);
	EXPECT_EQ(view->Apply(scope, store.Read(scope, handle, 7, 99)), SenpTextViewResult::Applied);
	EXPECT_EQ(view->Viewport().state, TextResourceState::Expired); EXPECT_TRUE(Text().empty()); EXPECT_FALSE(view->Copy());
	EXPECT_EQ(view->Find(L"private"), SenpTextFindResult::Closed);
}
TEST_F(SenpTextResourceViewTest, NativeHiddenAppendDoesNotRevealAnySurfaceAndParentDestructionClosesIt)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative()); const auto root = view->Window(), text = view->FocusWindow();
	::ShowWindow(root, SW_HIDE);
	ASSERT_NO_FATAL_FAILURE(Append("hidden", true));
	EXPECT_FALSE(::IsWindowVisible(root)); EXPECT_FALSE(::IsWindowVisible(text));
	EXPECT_EQ(Text(), L"hidden"); ASSERT_TRUE(::DestroyWindow(parent.get())); (void)parent.release();
	EXPECT_EQ(view->Viewport().state, TextResourceState::Closed); EXPECT_EQ(view->Window(), nullptr); EXPECT_FALSE(::IsWindow(text));
	EXPECT_EQ(view->Apply(scope, store.Read(scope, handle, 0, 10)), SenpTextViewResult::Closed);
}
TEST_F(SenpTextResourceViewTest, NativeTextAccessibilityExposesItsReadonlyValueAndSelection)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Append("Accessible text", true)); Select(0, 10);
	ComPtr<IUIAutomation> automation; ASSERT_EQ(S_OK, ::CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation)));
	ComPtr<IUIAutomationElement> element; ASSERT_EQ(S_OK, automation->ElementFromHandle(view->FocusWindow(), &element));
	ComPtr<IUIAutomationTextPattern> pattern; ASSERT_EQ(S_OK, element->GetCurrentPatternAs(UIA_TextPatternId, IID_PPV_ARGS(&pattern)));
	ComPtr<IUIAutomationTextRangeArray> selections; ASSERT_EQ(S_OK, pattern->GetSelection(&selections));
	ComPtr<IUIAutomationTextRange> selected; ASSERT_EQ(S_OK, selections->GetElement(0, &selected));
	SysString value;
	ASSERT_EQ(S_OK, selected->GetText(100, &value.Data));
	ASSERT_NE(nullptr, value.Data);
	EXPECT_EQ(std::wstring_view(value.Data, ::SysStringLen(value.Data)), L"Accessible");
	Variant readOnly;
	ASSERT_EQ(S_OK, selected->GetAttributeValue(UIA_IsReadOnlyAttributeId, &readOnly.Data));
	ASSERT_EQ(readOnly.Data.vt, VT_BOOL);
	EXPECT_EQ(readOnly.Data.boolVal, VARIANT_TRUE);
}
// The 60 s performance contract covers the native control as well as the
// editor. Full Page Heap on tests1.exe instruments allocations inside
// Msftedit.dll itself. Isolate this benchmark only, as in docs/subsystems/tests.md.
// Fault, lifetime, scrolling and accessibility cases stay in the original image.
constexpr wchar_t kTimingImage[] = L"senp-text-resource-timing.exe";

void RunTextResourceTiming(const std::filesystem::path& runner)
{
	using namespace platform::process;
	namespace fs = std::filesystem;
	const auto directory = fs::temp_directory_path() / (L"sakura-text-timing-" + std::to_wstring(::GetCurrentProcessId())
		+ L"-" + std::to_wstring(::GetTickCount64()));
	const auto image = directory / kTimingImage;
	ASSERT_TRUE(fs::create_directory(directory));
	struct Cleanup {
		const fs::path& image;
		~Cleanup() {
			std::error_code error;
			fs::remove(image, error);
			EXPECT_FALSE(error) << error.message();
			fs::remove(image.parent_path(), error);
			EXPECT_FALSE(error) << error.message();
		}
	} cleanup{ image };
	ASSERT_TRUE(fs::copy_file(runner, image));
	BoundedProcessRequest request(image.wstring(), fs::current_path().wstring(), {
		L"--gtest_filter=SenpTextResourceViewTest.NativeMaximumPayloadUsesOnlyIncrementalAppendsAndHasAnExactFinalLength",
		L"--gtest_repeat=1", L"--gtest_color=no" });
	request.SetEnvironmentRemovals({ L"GTEST_OUTPUT", L"GTEST_TOTAL_SHARDS", L"GTEST_SHARD_INDEX",
		L"GTEST_SHARD_STATUS_FILE", L"XML_OUTPUT_FILE" });
	// The child enforces 60 s for all 512 appends. Bound setup, the independent
	// full-content comparison and teardown too.
	request.SetTimeoutMilliseconds(90000);
	const auto result = RunBoundedProcess(request, nullptr);
	const std::string output(result.StandardOutput().begin(), result.StandardOutput().end());
	ASSERT_EQ(EBoundedProcessStatus::Succeeded, result.Status())
		<< output << std::string(result.StandardError().begin(), result.StandardError().end());
	// No test selected, an early exit or a skipped case cannot satisfy the probe.
	const auto marker = output.find("verified-append-ms ");
	ASSERT_NE(std::string::npos, marker) << output;
	std::istringstream times(output.substr(marker));
	std::string label;
	times >> label;
	for (const int mib : { 8, 16, 24, 32 }) {
		int elapsed{};
		ASSERT_TRUE(times >> elapsed) << output;
		::testing::Test::RecordProperty("append_" + std::to_string(mib) + "_mib_ms", elapsed);
	}
}

TEST_F(SenpTextResourceViewTest, NativeMaximumPayloadUsesOnlyIncrementalAppendsAndHasAnExactFinalLength)
{
	std::wstring executable(32768, L'\0');
	const auto lengthInChars = ::GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
	ASSERT_GT(lengthInChars, 0u);
	ASSERT_LT(lengthInChars, executable.size());
	executable.resize(lengthInChars);
	if (std::filesystem::path(executable).filename() != kTimingImage) {
		RunTextResourceTiming(executable);
		return;
	}
	std::ostringstream durations;
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	::ShowWindow(parent, SW_HIDE);
	struct Counts final { std::size_t append{}, replace{}; } counts;
	const auto observer = [](cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR, DWORD_PTR context) -> LRESULT {
		auto& counts = *reinterpret_cast<Counts*>(context);
		if (message == EM_REPLACESEL) ++counts.append;
		if (message == WM_SETTEXT || message == EM_STREAMIN) ++counts.replace;
		return ::DefSubclassProc(window, message, wParam, lParam);
	};
	ASSERT_TRUE(::SetWindowSubclass(view->FocusWindow(), observer, 77, reinterpret_cast<DWORD_PTR>(&counts)));
	struct ObserverGuard final {
		cxx::WindowMessage::Handle window; SUBCLASSPROC procedure;
		~ObserverGuard() { if (::IsWindow(window)) ::RemoveWindowSubclass(window, procedure, 77); }
	} guard{ view->FocusWindow(), observer };
	std::string page; for (int line = 0; line < 1024; ++line) page += std::string(63, 'x') + '\n';
	const auto started = std::chrono::steady_clock::now(); auto quarter = started;
	for (std::size_t offset = 0; offset < SenpTextResourceStore::kResourceBytes; offset += page.size()) {
		ASSERT_EQ(store.Append(scope, handle, offset, page), TextResourceResult::Accepted);
		ASSERT_EQ(view->Apply(scope, store.Read(scope, handle, offset, page.size())), SenpTextViewResult::Applied);
		if ((offset + page.size()) % (8 * 1024 * 1024) == 0) {
			const auto now = std::chrono::steady_clock::now();
			durations << ' ' << std::chrono::duration_cast<std::chrono::milliseconds>(now - quarter).count();
			quarter = now;
		}
		ASSERT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(60));
	}
	EXPECT_EQ(store.Finish(scope, handle, TextResourceEnd::Complete), TextResourceResult::Accepted);
	EXPECT_EQ(view->Apply(scope, store.Read(scope, handle, SenpTextResourceStore::kResourceBytes, 1)), SenpTextViewResult::Applied);
	ASSERT_TRUE(::RemoveWindowSubclass(guard.window, guard.procedure, 77));
	guard.window = nullptr;
	GETTEXTLENGTHEX length{ GTL_PRECISE | GTL_NUMCHARS, 1200 };
	EXPECT_EQ(::SendMessageW(view->FocusWindow(), EM_GETTEXTLENGTHEX, cxx::WindowMessage::ToWord(&length), 0), static_cast<LRESULT>(SenpTextResourceStore::kResourceBytes));
	const auto actual = Text(); ASSERT_EQ(actual.size(), SenpTextResourceStore::kResourceBytes);
	const std::wstring expectedPage(page.begin(), page.end());
	for (std::size_t offset = 0; offset < actual.size(); offset += page.size())
		ASSERT_TRUE(std::wstring_view(actual).substr(offset, page.size()) == expectedPage) << "Content mismatch at " << offset;
	EXPECT_EQ(counts.append, SenpTextResourceStore::kResourceBytes / page.size()); EXPECT_EQ(counts.replace, 0u);
	EXPECT_EQ(view->Viewport().state, TextResourceState::Complete); EXPECT_EQ(view->Viewport().characters, SenpTextResourceStore::kResourceBytes);
	if (!HasFailure()) std::printf("verified-append-ms%s\n", durations.str().c_str());
}
TEST_F(SenpTextResourceViewTest, NativeAllocationFailureClosesTheUncertainProjection)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Append("prefix"));
	const auto fail = [](cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR, DWORD_PTR) -> LRESULT {
		const auto result = ::DefSubclassProc(window, message, wParam, lParam);
		if (message == EM_REPLACESEL) ::SendMessageW(::GetParent(window), WM_COMMAND, MAKEWPARAM(0, EN_ERRSPACE), cxx::WindowMessage::ToLong(window));
		return result;
	};
	ASSERT_TRUE(::SetWindowSubclass(view->FocusWindow(), fail, 78, 0));
	ASSERT_EQ(store.Append(scope, handle, 6, "uncertain"), TextResourceResult::Accepted);
	EXPECT_EQ(view->Apply(scope, store.Read(scope, handle, 6, 99)), SenpTextViewResult::Failed);
	EXPECT_EQ(view->Viewport().state, TextResourceState::Closed); EXPECT_EQ(view->FocusWindow(), nullptr);
}
TEST_F(SenpTextResourceViewTest, NativeRefusedAppendClosesWithoutAdvancingTheProjection)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Append("prefix"));
	const auto refuse = [](cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam,
		cxx::WindowMessage::Long lParam, UINT_PTR, DWORD_PTR) -> LRESULT {
		if (message == EM_REPLACESEL) return 0; // No EN_ERRSPACE notification.
		return ::DefSubclassProc(window, message, wParam, lParam);
	};
	ASSERT_TRUE(::SetWindowSubclass(view->FocusWindow(), refuse, 81, 0));
	ASSERT_EQ(store.Append(scope, handle, 6, "missing"), TextResourceResult::Accepted);
	EXPECT_EQ(SenpTextViewResult::Failed, view->Apply(scope, store.Read(scope, handle, 6, 99)));
	EXPECT_EQ(TextResourceState::Closed, view->Viewport().state);
	EXPECT_EQ(0u, view->Viewport().characters);
	EXPECT_EQ(nullptr, view->Window());
}

TEST_F(SenpTextResourceViewTest, NativeRevocationDuringAppendClearsEvenALateNativeWrite)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Append("private"));
	const auto revoke = [](cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam,
		cxx::WindowMessage::Long lParam, UINT_PTR, DWORD_PTR context) -> LRESULT {
		if (message == EM_REPLACESEL) reinterpret_cast<SenpTextResourceView*>(context)->Expire();
		return ::DefSubclassProc(window, message, wParam, lParam);
	};
	const auto text = view->FocusWindow();
	ASSERT_TRUE(::SetWindowSubclass(text, revoke, 82, reinterpret_cast<DWORD_PTR>(view.get())));
	ASSERT_EQ(store.Append(scope, handle, 7, "late"), TextResourceResult::Accepted);
	EXPECT_EQ(SenpTextViewResult::Stale, view->Apply(scope, store.Read(scope, handle, 7, 99)));
	ASSERT_TRUE(::RemoveWindowSubclass(text, revoke, 82));
	EXPECT_EQ(TextResourceState::Expired, view->Viewport().state);
	EXPECT_EQ(TextResourceEnd::Revoked, view->Viewport().end);
	EXPECT_EQ(0u, view->Viewport().characters);
	EXPECT_TRUE(WindowText(text).empty());
	EXPECT_TRUE(view->SelectedText().empty());
	EXPECT_FALSE(view->Copy());
}

TEST_F(SenpTextResourceViewTest, NativeRejectedExpiryEraseClosesTheUntrustedControl)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Append("private"));
	const auto refuse = [](cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam,
		cxx::WindowMessage::Long lParam, UINT_PTR, DWORD_PTR) -> LRESULT {
		if (message == WM_SETTEXT) return FALSE;
		return ::DefSubclassProc(window, message, wParam, lParam);
	};
	const auto text = view->FocusWindow();
	ASSERT_TRUE(::SetWindowSubclass(text, refuse, 83, 0));
	ASSERT_EQ(TextResourceResult::Expired, store.Expire(scope, handle));
	EXPECT_EQ(SenpTextViewResult::Failed, view->Apply(scope, store.Read(scope, handle, 7, 99)));
	EXPECT_EQ(TextResourceState::Closed, view->Viewport().state);
	EXPECT_FALSE(::IsWindow(text));
	EXPECT_EQ(nullptr, view->Window());
	EXPECT_FALSE(view->Copy());
}

TEST_F(SenpTextResourceViewTest, NativeDestructionDuringAppendCannotReopenTheClosedProjection)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	const auto destroy = [](cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR, DWORD_PTR) -> LRESULT {
		const auto result = ::DefSubclassProc(window, message, wParam, lParam);
		if (message == EM_REPLACESEL) ::DestroyWindow(::GetParent(window));
		return result;
	};
	ASSERT_TRUE(::SetWindowSubclass(view->FocusWindow(), destroy, 79, 0));
	ASSERT_EQ(store.Append(scope, handle, 0, "closing"), TextResourceResult::Accepted);
	EXPECT_EQ(view->Apply(scope, store.Read(scope, handle, 0, 99)), SenpTextViewResult::Closed);
	EXPECT_EQ(view->Viewport().state, TextResourceState::Closed); EXPECT_EQ(view->Viewport().characters, 0u);
	EXPECT_EQ(view->Apply(scope, store.Read(scope, handle, 0, 99)), SenpTextViewResult::Closed);
}
TEST_F(SenpTextResourceViewTest, DISABLED_VisualCaptureProbe)
{
	wchar_t enabled[2]{};
	if (::GetEnvironmentVariableW(L"SAKURA_SENP_VIEW_PROBE", enabled, 2) != 1 || enabled[0] != L'1')
		GTEST_SKIP() << "Use tools/verify-senp-view-rendering.ps1 -ProbeSet TextResources";
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	std::string content = "Job 7: readonly build log\n\n";
	for (int i = 0; i < 300; ++i) content += "2026-09-08T10:30:00Z verification " + std::to_string(i) + " passed\n";
	ASSERT_NO_FATAL_FAILURE(Append(content));
	::tests1::MessageDeadline deadline(500000);
	ASSERT_TRUE(deadline.Valid());
	ASSERT_TRUE(::SetWindowSubclass(parent, ProbeProcedure, 296, reinterpret_cast<DWORD_PTR>(this)));
	while (!probeDone && !probeFailed && deadline.Wait(10)) {
		Pump();
	}
	EXPECT_TRUE(::RemoveWindowSubclass(parent, ProbeProcedure, 296));
	EXPECT_FALSE(probeFailed);
	EXPECT_TRUE(probeDone);
}
} // namespace
