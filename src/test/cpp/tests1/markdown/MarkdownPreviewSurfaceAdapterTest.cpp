/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "markdown/MarkdownPreviewSurfaceAdapter.h"
#include "markdown/CMarkdownPreviewWnd.h"

#include <gtest/gtest.h>

namespace markdown {
namespace {

using workbench::rendering::EFrameSurfaceAdapterPhase;
using workbench::rendering::EFrameSurfaceAdapterStatus;

struct PreviewTestHost {
	// A fully off-screen HWND can receive an empty BeginPaint clip.
	// Keep the real child on the desktop without showing or activating UI.
	HWND handle = ::CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT,
		L"STATIC", L"", WS_POPUP, 0, 0, 480, 320, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	~PreviewTestHost() { if (handle) ::DestroyWindow(handle); }
};

TEST(MarkdownPreviewSurfaceAdapter, ChildPaintPublishesNewDocumentWithoutAnotherParentLayout)
{
	PreviewTestHost parent;
	ASSERT_NE(nullptr, parent.handle);
	ASSERT_TRUE(::SetLayeredWindowAttributes(parent.handle, 0, 0, LWA_ALPHA));
	::ShowWindow(parent.handle, SW_SHOWNOACTIVATE);
	unsigned frames = 0, checks = 0;
	std::vector<std::wstring> opened;
	CMarkdownPreviewWnd preview;
	ASSERT_TRUE(preview.Create(parent.handle));
	const auto window = preview.GetHwnd();
	preview.SetNativeSurfaceSink({ [](const auto&) { return true; }, [](const auto&) { return true; },
		[](auto, auto) {}, [&](auto) { ++frames; return true; } });
	ASSERT_TRUE(preview.SetNativeSurfaceTarget({ kMarkdownPreviewSurfaceId, 1, 1, 1, 1,
		480, 320, window, 0, 0, true, false }));
	preview.Layout({ 0, 0, 480, 320 }, 96);
	preview.Show(true);
	preview.SetPresentationBackpressureCheck([&](const auto& target) {
		EXPECT_EQ(kMarkdownPreviewSurfaceId, target.surfaceId);
		++checks;
		return true;
	});
	preview.SetWorkspaceLinkCallback([&](std::wstring path) { opened.push_back(std::move(path)); });
	const auto load = [&](std::wstring source, std::uint64_t generation, std::wstring_view expected) {
		const auto before = frames;
		const auto previousChecks = checks;
		ParseOptions options;
		options.remoteDocumentPath = L"docs/start.md";
		ASSERT_TRUE(preview.QueueDocument(std::move(source), options, false, { generation, 0 }));
		ASSERT_TRUE(preview.SelectedText().empty());
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
		do {
			MSG message{};
			for (int i = 0; i < 64 && ::PeekMessageW(&message, window, 0, 0, PM_REMOVE); ++i)
				::DispatchMessageW(&message);
			// A transparent test host can defer WM_PAINT indefinitely.
			// Flush only existing damage and never invalidate from the test.
			::UpdateWindow(window);
			preview.SelectAllText();
			if (frames > before && preview.SelectedText().find(expected) != std::wstring::npos) break;
			::Sleep(5);
		} while (std::chrono::steady_clock::now() < until);
		ASSERT_NE(std::wstring::npos, preview.SelectedText().find(expected));
		EXPECT_GT(frames, before);
		// Finish selection paints first, then exercise a busy compositor:
		// one retry, even when the check would still report backpressure.
		::UpdateWindow(window);
		const auto submitted = frames;
		const auto finish = std::chrono::steady_clock::now() + std::chrono::milliseconds(280);
		while (std::chrono::steady_clock::now() < finish) {
			MSG message{};
			if (::PeekMessageW(&message, window, 0, 0, PM_REMOVE)) ::DispatchMessageW(&message);
			else ::Sleep(5);
			::UpdateWindow(window);
		}
		EXPECT_EQ(previousChecks + 1, checks);
		EXPECT_EQ(submitted + 1, frames);
	};
	const auto click = [&](int start, int end) {
		::SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(start, 22));
		::SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(end, 22));
	};
	ASSERT_NO_FATAL_FAILURE(load(L"[Open next](Next%20%E5%90%8D.md)\n\n$x_i^2$", 1, L"Open next"));
	click(320, 320);
	click(34, 80);
	EXPECT_TRUE(opened.empty());
	click(34, 34);
	ASSERT_EQ(1u, opened.size());
	EXPECT_EQ(L"docs/Next \u540d.md", opened.front());
	ASSERT_NO_FATAL_FAILURE(load(L"[Second](https://localhost)\n\n$$\\frac{1}{2}$$", 2, L"Second"));
	EXPECT_NE(preview.SelectedText().npos, preview.SelectedText().find(L"\\frac{1}{2}"));
	EXPECT_EQ(preview.SelectedText().npos, preview.SelectedText().find(L"Open next"));
	click(34, 34);
	EXPECT_EQ(1u, opened.size());
}

