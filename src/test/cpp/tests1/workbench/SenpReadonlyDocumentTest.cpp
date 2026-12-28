/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include "MessageDeadline.h"
#include "cxx/WindowMessage.hpp"
#include "cxx/ResourceHolder.hpp"
#include <numeric>
#include <sakura/foundation/CallbackBoundary.h>
#include <gtest/gtest.h>
#include "workbench/editor/SenpReadonlyDocumentView.h"
#include "workbench/editor/SenpEditorSurfaceSwitcher.h"
#include "markdown/CMarkdownPreviewWnd.h"
#include "markdown/MarkdownRemoteImageFetcher.h"
#include "theme/CThemeService.h"
#include "CSelectLang.h"
#include "ScopedLanguageSelection.h"
#include <CommCtrl.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <stdexcept>

namespace workbench::editor::tests {
namespace {
using tests1::ScopedLanguageSelection;
using Model = editor::SenpReadonlyDocument;
using Context = senp::effect::OperationContext;
using Published = senp::effect::PublishDocument;
SenpReadonlyInput Input() { return { "detail", { "sample.details", 1, 2, 3 }, L"issue/7", L"Issue 7" }; }
Context Request(std::int64_t generation = 1) { return { L"document-" + std::to_wstring(generation), 1, 2, 3, generation }; }
Published Document(std::int64_t revision = 1) {
	return { L"issue/7", L"Issue 7: preserve unsaved work", revision, {
		senp::effect::MetadataSection{ { { L"Status", L"Open" }, { L"Author", L"sakura-user" } } },
		senp::effect::MarkdownSection{ L"## Description\n\nKeep **unsaved text** and the undo buffer when reading a detail.\n\n- Retain the editor\n- Restore focus\n\n```cpp\nreturn currentInput;\n```" },
		senp::effect::TableSection{ { L"Check", L"Result" }, { { { L"Source document", L"Retained" } }, { { L"Readonly detail", L"Available" } } } }
	} };
}
bool PumpUntil(const std::function<bool()>& predicate, DWORD timeout = 5000) {
	::tests1::MessageDeadline deadline(timeout);
	if (!deadline.Valid()) return false;
	while (!predicate() && deadline.Wait(10)) {
		MSG message{};
		for (int i = 0; i < 1000 && ::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
			::TranslateMessage(&message); ::DispatchMessageW(&message);
		}
	}
	return deadline.Valid() && predicate();
}
std::wstring ResourceText(UINT id) { return std::wstring(CSelectLang::LoadStringW(id)); }
std::wstring WindowText(cxx::WindowMessage::Handle window) {
	wchar_t text[1024]{}; ::GetWindowTextW(window, text, 1024); return text;
}
class SenpReadonlyDocument : public testing::Test {
protected:
	EditorCoreService core;
	editor::SenpReadonlyWorkbench inputs{ core };
	SenpReadonlyOpenResult opened{ inputs.Open(Input().scope, Input().resourceId, Input().title) };
	std::optional<Model> model;
	cxx::ResourceHolder<&::DestroyWindow> parent;
	std::unique_ptr<SenpReadonlyDocumentView> view;
	std::unique_ptr<SenpEditorSurfaceSwitcher> switcher;
	HRESULT apartment{ E_FAIL };
	bool probeDone{};
	bool probeFailed{};
	std::int64_t probeRevision{ 1 };
	unsigned int probeDpi{}, probeTheme{ 3 };
	cxx::ResourceHolder<&::DeleteObject, HBRUSH> probeBrush;
	void SetUp() override {
		ASSERT_EQ(SenpReadonlyStatus::Succeeded, opened.status);
		const auto* input = inputs.Find(opened.InputId());
		ASSERT_NE(nullptr, input);
		model.emplace(*input);
	}
	void TearDown() override {
		if (switcher) { switcher->Close(); switcher.reset(); }
		if (view) { view->Close(); view.reset(); }
		EXPECT_TRUE(PumpUntil([] { return markdown::MarkdownPreviewWorkerRetirement::ReservedOrPendingCount() == 0; }));
		parent.reset(nullptr);
		probeBrush.reset(nullptr);
		EXPECT_EQ(SenpReadonlyStatus::Succeeded, inputs.Shutdown());
		if (SUCCEEDED(apartment)) ::CoUninitialize();
	}
	void CreateNative() {
		apartment = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		ASSERT_TRUE(SUCCEEDED(apartment) || apartment == RPC_E_CHANGED_MODE);
		INITCOMMONCONTROLSEX controls{ sizeof(controls), ICC_STANDARD_CLASSES };
		ASSERT_TRUE(::InitCommonControlsEx(&controls));
		parent = ::CreateWindowExW(0, L"STATIC", L"SENP native document verification", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
			80, 80, 720, 540, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		ASSERT_NE(nullptr, parent.get());
		view = std::make_unique<SenpReadonlyDocumentView>(*model, 700296);
		ASSERT_TRUE(view->Create(parent));
		switcher = std::make_unique<SenpEditorSurfaceSwitcher>(inputs, parent);
		ASSERT_TRUE(switcher->Bind(opened.InputId(), { view->Window(), view->FocusWindow() }));
		LOGFONT font{}; wcscpy_s(font.lfFaceName, L"Consolas");
		view->SetStyle(theme::CThemeService::PaletteFor(theme::ThemeMode::Dark), font, 96);
		ASSERT_EQ(SenpSurfaceProjection::Empty, switcher->Layout({ 0, 0, 660, 440 }));
		ASSERT_EQ(SenpSurfaceProjection::Applied, switcher->Show(opened.InputId(), false));
		::ShowWindow(parent, SW_SHOW); ::UpdateWindow(parent);
		ASSERT_TRUE(PumpUntil([&] { return view->State() == SenpDocumentViewState::Prepared; }));
	}
	void Publish(Published document = Document(), Context context = Request()) {
		ASSERT_EQ(SenpDocumentResult::Accepted, model->Begin(context).result);
		ASSERT_EQ(SenpDocumentResult::Accepted, model->Apply(context, std::move(document)).result);
		if (view) {
			ASSERT_TRUE(view->Sync());
			ASSERT_TRUE(PumpUntil([&] { return view->State() != SenpDocumentViewState::Preparing; }));
		}
	}
	LRESULT Fingerprint() const {
		const auto viewport = view->ViewportSnapshot();
		std::uint64_t hash = 2166136261;
		for (const auto value : { static_cast<std::uint64_t>(viewport.scrollPosition), view->PreparedGeneration(),
			static_cast<std::uint64_t>(viewport.renderedLines), static_cast<std::uint64_t>(::IsWindowVisible(view->Window())) }) hash = (hash ^ value) * 16777619;
		const auto& focusText = WindowText(view->FocusWindow());
		hash = std::accumulate(focusText.begin(), focusText.end(), hash,
			[](std::uint64_t current, wchar_t ch) { return (current ^ ch) * 16777619; });
		const auto& selectedText = view->SelectedText();
		hash = std::accumulate(selectedText.begin(), selectedText.end(), hash,
			[](std::uint64_t current, wchar_t ch) { return (current ^ ch) * 16777619; });
		for (auto child = ::GetWindow(view->Window(), GW_CHILD); child; child = ::GetWindow(child, GW_HWNDNEXT)) {
			wchar_t name[64]{}; ::GetClassNameW(child, name, 64);
			if (::lstrcmpiW(name, L"Edit") == 0) hash = (hash ^ ::IsWindowVisible(child)) * 16777619;
		}
		return static_cast<LRESULT>((hash & 0x7fffffffffffffff) | 1);
	}
	static LRESULT CALLBACK ProbeProcedure(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR, DWORD_PTR context) {
		auto& self = *reinterpret_cast<SenpReadonlyDocument*>(context);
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
			case 0: return self.view && self.view->State() == SenpDocumentViewState::Prepared && !self.view->ViewportSnapshot().layoutPending;
			case 1: {
				const int width = LOWORD(lParam); const unsigned int dpi = HIWORD(lParam) & 0x3ff, themeId = HIWORD(lParam) >> 10;
				if (width < 40 || width > 380 || dpi < 96 || dpi > 192 || themeId > 2) return 0;
				const bool styleChanged = self.probeDpi != dpi || self.probeTheme != themeId;
				if (styleChanged) {
					const auto palette = themeId == 2 ? theme::CThemeService::HighContrastPalette()
						: theme::CThemeService::PaletteFor(themeId == 1 ? theme::ThemeMode::Light : theme::ThemeMode::Dark);
					const auto brush = ::CreateSolidBrush(palette.Color(theme::ColorRole::Canvas).ToColorRef()); if (!brush) return 0;
					self.probeBrush.reset(brush);
					LOGFONT font{}; wcscpy_s(font.lfFaceName, L"Consolas"); self.view->SetStyle(palette, font, dpi);
					self.probeDpi = dpi; self.probeTheme = themeId;
				}
				const auto result = self.switcher->Layout({ 0, 0, width + 200, 360 });
				if (styleChanged) ::RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
				return result == SenpSurfaceProjection::Applied;
			}
			case 2: self.switcher->SetVisible(lParam == 0); return 1;
			case 3: ::SendMessageW(self.view->FocusWindow(), WM_VSCROLL, lParam ? SB_BOTTOM : SB_TOP, 0); return 1;
			case 4: self.probeDone = true; return 1;
			case 5: return reinterpret_cast<LRESULT>(self.view->Window());
			case 7: return reinterpret_cast<LRESULT>(self.view->FocusWindow());
			case 8: {
				auto document = Document(++self.probeRevision); document.title = lParam ? L"Issue 7: refreshed detail" : L"Issue 7: preserve unsaved work";
				for (int row = 0; row < 24; ++row) std::get<senp::effect::TableSection>(document.sections[2]).rows.push_back({ { L"Verification " + std::to_wstring(row + 1), L"Passed" } });
				const auto request = Request(self.probeRevision);
				if (self.model->Begin(request).result != SenpDocumentResult::Accepted
					|| self.model->Apply(request, std::move(document)).result != SenpDocumentResult::Accepted) return 0;
				return self.view->Sync();
			}
			case 9: return self.Fingerprint();
			case 10:
				self.view->ShowFind(lParam != 0);
				if (lParam) {
					const auto result = self.view->Find(L"Verification");
					return result == markdown::PreviewFindResult::Found || result == markdown::PreviewFindResult::Wrapped;
				}
				return 1;
			case 11:
				if (lParam) self.view->SelectAll();
				else {
					::SendMessageW(self.view->FocusWindow(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(1, 1));
					::SendMessageW(self.view->FocusWindow(), WM_LBUTTONUP, 0, MAKELPARAM(1, 1));
				}
				return 1;
			default: return 0;
			}
		}, [&]() noexcept -> LRESULT {
			self.probeFailed = true;
			return 0;
		});
	}
};

TEST_F(SenpReadonlyDocument, MixedSectionsKeepMetadataAndTableValuesLiteral)
{
	auto document = Document();
	auto& metadata = std::get<senp::effect::MetadataSection>(document.sections[0]);
	metadata.fields[0] = { L"**literal**", L"<script>alert(1)</script> | [x](command:danger)" };
	auto& table = std::get<senp::effect::TableSection>(document.sections[2]);
	table.rows[0].cells[1] = L"**not bold**\n<script>literal</script>";
	const auto result = PrepareSenpReadonlyDocument(document);
	ASSERT_EQ(SenpDocumentResult::Accepted, result.result);
	ASSERT_GE(result.Document().Blocks().size(), 4u);
	EXPECT_EQ(document.title, result.Document().Blocks()[0].Text());
	const auto& fields = result.Document().Blocks()[1].TableRows();
	ASSERT_EQ(3u, fields.size()); EXPECT_TRUE(fields[0].Header());
	EXPECT_EQ(metadata.fields[0].name, fields[1].Cells()[0].Text());
	EXPECT_EQ(metadata.fields[0].value, fields[1].Cells()[1].Text());
	EXPECT_TRUE(fields[1].Cells()[1].InlineSpans().empty());
	EXPECT_EQ(table.rows[0].cells[1], result.Document().Blocks().back().TableRows()[1].Cells()[1].Text());
	EXPECT_TRUE(result.Document().Blocks().back().TableRows()[1].Cells()[1].InlineSpans().empty());
}

TEST_F(SenpReadonlyDocument, ScriptUnsafeCommandsAndAllImageResourcesAreInert)
{
	auto document = Document();
	document.sections = { senp::effect::MarkdownSection{
		L"<script>secret_script_body</script>\n\n<style>secret_style_body</style>\n\n"
		L"[execute](command:danger) [script](javascript:bad) [relative](./private.txt) [anchor](#section)\n\n"
		L"![local](C:/private/image.png)\n\n![network](https://example.com/tracker.png)\n\n"
		L"<img src=\"file:///C:/private/image.png\" onerror=\"bad()\">\n\n"
		L"| Link |\n| --- |\n| [secret](file:///C:/private.txt) |" } };
	const auto result = PrepareSenpReadonlyDocument(document);
	ASSERT_EQ(SenpDocumentResult::Accepted, result.result);
	std::size_t references = 0;
	const auto denied = [&](const markdown::ResourceReference& resource) {
		++references; EXPECT_EQ(markdown::ResourceDisposition::ExternalBlocked, resource.Disposition());
		EXPECT_TRUE(resource.AllowedRoot().empty()); EXPECT_TRUE(resource.ResolvedPath().empty());
	};
	for (const auto& block : result.Document().Blocks()) {
		EXPECT_EQ(std::wstring::npos, block.Text().find(L"secret_script_body"));
		EXPECT_EQ(std::wstring::npos, block.Text().find(L"secret_style_body"));
		for (const auto& span : block.InlineSpans()) if (span.Resource()) denied(*span.Resource());
		for (const auto& image : block.Images()) denied(image.Source());
		for (const auto& row : block.TableRows()) for (const auto& cell : row.Cells())
			for (const auto& span : cell.InlineSpans()) if (span.Resource()) denied(*span.Resource());
	}
	EXPECT_GE(references, 6u);
	EXPECT_EQ(markdown::CapabilityStatus::Unsupported, result.Document().Capabilities().localImageProjection);
	EXPECT_EQ(markdown::CapabilityStatus::Unsupported, result.Document().Capabilities().secureRemoteImageProjection);
	EXPECT_EQ(markdown::CapabilityStatus::Unsupported, result.Document().Capabilities().rawHtmlExecution);
}

TEST_F(SenpReadonlyDocument, MalformedUtf16ShapeAndAggregateLimitsPublishNothing)
{
	auto invalid = Document(); invalid.title = std::wstring(1, L'\xd800');
	EXPECT_EQ(SenpDocumentResult::Invalid, PrepareSenpReadonlyDocument(invalid).result);
	invalid = Document(); std::get<senp::effect::TableSection>(invalid.sections[2]).rows[0].cells.pop_back();
	EXPECT_EQ(SenpDocumentResult::Invalid, PrepareSenpReadonlyDocument(invalid).result);
	invalid = Document(); invalid.sections = { senp::effect::MarkdownSection{ std::wstring(262145, L'a') } };
	EXPECT_EQ(SenpDocumentResult::Invalid, PrepareSenpReadonlyDocument(invalid).result);
	invalid.sections.assign(5, senp::effect::MarkdownSection{ std::wstring(240000, L'a') });
	EXPECT_FALSE(senp::effect::ValidateDocument(invalid));
	EXPECT_EQ(SenpDocumentResult::Invalid, PrepareSenpReadonlyDocument(invalid).result);
	invalid = Document(); invalid.sections.assign(33, senp::effect::MarkdownSection{ L"a" });
	EXPECT_EQ(SenpDocumentResult::Invalid, PrepareSenpReadonlyDocument(invalid).result);
}

TEST_F(SenpReadonlyDocument, EmptyContentIsValidAndControlUnitsRemainVisible)
{
	auto document = Document(); document.sections.clear();
	auto result = PrepareSenpReadonlyDocument(document);
	ASSERT_EQ(SenpDocumentResult::Accepted, result.result); ASSERT_EQ(1u, result.Document().Blocks().size());
	document.sections = { senp::effect::MetadataSection{ { { L"control", std::wstring(L"a\0b", 3) } } } };
	const auto withTable = PrepareSenpReadonlyDocument(document); ASSERT_EQ(SenpDocumentResult::Accepted, withTable.result);
	EXPECT_EQ(L"a\xfffd" L"b", withTable.Document().Blocks()[1].TableRows()[1].Cells()[1].Text());
	document.title = L"bad\ntitle"; EXPECT_EQ(SenpDocumentResult::Invalid, PrepareSenpReadonlyDocument(document).result);
}

TEST_F(SenpReadonlyDocument, GenericModelRetainsTextReferencesWhileStructuredRendererRejectsThem)
{
	auto document = Document(); document.sections.push_back(senp::effect::TextResourceSection{ L"log-1", 10, senp::effect::TextStatus::Complete });
	EXPECT_EQ(SenpDocumentResult::Unsupported, PrepareSenpReadonlyDocument(document).result);
	ASSERT_EQ(SenpDocumentResult::Accepted, model->Begin(Request()).result);
	auto result = model->Apply(Request(), document);
	EXPECT_EQ(SenpDocumentResult::Accepted, result.result); EXPECT_TRUE(result.Retired());
	EXPECT_EQ(SenpDocumentState::Ready, model->State());
	ASSERT_TRUE(model->Content());
	EXPECT_EQ(document, *model->Content());
	const auto details = PrepareSenpReadonlyDocument(document, SenpStructuredSectionRange{ 0, 3 });
	EXPECT_EQ(SenpDocumentResult::Accepted, details.result);
	EXPECT_EQ(SenpDocumentResult::Unsupported,
		PrepareSenpReadonlyDocument(document, SenpStructuredSectionRange{ 3, 1 }).result);
	EXPECT_EQ(SenpDocumentResult::Invalid,
		PrepareSenpReadonlyDocument(document, SenpStructuredSectionRange{ 4, 1 }).result);
}

TEST_F(SenpReadonlyDocument, ReplacingARequestReturnsItsCancellationOwnerAndRejectsLateResults)
{
	ASSERT_EQ(SenpDocumentResult::Accepted, model->Begin(Request()).result);
	const auto replaced = model->Begin(Request(2));
	ASSERT_TRUE(replaced.Retired()); EXPECT_EQ(Request(), *replaced.Retired());
	EXPECT_EQ(SenpDocumentResult::Stale, model->Apply(Request(), Document()).result);
	auto derived = Request(2); derived.operationId = L"tool-completed-2";
	EXPECT_EQ(SenpDocumentResult::Accepted, model->Apply(derived, Document()).result);
	EXPECT_EQ(SenpDocumentState::Ready, model->State()); ASSERT_TRUE(model->Content());
	EXPECT_EQ(Document(), *model->Content());
	EXPECT_EQ(SenpDocumentResult::Stale, model->Apply(derived, Document(2)).result);
}

TEST_F(SenpReadonlyDocument, AllScopeDimensionsFencePublicationAndAdmission)
{
	ASSERT_EQ(SenpDocumentResult::Accepted, model->Begin(Request()).result);
	for (int dimension = 0; dimension < 4; ++dimension) {
		auto foreign = Request();
		if (dimension == 0) ++foreign.ownerGeneration;
		if (dimension == 1) ++foreign.workspaceRevision;
		if (dimension == 2) ++foreign.accountGeneration;
		if (dimension == 3) ++foreign.requestGeneration;
		EXPECT_EQ(SenpDocumentResult::Stale, model->Apply(foreign, Document()).result);
		EXPECT_EQ(SenpDocumentState::Loading, model->State());
		if (dimension != 3) EXPECT_EQ(SenpDocumentResult::Stale, model->Begin(foreign).result);
	}
	EXPECT_EQ(SenpDocumentResult::Stale, model->Begin(Request()).result);
	auto invalid = Request(2); invalid.operationId = L"bad id";
	EXPECT_EQ(SenpDocumentResult::Invalid, model->Begin(invalid).result);
	EXPECT_EQ(SenpDocumentResult::Accepted, model->Apply(Request(), Document()).result);
}

TEST_F(SenpReadonlyDocument, SameRevisionRefreshMustBeIdenticalAndNewRevisionsKeepInputIdentity)
{
	Publish(); const auto input = model->Input().inputId;
	ASSERT_EQ(SenpDocumentResult::Accepted, model->Begin(Request(2)).result);
	EXPECT_EQ(SenpDocumentResult::Accepted, model->Apply(Request(2), Document()).result);
	ASSERT_EQ(SenpDocumentResult::Accepted, model->Begin(Request(3)).result);
	auto changed = Document(); changed.title = L"Forged same revision";
	EXPECT_EQ(SenpDocumentResult::Invalid, model->Apply(Request(3), changed).result);
	EXPECT_EQ(SenpDocumentState::Failed, model->State());
	ASSERT_EQ(SenpDocumentResult::Accepted, model->Begin(Request(4)).result);
	changed.revision = INT64_MAX;
	EXPECT_EQ(SenpDocumentResult::Accepted, model->Apply(Request(4), changed).result);
	EXPECT_EQ(input, model->Input().inputId);
	ASSERT_TRUE(model->Content());
	EXPECT_EQ(changed.title, model->Content()->title);
	ASSERT_EQ(SenpDocumentResult::Accepted, model->Begin(Request(5)).result);
	EXPECT_EQ(SenpDocumentResult::Stale, model->Apply(Request(5), Document(2)).result);
}

TEST_F(SenpReadonlyDocument, FailureExpiryAndCloseEachRetireExactlyOnePendingRequest)
{
	ASSERT_EQ(SenpDocumentResult::Accepted, model->Begin(Request()).result);
	EXPECT_TRUE(model->Fail(Request()).Retired()); EXPECT_FALSE(model->Fail(Request()).Retired());
	EXPECT_EQ(SenpDocumentState::Failed, model->State());
	Publish(Document(2), Request(2));
	ASSERT_EQ(SenpDocumentResult::Accepted, model->Begin(Request(3)).result);
	EXPECT_TRUE(model->Expire().Retired()); EXPECT_FALSE(model->Content());
	EXPECT_FALSE(model->Expire().Retired()); EXPECT_EQ(SenpDocumentState::Expired, model->State());
	EXPECT_EQ(SenpDocumentResult::Closed, model->Begin(Request(4)).result);
	EXPECT_EQ(SenpDocumentResult::Stale, model->Apply(Request(3), Document(3)).result);
	EXPECT_EQ(SenpDocumentResult::Accepted, model->Close().result);
	EXPECT_EQ(SenpDocumentState::Closed, model->State()); EXPECT_EQ(SenpDocumentResult::Closed, model->Close().result);
	Model other(Input()); ASSERT_EQ(SenpDocumentResult::Accepted, other.Begin(Request()).result);
	EXPECT_TRUE(other.Close().Retired()); EXPECT_FALSE(other.Close().Retired());
}

TEST_F(SenpReadonlyDocument, NativeMixedContentUsesTheExistingPreviewAndRetainsItsWindow)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_TRUE(view);
	const auto root = view->Window(), preview = view->FocusWindow();
	ASSERT_NO_FATAL_FAILURE(Publish()); EXPECT_EQ(SenpDocumentViewState::Prepared, view->State());
	EXPECT_EQ(model->Generation(), view->PreparedGeneration()); EXPECT_EQ(Document().title, WindowText(preview));
	EXPECT_EQ(root, ::GetParent(preview));
	for (int i = 0; i < 10; ++i) EXPECT_TRUE(view->Sync());
	EXPECT_EQ(root, view->Window()); EXPECT_EQ(preview, view->FocusWindow());
	auto changed = Document(INT64_MAX); changed.title = L"Updated title";
	Publish(std::move(changed), Request(2)); EXPECT_EQ(L"Updated title", WindowText(preview));
	view->Show(false); EXPECT_FALSE(::IsWindowVisible(preview));
	view->Show(true); EXPECT_TRUE(::IsWindowVisible(preview));
	EXPECT_EQ(root, view->Window()); EXPECT_EQ(preview, view->FocusWindow());
	::SetFocus(root); EXPECT_EQ(preview, ::GetFocus());
}

