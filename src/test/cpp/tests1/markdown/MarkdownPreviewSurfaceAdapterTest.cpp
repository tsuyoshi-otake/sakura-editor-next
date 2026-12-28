/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "cxx/WindowMessage.hpp"

#include "markdown/MarkdownPreviewSurfaceAdapter.h"
#include "markdown/CMarkdownPreviewWnd.h"
#include "markdown/MarkdownRemoteImageFetcher.h"
#include "theme/CThemeService.h"

#include <gtest/gtest.h>
#include <array>
#include <atomic>
#include <future>
#include <utility>

namespace markdown {
namespace {

using workbench::rendering::EFrameSurfaceAdapterPhase;
using workbench::rendering::EFrameSurfaceAdapterStatus;

struct PreviewTestHost {
	// A fully off-screen HWND can receive an empty BeginPaint clip.
	// Keep the real child on the desktop without showing or activating UI.
	const cxx::WindowMessage::Handle handle = ::CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT,
		L"STATIC", L"", WS_POPUP, 0, 0, 480, 320, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	~PreviewTestHost() { if (handle) ::DestroyWindow(handle); }
};

template<class Ready>
bool PumpPreview(CMarkdownPreviewWnd& preview, Ready ready)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
	while (std::chrono::steady_clock::now() < deadline) {
		if (ready()) return true;
		const auto window = preview.GetHwnd();
		if (!window) return false;
		MSG message{};
		if (::PeekMessageW(&message, window, 0, 0, PM_REMOVE)) ::DispatchMessageW(&message);
		else ::Sleep(2);
	}
	return ready();
}

TEST(MarkdownPreviewSurfaceAdapter, FaultsKeepLastProjectionAndDoNotStrandTheWorker)
{
	class FaultyFetcher final : public IMarkdownRemoteImageFetcher {
	public:
		RemoteImageFetchResult Fetch(std::wstring_view, const platform::request::IRequestCancellation*) override
		{
			++m_requests;
			throw ERROR_READ_FAULT;
		}
		unsigned Requests() const noexcept { return m_requests.load(); }
	private:
		std::atomic<unsigned> m_requests{};
	};
	PreviewTestHost parent;
	const auto fetcher = std::make_shared<FaultyFetcher>();
	std::vector<std::pair<std::uint64_t, bool>> delivered;
	CMarkdownPreviewWnd preview(fetcher);
	ASSERT_TRUE(preview.Create(parent.handle));
	preview.Layout({ 0, 0, 480, 320 }, 96);
	preview.SetDocument(ParseMarkdown(L"Last good projection"));
	ASSERT_TRUE(PumpPreview(preview, [&] { return !preview.ViewportSnapshot().layoutPending; }));
	const auto rows = preview.ViewportSnapshot().renderedLines;
	ASSERT_GT(rows, 0u);
	const auto generation = preview.FrameSurfaceSnapshot().contentGeneration;
	preview.SetPreparationCallback([&](PreviewRenderKey key, bool succeeded) {
		delivered.emplace_back(key.Generation(), succeeded);
	});
	ASSERT_TRUE(preview.QueuePreparedDocument([]() -> Document { throw ERROR_INVALID_DATA; }, { 1, 0 }));
	ASSERT_TRUE(PumpPreview(preview, [&] { return delivered.size() == 1; }));
	EXPECT_EQ(generation, preview.FrameSurfaceSnapshot().contentGeneration);
	EXPECT_EQ(rows, preview.ViewportSnapshot().renderedLines);

	ASSERT_TRUE(preview.QueuePreparedDocument([] {
		return ParseMarkdown(L"![image](https://example.invalid/image.png)");
	}, { 2, 0 }));
	ASSERT_TRUE(PumpPreview(preview, [&] { return delivered.size() == 2; }));
	EXPECT_EQ(1u, fetcher->Requests());
	EXPECT_EQ(generation, preview.FrameSurfaceSnapshot().contentGeneration);
	EXPECT_EQ(rows, preview.ViewportSnapshot().renderedLines);
	ASSERT_TRUE(preview.QueuePreparedDocument([] { return ParseMarkdown(L"Recovered"); }, { 3, 0 }));
	ASSERT_TRUE(PumpPreview(preview, [&] { return delivered.size() == 3 && !preview.ViewportSnapshot().layoutPending; }));
	const std::vector<std::pair<std::uint64_t, bool>> expected{ { 1, false }, { 2, false }, { 3, true } };
	EXPECT_EQ(expected, delivered);
	preview.SelectAllText();
	EXPECT_NE(std::wstring::npos, preview.SelectedText().find(L"Recovered"));

	const auto recovered = preview.FrameSurfaceSnapshot().contentGeneration;
	preview.SetSourceTruncated(true);
	ASSERT_TRUE(PumpPreview(preview, [&] { return !preview.ViewportSnapshot().layoutPending; }));
	const auto clipped = preview.FrameSurfaceSnapshot().contentGeneration;
	EXPECT_GT(clipped, recovered);
	preview.SetSourceTruncated(true);
	EXPECT_EQ(clipped, preview.FrameSurfaceSnapshot().contentGeneration);
	preview.SelectAllText();
	EXPECT_NE(std::wstring::npos, preview.SelectedText().find(L"Preview truncated:"));
	preview.SetSourceTruncated(false);
	ASSERT_TRUE(PumpPreview(preview, [&] { return !preview.ViewportSnapshot().layoutPending; }));
	preview.SelectAllText();
	EXPECT_EQ(std::wstring::npos, preview.SelectedText().find(L"Preview truncated:"));
	EXPECT_NE(std::wstring::npos, preview.SelectedText().find(L"Recovered"));
}

TEST(MarkdownPreviewSurfaceAdapter, FailingObserverCannotCloseItsReentrantReplacement)
{
	PreviewTestHost parent;
	CMarkdownPreviewWnd preview;
	ASSERT_TRUE(preview.Create(parent.handle));
	const auto original = preview.FrameSurfaceSnapshot().surfaceLifetimeEpoch;
	unsigned notifications = 0;
	preview.SetPreparationCallback([&](PreviewRenderKey key, bool succeeded) {
		++notifications;
		EXPECT_EQ(1u, key.Generation());
		EXPECT_TRUE(succeeded);
		// A continuation for this model has already been posted to the old
		// child. The replacement must schedule and commit its own layout.
		preview.Close();
		ASSERT_TRUE(preview.Create(parent.handle));
		preview.Layout({ 0, 0, 480, 320 }, 96);
		preview.SetPreparationCallback([&](PreviewRenderKey next, bool accepted) {
			++notifications;
			EXPECT_TRUE(accepted);
			EXPECT_EQ(2u, next.Generation());
		});
		ASSERT_TRUE(preview.QueuePreparedDocument([] { return ParseMarkdown(L"Replacement"); }, { 2, 0 }));
		throw ERROR_CANCELLED;
	});
	ASSERT_TRUE(preview.QueuePreparedDocument([] { return ParseMarkdown(L"Original"); }, { 1, 0 }));
	ASSERT_TRUE(PumpPreview(preview, [&] { return notifications == 2 && !preview.ViewportSnapshot().layoutPending; }));
	EXPECT_GT(preview.FrameSurfaceSnapshot().surfaceLifetimeEpoch, original);
	preview.SelectAllText();
	EXPECT_NE(std::wstring::npos, preview.SelectedText().find(L"Replacement"));
	preview.SetCopyCommand([] { throw ERROR_INVALID_FUNCTION; });
	::SendMessageW(preview.GetHwnd(), WM_COPY, 0, 0);
	EXPECT_FALSE(preview.IsCreated());
	EXPECT_FALSE(preview.ViewportSnapshot().layoutPending);
}

TEST(MarkdownPreviewSurfaceAdapter, BrokenSvgCancellationObserverCannotPublishPartialPixels)
{
	std::array<BYTE, 64 * 32 * 4> pixels{};
	pixels.fill(0x45);
	const auto before = pixels;
	unsigned calls = 0;
	const auto status = detail::OverlaySvgText(pixels.data(), 64, 32, 64 * 4,
		R"(<svg><text x="3" y="22">Hi</text></svg>)", 64, 32, 100'000,
		[&] {
			if (++calls == 2) throw ERROR_CANCELLED;
			return false;
		});
	EXPECT_EQ(detail::SvgTextOverlayResult::Failed, status);
	EXPECT_EQ(before, pixels);
	EXPECT_EQ(2u, calls);
}

TEST(MarkdownPreviewSurfaceAdapter, PaletteReplacementReusesBrushRolesAndReleasesOwnedHandles)
{
	const auto count = [] {
		::GdiFlush();
		return ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
	};
	// Win32 can keep slots for deleted solid brushes in the process count.
	// Measure an independent full palette and verify each native handle dies.
	const auto control = [&] {
		constexpr auto palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Light);
		const auto brushes = std::array{
			::CreateSolidBrush(palette.Color(theme::ColorRole::Canvas).ToColorRef()),
			::CreateSolidBrush(palette.Color(theme::ColorRole::Raised).ToColorRef()),
			::CreateSolidBrush(palette.Color(theme::ColorRole::Border).ToColorRef()),
			::CreateSolidBrush(palette.Color(theme::ColorRole::SecondaryText).ToColorRef()),
		};
		const auto pens = std::array{
			::CreatePen(PS_SOLID, 1, palette.Color(theme::ColorRole::Border).ToColorRef()),
			::CreatePen(PS_SOLID, 1, palette.Color(theme::ColorRole::SecondaryText).ToColorRef()),
			::CreatePen(PS_DOT, 1, palette.Color(theme::ColorRole::SecondaryText).ToColorRef()),
			::CreatePen(PS_SOLID, 2, palette.Color(theme::ColorRole::SecondaryText).ToColorRef()),
		};
		const auto live = count();
		LOGPEN penData{};
		LOGBRUSH brushData{};
		for (const auto pen : pens) {
			EXPECT_EQ(sizeof(penData), ::GetObjectW(pen, sizeof(penData), &penData));
			EXPECT_TRUE(::DeleteObject(pen));
		}
		for (const auto brush : brushes) {
			EXPECT_EQ(sizeof(brushData), ::GetObjectW(brush, sizeof(brushData), &brushData));
			EXPECT_TRUE(::DeleteObject(brush));
		}
		const auto released = count();
		for (const auto pen : pens) EXPECT_EQ(0, ::GetObjectW(pen, sizeof(penData), &penData));
		for (const auto brush : brushes) EXPECT_EQ(0, ::GetObjectW(brush, sizeof(brushData), &brushData));
		return std::pair{ live, released };
	};
	const auto expected = control();
	{
		CMarkdownPreviewWnd preview;
		// No native window or font cache. Only the four brush colours and
		// four pen styles should occupy GDI handles, even after repeated swaps.
		for (int i = 0; i < 32; ++i) {
			preview.SetPalette(theme::CThemeService::PaletteFor(
				i % 2 ? theme::ThemeMode::Dark : theme::ThemeMode::Light));
			ASSERT_EQ(expected.first, count());
		}
	}
	EXPECT_EQ(expected.second, count());
	// Leaked brushes could occupy the cached slots without changing the last
	// count. Reallocate the whole control batch to prove all slots are reusable.
	EXPECT_EQ(expected, control());
}