TEST(MarkdownPreviewSurfaceAdapter, SliceBoundaryDoesNotInsertAnEmptyRowBeforeALink)
{
	PreviewTestHost parent;
	ASSERT_NE(nullptr, parent.handle);
	ASSERT_TRUE(::MoveWindow(parent.handle, 0, 0, 480, 900, FALSE));
	CMarkdownPreviewWnd preview;
	ASSERT_TRUE(preview.Create(parent.handle));
	preview.Layout({ 0, 0, 480, 900 }, 96);
	preview.Show(true);
	std::wstring opened;
	preview.SetWorkspaceLinkCallback([&](std::wstring path) { opened = std::move(path); });
	// Exactly 32 rows exhaust a slice. A hard break remains in the same
	// paragraph, so the final row can end both a paragraph and a slice.
	std::wstring source;
	for (int i = 0; i < 31; ++i) source += L"line  \n";
	source += L"last\n\n[Next](Next.md)";
	ParseOptions options;
	options.remoteDocumentPath = L"docs/start.md";
	ASSERT_TRUE(preview.QueueDocument(std::move(source), options, false, { 1, 0 }));
	const auto window = preview.GetHwnd();
	const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
	do {
		MSG message{};
		for (int i = 0; i < 64 && ::PeekMessageW(&message, window, 0, 0, PM_REMOVE); ++i)
			::DispatchMessageW(&message);
		preview.SelectAllText();
		if (preview.SelectedText().find(L"Next") != std::wstring::npos) break;
		::Sleep(5);
	} while (std::chrono::steady_clock::now() < until);
	ASSERT_NE(std::wstring::npos, preview.SelectedText().find(L"Next"));
	// At 96 dpi the preview uses 14 px top padding, 22 px prose line boxes
	// and one 14 px paragraph gap. Hit the actual link, not just its text.
	constexpr int y = 14 + 32 * 22 + 14 + 10;
	::SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(34, y));
	::SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(34, y));
	EXPECT_EQ(L"docs/Next.md", opened);
}

TEST(MarkdownPreviewSurfaceAdapter, OpensWithStableIdentityAndAllExplicitEpochs)
{
	MarkdownPreviewSurfaceAdapter adapter;
	ASSERT_TRUE(adapter.Open("markdown-host", true, 7, 11, 13, 17).Accepted());

	const auto snapshot = adapter.Snapshot();
	EXPECT_EQ(kMarkdownPreviewSurfaceId, snapshot.surfaceId);
	EXPECT_EQ("markdown-host", snapshot.hostId);
	EXPECT_EQ(7U, snapshot.surfaceLifetimeEpoch);
	EXPECT_EQ(11U, snapshot.layoutEpoch);
	EXPECT_EQ(13U, snapshot.deviceEpoch);
	EXPECT_EQ(17U, snapshot.contentGeneration);
	EXPECT_TRUE(snapshot.visible);
	EXPECT_EQ(EFrameSurfaceAdapterPhase::Idle, snapshot.phase);
}

TEST(MarkdownPreviewSurfaceAdapter, DoesNotPublishBeforeTheExplicitGdiBoundary)
{
	MarkdownPreviewSurfaceAdapter adapter(42);
	ASSERT_TRUE(adapter.Open("markdown-host", true).Accepted());
	ASSERT_TRUE(adapter.NotifyContent().Accepted());

	EXPECT_TRUE(adapter.HasPendingFrame());
	EXPECT_EQ(0U, adapter.Snapshot().committedRequestId);
	EXPECT_FALSE(adapter.Snapshot().hasLastGoodContent);

	const auto committed = adapter.CommitGdiFrame();
	ASSERT_TRUE(committed.has_value());
	EXPECT_EQ(2U, committed->contentGeneration);
	EXPECT_EQ(1U, committed->committedRequestId);
	EXPECT_TRUE(committed->hasLastGoodContent);
	EXPECT_FALSE(adapter.HasPendingFrame());
}