TEST_F(SenpReadonlyDocument, NativeFailureAndExpiryReplacePreviousBodyWithExplicitStates)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_TRUE(view);
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_EQ(SenpDocumentResult::Accepted, model->Begin(Request(2)).result);
	EXPECT_TRUE(view->Sync());
	ASSERT_TRUE(PumpUntil([&] { return view->State() == SenpDocumentViewState::Prepared; }));
	EXPECT_EQ(ResourceText(STR_WORKBENCH_DOCUMENT_LOADING), WindowText(view->FocusWindow()));
	(void)model->Fail(Request(2)); EXPECT_TRUE(view->Sync());
	ASSERT_TRUE(PumpUntil([&] { return view->State() == SenpDocumentViewState::Prepared; }));
	EXPECT_EQ(ResourceText(STR_WORKBENCH_DOCUMENT_LOAD_FAILED), WindowText(view->FocusWindow()));
	(void)model->Expire(); EXPECT_TRUE(view->Sync());
	ASSERT_TRUE(PumpUntil([&] { return view->State() == SenpDocumentViewState::Prepared; }));
	EXPECT_EQ(ResourceText(STR_WORKBENCH_DOCUMENT_EXPIRED), WindowText(view->FocusWindow()));
	const auto preview = view->FocusWindow(); view->Close(); view->Close();
	EXPECT_FALSE(::IsWindow(preview)); EXPECT_EQ(SenpDocumentViewState::Closed, view->State()); EXPECT_FALSE(view->Sync());
}

