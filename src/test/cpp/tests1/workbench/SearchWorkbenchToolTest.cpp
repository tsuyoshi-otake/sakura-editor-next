/*! @file */
/*
Copyright (C) 2026, Sakura Editor Organization

SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include <windowsx.h>

#include <gtest/gtest.h>

#include <cstdlib>
#include <utility>

#include "workbench/search/CSearchWorkbenchTool.h"
#include "workbench/rendering/CGdiBackBuffer.h"
#include "theme/CThemeService.h"
#include "remote/development/RemoteDevelopment.h"
#include "remote/development/RemoteReplace.h"

namespace {

//! The geometry's "the font has not been measured yet" input, which selects the
//! CSS vertical padding as the fallback line height.
constexpr int kUnmeasuredLineHeight = 0;

int ScaleDip(int dip, unsigned int dpi)
{
	return ::MulDiv(dip, static_cast<int>(dpi == 0 ? 96u : dpi), 96);
}

void ExpectRect(const RECT& expected, const RECT& actual)
{
	EXPECT_EQ(expected.left, actual.left);
	EXPECT_EQ(expected.top, actual.top);
	EXPECT_EQ(expected.right, actual.right);
	EXPECT_EQ(expected.bottom, actual.bottom);
}

TEST(SearchWorkbenchToolGeometry, MatchesVsCodeSearchWidgetAtDefaultDpi)
{
	const auto geometry = workbench::search::CalculateSearchWidgetGeometry(
		RECT{ 0, 0, 480, 320 }, 96, false, kUnmeasuredLineHeight);

	ExpectRect(RECT{ 2, 0, 468, 38 }, geometry.container);
	ExpectRect(RECT{ 20, 6, 468, 32 }, geometry.queryBox);
	ExpectRect(RECT{ 2, 6, 18, 32 }, geometry.toggleReplace);
	ExpectRect(RECT{ 21, 9, 384, 29 }, geometry.queryEdit);
	EXPECT_EQ(26, geometry.queryBox.bottom - geometry.queryBox.top);
	EXPECT_EQ(18, geometry.queryBox.left - geometry.container.left);
	EXPECT_EQ(16, geometry.toggleReplace.right - geometry.toggleReplace.left);
	EXPECT_EQ(6, geometry.queryBox.top - geometry.container.top);
	EXPECT_EQ(6, geometry.container.bottom - geometry.queryBox.bottom);
}

TEST(SearchWorkbenchToolGeometry, ReplaceRowUsesCssMarginsAndCentersNativeEdit)
{
	const auto geometry = workbench::search::CalculateSearchWidgetGeometry(
		RECT{ 0, 0, 480, 320 }, 96, true, kUnmeasuredLineHeight);

	ExpectRect(RECT{ 20, 6, 468, 32 }, geometry.queryBox);
	ExpectRect(RECT{ 20, 38, 440, 64 }, geometry.replaceBox);
	ExpectRect(RECT{ 444, 39, 468, 63 }, geometry.replaceAll);
	ExpectRect(RECT{ 2, 6, 18, 64 }, geometry.toggleReplace);
	ExpectRect(RECT{ 21, 9, 384, 29 }, geometry.queryEdit);
	ExpectRect(RECT{ 21, 41, 396, 61 }, geometry.replaceEdit);
	EXPECT_EQ(6, geometry.replaceBox.top - geometry.queryBox.bottom);
	EXPECT_EQ(6, geometry.container.bottom - geometry.replaceBox.bottom);
	EXPECT_EQ(20, geometry.replaceEdit.bottom - geometry.replaceEdit.top);
	EXPECT_EQ(geometry.queryEdit.top - geometry.queryBox.top,
		geometry.queryBox.bottom - geometry.queryEdit.bottom);
	EXPECT_EQ(geometry.replaceEdit.top - geometry.replaceBox.top,
		geometry.replaceBox.bottom - geometry.replaceEdit.bottom);
}

TEST(SearchWorkbenchToolGeometry, PreservesCssRelationshipsAcrossSupportedDpi)
{
	constexpr RECT client{ 10, 20, 810, 620 };
	for (const unsigned int dpi : { 96u, 120u, 144u, 192u }) {
		const auto geometry = workbench::search::CalculateSearchWidgetGeometry(
			client, dpi, true, kUnmeasuredLineHeight);
		const int inputHeight = ScaleDip(26, dpi);

		EXPECT_EQ(client.left + ScaleDip(2, dpi), geometry.container.left);
		EXPECT_EQ(client.right - ScaleDip(12, dpi), geometry.container.right);
		EXPECT_EQ(ScaleDip(6, dpi), geometry.queryBox.top - geometry.container.top);
		EXPECT_EQ(ScaleDip(18, dpi), geometry.queryBox.left - geometry.container.left);
		EXPECT_EQ(ScaleDip(16, dpi),
			geometry.toggleReplace.right - geometry.toggleReplace.left);
		EXPECT_EQ(inputHeight, geometry.queryBox.bottom - geometry.queryBox.top);
		EXPECT_EQ(ScaleDip(6, dpi), geometry.replaceBox.top - geometry.queryBox.bottom);
		EXPECT_EQ(inputHeight - 2 * ScaleDip(3, dpi),
			geometry.replaceEdit.bottom - geometry.replaceEdit.top);
		EXPECT_EQ(geometry.queryEdit.top - geometry.queryBox.top,
			geometry.queryBox.bottom - geometry.queryEdit.bottom);
		EXPECT_EQ(geometry.replaceEdit.top - geometry.replaceBox.top,
			geometry.replaceBox.bottom - geometry.replaceEdit.bottom);
		EXPECT_EQ(ScaleDip(6, dpi), geometry.container.bottom - geometry.replaceBox.bottom);
		EXPECT_LE(geometry.queryEdit.left, geometry.queryEdit.right);
		EXPECT_LE(geometry.replaceEdit.left, geometry.replaceEdit.right);
	}
}

TEST(SearchWorkbenchToolGeometry, MeasuredLineHeightCentersTheCaretLineNotJustTheHwnd)
{
	// The HWND being centered is not enough: a single-line EDIT top-anchors its
	// text inside a taller client, so a 20px control holding a 13px line leaves
	// 3px above the caret and 10px below it.  Sizing the control to the measured
	// line is what actually centers the text the user sees.
	constexpr int kLineHeight = 13;
	const auto geometry = workbench::search::CalculateSearchWidgetGeometry(
		RECT{ 0, 0, 480, 320 }, 96, true, kLineHeight);

	EXPECT_EQ(kLineHeight, geometry.queryEdit.bottom - geometry.queryEdit.top);
	EXPECT_EQ(kLineHeight, geometry.replaceEdit.bottom - geometry.replaceEdit.top);
	for (const auto& [box, edit] : {
			std::pair{ geometry.queryBox, geometry.queryEdit },
			std::pair{ geometry.replaceBox, geometry.replaceEdit } }) {
		const LONG above = edit.top - box.top;
		const LONG below = box.bottom - edit.bottom;
		EXPECT_EQ((box.bottom - box.top - kLineHeight) / 2, above);
		EXPECT_LE(std::abs(above - below), 1);
	}
}

TEST(SearchWorkbenchToolGeometry, MeasuredLineHeightStaysCenteredAcrossSupportedDpi)
{
	constexpr RECT client{ 10, 20, 810, 620 };
	for (const unsigned int dpi : { 96u, 120u, 144u, 192u }) {
		const int lineHeight = ScaleDip(13, dpi);
		const auto geometry = workbench::search::CalculateSearchWidgetGeometry(
			client, dpi, true, lineHeight);

		EXPECT_EQ(lineHeight, geometry.queryEdit.bottom - geometry.queryEdit.top);
		EXPECT_EQ(lineHeight, geometry.replaceEdit.bottom - geometry.replaceEdit.top);
		EXPECT_LE(std::abs((geometry.queryEdit.top - geometry.queryBox.top)
			- (geometry.queryBox.bottom - geometry.queryEdit.bottom)), 1);
		// The horizontal contract must survive the vertical change.
		EXPECT_EQ(ScaleDip(1, dpi), geometry.queryEdit.left - geometry.queryBox.left);
		EXPECT_LE(geometry.queryEdit.right, geometry.queryBox.right);
		const int inset = ScaleDip(2, dpi) * 2 + ScaleDip(20, dpi);
		EXPECT_EQ(inset + ScaleDip(20, dpi) * 3, geometry.queryBox.right - geometry.queryEdit.right);
		EXPECT_EQ(inset + ScaleDip(20, dpi), geometry.replaceBox.right - geometry.replaceEdit.right);
	}
}

TEST(SearchWorkbenchToolGeometry, LineHeightTallerThanTheBoxIsClampedToTheBox)
{
	const auto geometry = workbench::search::CalculateSearchWidgetGeometry(
		RECT{ 0, 0, 480, 320 }, 96, true, 999);

	EXPECT_EQ(geometry.queryBox.top, geometry.queryEdit.top);
	EXPECT_EQ(geometry.queryBox.bottom, geometry.queryEdit.bottom);
	EXPECT_EQ(geometry.replaceBox.top, geometry.replaceEdit.top);
	EXPECT_EQ(geometry.replaceBox.bottom, geometry.replaceEdit.bottom);
}

TEST(SearchWorkbenchToolGeometry, ClampsNarrowClientWithoutNegativeEditBounds)
{
	const auto geometry = workbench::search::CalculateSearchWidgetGeometry(
		RECT{ 0, 0, 32, 100 }, 192, true, kUnmeasuredLineHeight);

	EXPECT_LE(geometry.container.left, geometry.container.right);
	EXPECT_LE(geometry.queryEdit.left, geometry.queryEdit.right);
	EXPECT_LE(geometry.replaceEdit.left, geometry.replaceEdit.right);
	EXPECT_EQ(ScaleDip(26, 192) - 2 * ScaleDip(3, 192),
		geometry.queryEdit.bottom - geometry.queryEdit.top);
	EXPECT_EQ(ScaleDip(26, 192) - 2 * ScaleDip(3, 192),
		geometry.replaceEdit.bottom - geometry.replaceEdit.top);
}

} // namespace

#include "env/ShareDataTestSuite.hpp"
#include "workbench/search/WorkspaceSearchEngine.h"
#include "workbench/WorkerRetirementService.h"
#include <fstream>
#include <random>
#include "cxx/ResourceHolder.hpp"

class SearchRequestSafetyTest : public ::testing::Test, public env::ShareDataTestSuite {
protected:
    static void SetUpTestSuite() { SetUpShareData(); }
    static void TearDownTestSuite() { TearDownShareData(); }
    void SetUp() override {
        wchar_t temporary[MAX_PATH]{}, name[MAX_PATH]{};
        ASSERT_NE(0u, ::GetTempPathW(MAX_PATH, temporary));
        ASSERT_NE(0u, ::GetTempFileNameW(temporary, L"ssr", 0, name));
        ASSERT_TRUE(::DeleteFileW(name));
        ASSERT_TRUE(::CreateDirectoryW(name, nullptr));
        root = name;
        Write(std::string(600, 'a') + "needle\r\n");
    }
    static void WaitForSearchRetirement() {
        const auto deadline = ::GetTickCount64() + 10000;
        auto& retirement = workbench::WorkerRetirementService::Instance();
        while (retirement.ReservedOrPendingCount() != 0 && ::GetTickCount64() < deadline) {
            ::Sleep(10);
        }
        EXPECT_EQ(0u, retirement.ReservedOrPendingCount());
    }
    void TearDown() override {
        if (root.empty()) return;
        // Closing the view hands off its worker. The last local read can
        // still hold input.txt after a switch to a remote search target.
        WaitForSearchRetirement();
        EXPECT_TRUE(::DeleteFileW((root / L"input.txt").c_str())) << ::GetLastError();
        EXPECT_TRUE(::RemoveDirectoryW(root.c_str()));
    }
    void Write(const std::string& content) {
        std::ofstream file(root / L"input.txt", std::ios::binary | std::ios::trunc);
        file << "\xef\xbb\xbf" << content;
        file.close();
        ASSERT_FALSE(file.fail());
    }
    std::filesystem::path root;
};

namespace {

struct RemoteSearchRequests {
    using Reply = std::function<void(remote::RemoteSearchResults)>;
    std::vector<workbench::search::SearchQuery> queries;
    std::vector<Reply> replies;
    std::vector<std::uint64_t> cancelled;

    workbench::search::SearchRemoteOperations Operations()
    {
        return {
            .search = [this](workbench::search::SearchQuery query, Reply reply) -> std::uint64_t {
                queries.push_back(std::move(query));
                replies.push_back(std::move(reply));
                return replies.size();
            },
            .cancel = [this](std::uint64_t id) { cancelled.push_back(id); },
        };
    }

    static remote::RemoteSearchResults Results(std::uint64_t epoch)
    {
        remote::RemoteSearchResults reply;
        reply.epoch = epoch;
        for (const std::wstring path : { L"src/A", L"src/a" }) {
            reply.paths.push_back(path);
            reply.versions.emplace_back(); // opaque to the view, validated by RemoteFiles
            reply.results.files.push_back({
                .fullPath = L"vscode-remote://wsl+Example/home/dev/" + path,
                .folderLabel = L"src",
                .fileName = path.substr(4),
                .matches = { { .line = 5, .column = 3, .length = 6,
                    .preview = L"\U0001F30Fneedle", .previewOffset = 2, .previewLength = 6 } },
            });
            ++reply.results.matchCount;
        }
        return reply;
    }
};

struct RemoteReplaceView {
    const cxx::ResourceHolder<&::DestroyWindow> parent{::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
        0, 0, 440, 370, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr)};
    RemoteSearchRequests reads;
    std::vector<std::wstring> prompts;
    std::function<bool()> confirm;
    std::vector<remote::RemoteReplace::Callback> writes;
    std::function<void(std::size_t)> progress;
    std::uint64_t stoppedId{};
    bool batch{};
    std::wstring reject;
    std::size_t fileIndex{};
    std::optional<std::size_t> matchIndex;
    workbench::search::SearchQuery submitted;
    remote::RemoteSearchResults source;
    workbench::search::CSearchWorkbenchTool tool;
    HWND list{};
    HWND replace{};

    void Open()
    {
        ASSERT_NE(nullptr, parent.get());
        ASSERT_TRUE(tool.Create(parent.get()));
        tool.Layout({0, 0, 440, 370}, 96);
        tool.Activate();
        auto operations = reads.Operations();
        operations.confirmReplace = [this](HWND, std::wstring_view prompt) {
            prompts.emplace_back(prompt);
            return !confirm || confirm();
        };
        operations.cancelReplace = [this](auto id) {
            EXPECT_EQ(0u, stoppedId);
            stoppedId = id;
            return true;
        };
        operations.replace = [this](const remote::RemoteSearchResults& pinned, std::optional<std::size_t> file,
            std::optional<std::size_t> match, const auto& query, bool consent,
            remote::RemoteReplace::Callback complete, std::function<void(std::size_t)> notify) -> std::uint64_t {
            EXPECT_TRUE(consent);
            source = pinned;
            progress = std::move(notify);
            batch = !file;
            fileIndex = file.value_or(0);
            matchIndex = match;
            submitted = query;
            writes.push_back(complete);
            if (reject.empty()) return writes.size();
            remote::RemoteReplaceResult failure;
            failure.epoch = 8;
            failure.errorCode = reject;
            failure.path = pinned.paths.at(fileIndex);
            complete(std::move(failure));
            return 0;
        };
        tool.SetFilesChangedCallback([](const auto&) { ADD_FAILURE() << "local write during remote replace"; });
        tool.SetRemoteRoot(8, std::move(operations), {});
        tool.SetQueryText(L"needle");
        ASSERT_EQ(1u, reads.replies.size());
        tool.FocusReplace();
        list = ::GetDlgItem(tool.GetHwnd(), 3);
        replace = ::GetDlgItem(tool.GetHwnd(), 2);
        ASSERT_NE(0, ::GetWindowLongPtrW(replace, GWL_STYLE) & WS_VISIBLE);
        ASSERT_TRUE(::SetWindowTextW(replace, L"new text"));
    }

    void ClickAll(bool preserve = false)
    {
        const auto geometry = workbench::search::CalculateSearchWidgetGeometry({0, 0, 440, 370}, 96, true, 0);
        const auto& box = preserve ? geometry.replaceBox : geometry.replaceAll;
        const auto x = preserve ? geometry.replaceEdit.right + 12 : (box.left + box.right) / 2;
        ::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(x, (box.top + box.bottom) / 2));
    }

    void ClickReplace(int row)
    {
        RECT bounds{};
        ASSERT_NE(LB_ERR, ::SendMessageW(list, LB_GETITEMRECT, row, reinterpret_cast<LPARAM>(&bounds)));
        // The 22-DIP Replace action immediately precedes Dismiss and the 4-DIP inset.
        ::SendMessageW(list, WM_LBUTTONUP, 0, MAKELPARAM(bounds.right - 37, (bounds.top + bounds.bottom) / 2));
    }

    void Dismiss(int row)
    {
        ASSERT_EQ(row, ::SendMessageW(list, LB_SETCURSEL, row, 0));
        MSG message{list, WM_KEYDOWN, VK_DELETE};
        ASSERT_TRUE(tool.PreTranslateMessage(message));
    }

    std::wstring Status() const
    {
        wchar_t buffer[512]{};
        ::GetWindowTextW(tool.GetHwnd(), buffer, 512);
        return buffer;
    }
};

} // namespace

TEST_F(SearchRequestSafetyTest, FileDescriptionLeavesAnEmptyGutterBeforeTheCount)
{
    const cxx::ResourceHolder<&::DestroyWindow> parent{::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
        0, 0, 400, 300, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr)};
    ASSERT_NE(nullptr, parent.get());
    RemoteSearchRequests reads;
    workbench::search::CSearchWorkbenchTool tool;
    ASSERT_TRUE(tool.Create(parent.get()));
    tool.SetRemoteRoot(8, reads.Operations(), {});
    tool.SetQueryText(L"needle");
    ASSERT_EQ(1u, reads.replies.size());
    auto result = RemoteSearchRequests::Results(8);
    result.results.files.front().folderLabel.assign(180, L'W');
    reads.replies.front()(std::move(result));
    const auto list = ::GetDlgItem(tool.GetHwnd(), 3);
    ASSERT_EQ(4, ::SendMessageW(list, LB_GETCOUNT, 0, 0));

    workbench::rendering::CGdiBackBuffer buffer;
    const HDC reference = ::GetDC(nullptr);
    const bool ready = buffer.Ensure(reference, 400, 100);
    ::ReleaseDC(nullptr, reference);
    ASSERT_TRUE(ready);
    for (const auto mode : { theme::ThemeMode::Dark, theme::ThemeMode::Light }) {
        const auto palette = theme::CThemeService::PaletteFor(mode);
        tool.SetPalette(palette);
        for (const int width : { 218, 280, 400 }) {
            SCOPED_TRACE(width);
            tool.Layout({0, 0, width, 300}, 96);
            RECT bounds{};
            ASSERT_NE(LB_ERR, ListBox_GetItemRect(list, 0, &bounds));
            DRAWITEMSTRUCT row{ODT_LISTBOX, 3, 0, ODA_DRAWENTIRE, 0, list, buffer.Dc(), bounds, 0};
            ASSERT_EQ(TRUE, ::SendMessageW(tool.GetHwnd(), WM_DRAWITEM, 3, reinterpret_cast<LPARAM>(&row)));
            const int badgeRight = bounds.right - 12;
            const int badgeLeft = badgeRight - 18;
            EXPECT_EQ(palette.activityBarBadgeBackground.ToColorRef(),
                ::GetPixel(buffer.Dc(), badgeLeft + 1, bounds.top + 5));
            for (int y = bounds.top; y < bounds.bottom; ++y) {
                for (int x = badgeLeft - 10; x < badgeLeft; ++x) {
                    EXPECT_EQ(palette.sideBar.ToColorRef(), ::GetPixel(buffer.Dc(), x, y)) << x << ',' << y;
                }
            }
        }
    }
}

TEST_F(SearchRequestSafetyTest, RemoteReplacePinsOriginalFileAndMatchAfterDismissalAndRequiresFreshConsent)
{
    RemoteReplaceView view;
    ASSERT_NO_FATAL_FAILURE(view.Open());
    auto result = RemoteSearchRequests::Results(8);
    auto another = result.results.files[1].matches.front();
    another.line = 9;
    result.results.files[1].matches.push_back(another);
    ++result.results.matchCount;
    view.reads.replies.front()(result);
    view.Dismiss(0);
    view.Dismiss(1);
    view.ClickReplace(0);
    EXPECT_TRUE(view.writes.empty());
    EXPECT_TRUE(view.prompts.empty());
    view.confirm = [] { return false; };
    view.ClickReplace(1);
    ASSERT_EQ(1u, view.prompts.size());
    EXPECT_NE(std::wstring::npos, view.prompts.front().find(L"optimistic"));
    EXPECT_NE(std::wstring::npos, view.prompts.front().find(result.results.files[1].fullPath));
    EXPECT_TRUE(view.writes.empty());
    view.confirm = [] { return true; };
    view.ClickReplace(1);
    ASSERT_EQ(2u, view.prompts.size());
    ASSERT_EQ(1u, view.writes.size());
    EXPECT_EQ(result.results, view.source.results);
    EXPECT_EQ(result.paths, view.source.paths);
    EXPECT_EQ(1u, view.fileIndex);
    EXPECT_EQ(1u, view.matchIndex);
    EXPECT_EQ(L"needle", view.submitted.text);
    EXPECT_EQ(L"new text", view.submitted.replaceText);
    ASSERT_EQ(0, ::SendMessageW(view.list, LB_GETCOUNT, 0, 0));
    view.tool.SetQueryText(L"changed during write");
    EXPECT_EQ(1u, view.reads.replies.size());
    remote::RemoteReplaceResult success;
    success.epoch = 8;
    success.scope = { remote::RemoteKind::Wsl, L"Example", L"/home/dev" };
    success.path = L"src/a";
    success.RecordConfirmed({}, 1);
    view.writes.front()(success);
    ASSERT_EQ(2u, view.reads.queries.size());
    EXPECT_EQ(L"changed during write", view.reads.queries.back().text);
    EXPECT_TRUE(view.reads.queries.back().replaceText.empty());
    EXPECT_NE(std::wstring::npos, view.Status().find(L"Replaced 1"));
    view.writes.front()({});
    EXPECT_NE(std::wstring::npos, view.Status().find(L"Replaced 1"));
}

TEST_F(SearchRequestSafetyTest, RemoteReplaceRequiresFreshConsentAfterChangingWordBoundaries)
{
    RemoteReplaceView view;
    ASSERT_NO_FATAL_FAILURE(view.Open());
    view.reads.replies.front()(RemoteSearchRequests::Results(8));
    view.confirm = [&] {
        ::SendMessageW(view.tool.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(396, 19));
        return true;
    };
    view.ClickAll();
    ASSERT_EQ(1u, view.prompts.size());
    EXPECT_EQ(view.prompts.front().npos, view.prompts.front().find(L"Match Whole Word"));
    EXPECT_TRUE(view.writes.empty());
    ASSERT_EQ(2u, view.reads.queries.size());
    EXPECT_TRUE(view.reads.queries.back().wholeWord);
    view.reads.replies.back()(RemoteSearchRequests::Results(8));
    view.confirm = {};
    view.ClickAll();
    ASSERT_EQ(2u, view.prompts.size());
    EXPECT_NE(view.prompts.back().npos, view.prompts.back().find(L"Match Whole Word"));
    ASSERT_EQ(1u, view.writes.size());
    EXPECT_TRUE(view.submitted.wholeWord);
    EXPECT_TRUE(view.batch);
}

TEST_F(SearchRequestSafetyTest, RemoteReplaceAllConfirmsOnlyRemainingMatchesAndCaseMode)
{
    RemoteReplaceView view;
    ASSERT_NO_FATAL_FAILURE(view.Open());
    auto result = RemoteSearchRequests::Results(8);
    auto extra = result.results.files.back().matches.front();
    extra.line = 17;
    result.results.files.back().matches.push_back(extra);
    ++result.results.matchCount;
    result.skipped = 7;
    view.reads.replies.front()(result);
    view.Dismiss(0);
    view.Dismiss(1);
    view.ClickAll(true);
    view.confirm = [] { return false; };
    view.ClickAll();
    ASSERT_EQ(1u, view.prompts.size());
    EXPECT_NE(view.prompts.front().npos, view.prompts.front().find(L"1 matches across 1"));
    EXPECT_NE(view.prompts.front().npos, view.prompts.front().find(L"Preserve Case"));
    EXPECT_NE(view.prompts.front().npos, view.prompts.front().find(L"7 entries skipped"));
    EXPECT_NE(view.prompts.front().npos, view.prompts.front().find(L"new text"));
    EXPECT_TRUE(view.writes.empty());
    view.confirm = [&] { ::SetWindowTextW(view.replace, L"different"); return true; };
    view.ClickAll();
    EXPECT_TRUE(view.writes.empty());
    view.confirm = {};
    view.ClickAll();
    ASSERT_EQ(1u, view.writes.size());
    EXPECT_TRUE(view.batch);
    EXPECT_FALSE(view.matchIndex);
    EXPECT_TRUE(view.submitted.preserveCase);
    EXPECT_EQ(L"different", view.submitted.replaceText);
    ASSERT_EQ(1u, view.source.paths.size());
    EXPECT_EQ(L"src/a", view.source.paths.front());
    EXPECT_EQ(1u, view.source.versions.size());
    EXPECT_EQ(1u, view.source.results.matchCount);
    ASSERT_EQ(1u, view.source.results.files.size());
    ASSERT_EQ(1u, view.source.results.files.front().matches.size());
    EXPECT_EQ(extra, view.source.results.files.front().matches.front());
    remote::RemoteReplaceResult done;
    done.epoch = 8;
    done.scope = {remote::RemoteKind::Wsl, L"Example", L"/home/dev"};
    done.path = L"src/a";
    done.RecordConfirmed({}, 1);
    view.writes.front()(done);
    EXPECT_NE(std::wstring::npos, view.Status().find(L"Replaced 1 matches in 1 files"));
    EXPECT_EQ(2u, view.reads.replies.size());
}

TEST_F(SearchRequestSafetyTest, RemoteReplaceAllReportsProgressAndStopsAtConfirmedPrefix)
{
    RemoteReplaceView view;
    ASSERT_NO_FATAL_FAILURE(view.Open());
    view.reads.replies.front()(RemoteSearchRequests::Results(8));
    view.ClickAll();
    ASSERT_EQ(1u, view.writes.size());
    EXPECT_NE(std::wstring::npos, view.Status().find(L"0 of 2"));
    view.progress(1);
    EXPECT_NE(std::wstring::npos, view.Status().find(L"1 of 2"));
    MSG escape{view.replace, WM_KEYDOWN, VK_ESCAPE};
    ASSERT_TRUE(view.tool.PreTranslateMessage(escape));
    view.ClickAll();
    EXPECT_EQ(1u, view.stoppedId);
    view.progress(1);
    EXPECT_NE(std::wstring::npos, view.Status().find(L"Stopping"));
    remote::RemoteReplaceResult stopped;
    stopped.epoch = 8;
    stopped.scope = {remote::RemoteKind::Wsl, L"Example", L"/home/dev"};
    stopped.path = L"src/A";
    stopped.RecordConfirmed({}, 1);
    stopped.path = L"src/a";
    stopped.errorCode = L"cancelled";
    view.writes.front()(stopped);
    EXPECT_NE(std::wstring::npos, view.Status().find(L"Stopped at src/a"));
    EXPECT_NE(std::wstring::npos, view.Status().find(L"1 of 2 files completed"));
    EXPECT_NE(std::wstring::npos, view.Status().find(L"src/A"));
    EXPECT_EQ(1u, view.reads.replies.size());
}

TEST_F(SearchRequestSafetyTest, RemoteReplaceAllRejectsReorderedReceiptsAndAcceptsVerifiedNoOp)
{
    RemoteReplaceView view;
    ASSERT_NO_FATAL_FAILURE(view.Open());
    ASSERT_TRUE(::SetWindowTextW(view.replace, L"needle"));
    view.reads.replies.front()(RemoteSearchRequests::Results(8));
    view.ClickAll();
    ASSERT_EQ(1u, view.writes.size());
    remote::RemoteReplaceResult done;
    done.epoch = 8;
    done.scope = {remote::RemoteKind::Wsl, L"Example", L"/home/dev"};
    done.path = L"src/a";
    auto reordered = done;
    reordered.RecordConfirmed({}, 0);
    reordered.path = L"src/A";
    reordered.RecordConfirmed({}, 0);
    reordered.path = done.path;
    view.writes.front()(reordered);
    EXPECT_NE(std::wstring::npos, view.Status().find(L"unconfirmed"));
    EXPECT_EQ(1u, view.reads.replies.size());
    view.tool.Refresh();
    view.reads.replies.back()(RemoteSearchRequests::Results(8));
    view.ClickAll();
    ASSERT_EQ(2u, view.writes.size());
    done.path = L"src/A";
    done.RecordConfirmed({}, 0);
    done.path = L"src/a";
    done.RecordConfirmed({}, 0);
    view.writes.back()(done);
    EXPECT_NE(std::wstring::npos, view.Status().find(L"No content changed"));
    EXPECT_EQ(3u, view.reads.replies.size());
}

TEST_F(SearchRequestSafetyTest, RemoteReplaceBlocksStaleConfirmationAndIncompleteResults)
{
    RemoteReplaceView view;
    ASSERT_NO_FATAL_FAILURE(view.Open());
    auto result = RemoteSearchRequests::Results(8);
    result.results.completion = workbench::search::ESearchCompletion::LimitHit;
    view.reads.replies.front()(result);
    view.ClickReplace(0);
    view.ClickReplace(1);
    view.ClickAll();
    EXPECT_TRUE(view.prompts.empty());
    view.tool.Refresh();
    ASSERT_EQ(2u, view.reads.replies.size());
    view.reads.replies.back()(RemoteSearchRequests::Results(8));
    ASSERT_TRUE(::SetWindowTextW(view.replace, std::wstring(4097, L'a').c_str()));
    view.ClickReplace(1);
    EXPECT_TRUE(view.prompts.empty());
    ASSERT_TRUE(::SetWindowTextW(view.replace, L""));
    view.confirm = [&] { view.tool.SetQueryText(L"new query"); return true; };
    view.ClickReplace(1);
    EXPECT_EQ(1u, view.prompts.size());
    EXPECT_TRUE(view.writes.empty());
    ASSERT_EQ(3u, view.reads.replies.size());
    view.reads.replies.back()(RemoteSearchRequests::Results(8));
    view.confirm = [&] { view.tool.SetRemoteRoot(0, {}, {}); return true; };
    view.ClickReplace(0);
    EXPECT_EQ(2u, view.prompts.size());
    EXPECT_TRUE(view.writes.empty());
}

TEST_F(SearchRequestSafetyTest, RemoteFileReplaceRetainsUnknownOutcomeUntilExplicitReadAndIgnoresOldEpoch)
{
    RemoteReplaceView view;
    ASSERT_NO_FATAL_FAILURE(view.Open());
    view.reads.replies.front()(RemoteSearchRequests::Results(8));
    ASSERT_TRUE(::SetWindowTextW(view.replace, L""));
    view.ClickReplace(0);
    ASSERT_EQ(1u, view.writes.size());
    EXPECT_EQ(0u, view.fileIndex);
    EXPECT_FALSE(view.matchIndex);
    EXPECT_TRUE(view.submitted.replaceText.empty());
    ASSERT_TRUE(::SetWindowTextW(::GetDlgItem(view.tool.GetHwnd(), 1), L"different"));
    remote::RemoteReplaceResult unknown;
    unknown.epoch = 8;
    unknown.errorCode = L"outcome_unknown";
    unknown.path = L"src/A";
    view.writes.front()(unknown);
    ::SendMessageW(view.tool.GetHwnd(), WM_TIMER, 0x5e2, 0);
    EXPECT_EQ(1u, view.reads.replies.size());
    EXPECT_EQ(0, ::SendMessageW(view.list, LB_GETCOUNT, 0, 0));
    const auto warning = view.Status();
    EXPECT_NE(std::wstring::npos, warning.find(L"unconfirmed"));
    view.tool.SetQueryText(L"needle");
    ASSERT_EQ(2u, view.reads.replies.size());
    view.reads.replies.back()(RemoteSearchRequests::Results(8));
    EXPECT_EQ(warning, view.Status());
    view.reject = L"active_file";
    view.ClickReplace(0);
    EXPECT_NE(std::wstring::npos, view.Status().find(L"Close src/A"));
    view.reject.clear();
    view.tool.Refresh();
    ASSERT_EQ(3u, view.reads.replies.size());
    view.reads.replies.back()(RemoteSearchRequests::Results(8));
    view.ClickReplace(1);
    ASSERT_EQ(3u, view.writes.size());
    view.tool.SetRemoteRoot(9, view.reads.Operations(), {});
    view.writes.back()(unknown);
    EXPECT_TRUE(view.Status().empty());
    EXPECT_EQ(3u, view.reads.replies.size());
}

TEST_F(SearchRequestSafetyTest, RemoteReplaceNeverRefreshesOnAnAcknowledgementForAnotherTarget)
{
    RemoteReplaceView view;
    ASSERT_NO_FATAL_FAILURE(view.Open());
    for (int mismatch = 0; mismatch < 4; ++mismatch) {
        if (mismatch) view.tool.Refresh();
        const auto reads = view.reads.replies.size();
        view.reads.replies.back()(RemoteSearchRequests::Results(8));
        view.ClickReplace(1);
        ASSERT_EQ(static_cast<std::size_t>(mismatch + 1), view.writes.size());
        remote::RemoteReplaceResult reply;
        reply.epoch = mismatch == 0 ? 9 : 8;
        reply.scope = {remote::RemoteKind::Wsl, mismatch == 1 ? L"Another" : L"Example", L"/home/dev"};
        reply.path = mismatch == 2 ? L"src/a" : L"src/A";
        reply.RecordConfirmed({}, mismatch == 3 ? 2 : 1);
        view.writes.back()(std::move(reply));
        EXPECT_EQ(reads, view.reads.replies.size());
        EXPECT_EQ(0, ::SendMessageW(view.list, LB_GETCOUNT, 0, 0));
        EXPECT_NE(std::wstring::npos, view.Status().find(L"unconfirmed"));
    }
}

TEST_F(SearchRequestSafetyTest, RemoteActivationKeepsExactFileAfterDismissalAndCannotReplaceLocally)
{
    const cxx::ResourceHolder<&::DestroyWindow> parent{::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
        0, 0, 400, 300, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr)};
    ASSERT_NE(nullptr, parent.get());
    RemoteSearchRequests requests;
    std::vector<std::wstring> opened;
    workbench::search::CSearchWorkbenchTool tool;
    ASSERT_TRUE(tool.Create(parent.get()));
    tool.Layout(RECT{0, 0, 400, 300}, 96);
    tool.Activate();
    tool.SetRoot(root.wstring());
    tool.SetQueryText(L"local only");
    tool.FocusReplace();
    tool.SetMatchActivationCallback([](std::wstring_view, std::int64_t, int, int) {
        ADD_FAILURE() << "a Linux result reached the local activation route";
    });
    tool.SetFilesChangedCallback([](const auto&) { ADD_FAILURE() << "unexpected local replace"; });
    const HWND query = ::GetDlgItem(tool.GetHwnd(), 1);
    const HWND replace = ::GetDlgItem(tool.GetHwnd(), 2);
    const auto list = ::GetDlgItem(tool.GetHwnd(), 3);
    ASSERT_NE(nullptr, query);
    ASSERT_NE(nullptr, replace);
    ASSERT_NE(nullptr, list);
    ASSERT_TRUE(::SetWindowTextW(replace, L"private replacement"));
    tool.SetRemoteRoot(8, requests.Operations(),
        [&](std::wstring_view path, const remote::RemoteVersion&, std::int64_t line, int column, int length) {
            opened.emplace_back(path);
            EXPECT_EQ(5, line);
            EXPECT_EQ(3, column);
            EXPECT_EQ(6, length);
        });
    EXPECT_TRUE(tool.IsRemote());
    EXPECT_TRUE(requests.queries.empty());
    EXPECT_EQ(0, ::GetWindowTextLengthW(query));
    EXPECT_EQ(0, ::GetWindowTextLengthW(replace));
    tool.SetQueryText(L"needle");
    ASSERT_EQ(1u, requests.queries.size());
    EXPECT_EQ(L"needle", requests.queries.front().text);
    EXPECT_TRUE(requests.queries.front().replaceText.empty());
    requests.replies.front()(RemoteSearchRequests::Results(8));
    ASSERT_EQ(4, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
    tool.FocusReplace();
    EXPECT_EQ(0, ::GetWindowLongPtrW(replace, GWL_STYLE) & WS_VISIBLE);
    ASSERT_EQ(0, ::SendMessageW(list, LB_SETCURSEL, 0, 0));
    MSG dismiss{ list, WM_KEYDOWN, VK_DELETE };
    ASSERT_TRUE(tool.PreTranslateMessage(dismiss));
    ASSERT_EQ(2, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
    ASSERT_EQ(1, ::SendMessageW(list, LB_SETCURSEL, 1, 0));
    MSG enter{ list, WM_KEYDOWN, VK_RETURN };
    ASSERT_TRUE(tool.PreTranslateMessage(enter));
    EXPECT_EQ((std::vector<std::wstring>{ L"src/a" }), opened);
    // The remote row keeps Match Case and Whole Word, without the regex action.
    (void)::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(336, 19));
    ASSERT_EQ(2u, requests.queries.size());
    EXPECT_TRUE(requests.queries.back().matchCase);
    EXPECT_FALSE(requests.queries.back().wholeWord);
    EXPECT_FALSE(requests.queries.back().useRegex);
    (void)::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(356, 19));
    ASSERT_EQ(3u, requests.queries.size());
    EXPECT_TRUE(requests.queries.back().matchCase);
    EXPECT_TRUE(requests.queries.back().wholeWord);
    EXPECT_FALSE(requests.queries.back().useRegex);
    tool.SetQueryText(std::wstring(129, L'a'));
    EXPECT_EQ(3u, requests.queries.size());
    EXPECT_EQ((std::vector<std::uint64_t>{2, 3}), requests.cancelled);
    EXPECT_EQ(0, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
    tool.ClearRemoteRoot();
    EXPECT_FALSE(tool.IsRemote());
    EXPECT_EQ(0, ::GetWindowTextLengthW(query));
    tool.FocusReplace();
    EXPECT_NE(0, ::GetWindowLongPtrW(replace, GWL_STYLE) & WS_VISIBLE);
}

TEST_F(SearchRequestSafetyTest, RemoteQueriesRejectStaleMalformedDisconnectedAndLateCompletions)
{
    const cxx::ResourceHolder<&::DestroyWindow> parent{::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
        0, 0, 400, 300, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr)};
    ASSERT_NE(nullptr, parent.get());
    RemoteSearchRequests requests;
    workbench::search::CSearchWorkbenchTool tool;
    ASSERT_TRUE(tool.Create(parent.get()));
    tool.SetRoot(root.wstring());
    const auto list = ::GetDlgItem(tool.GetHwnd(), 3);
    ASSERT_NE(nullptr, list);
    tool.SetRemoteRoot(8, requests.Operations(), {});
    tool.SetQueryText(L"old");
    tool.SetQueryText(L"needle");
    ASSERT_EQ(2u, requests.replies.size());
    EXPECT_EQ((std::vector<std::uint64_t>{1}), requests.cancelled);
    requests.replies[0](RemoteSearchRequests::Results(8));
    EXPECT_EQ(0, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
    auto malformed = RemoteSearchRequests::Results(8);
    malformed.versions.clear();
    requests.replies[1](std::move(malformed));
    EXPECT_EQ(0, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
    tool.Refresh();
    ASSERT_EQ(3u, requests.replies.size());
    requests.replies[2](RemoteSearchRequests::Results(7));
    EXPECT_EQ(0, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
    tool.Refresh();
    ASSERT_EQ(4u, requests.replies.size());
    tool.SetRemoteRoot(0, {}, {});
    tool.SetQueryText(L"needle");
    tool.Refresh();
    requests.replies[3](RemoteSearchRequests::Results(8));
    EXPECT_TRUE(tool.IsRemote());
    EXPECT_EQ(0, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
    int rejected = 0;
    tool.SetRemoteRoot(9, {
        .search = [&](workbench::search::SearchQuery, RemoteSearchRequests::Reply reply) -> std::uint64_t {
            ++rejected;
            remote::RemoteSearchResults failure;
            failure.epoch = 9;
            failure.errorCode = L"unsupported";
            reply(std::move(failure));
            return 0;
        },
        .cancel = [](std::uint64_t) { ADD_FAILURE() << "inline rejection has no pending operation"; },
    }, {});
    tool.SetQueryText(L"needle");
    EXPECT_EQ(1, rejected);
    EXPECT_EQ(0, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
    tool.SetRemoteRoot(9, requests.Operations(), {});
    tool.SetQueryText(L"needle");
    ASSERT_EQ(5u, requests.replies.size());
    tool.Close();
    EXPECT_EQ((std::vector<std::uint64_t>{1, 4, 5}), requests.cancelled);
    requests.replies[4](RemoteSearchRequests::Results(9));
}

TEST_F(SearchRequestSafetyTest, LongLinePreviewContainsTheActualMatch)
{
    workbench::search::SearchQuery query;
    query.text = L"needle";
    const auto result = workbench::search::RunWorkspaceSearch(root.wstring(), query, {});
    ASSERT_EQ(1u, result.matchCount);
    const auto& match = result.files.front().matches.front();
    EXPECT_EQ(601, match.column);
    EXPECT_EQ(6, match.length);
    EXPECT_EQ(6, match.previewLength);
    EXPECT_EQ(L"needle", match.preview.substr(match.previewOffset, match.previewLength));
    EXPECT_LE(match.preview.size(), workbench::search::kSearchPreviewMaxLength);
}

TEST_F(SearchRequestSafetyTest, PreviewDoesNotSplitUtf16SurrogatePair)
{
    Write(std::string(249, 'a') + "\xf0\x9f\x98\x80" + std::string(400, 'a') + "needle");
    workbench::search::SearchQuery query;
    query.text = L"a";
    const auto result = workbench::search::RunWorkspaceSearch(root.wstring(), query, {});
    ASSERT_GT(result.matchCount, 0u);
    for (const auto& match : result.files.front().matches) {
        ASSERT_FALSE(match.preview.empty());
        EXPECT_FALSE(match.preview.front() >= 0xdc00 && match.preview.front() <= 0xdfff);
        EXPECT_FALSE(match.preview.back() >= 0xd800 && match.preview.back() <= 0xdbff);
    }
}

TEST_F(SearchRequestSafetyTest, HiddenNativeBarStillScrollsSearchResultsByWheel)
{
    std::string lines;
    for (int index = 0; index < 60; ++index) lines += "needle\r\n";
    Write(lines);
    const cxx::ResourceHolder<&::DestroyWindow> parent{::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
        0, 0, 400, 300, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr)};
    ASSERT_NE(nullptr, parent.get());
    workbench::search::CSearchWorkbenchTool tool;
    ASSERT_TRUE(tool.Create(parent.get()));
    tool.Layout(RECT{0, 0, 400, 300}, 96);
    tool.SetRoot(root.wstring());
    tool.SetQueryText(L"needle");
    const auto list = ::GetDlgItem(tool.GetHwnd(), 3);
    ASSERT_NE(nullptr, list);
    const ULONGLONG deadline = ::GetTickCount64() + 10000;
    MSG message{};
    while (::SendMessageW(list, LB_GETCOUNT, 0, 0) < 61 && ::GetTickCount64() < deadline) {
        while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) ::DispatchMessageW(&message);
        ::MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, 0);
    }
    ASSERT_EQ(61, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
    ASSERT_EQ(0, ::SendMessageW(list, LB_GETTOPINDEX, 0, 0));
    constexpr WPARAM halfWheelDown = static_cast<WPARAM>(static_cast<WORD>(-WHEEL_DELTA / 2)) << 16;
    (void)::SendMessageW(list, WM_MOUSEWHEEL, halfWheelDown, 0);
    EXPECT_EQ(0, ::SendMessageW(list, LB_GETTOPINDEX, 0, 0));
    (void)::SendMessageW(list, WM_MOUSEWHEEL, halfWheelDown, 0);
    EXPECT_GT(::SendMessageW(list, LB_GETTOPINDEX, 0, 0), 0);
    tool.Close();
}

TEST_F(SearchRequestSafetyTest, ClearingQueryRejectsAlreadyPostedCompletion)
{
    for (int scenario = 0; scenario < 5; ++scenario) {
    SCOPED_TRACE(scenario);
    using workbench::search::CSearchWorkbenchTool;
    const cxx::ResourceHolder<&::DestroyWindow> parent{::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
        0, 0, 400, 300, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr)};
    ASSERT_NE(nullptr, parent.get());
    CSearchWorkbenchTool tool;
    ASSERT_TRUE(tool.Create(parent.get()));
    tool.SetRoot(root.wstring());
    tool.SetQueryText(L"needle");
    const auto originalWindow = tool.GetHwnd();
    const auto originalList = ::GetDlgItem(originalWindow, 3);
    ASSERT_TRUE(::IsWindow(originalWindow));
    ASSERT_TRUE(::IsWindow(originalList));
    // Hold the actual posted completion in USER32's queue, then clear input.
    constexpr UINT completed = WM_APP + 0x5e1;
    const ULONGLONG deadline = ::GetTickCount64() + 10000;
    MSG message{};
    bool posted = false;
    while (::GetTickCount64() < deadline) {
        if (::PeekMessageW(&message, tool.GetHwnd(), completed, completed, PM_NOREMOVE)) {
            posted = true;
            break;
        }
        ::MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_POSTMESSAGE, 0);
    }
    ASSERT_TRUE(posted);
    if (scenario == 0) tool.SetQueryText(L"");
    if (scenario == 1) ::SetWindowTextW(::GetDlgItem(tool.GetHwnd(), 1), L"different");
    if (scenario == 2) tool.SetRoot(L"");
    if (scenario == 3) tool.Close();
    if (scenario == 4) {
        ::SetWindowTextW(::GetDlgItem(originalWindow, 1), L"different");
        ::SetWindowTextW(::GetDlgItem(originalWindow, 1), L"needle");
    }
    while (::PeekMessageW(&message, originalWindow, completed, completed, PM_REMOVE)) {
        ::DispatchMessageW(&message);
    }
    if (scenario == 3) {
        EXPECT_EQ(nullptr, tool.GetHwnd());
        EXPECT_FALSE(::IsWindow(originalWindow));
        EXPECT_FALSE(::IsWindow(originalList));
    } else {
        ASSERT_TRUE(::IsWindow(originalList));
        EXPECT_EQ(0, ::SendMessageW(originalList, LB_GETCOUNT, 0, 0));
    }
    tool.Close();
    WaitForSearchRetirement();
    }
}
TEST_F(SearchRequestSafetyTest, SeededPreviewWindowsPreserveSourceCoordinatesAndHitText)
{
    constexpr unsigned seed = 0x290;
    std::mt19937 random(seed);
    for (int sample = 0; sample < 64; ++sample) {
        SCOPED_TRACE(sample);
        const std::size_t prefix = random() % 2000;
        const std::size_t hitLength = 1 + random() % 400;
        const std::string needle(hitLength, 'n');
        Write(std::string(prefix, 'x') + needle + std::string(random() % 600, 'x'));
        workbench::search::SearchQuery query;
        query.text.assign(hitLength, L'n');
        const auto result = workbench::search::RunWorkspaceSearch(root.wstring(), query, {});
        ASSERT_EQ(1u, result.matchCount);
        const auto& match = result.files.front().matches.front();
        EXPECT_EQ(prefix + 1, static_cast<std::size_t>(match.column));
        EXPECT_EQ(hitLength, static_cast<std::size_t>(match.length));
        EXPECT_GT(match.previewLength, 0);
        ASSERT_GE(match.previewOffset, 0);
        EXPECT_LE(match.preview.size(), workbench::search::kSearchPreviewMaxLength);
        EXPECT_EQ(std::wstring(match.previewLength, L'n'),
            match.preview.substr(match.previewOffset, match.previewLength));
    }
}
TEST_F(SearchRequestSafetyTest, NativeReplaceAllPreservesFilesAfterQueryInvalidation)
{
    using workbench::search::CSearchWorkbenchTool;
    for (int scenario = 0; scenario < 8; ++scenario) {
        SCOPED_TRACE(scenario);
        Write(scenario == 7 ? "NEEDLE\r\n" : "needle\r\n");
        int changedCallbacks = 0;
        const cxx::ResourceHolder<&::DestroyWindow> parent{::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
            0, 0, 400, 300, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr)};
        ASSERT_NE(nullptr, parent.get());
        CSearchWorkbenchTool tool;
        tool.SetFilesChangedCallback([&](const auto& files) {
            ++changedCallbacks;
            EXPECT_EQ(1u, files.size());
        });
        ASSERT_TRUE(tool.Create(parent.get()));
        tool.Layout(RECT{0, 0, 400, 300}, 96);
        tool.FocusReplace();
        tool.SetRoot(root.wstring());
        tool.SetQueryText(L"needle");
        constexpr UINT completed = WM_APP + 0x5e1;
        const auto deadline = ::GetTickCount64() + 10000;
        MSG message{};
        bool posted = false;
        while (::GetTickCount64() < deadline) {
            if (::PeekMessageW(&message, tool.GetHwnd(), completed, completed, PM_REMOVE)) {
                ::DispatchMessageW(&message);
                posted = true;
                break;
            }
            ::MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_POSTMESSAGE, 0);
        }
        ASSERT_TRUE(posted);
        const auto list = ::GetDlgItem(tool.GetHwnd(), 3);
        ASSERT_TRUE(::IsWindow(list));
        ASSERT_EQ(2, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
        ASSERT_TRUE(::SetWindowTextW(::GetDlgItem(tool.GetHwnd(), 2), L"changed"));
        if (scenario == 1) tool.SetQueryText(L"");
        if (scenario == 2) {
            ASSERT_TRUE(::SetWindowTextW(::GetDlgItem(tool.GetHwnd(), 1), L"different"));
            ASSERT_TRUE(::SetWindowTextW(::GetDlgItem(tool.GetHwnd(), 1), L"needle"));
        }
        if (scenario == 3) tool.SetRoot(L"");
        // Invoke the actual native action before a debounce timer can run.
        RECT client{};
        ASSERT_TRUE(::GetClientRect(tool.GetHwnd(), &client));
        const auto geometry = workbench::search::CalculateSearchWidgetGeometry(client, 96, true, 0);
        // At 96 DPI the existing inline controls are 20 px, with a 2 px inset.
        const auto toggle = [&](const RECT& box, int indexFromRight) {
            ::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0,
                MAKELPARAM(box.right - 2 - indexFromRight * 20 - 10,
                    (box.top + box.bottom) / 2));
        };
        if (scenario >= 4 && scenario <= 6) {
            toggle(geometry.queryBox, scenario - 3); // Regex, whole-word, case.
            EXPECT_EQ(0, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
        }
        if (scenario == 7) {
            toggle(geometry.replaceBox, 1); // Preserve-case keeps accepted results.
            ASSERT_EQ(2, ::SendMessageW(list, LB_GETCOUNT, 0, 0));
        }
        const auto& button = geometry.replaceAll;
        ::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0,
            MAKELPARAM((button.left + button.right) / 2, (button.top + button.bottom) / 2));
        EXPECT_EQ(scenario == 0 || scenario == 7 ? 1 : 0, changedCallbacks);
        std::ifstream file(root / L"input.txt", std::ios::binary);
        ASSERT_TRUE(file.is_open());
        const std::string bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        EXPECT_EQ(std::string("\xef\xbb\xbf") + (scenario == 7 ? "CHANGED\r\n" : scenario == 0 ? "changed\r\n" : "needle\r\n"), bytes);
        file.close();
        tool.Close();
        WaitForSearchRetirement();
    }
}

TEST_F(SearchRequestSafetyTest, PreviewBoundaryFixturesPreserveExplicitUtf16Lengths)
{
    std::vector<std::wstring> inputs;
    for (int prefix : {249, 250, 251}) {
        for (int hit : {249, 250, 251}) {
            inputs.push_back(std::wstring(prefix, L'x') + std::wstring(hit, L'n') + L"tail");
        }
    }
    // A real surrogate pair straddles a potential window boundary.
    inputs.push_back(std::wstring(249, L'x') + L"\U0001f600needle");
    std::wstring raw(250, L'x');
    raw.push_back(static_cast<wchar_t>(0xd800)); // Intentional raw UTF-16 unit.
    raw += L"needle";
    raw.push_back(static_cast<wchar_t>(0xdc00));
    inputs.push_back(raw);
    inputs.push_back(std::wstring(1, L'\0') + raw);
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        SCOPED_TRACE(i);
        const auto& input = inputs[i];
        std::ofstream file(root / L"input.txt", std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(file.is_open());
        file.put(static_cast<char>(0xff));
        file.put(static_cast<char>(0xfe));
        for (wchar_t unit : input) {
            file.put(static_cast<char>(unit & 0xff));
            file.put(static_cast<char>((unit >> 8) & 0xff));
        }
        file.close();
        ASSERT_FALSE(file.fail());
        workbench::search::SearchQuery query;
        query.text = i < 9 ? std::wstring(249 + i % 3, L'n') : L"needle";
        const auto result = workbench::search::RunWorkspaceSearch(root.wstring(), query, {});
        if (input.find(L'\0') != std::wstring::npos) {
            // Existing Search contract: embedded NUL marks a binary file.
            EXPECT_EQ(0u, result.matchCount);
            EXPECT_TRUE(result.files.empty());
            continue;
        }
        ASSERT_EQ(1u, result.matchCount);
        const auto& match = result.files.front().matches.front();
        const auto offset = input.find(query.text);
        ASSERT_NE(std::wstring::npos, offset);
        EXPECT_EQ(offset + 1, static_cast<std::size_t>(match.column));
        EXPECT_EQ(query.text.size(), static_cast<std::size_t>(match.length));
        ASSERT_GE(match.previewOffset, 0);
        ASSERT_GT(match.previewLength, 0);
        ASSERT_LE(static_cast<std::size_t>(match.previewOffset), offset);
        const auto start = offset - match.previewOffset;
        EXPECT_LE(match.preview.size(), workbench::search::kSearchPreviewMaxLength);
        EXPECT_EQ(input.substr(start, match.preview.size()), match.preview);
        EXPECT_EQ(query.text.substr(0, match.previewLength),
            match.preview.substr(match.previewOffset, match.previewLength));
        const auto end = start + match.preview.size();
        const auto isPair = [&](std::size_t left) {
            return left + 1 < input.size() && input[left] >= 0xd800 && input[left] <= 0xdbff
                && input[left + 1] >= 0xdc00 && input[left + 1] <= 0xdfff;
        };
        if (start > 0) EXPECT_FALSE(isPair(start - 1));
        if (end > 0) EXPECT_FALSE(isPair(end - 1));
    }
}