TEST(MarkdownPreviewSurfaceAdapter, FailedAdmissionAndBlockedCloseAllowAnotherWorkerLifetime)
{
	using namespace std::chrono_literals;
	using Retirement = MarkdownPreviewWorkerRetirement;
	const auto drained = [] {
		const auto deadline = std::chrono::steady_clock::now() + 3s;
		while (Retirement::ReservedOrPendingCount() && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(5ms);
		return Retirement::ReservedOrPendingCount() == 0;
	};
	ASSERT_TRUE(drained());
	PreviewTestHost parent;
	ASSERT_NE(nullptr, parent.handle);
	CMarkdownPreviewWnd preview;
	{
		std::vector<MarkdownPreviewWorkerRetirement::Reservation> slots;
		for (std::size_t i = 0; i < workbench::WorkerRetirementService::kMaximumWorkers; ++i) {
			auto slot = Retirement::TryReserve();
			ASSERT_TRUE(slot);
			slots.push_back(std::move(*slot));
		}
		EXPECT_FALSE(preview.Create(parent.handle));
		EXPECT_EQ(nullptr, preview.GetHwnd());
		EXPECT_FALSE(preview.QueuePreparedDocument([] { return Document{}; }, { 1, 0 }));
	}

	ASSERT_TRUE(preview.Create(parent.handle));
	auto entered = std::make_shared<std::promise<void>>();
	auto running = entered->get_future();
	std::promise<void> unblock;
	auto finished = std::make_shared<std::atomic<bool>>(false);
	ASSERT_TRUE(preview.QueuePreparedDocument(
		[entered, finished, gate = unblock.get_future().share()] {
			entered->set_value();
			(void)gate.wait_for(5s);
			finished->store(true);
			return Document{};
		}, { 2, 0 }));
	ASSERT_EQ(std::future_status::ready, running.wait_for(3s));
	auto pending = std::make_shared<std::atomic<bool>>(false);
	ASSERT_TRUE(preview.QueuePreparedDocument([pending] {
		pending->store(true);
		return Document{};
	}, { 3, 0 }));
	preview.Close();
	preview.Close();
	EXPECT_FALSE(finished->load());
	EXPECT_EQ(1u, Retirement::ReservedOrPendingCount());
	EXPECT_EQ(1L, pending.use_count());
	EXPECT_FALSE(preview.QueuePreparedDocument([] { return Document{}; }, { 4, 0 }));

	ASSERT_TRUE(preview.Create(parent.handle));
	EXPECT_EQ(2u, Retirement::ReservedOrPendingCount());
	unblock.set_value();
	preview.Close();
	ASSERT_TRUE(drained());
	EXPECT_TRUE(finished->load());
	EXPECT_FALSE(pending->load());
}

TEST(MarkdownPreviewSurfaceAdapter, ChildPaintPublishesNewDocumentWithoutAnotherParentLayout)
{
	PreviewTestHost parent;
	ASSERT_NE(nullptr, parent.handle);
	ASSERT_TRUE(::SetLayeredWindowAttributes(parent.handle, 0, 0, LWA_ALPHA));
	::ShowWindow(parent.handle, SW_SHOWNOACTIVATE);
	struct Submission final {
		const std::uint64_t requestId;
		const std::uint64_t contentGeneration;
	};
	std::vector<Submission> submittedRequests;
	unsigned checks = 0;
	std::vector<std::wstring> opened;
	CMarkdownPreviewWnd preview;
	ASSERT_TRUE(preview.Create(parent.handle));
	const auto window = preview.GetHwnd();
	preview.SetNativeSurfaceSink({ [](const auto&) { return true; }, [](const auto&) { return true; },
		[](auto, auto) {}, [&](const auto& frame) {
			if (!frame || !frame->IsValid()) {
				ADD_FAILURE() << "invalid Markdown frame";
				return false;
			}
			EXPECT_EQ(kMarkdownPreviewSurfaceId, frame->surfaceId);
			if (!submittedRequests.empty()) {
				EXPECT_GT(frame->requestId, submittedRequests.back().requestId);
			}
			// The child commits its GDI frame before publishing the native payload.
			// A repaint of the previous document must not satisfy the next load.
			submittedRequests.push_back({ frame->requestId, preview.FrameSurfaceSnapshot().contentGeneration });
			return true;
		} });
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
		const auto previousGeneration = preview.FrameSurfaceSnapshot().contentGeneration;
		const auto previousChecks = checks;
		ParseOptions options;
		options.BindRemoteDocument(L"docs/start.md");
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
			if (!submittedRequests.empty() && submittedRequests.back().contentGeneration > previousGeneration
				&& submittedRequests.back().contentGeneration == preview.FrameSurfaceSnapshot().contentGeneration
				&& preview.SelectedText().find(expected) != std::wstring::npos) break;
			::Sleep(5);
		} while (std::chrono::steady_clock::now() < until);
		ASSERT_NE(std::wstring::npos, preview.SelectedText().find(expected));
		ASSERT_FALSE(submittedRequests.empty());
		ASSERT_GT(submittedRequests.back().contentGeneration, previousGeneration);
		EXPECT_EQ(preview.FrameSurfaceSnapshot().contentGeneration, submittedRequests.back().contentGeneration);
		EXPECT_NE(0U, submittedRequests.back().requestId);
		// Finish selection paints first, then exercise a busy compositor:
		// one retry, even when the check would still report backpressure.
		::UpdateWindow(window);
		const auto submitted = submittedRequests.size();
		const auto finish = std::chrono::steady_clock::now() + std::chrono::milliseconds(280);
		while (std::chrono::steady_clock::now() < finish) {
			MSG message{};
			if (::PeekMessageW(&message, window, 0, 0, PM_REMOVE)) ::DispatchMessageW(&message);
			else ::Sleep(5);
			::UpdateWindow(window);
		}
		EXPECT_EQ(previousChecks + 1, checks);
		EXPECT_EQ(submitted + 1, submittedRequests.size());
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
	options.BindRemoteDocument(L"docs/start.md");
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

	PreviewTestHost parent;
	CMarkdownPreviewWnd preview;
	ASSERT_TRUE(preview.Create(parent.handle));
	const auto originalHost = preview.FrameSurfaceSnapshot().hostEpoch;
	ASSERT_TRUE(preview.SetFrameHost("secondary-markdown-host").Accepted());
	EXPECT_EQ(originalHost + 1, preview.FrameSurfaceSnapshot().hostEpoch);
	ASSERT_TRUE(preview.SetFrameHost("secondary-markdown-host").Accepted());
	EXPECT_EQ(originalHost + 1, preview.FrameSurfaceSnapshot().hostEpoch);
	preview.Close();
	EXPECT_EQ(EFrameSurfaceAdapterStatus::Closed, preview.SetFrameHost("old-host").status);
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