TEST_F(SenpReadonlyDocument, NativePreparationLimitIsTerminalAndCanBeExplicitlyRefreshed)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_TRUE(view);
	auto large = Document(); std::wstring text;
	for (int i = 0; i < 5000; ++i) text += L"# heading\n\n";
	large.sections = { senp::effect::MarkdownSection{ text } };
	Publish(std::move(large));
	EXPECT_EQ(SenpDocumentViewState::Failed, view->State());
	EXPECT_EQ(ResourceText(STR_WORKBENCH_DOCUMENT_RENDER_FAILED), WindowText(view->FocusWindow()));
	const auto failedGeneration = view->PreparedGeneration();
	view->RefreshStrings();
	EXPECT_EQ(failedGeneration, view->PreparedGeneration());
	EXPECT_EQ(SenpDocumentViewState::Failed, view->State());
	EXPECT_EQ(ResourceText(STR_WORKBENCH_DOCUMENT_RENDER_FAILED), WindowText(view->FocusWindow()));
	EXPECT_FALSE(view->Sync());
	Publish(Document(2), Request(2)); EXPECT_EQ(SenpDocumentViewState::Prepared, view->State());
}

TEST_F(SenpReadonlyDocument, NativeParentDestructionClosesTheWorkerAndProjection)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_TRUE(view);
	ASSERT_NO_FATAL_FAILURE(Publish());
	const auto preview = view->FocusWindow(); ASSERT_TRUE(::DestroyWindow(parent.get())); (void)parent.release();
	EXPECT_FALSE(::IsWindow(preview)); EXPECT_EQ(SenpDocumentViewState::Closed, view->State());
	EXPECT_FALSE(view->Sync()); view->Close();
}

