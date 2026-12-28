/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include "MessageDeadline.h"
#include "cxx/WindowMessage.hpp"
#include "cxx/ResourceHolder.hpp"
#include <numeric>
#include <sakura/foundation/CallbackBoundary.h>
#include "CSelectLang.h"
#include "ScopedLanguageSelection.h"
#include "sakura_rc.h"
#include <gtest/gtest.h>
#include "workbench/editor/SenpReadonlyDocumentHost.h"
#include "markdown/CMarkdownPreviewWnd.h"
#include "theme/CThemeService.h"
#include <CommCtrl.h>
#include <stdexcept>

namespace workbench::editor::tests {
namespace {
using senp::effect::MarkdownSection;
using senp::effect::MetadataSection;
using senp::effect::OperationContext;
using senp::effect::PublishDocument;
using senp::effect::TableSection;
using senp::effect::TextResourceSection;

SenpReadonlyInput Input() { return { "mixed", { "sample.mixed", 7, 8, 9 }, L"run/42", L"Run 42" }; }
OperationContext Request(std::int64_t request = 1) { return { L"document-" + std::to_wstring(request), 7, 8, 9, request }; }
PublishDocument Mixed(std::int64_t revision = 1) {
	return { L"run/42", L"Run 42", revision, {
		MetadataSection{ { { L"Status", L"Passed" } } },
		MarkdownSection{ L"## Summary\n\nNative details." },
		TextResourceSection{ L"log-42", 11, senp::effect::TextStatus::Complete },
		TableSection{ { L"Check", L"Result" }, { { { L"Build", L"Passed" } } } }
	} };
}
bool PumpUntil(const std::function<bool()>& predicate, DWORD timeout = 5000) {
	::tests1::MessageDeadline deadline(timeout);
	if (!deadline.Valid()) return false;
	while (!predicate() && deadline.Wait(10)) {
		MSG message{};
		while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { ::TranslateMessage(&message); ::DispatchMessageW(&message); }
	}
	return deadline.Valid() && predicate();
}
class Authority final : public ISenpReadonlyTextResources {
public:
	Authority(int& resolveCalls, int& currentCalls)
		: m_resolveCalls(resolveCalls), m_currentCalls(currentCalls) {}
	const senp::TextResourceScope scope{ "profile", "sample.mixed", std::string(64, 'a'), "grant", 7, 8, 9, 55 };
	void Retire() noexcept { m_current = false; }
	void UseForeignScope(bool enabled) noexcept { m_foreign = enabled; }