TEST(MarkdownPreviewSurfaceAdapter, StaleEpochKeepsLastGoodProjection)
{
	MarkdownPreviewSurfaceAdapter adapter(43);
	ASSERT_TRUE(adapter.Open("markdown-host", true).Accepted());
	ASSERT_TRUE(adapter.NotifyContent().Accepted());
	ASSERT_TRUE(adapter.CommitGdiFrame().has_value());
	const auto before = adapter.Snapshot();

	ASSERT_TRUE(adapter.NotifyDeviceEpoch(2).Accepted());
	EXPECT_TRUE(adapter.HasPendingFrame());
	EXPECT_TRUE(adapter.Snapshot().hasLastGoodContent);
	EXPECT_EQ(before.committedRequestId, adapter.Snapshot().committedRequestId);

	// The pending replacement is not publishable until the owner reaches the
	// next GDI boundary. The previous frame remains the observable last-good one.
	const auto replacement = adapter.CommitGdiFrame();
	ASSERT_TRUE(replacement.has_value());
	EXPECT_EQ(2U, replacement->deviceEpoch);
	EXPECT_EQ(2U, replacement->committedRequestId);
	EXPECT_TRUE(replacement->hasLastGoodContent);
}

TEST(MarkdownPreviewSurfaceAdapter, HostAndVisibilityEpochsFencePendingWork)
{
	MarkdownPreviewSurfaceAdapter adapter(44);
	ASSERT_TRUE(adapter.Open("markdown-host", true).Accepted());
	ASSERT_TRUE(adapter.NotifyContent().Accepted());
	ASSERT_TRUE(adapter.CommitGdiFrame().has_value());

	const auto oldHostEpoch = adapter.Snapshot().hostEpoch;
	ASSERT_TRUE(adapter.SetHost("secondary-markdown-host").Accepted());
	EXPECT_EQ(oldHostEpoch + 1, adapter.Snapshot().hostEpoch);
	EXPECT_EQ(1U, adapter.Snapshot().committedRequestId);
	EXPECT_TRUE(adapter.Snapshot().hasLastGoodContent);

	ASSERT_TRUE(adapter.SetVisible(false).Accepted());
	EXPECT_FALSE(adapter.Snapshot().visible);
	EXPECT_EQ(2U, adapter.Snapshot().visibilityEpoch);
	EXPECT_EQ(1U, adapter.Snapshot().committedRequestId);

	ASSERT_TRUE(adapter.NotifyLayout().Accepted());
	const auto committed = adapter.CommitGdiFrame();
	ASSERT_TRUE(committed.has_value());
	EXPECT_EQ("secondary-markdown-host", committed->hostId);
	EXPECT_FALSE(committed->visible);
	EXPECT_EQ(2U, committed->hostEpoch);
	EXPECT_EQ(2U, committed->visibilityEpoch);
}

TEST(MarkdownPreviewSurfaceAdapter, CloseIsTerminalAndReopenAdvancesLifetime)
{
	MarkdownPreviewSurfaceAdapter adapter(45);
	ASSERT_TRUE(adapter.Open("markdown-host", true).Accepted());
	ASSERT_TRUE(adapter.NotifyContent().Accepted());
	ASSERT_TRUE(adapter.Close().Accepted());
	EXPECT_EQ(EFrameSurfaceAdapterStatus::Closed, adapter.NotifyLayout().status);
	EXPECT_FALSE(adapter.CommitGdiFrame().has_value());

	ASSERT_TRUE(adapter.Open("markdown-host", true).Accepted());
	EXPECT_EQ(2U, adapter.Snapshot().surfaceLifetimeEpoch);
	EXPECT_EQ(0U, adapter.Snapshot().committedRequestId);
	EXPECT_FALSE(adapter.Snapshot().hasLastGoodContent);
}

} // namespace
} // namespace markdown