TEST_F(SenpReadonlyDocument, NativeStatusRefreshRetiresPendingPreparationOnClose)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_EQ(SenpDocumentState::Dormant, model->State());
	const auto generation = model->Generation();
	const auto preview = view->FocusWindow();
	view->RefreshStrings();
	ASSERT_EQ(SenpDocumentViewState::Preparing, view->State());
	ASSERT_TRUE(view->Sync());
	ASSERT_TRUE(PumpUntil([&] { return view->State() == SenpDocumentViewState::Prepared; }));
	EXPECT_EQ(generation, view->PreparedGeneration());
	EXPECT_EQ(ResourceText(STR_WORKBENCH_DOCUMENT_NO_CONTENT), WindowText(preview));
	view->RefreshStrings();
	ASSERT_EQ(SenpDocumentViewState::Preparing, view->State());
	view->Close();
	EXPECT_FALSE(::IsWindow(preview));
	ASSERT_TRUE(PumpUntil([] { return markdown::MarkdownPreviewWorkerRetirement::ReservedOrPendingCount() == 0; }));
	EXPECT_EQ(SenpDocumentViewState::Closed, view->State());
	EXPECT_EQ(generation, model->Generation());
	EXPECT_FALSE(view->Sync());
}

TEST_F(SenpReadonlyDocument, DISABLED_VisualCaptureProbe)
{
	wchar_t enabled[2]{};
	if (::GetEnvironmentVariableW(L"SAKURA_SENP_VIEW_PROBE", enabled, 2) != 1 || enabled[0] != L'1')
		GTEST_SKIP() << "Use tools/verify-senp-view-rendering.ps1 -ProbeSet ReadonlyDocuments";
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_TRUE(view);
	ASSERT_NO_FATAL_FAILURE(Publish());
	::tests1::MessageDeadline deadline(300000);
	ASSERT_TRUE(deadline.Valid());
	ASSERT_TRUE(::SetWindowSubclass(parent, ProbeProcedure, 296, reinterpret_cast<DWORD_PTR>(this)));
	ASSERT_TRUE(::SendMessageW(parent, WM_APP + 0x296, 8, 0));
	while (!probeDone && !probeFailed && deadline.Wait(50)) {
		MSG message{};
		for (int i = 0; i < 1000 && ::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
			::TranslateMessage(&message); ::DispatchMessageW(&message);
		}
	}
	EXPECT_TRUE(::RemoveWindowSubclass(parent, ProbeProcedure, 296));
	EXPECT_FALSE(probeFailed);
	EXPECT_TRUE(probeDone);
}