	std::optional<senp::TextResourceScope> Resolve(const SenpReadonlyScope&, const TextResourceSection&) const override {
		++m_resolveCalls;
		auto result = scope;
		if (m_foreign) result = { scope.ProfileId(), "foreign", scope.PackageDigest(), scope.GrantId(),
			scope.OwnerGeneration(), scope.WorkspaceRevision(), scope.AccountGeneration(), scope.Revision() };
		return result;
	}
	bool IsCurrent(const senp::TextResourceScope& value, std::wstring_view handle) const override {
		++m_currentCalls;
		return m_current && value == scope && handle == L"log-42";
	}
private:
	int& m_resolveCalls;
	int& m_currentCalls;
	bool m_current{ true };
	bool m_foreign{};
};
class SenpReadonlyDocumentHostTest : public testing::Test {
protected:
	HRESULT apartment{ ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED) };
	SenpReadonlyDocument model{ Input() };
	int resolutions{}, currentChecks{};
	Authority authority{ resolutions, currentChecks };
	cxx::ResourceHolder<&::DestroyWindow> parent;
	std::unique_ptr<SenpReadonlyDocumentHost> host;
	std::wstring copied;
	int paints{};
	bool probeDone{};
	bool probeFailed{};
	bool probeFindVisible{};
	bool rejectSelectorAdd{};
	bool closeOnSelectorAdd{};
	bool focusDuringReset{};
	int selectorResets{};
	unsigned int probeDpi{}, probeTheme{ 3 };
	cxx::ResourceHolder<&::DeleteObject, HBRUSH> probeBrush;
	static LRESULT CALLBACK SelectorProcedure(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam,
		UINT_PTR, DWORD_PTR context)
	{
		auto& self = *reinterpret_cast<SenpReadonlyDocumentHostTest*>(context);
		if (message == CB_RESETCONTENT && self.focusDuringReset) {
			if (++self.selectorResets == 1) {
				EXPECT_TRUE(self.host->Pages().empty());
				EXPECT_FALSE(self.host->ActivePage());
				::SendMessageW(self.host->Window(), WM_SETFOCUS, 0, 0);
				EXPECT_TRUE(self.host->Pages().empty());
			}
		}
		if (message == CB_ADDSTRING && self.closeOnSelectorAdd) {
			self.host->Close();
			return 0;
		}
		if (message == CB_ADDSTRING && self.rejectSelectorAdd) return CB_ERR;
		return ::DefSubclassProc(window, message, wParam, lParam);
	}
	cxx::WindowMessage::Handle Selector() const {
		for (auto child = host ? ::GetWindow(host->Window(), GW_CHILD) : nullptr; child; child = ::GetWindow(child, GW_HWNDNEXT)) {
			wchar_t kind[64]{}; ::GetClassNameW(child, kind, _countof(kind));
			if (::lstrcmpiW(kind, L"ComboBox") == 0) return child;
		}
		return nullptr;
	}
	void Publish(PublishDocument document = Mixed(), OperationContext request = Request()) {
		ASSERT_EQ(SenpDocumentResult::Accepted, model.Begin(request).result);
		ASSERT_EQ(SenpDocumentResult::Accepted, model.Apply(request, std::move(document)).result);
	}
	void Create() {
		ASSERT_TRUE(SUCCEEDED(apartment) || apartment == RPC_E_CHANGED_MODE);
		INITCOMMONCONTROLSEX controls{ sizeof(controls), ICC_STANDARD_CLASSES };
		ASSERT_TRUE(::InitCommonControlsEx(&controls));
		parent = ::CreateWindowExW(0, L"STATIC", L"Mixed SENP document", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
			50, 50, 700, 480, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		ASSERT_NE(nullptr, parent.get());
		host = std::make_unique<SenpReadonlyDocumentHost>(model, 880000, &authority,
			[this](std::wstring_view text) { copied.assign(text); return true; });
		ASSERT_TRUE(host->Create(parent));
		LOGFONT font{}; wcscpy_s(font.lfFaceName, L"Consolas");
		host->SetStyle(theme::CThemeService::PaletteFor(theme::ThemeMode::Dark), font, 96);
		host->Layout({ 0, 0, 660, 400 }, 96); host->Show(true);
		::ShowWindow(parent, SW_SHOWNA); ::UpdateWindow(parent);
	}
	void TearDown() override {
		if (host) { host->Close(); host.reset(); }
		parent.reset(nullptr);
		probeBrush.reset(nullptr);
		EXPECT_TRUE(PumpUntil([] { return markdown::MarkdownPreviewWorkerRetirement::ReservedOrPendingCount() == 0; }));
		if (SUCCEEDED(apartment)) ::CoUninitialize();
	}
	LRESULT Fingerprint() {
		std::uint64_t hash = 2166136261;
		for (const auto value : { host->Pages().size(), host->ActivePage().value_or(99),
			static_cast<std::size_t>(::IsWindowVisible(host->Window())), static_cast<std::size_t>(probeFindVisible) })
			hash = (hash ^ value) * 16777619;
		const auto& selectedText = host->SelectedText();
		hash = std::accumulate(selectedText.begin(), selectedText.end(), hash,
			[](std::uint64_t current, wchar_t ch) { return (current ^ ch) * 16777619; });
		return static_cast<LRESULT>((hash & 0x7fffffffffffffff) | 1);
	}
	static LRESULT CALLBACK ProbeProcedure(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR, DWORD_PTR context) {
		auto& self = *reinterpret_cast<SenpReadonlyDocumentHostTest*>(context);
		if (message == WM_ERASEBKGND && self.probeBrush) {
			RECT rect{}; ::GetClientRect(window, &rect); ::FillRect(reinterpret_cast<HDC>(wParam), &rect, self.probeBrush); return 1;
		}
		if (message == WM_PAINT && self.probeBrush) {
			PAINTSTRUCT paint{}; const auto dc = ::BeginPaint(window, &paint);
			::FillRect(dc, &paint.rcPaint, self.probeBrush); ::EndPaint(window, &paint); return 0;
		}
		if (message != WM_APP + 0x296) return ::DefSubclassProc(window, message, wParam, lParam);
		return platform::foundation::CallbackBoundary::Invoke([&]() -> LRESULT {
			switch (wParam) {
			case 0: return self.host && self.host->State() == SenpDocumentHostState::Ready;
			case 1: {
				const int width = LOWORD(lParam); const unsigned int dpi = HIWORD(lParam) & 0x3ff, themeId = HIWORD(lParam) >> 10;
				if (width < 40 || width > 380 || dpi < 96 || dpi > 192 || themeId > 2) return 0;
				const bool styleChanged = self.probeDpi != dpi || self.probeTheme != themeId;
				if (styleChanged) {
					const auto palette = themeId == 2 ? theme::CThemeService::HighContrastPalette()
						: theme::CThemeService::PaletteFor(themeId == 1 ? theme::ThemeMode::Light : theme::ThemeMode::Dark);
					const auto brush = ::CreateSolidBrush(palette.Color(theme::ColorRole::Canvas).ToColorRef()); if (!brush) return 0;
					self.probeBrush.reset(brush);
					LOGFONT font{}; wcscpy_s(font.lfFaceName, L"Consolas"); self.host->SetStyle(palette, font, dpi);
					self.probeDpi = dpi; self.probeTheme = themeId;
				}
				self.host->Layout({ 0, 0, width + 200, 360 }, dpi);
				if (styleChanged) ::RedrawWindow(window, nullptr, nullptr,
					RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
				return 1;
			}
			case 2: return self.host->SelectPage(lParam ? 1 : 0, false);
			case 3: self.host->Show(lParam == 0); return 1;
			case 4: self.probeDone = true; return 1;
			case 5: case 7: return reinterpret_cast<LRESULT>(self.host->Window());
			case 9: return self.Fingerprint();
			case 10:
				self.probeFindVisible = lParam != 0;
				self.host->ShowFind(lParam != 0);
				if (lParam) {
					const auto found = self.host->Find(L"Native");
					return found == markdown::PreviewFindResult::Found || found == markdown::PreviewFindResult::Wrapped;
				}
				return 1;
			case 11:
				if (lParam) self.host->SelectAll(); else (void)self.host->Find(L"Native");
				return 1;
			default: return 0;
			}
		}, [&]() noexcept -> LRESULT {
			self.probeFailed = true;
			return 0;
		});
	}
};
}

TEST_F(SenpReadonlyDocumentHostTest, MixedSectionsPreserveOrderAndRetainedPageState)
{
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_EQ(SenpDocumentHostState::Ready, host->State());
	const auto pages = host->Pages(); ASSERT_EQ(3u, pages.size());
	EXPECT_EQ(SenpDocumentPageKind::Structured, pages[0].Kind()); EXPECT_EQ(std::wstring(LS(STR_WORKBENCH_DOCUMENT_DETAILS)) + L" 1", pages[0].Label());
	EXPECT_EQ(SenpDocumentPageKind::TextResource, pages[1].Kind()); EXPECT_EQ(std::wstring(LS(STR_WORKBENCH_DOCUMENT_TEXT_OUTPUT)), pages[1].Label());
	EXPECT_EQ(SenpDocumentPageKind::Structured, pages[2].Kind()); EXPECT_EQ(std::wstring(LS(STR_WORKBENCH_DOCUMENT_DETAILS)) + L" 2", pages[2].Label());
	EXPECT_EQ((SenpStructuredSectionRange{ 0, 2 }), pages[0].Sections());
	EXPECT_EQ((SenpStructuredSectionRange{ 2, 1 }), pages[1].Sections());
	EXPECT_EQ((SenpStructuredSectionRange{ 3, 1 }), pages[2].Sections());

	ASSERT_TRUE(host->SelectPage(1, false));
	auto read = host->TakeTextRead(); ASSERT_TRUE(read);
	EXPECT_EQ(0u, read->Offset()); EXPECT_EQ(senp::SenpTextResourceStore::kChunkBytes, read->Count());
	const std::string bytes = "first\nline\n";
	senp::TextResourceChunk chunk{ senp::TextResourceResult::Accepted, senp::TextResourceState::Complete,
		senp::TextResourceEnd::Complete, L"log-42", authority.scope.Revision(), 0, bytes.size(), bytes };
	ASSERT_EQ(SenpTextViewResult::Applied, host->ApplyText(*read, chunk));
	host->SelectAll(); EXPECT_EQ(L"first\nline\n", host->SelectedText()); EXPECT_TRUE(host->Copy());
	EXPECT_EQ(L"first\nline\n", copied);
	ASSERT_TRUE(host->SelectPage(0, false));
	ASSERT_TRUE(PumpUntil([&] { host->SelectAll(); return host->SelectedText().find(L"Native details") != std::wstring::npos; }));
	ASSERT_TRUE(host->SelectPage(1, false));
	EXPECT_EQ(L"first\nline\n", host->SelectedText());
	EXPECT_FALSE(host->TakeTextRead());
}

TEST_F(SenpReadonlyDocumentHostTest, PageSwitchPublishesOneFrameWithTheSelectedPageShown)
{
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_EQ(SenpDocumentHostState::Ready, host->State());
	ASSERT_TRUE(host->SelectPage(2, false));
	ASSERT_TRUE(host->SelectPage(0, false));
	const auto counter = [](cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR, DWORD_PTR data) -> LRESULT {
		if (message == WM_PAINT) ++*reinterpret_cast<int*>(data);
		return ::DefSubclassProc(window, message, wParam, lParam);
	};
	ASSERT_TRUE(::SetWindowSubclass(host->Window(), counter, 2, reinterpret_cast<DWORD_PTR>(&paints)));

	// The previous page is hidden and the retained page is shown inside one
	// transaction; an extra synchronous paint in between presents an empty host.
	ASSERT_TRUE(host->SelectPage(2, false));

	ASSERT_TRUE(::RemoveWindowSubclass(host->Window(), counter, 2));
	EXPECT_EQ(1, paints);
	EXPECT_EQ(std::optional<std::size_t>{ 2 }, host->ActivePage());
}

TEST_F(SenpReadonlyDocumentHostTest, LocaleRefreshRetainsSelectedPageAndProviderData)
{
	tests1::ScopedLanguageSelection restore;
	CSelectLang::InitializeLanguageEnvironment();
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_EQ(SenpDocumentHostState::Ready, host->State());
	ASSERT_TRUE(host->SelectPage(1, false));
	auto read = host->TakeTextRead(); ASSERT_TRUE(read);
	const std::string bytes = "retained log body\n";
	senp::TextResourceChunk chunk{ senp::TextResourceResult::Accepted, senp::TextResourceState::Complete,
		senp::TextResourceEnd::Complete, L"log-42", authority.scope.Revision(), 0, bytes.size(), bytes };
	ASSERT_EQ(SenpTextViewResult::Applied, host->ApplyText(*read, chunk));
	host->SelectAll();
	const auto selectedBody = host->SelectedText();
	ASSERT_EQ(L"retained log body\n", selectedBody);
	const auto content = model.Content(); ASSERT_TRUE(content);
	const auto title = content->title;
	const auto revision = content->revision;
	const auto resolveCalls = resolutions;
	const auto currentCalls = currentChecks;
	const auto selector = Selector(); ASSERT_NE(nullptr, selector);
	ASSERT_EQ(1, ::SendMessageW(selector, CB_GETCURSEL, 0, 0));

	CSelectLang::ChangeLang(L"sakura_lang_en_US.dll");
	host->RefreshStrings();
	EXPECT_EQ(resolveCalls, resolutions);
	EXPECT_EQ(currentCalls, currentChecks);
	EXPECT_EQ(1u, host->ActivePage().value_or(99));
	EXPECT_EQ(1, ::SendMessageW(selector, CB_GETCURSEL, 0, 0));
	EXPECT_EQ(L"retained log body\n", host->SelectedText());
	const auto pages = host->Pages();
	ASSERT_EQ(3u, pages.size());
	EXPECT_EQ(std::wstring(LS(STR_WORKBENCH_DOCUMENT_TEXT_OUTPUT)), pages[1].Label());
	const auto refreshedContent = model.Content(); ASSERT_TRUE(refreshedContent);
	EXPECT_EQ(title, refreshedContent->title);
	EXPECT_EQ(revision, refreshedContent->revision);
	EXPECT_FALSE(host->TakeTextRead());
}

TEST_F(SenpReadonlyDocumentHostTest, ReturningFocusDuringReplacementPublishesTheNextGenerationOnce)
{
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_TRUE(host->SelectPage(0, true));
	const auto selector = Selector();
	ASSERT_NE(nullptr, selector);
	ASSERT_TRUE(::SetWindowSubclass(selector, SelectorProcedure, 1, reinterpret_cast<DWORD_PTR>(this)));
	ASSERT_NO_FATAL_FAILURE(Publish(Mixed(2), Request(2)));
	focusDuringReset = true;
	EXPECT_EQ(SenpDocumentHostState::Ready, host->Sync());
	focusDuringReset = false;
	EXPECT_EQ(1, selectorResets);
	EXPECT_EQ(3u, host->Pages().size());
	EXPECT_EQ(3, ::SendMessageW(selector, CB_GETCOUNT, 0, 0));
	EXPECT_EQ(std::optional<std::size_t>{ 0 }, host->ActivePage());
	EXPECT_EQ(2, resolutions);
}

TEST_F(SenpReadonlyDocumentHostTest, CloseInsideSelectorInsertionInvalidatesTheRefresh)
{
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_NO_FATAL_FAILURE(Create());
	const auto selector = Selector(); ASSERT_NE(nullptr, selector);
	ASSERT_TRUE(::SetWindowSubclass(selector, SelectorProcedure, 1, reinterpret_cast<DWORD_PTR>(this)));
	closeOnSelectorAdd = true;
	host->RefreshStrings();
	EXPECT_EQ(SenpDocumentHostState::Closed, host->State());
	EXPECT_TRUE(host->Pages().empty());
	EXPECT_EQ(nullptr, host->Window());
	EXPECT_EQ(SenpDocumentState::Ready, model.State());
}

TEST_F(SenpReadonlyDocumentHostTest, LocaleRefreshClosesWhenSelectorCannotInsertRelabeledPage)
{
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_EQ(SenpDocumentHostState::Ready, host->State());
	const auto selector = Selector(); ASSERT_NE(nullptr, selector);
	ASSERT_TRUE(::SetWindowSubclass(selector, SelectorProcedure, 1, reinterpret_cast<DWORD_PTR>(this)));
	rejectSelectorAdd = true;

	host->RefreshStrings();

	EXPECT_EQ(SenpDocumentHostState::Closed, host->State());
	EXPECT_EQ(nullptr, host->Window());
	EXPECT_TRUE(host->Pages().empty());
	EXPECT_FALSE(host->ActivePage());
	EXPECT_EQ(SenpDocumentState::Ready, model.State());
}

TEST_F(SenpReadonlyDocumentHostTest, HiddenPagesDoNotReadAndAuthorityRevocationErasesTheCohort)
{
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_NO_FATAL_FAILURE(Create());
	EXPECT_FALSE(host->TakeTextRead());
	ASSERT_TRUE(host->SelectPage(1, false)); host->Show(false);
	EXPECT_FALSE(host->TakeTextRead());
	host->Show(true); ASSERT_TRUE(host->TakeTextRead());
	authority.Retire();
	EXPECT_EQ(SenpDocumentHostState::Denied, host->Sync());
	EXPECT_TRUE(host->Pages().empty()); EXPECT_FALSE(host->ActivePage()); EXPECT_FALSE(host->TakeTextRead());
}

TEST_F(SenpReadonlyDocumentHostTest, ForeignAuthorityAndLateReadResponsesFailClosed)
{
	ASSERT_NO_FATAL_FAILURE(Publish()); authority.UseForeignScope(true);
	ASSERT_NO_FATAL_FAILURE(Create());
	EXPECT_EQ(SenpDocumentHostState::Denied, host->State()); EXPECT_TRUE(host->Pages().empty());
	host->Close(); host.reset(); ASSERT_TRUE(::DestroyWindow(parent.get())); (void)parent.release();

	authority.UseForeignScope(false);
	ASSERT_NO_FATAL_FAILURE(Publish(Mixed(2), Request(2)));
	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_TRUE(host->SelectPage(1, false)); const auto oldRead = host->TakeTextRead(); ASSERT_TRUE(oldRead);
	ASSERT_NO_FATAL_FAILURE(Publish(Mixed(3), Request(3)));
	senp::TextResourceChunk chunk{ senp::TextResourceResult::Accepted, senp::TextResourceState::Complete,
		senp::TextResourceEnd::Complete, L"log-42", authority.scope.Revision(), 0, 4, "late" };
	EXPECT_EQ(SenpTextViewResult::Stale, host->ApplyText(*oldRead, chunk));
	EXPECT_EQ(SenpDocumentHostState::Ready, host->State()); EXPECT_EQ(std::optional<std::size_t>{ 0 }, host->ActivePage());
}

TEST_F(SenpReadonlyDocumentHostTest, MissingAuthorityAndParentDestructionReachExplicitTerminals)
{
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_TRUE(SUCCEEDED(apartment) || apartment == RPC_E_CHANGED_MODE);
	parent = ::CreateWindowExW(0, L"STATIC", L"Missing text authority", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
		50, 50, 500, 350, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	ASSERT_NE(nullptr, parent.get());
	host = std::make_unique<SenpReadonlyDocumentHost>(model, 881000);
	ASSERT_TRUE(host->Create(parent)); EXPECT_EQ(SenpDocumentHostState::Unsupported, host->State());
	EXPECT_TRUE(host->Pages().empty());
	host->Close(); host.reset(); ASSERT_TRUE(::DestroyWindow(parent.get())); (void)parent.release();

	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_EQ(SenpDocumentHostState::Ready, host->State());
	ASSERT_TRUE(::DestroyWindow(parent.get())); (void)parent.release();
	EXPECT_EQ(SenpDocumentHostState::Closed, host->State()); EXPECT_EQ(nullptr, host->Window());
}

TEST_F(SenpReadonlyDocumentHostTest, DuplicateTextReferencesShareOneRetainedBodyAndRead)
{
	auto document = Mixed();
	document.sections = { TextResourceSection{ L"log-42", 11, senp::effect::TextStatus::Complete },
		MarkdownSection{ L"## Between" }, TextResourceSection{ L"log-42", 11, senp::effect::TextStatus::Complete } };
	ASSERT_NO_FATAL_FAILURE(Publish(std::move(document)));
	ASSERT_NO_FATAL_FAILURE(Create());
	const auto pages = host->Pages(); ASSERT_EQ(3u, pages.size());
	EXPECT_EQ(std::wstring(LS(STR_WORKBENCH_DOCUMENT_TEXT_OUTPUT)) + L" 1", pages[0].Label()); EXPECT_EQ(std::wstring(LS(STR_WORKBENCH_DOCUMENT_DETAILS)), pages[1].Label()); EXPECT_EQ(std::wstring(LS(STR_WORKBENCH_DOCUMENT_TEXT_OUTPUT)) + L" 2", pages[2].Label());
	const auto read = host->TakeTextRead(); ASSERT_TRUE(read);
	const std::string bytes = "shared\n";
	senp::TextResourceChunk chunk{ senp::TextResourceResult::Accepted, senp::TextResourceState::Complete,
		senp::TextResourceEnd::Complete, L"log-42", authority.scope.Revision(), 0, bytes.size(), bytes };
	ASSERT_EQ(SenpTextViewResult::Applied, host->ApplyText(*read, chunk));
	host->SelectAll(); EXPECT_EQ(L"shared\n", host->SelectedText());
	ASSERT_TRUE(host->SelectPage(2, false)); EXPECT_EQ(L"shared\n", host->SelectedText());
	EXPECT_FALSE(host->TakeTextRead());
}

TEST_F(SenpReadonlyDocumentHostTest, AReadThatFailsKeepsWhatArrivedAndOneThatIsRevokedErasesIt)
{
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_TRUE(host->SelectPage(1, false));
	const std::string bytes = "half\n";
	// More is still expected, so the page holds text and is not yet terminal:
	// the only state in which erasing it is distinguishable from failing it.
	const auto ShowHalf = [&] {
		const auto read = host->TakeTextRead(); ASSERT_TRUE(read);
		const senp::TextResourceChunk chunk{ senp::TextResourceResult::Accepted, senp::TextResourceState::Loading,
			senp::TextResourceEnd::None, L"log-42", authority.scope.Revision(), 0, bytes.size() + 4, bytes };
		ASSERT_EQ(SenpTextViewResult::Applied, host->ApplyText(*read, chunk));
		host->SelectAll(); ASSERT_EQ(L"half\n", host->SelectedText());
	};

	ASSERT_NO_FATAL_FAILURE(ShowHalf());
	auto failed = host->TakeTextRead(); ASSERT_TRUE(failed);
	// A read that failed says nothing about the resource, so the bytes that did
	// arrive remain readable under a failed status.
	host->FailText(*failed, senp::TextResourceEnd::Failed);
	host->SelectAll(); EXPECT_EQ(L"half\n", host->SelectedText());
	// The read is settled, so a second answer for it changes nothing.
	host->FailText(*failed, senp::TextResourceEnd::Revoked);
	host->SelectAll(); EXPECT_EQ(L"half\n", host->SelectedText());
	EXPECT_FALSE(host->TakeTextRead());

	host->Close(); host.reset(); ASSERT_TRUE(::DestroyWindow(parent.get())); (void)parent.release();
	ASSERT_NO_FATAL_FAILURE(Publish(Mixed(2), Request(2)));
	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_TRUE(host->SelectPage(1, false));
	ASSERT_NO_FATAL_FAILURE(ShowHalf());
	const auto revoked = host->TakeTextRead(); ASSERT_TRUE(revoked);
	// Revoked says the resource itself is gone. Bytes nobody may read again are
	// not a partial answer, so they are erased rather than left on screen.
	host->FailText(*revoked, senp::TextResourceEnd::Revoked);
	host->SelectAll(); EXPECT_TRUE(host->SelectedText().empty());
	EXPECT_FALSE(host->TakeTextRead());
}

TEST_F(SenpReadonlyDocumentHostTest, DISABLED_VisualCaptureProbe)
{
	wchar_t enabled[2]{};
	if (::GetEnvironmentVariableW(L"SAKURA_SENP_VIEW_PROBE", enabled, 2) != 1 || enabled[0] != L'1')
		GTEST_SKIP() << "Use tools/verify-senp-view-rendering.ps1 -ProbeSet MixedDocuments";
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_NO_FATAL_FAILURE(Create());
	ASSERT_TRUE(host->SelectPage(1, false)); const auto read = host->TakeTextRead(); ASSERT_TRUE(read);
	std::string bytes;
	for (int row = 0; row < 160; ++row) bytes += "2026-09-08 verification " + std::to_string(row) + " passed\n";
	senp::TextResourceChunk chunk{ senp::TextResourceResult::Accepted, senp::TextResourceState::Complete,
		senp::TextResourceEnd::Complete, L"log-42", authority.scope.Revision(), 0, bytes.size(), bytes };
	ASSERT_EQ(SenpTextViewResult::Applied, host->ApplyText(*read, chunk));
	ASSERT_TRUE(host->SelectPage(0, false));
	ASSERT_TRUE(PumpUntil([&] { host->SelectAll(); return host->SelectedText().find(L"Native details") != std::wstring::npos; }));
	::tests1::MessageDeadline deadline(300000);
	ASSERT_TRUE(deadline.Valid());
	ASSERT_TRUE(::SetWindowSubclass(parent, ProbeProcedure, 296, reinterpret_cast<DWORD_PTR>(this)));
	while (!probeDone && !probeFailed && deadline.Wait(10)) {
		MSG message{}; while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { ::TranslateMessage(&message); ::DispatchMessageW(&message); }
	}
	EXPECT_TRUE(::RemoveWindowSubclass(parent, ProbeProcedure, 296));
	EXPECT_FALSE(probeFailed);
	EXPECT_TRUE(probeDone);
}

} // namespace workbench::editor::tests