TEST_F(SenpReadonlyDocument, NativePreparedWorkerCoalescesPendingValuesAndFencesStaleCallbacks)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_TRUE(view);
	markdown::CMarkdownPreviewWnd preview({}, 700297); ASSERT_TRUE(preview.Create(parent));
	std::mutex mutex; std::condition_variable condition; bool release = false;
	std::atomic_bool entered{ false }; std::atomic_int skipped{ 0 };
	std::vector<markdown::PreviewRenderKey> delivered;
	preview.SetPreparationCallback([&](auto key, bool success) { EXPECT_TRUE(success); delivered.push_back(key); });
	ASSERT_TRUE(preview.QueuePreparedDocument([&] {
		entered = true; std::unique_lock lock(mutex);
		condition.wait_for(lock, std::chrono::seconds(3), [&] { return release; });
		return markdown::Document{};
	}, { 1, 0 }));
	const bool started = PumpUntil([&] { return entered.load(); });
	EXPECT_TRUE(started);
	EXPECT_TRUE(preview.QueuePreparedDocument([&] { ++skipped; return markdown::Document{}; }, { 2, 0 }));
	EXPECT_TRUE(preview.QueuePreparedDocument([] { return markdown::Document{}; }, { 3, 0 }));
	{ std::lock_guard lock(mutex); release = true; } condition.notify_all();
	EXPECT_TRUE(PumpUntil([&] { return !delivered.empty(); }));
	ASSERT_EQ(1u, delivered.size()); EXPECT_EQ(3u, delivered[0].Generation()); EXPECT_EQ(0, skipped.load());
	preview.Close(); EXPECT_FALSE(preview.QueuePreparedDocument([] { return markdown::Document{}; }, { 4, 0 }));
}

TEST_F(SenpReadonlyDocument, NativePreparedWorkerReportsFailuresAndDeferredCommitExactlyOnce)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_TRUE(view);
	markdown::CMarkdownPreviewWnd preview({}, 700298); ASSERT_TRUE(preview.Create(parent));
	std::vector<std::pair<std::uint64_t, bool>> delivered;
	preview.SetPreparationCallback([&](auto key, bool success) { delivered.emplace_back(key.Generation(), success); });
	ASSERT_TRUE(preview.QueuePreparedDocument([]() -> markdown::Document { throw std::runtime_error("failure"); }, { 1, 0 }));
	ASSERT_TRUE(PumpUntil([&] { return delivered.size() == 1; })); EXPECT_FALSE(delivered[0].second);
	preview.Layout({ 0, 0, 400, 200 }, 96, true);
	std::atomic_bool prepared{ false };
	ASSERT_TRUE(preview.QueuePreparedDocument([&] { prepared = true; return markdown::Document{}; }, { 2, 0 }));
	ASSERT_TRUE(PumpUntil([&] { return prepared.load(); }));
	// A following message-queue barrier lets the already prepared completion defer.
	(void)PumpUntil([&] { return delivered.size() > 1; }, 50);
	EXPECT_EQ(1u, delivered.size()); preview.Layout({ 0, 0, 400, 200 }, 96);
	ASSERT_TRUE(PumpUntil([&] { return delivered.size() == 2; })); EXPECT_TRUE(delivered[1].second);
	preview.Layout({ 0, 0, 450, 200 }, 96); EXPECT_EQ(2u, delivered.size()); preview.Close();
}
TEST_F(SenpReadonlyDocument, LocaleRefreshReprojectsMetadataWithoutReloadingInput)
{
	ScopedLanguageSelection restoreLanguage;
	CSelectLang::InitializeLanguageEnvironment();
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_TRUE(PumpUntil([&] { return !view->ViewportSnapshot().layoutPending; }));
	ASSERT_EQ(SenpDocumentViewState::Prepared, view->State());
	ASSERT_EQ(markdown::PreviewFindResult::Found, view->Find(L"unsaved"));
	ASSERT_EQ(L"unsaved", view->SelectedText());
	const auto generation = model->Generation();
	const auto* const input = inputs.Find(opened.InputId());
	ASSERT_NE(nullptr, input);

	const auto expectHeader = [&](std::wstring_view field, std::wstring_view value) {
		view->SelectAll();
		const auto rendered = view->SelectedText();
		EXPECT_NE(std::wstring::npos, rendered.find(field));
		EXPECT_NE(std::wstring::npos, rendered.find(value));
	};
	CSelectLang::ChangeLang(L"sakura_lang_en_US.dll");
	view->RefreshStrings();
	ASSERT_EQ(SenpDocumentViewState::Preparing, view->State());
	ASSERT_TRUE(PumpUntil([&] { return view->State() != SenpDocumentViewState::Preparing; }));
	ASSERT_EQ(SenpDocumentViewState::Prepared, view->State());
	ASSERT_TRUE(PumpUntil([&] { return !view->ViewportSnapshot().layoutPending; }));
	EXPECT_TRUE(view->SelectedText().empty());
	expectHeader(L"Field", L"Value");

	CSelectLang::ChangeLang(L"");
	view->RefreshStrings();
	// The Chinese locale queue supersedes Japanese before its completion message
	// can be dispatched; the committed headings must use the latest resource.
	CSelectLang::ChangeLang(L"sakura_lang_zh_CN.dll");
	view->RefreshStrings();
	ASSERT_TRUE(PumpUntil([&] { return view->State() != SenpDocumentViewState::Preparing; }));
	EXPECT_EQ(SenpDocumentViewState::Prepared, view->State());
	ASSERT_TRUE(PumpUntil([&] { return !view->ViewportSnapshot().layoutPending; }));
	EXPECT_EQ(generation, model->Generation());
	EXPECT_EQ(input, inputs.Find(opened.InputId()));
	EXPECT_TRUE(view->SelectedText().empty());
	expectHeader(L"字段", L"值");
	const auto content = model->Content();
	ASSERT_TRUE(content);
	EXPECT_EQ(L"Issue 7: preserve unsaved work", content->title);
	const auto* metadata = std::get_if<senp::effect::MetadataSection>(&content->sections.front());
	ASSERT_NE(nullptr, metadata);
	ASSERT_EQ(2u, metadata->fields.size());
	EXPECT_EQ(L"Status", metadata->fields.front().name);
	EXPECT_EQ(L"Open", metadata->fields.front().value);
}
TEST_F(SenpReadonlyDocument, NativeRenderedSelectionFindAndCopyPreserveTextAcrossReflow)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	const std::wstring paragraph = L"one two three four five six seven eight nine ten \u65e5\u672c\u8a9e \u03a9mega one two";
	Published document{ L"issue/7", L"Selection", 1, {
		senp::effect::MarkdownSection{ paragraph },
		senp::effect::TableSection{ { L"Column A", L"Column B" }, { { { L"literal **value**", L"second cell" } } } }
	} };
	ASSERT_NO_FATAL_FAILURE(Publish(document));
	ASSERT_TRUE(PumpUntil([&] { return !view->ViewportSnapshot().layoutPending; }));
	view->SelectAll();
	const auto complete = view->SelectedText();
	EXPECT_EQ(complete, L"Selection\n" + paragraph + L"\nColumn A\tColumn B\nliteral **value**\tsecond cell\n\n");
	std::wstring copied; int copies{};
	view->SetCopySink([&](std::wstring_view text) { copied = text; ++copies; return true; });
	ASSERT_TRUE(view->Copy()); EXPECT_EQ(copied, complete);
	ASSERT_EQ(markdown::PreviewFindResult::Wrapped, view->Find(L"one two"));
	EXPECT_EQ(view->SelectedText(), L"one two");
	EXPECT_EQ(markdown::PreviewFindResult::Invalid, view->Find(std::wstring(1, L'\xd800')));
	EXPECT_EQ(view->SelectedText(), L"one two");
	ASSERT_EQ(SenpSurfaceProjection::Applied, switcher->Layout({ 0, 0, 180, 440 }));
	ASSERT_TRUE(PumpUntil([&] { return !view->ViewportSnapshot().layoutPending; }));
	EXPECT_EQ(view->SelectedText(), L"one two");
	view->SelectAll(); EXPECT_EQ(view->SelectedText(), complete);
	ASSERT_EQ(markdown::PreviewFindResult::Wrapped, view->Find(L"\u03c9MEGA", false, false));
	EXPECT_EQ(view->SelectedText(), L"\u03a9mega");
	EXPECT_EQ(markdown::PreviewFindResult::NotFound, view->Find(L"\u03c9MEGA", false, true));
	ASSERT_EQ(markdown::PreviewFindResult::Found, view->Find(L"one two"));
	ASSERT_EQ(markdown::PreviewFindResult::Found, view->Find(L"one two", true));
	::SendMessageW(view->FocusWindow(), WM_COPY, 0, 0);
	EXPECT_EQ(copies, 2); EXPECT_EQ(copied, L"one two");
	view->SetCopySink([](std::wstring_view) { return false; }); EXPECT_FALSE(view->Copy());
	::SendMessageW(view->FocusWindow(), WM_COPY, 0, 0);
	bool failureShown{};
	for (auto child = ::GetWindow(view->Window(), GW_CHILD); child; child = ::GetWindow(child, GW_HWNDNEXT)) {
		wchar_t text[128]{}; ::GetWindowTextW(child, text, 128);
		if (::IsWindowVisible(child) && std::wstring_view(text) == ResourceText(STR_WORKBENCH_DOCUMENT_SELECTION_COPY_FAILED)) failureShown = true;
	}
	EXPECT_TRUE(failureShown);
	view->ShowFind(true);
	ASSERT_EQ(SenpDocumentResult::Accepted, model->Expire().result); ASSERT_TRUE(view->Sync());
	EXPECT_TRUE(view->SelectedText().empty()); EXPECT_FALSE(view->Copy());
	EXPECT_EQ(markdown::PreviewFindResult::Unavailable, view->Find(L"one two"));
	ASSERT_TRUE(PumpUntil([&] { return !view->ViewportSnapshot().layoutPending && view->State() == SenpDocumentViewState::Prepared; }));
	EXPECT_TRUE(view->SelectedText().empty());
}
TEST_F(SenpReadonlyDocument, NativeCopyFailureClosesOnceAndRevokesSink)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_TRUE(PumpUntil([&] { return !view->ViewportSnapshot().layoutPending; }));
	view->SelectAll();
	ASSERT_FALSE(view->SelectedText().empty());
	const auto root = view->Window(), preview = view->FocusWindow();
	int calls{};
	auto lease = std::make_shared<int>(0);
	const std::weak_ptr<int> retained = lease;
	view->SetCopySink([lease, &calls](std::wstring_view) -> bool {
		++calls;
		throw std::runtime_error("test copy sink failure");
	});
	lease.reset();
	ASSERT_FALSE(retained.expired());
	EXPECT_FALSE(view->Copy());
	EXPECT_EQ(SenpDocumentViewState::Closed, view->State());
	EXPECT_TRUE(retained.expired());
	EXPECT_FALSE(::IsWindow(root));
	EXPECT_FALSE(::IsWindow(preview));
	EXPECT_EQ(SenpDocumentState::Ready, model->State());
	view->Close();
	EXPECT_FALSE(view->Copy());
	EXPECT_EQ(1, calls);
	EXPECT_EQ(markdown::PreviewFindResult::Unavailable, view->Find(L"unsaved"));
}

TEST_F(SenpReadonlyDocument, NativeCopyCannotPublishFeedbackIntoAReplacement)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_TRUE(PumpUntil([&] { return !view->ViewportSnapshot().layoutPending; }));
	view->SelectAll();
	ASSERT_FALSE(view->SelectedText().empty());
	const auto status = ::FindWindowExW(view->Window(), nullptr, L"STATIC", nullptr);
	ASSERT_NE(nullptr, status);
	view->SetCopySink([&](std::wstring_view) {
		EXPECT_EQ(SenpDocumentResult::Accepted, model->Begin(Request(2)).result);
		EXPECT_EQ(SenpDocumentResult::Accepted, model->Apply(Request(2), Document(2)).result);
		EXPECT_TRUE(view->SelectedText().empty());
		return view->Sync();
	});
	ASSERT_TRUE(view->Copy());
	ASSERT_TRUE(PumpUntil([&] { return view->State() == SenpDocumentViewState::Prepared; }));
	EXPECT_EQ(model->Generation(), view->PreparedGeneration());
	EXPECT_TRUE(::IsWindow(status));
	EXPECT_FALSE(::IsWindowVisible(status));
	EXPECT_TRUE(WindowText(status).empty());
}

TEST_F(SenpReadonlyDocument, NativePreviewMouseSelectionAndCancellationOwnCapture)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	markdown::CMarkdownPreviewWnd preview({}, 700297);
	ASSERT_TRUE(preview.Create(parent)); preview.Layout({ 0, 0, 600, 300 }, 96); preview.Show(true);
	preview.SetDocument(markdown::ParseMarkdown(L"alpha beta gamma"));
	ASSERT_TRUE(PumpUntil([&] { return !preview.ViewportSnapshot().layoutPending; }));
	const auto window = preview.GetHwnd();
	::SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(26, 20));
	EXPECT_EQ(::GetCapture(), window);
	::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(400, 20));
	::SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(400, 20));
	EXPECT_NE(::GetCapture(), window); EXPECT_EQ(preview.SelectedText(), L"alpha beta gamma");
	::SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(26, 20));
	::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(400, 20));
	::SendMessageW(window, WM_CANCELMODE, 0, 0);
	EXPECT_NE(::GetCapture(), window);
	const auto retained = preview.SelectedText();
	::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(26, 20));
	EXPECT_EQ(preview.SelectedText(), retained);
	preview.Layout({ 0, 0, 140, 300 }, 96);
	ASSERT_TRUE(PumpUntil([&] { return !preview.ViewportSnapshot().layoutPending; }));
	EXPECT_EQ(preview.SelectedText(), retained);
	ASSERT_TRUE(preview.QueuePreparedDocument([] { return markdown::ParseMarkdown(L"new body"); }, { 1, 0 }));
	EXPECT_TRUE(preview.SelectedText().empty());
	EXPECT_EQ(preview.FindText(L"alpha"), markdown::PreviewFindResult::Unavailable);
	preview.Close(); EXPECT_NE(::GetCapture(), window); EXPECT_TRUE(preview.SelectedText().empty());
}
TEST_F(SenpReadonlyDocument, NativeFindKeyboardAndHiddenRefreshKeepFocusOwnership)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	ASSERT_NO_FATAL_FAILURE(Publish());
	ASSERT_TRUE(PumpUntil([&] { return !view->ViewportSnapshot().layoutPending; }));
	cxx::WindowMessage::Handle query{};
	for (auto child = ::GetWindow(view->Window(), GW_CHILD); child; child = ::GetWindow(child, GW_HWNDNEXT)) {
		wchar_t name[64]{}; ::GetClassNameW(child, name, 64);
		if (::lstrcmpiW(name, L"Edit") == 0) query = child;
	}
	ASSERT_NE(query, nullptr); EXPECT_FALSE(::IsWindowVisible(query));
	struct KeyboardState final {
		BYTE original[256]{};
		KeyboardState() { ::GetKeyboardState(original); }
		~KeyboardState() { ::SetKeyboardState(original); }
	} keyboard;
	BYTE control[256]{}; control[VK_CONTROL] = 0x80;
	ASSERT_TRUE(::SetKeyboardState(control));
	::SendMessageW(view->FocusWindow(), WM_KEYDOWN, 'F', 0);
	ASSERT_TRUE(::SetKeyboardState(keyboard.original));
	EXPECT_TRUE(::IsWindowVisible(query)); EXPECT_EQ(::GetFocus(), query);
	::SetWindowTextW(query, L"unsaved text");
	::SendMessageW(query, WM_KEYDOWN, VK_RETURN, 0);
	EXPECT_EQ(view->SelectedText(), L"unsaved text");
	::SendMessageW(query, WM_KEYDOWN, VK_ESCAPE, 0);
	EXPECT_FALSE(::IsWindowVisible(query)); EXPECT_EQ(::GetFocus(), view->FocusWindow());
	const auto other = ::CreateWindowExW(0, L"EDIT", L"Retained other input", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
		0, 0, 10, 10, parent, nullptr, nullptr, nullptr);
	ASSERT_NE(other, nullptr); ::SetFocus(other);
	switcher->SetVisible(false);
	ASSERT_EQ(SenpDocumentResult::Accepted, model->Begin(Request(2)).result);
	ASSERT_TRUE(view->Sync()); EXPECT_EQ(::GetFocus(), other);
	EXPECT_TRUE(view->SelectedText().empty());
	::DestroyWindow(other);
	ASSERT_NO_FATAL_FAILURE(Publish(Document(3), Request(3)));
	ASSERT_TRUE(PumpUntil([&] { return !view->ViewportSnapshot().layoutPending; }));
	view->SelectAll();
	view->SetCopySink([](std::wstring_view) -> bool { throw std::runtime_error("clipboard failure"); });
	::SendMessageW(view->FocusWindow(), WM_COPY, 0, 0);
	EXPECT_EQ(SenpDocumentViewState::Closed, view->State());
	EXPECT_EQ(nullptr, view->Window()); EXPECT_EQ(nullptr, view->FocusWindow());
}

TEST_F(SenpReadonlyDocument, NativePreparedContentPerformsZeroRemoteImageFetches)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	class Fetcher final : public markdown::IMarkdownRemoteImageFetcher {
	public:
		std::atomic_int requests{ 0 };
		markdown::RemoteImageFetchResult Fetch(std::wstring_view, const platform::request::IRequestCancellation*) override {
			++requests; return {};
		}
	};
	const auto fetcher = std::make_shared<Fetcher>();
	markdown::CMarkdownPreviewWnd preview(fetcher, 700299); ASSERT_TRUE(preview.Create(parent));
	bool delivered = false;
	preview.SetPreparationCallback([&](auto, bool success) { EXPECT_TRUE(success); delivered = true; });
	auto document = Document();
	document.sections = { senp::effect::MarkdownSection{ L"![tracking](https://example.com/one.png)\n\n![local](C:/private/two.png)" } };
	ASSERT_TRUE(preview.QueuePreparedDocument([document] { return PrepareSenpReadonlyDocument(document).TakeDocument(); }, { 1, 0 }));
	EXPECT_TRUE(PumpUntil([&] { return delivered; })); EXPECT_EQ(0, fetcher->requests.load());
	preview.Close();
}

TEST_F(SenpReadonlyDocument, NativeDeferredResultCannotPublishAfterAReplacementWasQueued)
{
	ASSERT_NO_FATAL_FAILURE(CreateNative());
	markdown::CMarkdownPreviewWnd preview({}, 700300); ASSERT_TRUE(preview.Create(parent));
	std::vector<std::uint64_t> delivered;
	preview.SetPreparationCallback([&](auto key, bool success) { EXPECT_TRUE(success); delivered.push_back(key.Generation()); });
	preview.Layout({ 0, 0, 400, 200 }, 96, true);
	ASSERT_TRUE(preview.QueuePreparedDocument([] { return markdown::Document{}; }, { 1, 0 }));
	EXPECT_TRUE(PumpUntil([&] { return preview.ViewportSnapshot().layoutPending; }));
	(void)PumpUntil([&] { return !delivered.empty(); }, 50);
	EXPECT_TRUE(delivered.empty());
	ASSERT_TRUE(preview.QueuePreparedDocument([] { return markdown::Document{}; }, { 2, 0 }));
	preview.Layout({ 0, 0, 400, 200 }, 96);
	EXPECT_TRUE(PumpUntil([&] { return !delivered.empty(); }));
	preview.Close(); ASSERT_EQ(1u, delivered.size()); EXPECT_EQ(2u, delivered[0]);
}

} // namespace
} // namespace workbench::editor::tests
