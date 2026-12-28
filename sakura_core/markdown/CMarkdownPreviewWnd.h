/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "cxx/WindowMessage.hpp"
#include "util/WindowTimer.h"

#include <windows.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "cxx/ResourceHolder.hpp"
#include "MarkdownCodeHighlighter.h"
#include "MarkdownParser.h"
#include "MarkdownMath.h"
#include "MarkdownInlineStyleRuns.h"
#include "MarkdownPreviewAsyncState.h"
#include "MarkdownPreviewScrollMap.h"
#include "MarkdownPreviewSurfaceAdapter.h"
#include "MarkdownPreviewWorkerRetirement.h"
#include "MermaidDiagram.h"
#include "workbench/rendering/FrameNativeSurfacePayloadAdapter.h"
#include "workbench/controls/COverlayScrollbar.h"
#include "workbench/rendering/CGdiBackBuffer.h"

namespace platform::request {
class IRequestCancellation;
}

namespace theme {
struct ThemePalette;
}

namespace markdown {

namespace detail {

//! Result of applying SVG text to an already rasterized image. Any non-complete
//! result guarantees that `destination` was left byte-for-byte unchanged.
enum class SvgTextOverlayResult : std::uint8_t {
	Completed,
	Cancelled,
	WorkBudgetExceeded,
	Failed,
};

//! Internal test seam for the bounded, transactional SVG text overlay pass.
[[nodiscard]] SvgTextOverlayResult OverlaySvgText(
	BYTE* destination, int width, int height, std::size_t destinationStride,
	std::string_view xml, double sourceWidth, double sourceHeight,
	std::size_t workPixelBudget, const std::function<bool()>& isCancelled = {}) noexcept;

} // namespace detail

class IMarkdownRemoteImageFetcher;
enum class PreviewFindResult { Found, Wrapped, NotFound, Invalid, Unavailable };
enum class PreviewFindAction { Show, Next, Previous };

//! A cached, GDI-only Markdown preview child window.
//!
//! Parsing and line wrapping happen before WM_PAINT.  Painting only consumes the
//! cached visual lines intersecting the native scroll position.
class CMarkdownPreviewWnd final {
public:
	explicit CMarkdownPreviewWnd(
		std::shared_ptr<IMarkdownRemoteImageFetcher> remoteImageFetcher = {},
		workbench::rendering::FrameSurfaceId surfaceId = kMarkdownPreviewSurfaceId) noexcept
		: m_remoteImageFetcher(std::move(remoteImageFetcher))
		, m_frameSurface(surfaceId)
		, m_nativeSurface(surfaceId)
	{
	}
	~CMarkdownPreviewWnd();

	CMarkdownPreviewWnd(const CMarkdownPreviewWnd&) = delete;
	CMarkdownPreviewWnd& operator=(const CMarkdownPreviewWnd&) = delete;

	[[nodiscard]] bool Create(cxx::WindowMessage::Handle parent);
	void Close() noexcept;
	void SetDocument(Document document);
	//! Queues one immutable UI-thread snapshot. Parsing and highlighting run only
	//! on the persistent worker; a custom window message commits the latest key.
	[[nodiscard]] bool QueueDocument(std::wstring source, ParseOptions options,
		bool truncated, PreviewRenderKey key,
		const std::shared_ptr<IMarkdownRemoteImageFetcher> workspaceImages = {});
	//! Trusted host-owned, bounded, I/O-free producer. Captures immutable values
	//! only; the existing worker owns invocation and retirement after Close.
	[[nodiscard]] bool QueuePreparedDocument(std::function<Document()> prepare, PreviewRenderKey key);
	//! Delivered on the owning UI thread after preparation commits, not from the
	//! worker. Clear before destroying an observer. No callback on stale results.
	void SetPreparationCallback(std::function<void(PreviewRenderKey, bool)> callback);
	void SetSourceTruncated(bool truncated);
	void SetPalette(const theme::ThemePalette& palette);
	void SetEditorFont(const LOGFONT& font, unsigned int dpi);
	//! Moves the preview. Transient layouts preserve the cached line layout and
	//! defer the expensive width-dependent reflow until the committed call.
	void Layout(const RECT& bounds, unsigned int dpi, bool transient = false);
	void Show(bool visible) noexcept;
	//! Changes the logical host without exposing an HWND identity to the caller.
	[[nodiscard]] workbench::rendering::FrameSurfaceAdapterResult SetFrameHost(
		std::string_view hostId) noexcept;
	using NativeSurfaceSink = workbench::rendering::FrameNativeSurfacePayloadSink;
	using NativeSurfaceTarget = workbench::rendering::FrameNativeSurfacePayloadTarget;
	using NativeSurfaceFrame = workbench::rendering::FrameNativeSurfaceFrame;
	using NativeSurfaceResult = workbench::rendering::FrameNativeSurfacePayloadResult;
	//! Installs non-blocking register/update/close/submit hooks for this
	//! physical preview surface. Runtime/GPU work remains outside the UI paint.
	void SetNativeSurfaceSink(NativeSurfaceSink sink) noexcept;
	//! Check once after a layout commit whether the owner skipped presentation.
	void SetPresentationBackpressureCheck(std::function<bool(const NativeSurfaceTarget&)> check)
	{
		m_backpressured = std::move(check);
	}
	[[nodiscard]] bool SetNativeSurfaceTarget(const NativeSurfaceTarget& target) noexcept;
	[[nodiscard]] bool SetNativeSurfaceVisible(bool visible) noexcept;
	[[nodiscard]] const std::optional<NativeSurfaceTarget>& NativeSurfaceTargetSnapshot() const noexcept
	{
		return m_nativeSurfaceTarget;
	}
	void ClearNativeSurfaceTarget() noexcept;
	void SyncNativeSurfaceSize(std::uint32_t width, std::uint32_t height) noexcept;
	//! Publishes the latest captured payload after the enclosing GDI boundary.
	[[nodiscard]] NativeSurfaceResult PublishNativeSurface() noexcept;
	//! Advances the device domain and fences all work from the previous device.
	[[nodiscard]] workbench::rendering::FrameSurfaceAdapterResult NotifyFrameDeviceEpoch(
		std::uint64_t deviceEpoch) noexcept;
	//! Commits this preview after the enclosing GDI frame has actually flushed.
	//! No paint, wait, or flush is performed by this method.
	[[nodiscard]] std::optional<workbench::rendering::FrameSurfaceAdapterSnapshot>
		CommitGdiFrame() noexcept;
	[[nodiscard]] workbench::rendering::FrameSurfaceAdapterSnapshot FrameSurfaceSnapshot() const noexcept
	{
		return m_frameSurface.Snapshot();
	}
	void RevealSourceLine(std::size_t sourceLine);
	//! Only plain workspace file links in the currently selectable layout.
	void SetWorkspaceLinkCallback(std::function<void(std::wstring)> callback)
	{
		m_workspaceLink = std::move(callback);
	}
	void SetSourceLineCallback(std::function<void(std::size_t)> callback);
	//! Selection addresses rendered Unicode text, independently of soft wrapping.
	void SelectAllText() noexcept;
	[[nodiscard]] std::wstring SelectedText() const;
	[[nodiscard]] bool CopySelection();
	[[nodiscard]] PreviewFindResult FindText(std::wstring_view query, bool previous = false, bool matchCase = false);
	void SetFindCallback(std::function<void(PreviewFindAction)> callback);
	void SetCopySink(std::function<bool(std::wstring_view)> sink);
	//! Routes native copy keys through the owning document command and feedback.
	void SetCopyCommand(std::function<void()> callback);

	[[nodiscard]] cxx::WindowMessage::Handle GetHwnd() const noexcept { return m_hWnd; }
	[[nodiscard]] bool IsCreated() const noexcept { return m_hWnd != nullptr; }
	[[nodiscard]] PreviewViewportSnapshot ViewportSnapshot() const noexcept {
		return { m_scrollY, m_maxScroll, m_lines.size(), m_layoutBuild.has_value() || m_deferredCompletion.has_value() };
	}

private:
	enum class FontKind {
		Body,
		Heading1,
		Heading2,
		Heading3,
		Heading4,
		Heading5,
		Heading6,
		Code,
	};

	enum class LineKind {
		Text,
		Quote,
		Code,
		Table,
		TableHeader,
		//! Row shading behind a table row, sized by `left`/`width`.
		TableFill,
		//! One horizontal grid rule, sized by `left`/`width`.
		TableBorderH,
		//! One vertical grid rule at `left`, as tall as the line.
		TableBorderV,
		//! A laid-out Mermaid flowchart, sized by `width`/`height`.
		Diagram,
		Image,
		Notice,
		Rule,
	};

	class Colors final {
	public:
		Colors() = default;
		explicit Colors(const theme::ThemePalette& palette);

	private:
		friend class CMarkdownPreviewWnd;
		COLORREF background = RGB(255, 255, 255);
		COLORREF codeBackground = RGB(245, 245, 245);
		COLORREF border = RGB(190, 190, 190);
		COLORREF primaryText = RGB(32, 32, 32);
		COLORREF secondaryText = RGB(96, 96, 96);
		COLORREF link = RGB(0, 102, 204);
		COLORREF selectionBackground = RGB(0, 120, 215);
		COLORREF selectionText = RGB(255, 255, 255);
	};

	//! Own only the handles created for this palette. Stock fallbacks are borrowed.
	class PaintResources final {
	public:
		void Rebuild(const Colors& colors, int ruleWidth, int thickWidth) noexcept;
		[[nodiscard]] HBRUSH Background() const noexcept;
		[[nodiscard]] HBRUSH Raised() const noexcept;
		[[nodiscard]] HBRUSH Border() const noexcept;
		[[nodiscard]] HBRUSH Arrow() const noexcept;
		[[nodiscard]] HPEN Rule() const noexcept;
		[[nodiscard]] HPEN Edge(mermaid::EdgeStyle style) const noexcept;

	private:
		using Brush = cxx::ResourceHolder<&::DeleteObject, HBRUSH>;
		using Pen = cxx::ResourceHolder<&::DeleteObject, HPEN>;
		Brush m_background{ nullptr };
		Brush m_raised{ nullptr };
		Brush m_border{ nullptr };
		Brush m_arrow{ nullptr };
		Pen m_rule{ nullptr };
		Pen m_solid{ nullptr };
		Pen m_dotted{ nullptr };
		Pen m_thick{ nullptr };
	};

	struct Equation {
		std::size_t start{};
		math::Layout layout{};
	};

	class RenderLine final : public PreviewScrollRow {
	public:
		using PreviewScrollRow::PreviewScrollRow;
		[[nodiscard]] const math::Layout* EquationAt(std::size_t start) const noexcept;

	private:
		friend class CMarkdownPreviewWnd;
		std::wstring text;
		std::vector<InlineStyleRun> styleRuns;
		int left = 0;
		int height = 0;
		FontKind font = FontKind::Body;
		LineKind kind = LineKind::Text;
		std::size_t imageIndex = std::numeric_limits<std::size_t>::max();
		std::size_t diagramIndex = std::numeric_limits<std::size_t>::max();
		int width = 0;
		std::vector<CodeHighlightToken> codeTokens;
		std::size_t textOffset = std::wstring::npos;
		std::size_t blockIndex{ std::wstring::npos };
		std::size_t blockOffset{};
		std::size_t markerLength{};
		std::vector<Equation> equations{};
		int equationBaseline{};
	};

	class CachedImage final {
		// Published and in-progress layouts can retain the same decoded pixels.
		using SharedBitmap = std::shared_ptr<std::remove_pointer_t<HBITMAP>>;
	public:
		CachedImage(const ResourceReference& resource, SharedBitmap decoded, int pixelWidth, int pixelHeight)
			: path(resource.ImageIdentity())
			, allowedRoot(resource.AllowedRoot()), bitmap(std::move(decoded))
			, width(bitmap ? pixelWidth : 0), height(bitmap ? pixelHeight : 0) {}

		[[nodiscard]] int Width() const noexcept { return width; }
		[[nodiscard]] int Height() const noexcept { return height; }
		[[nodiscard]] std::size_t Pixels() const noexcept {
			return static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
		}

		[[nodiscard]] bool Matches(const ResourceReference& resource) const noexcept
		{
			if (resource.Disposition() == ResourceDisposition::ResolvedLocal) {
				return _wcsicmp(path.c_str(), resource.ResolvedPath().c_str()) == 0
					&& _wcsicmp(allowedRoot.c_str(), resource.AllowedRoot().c_str()) == 0;
			}
			return path == resource.ImageIdentity();
		}
		[[nodiscard]] HBITMAP Handle() const noexcept { return bitmap.get(); }

	private:
		std::wstring path;
		std::wstring allowedRoot;
		SharedBitmap bitmap;
		int width;
		int height;
	};

	class WrappedTextBuildState final {
	public:
		[[nodiscard]] std::size_t Size() const noexcept;
		[[nodiscard]] wchar_t At(std::size_t offset) const noexcept;
		[[nodiscard]] std::size_t FindBreak(std::size_t offset) const noexcept;
		[[nodiscard]] std::wstring CopyRange(std::size_t offset, std::size_t length) const;
		void Advance(std::size_t next) noexcept;

	private:
		friend class CMarkdownPreviewWnd;
		// Stable document blocks are observed by view so beginning a 2 MiB
		// paragraph cannot monopolize the UI thread merely by copying it. Temporary
		// synthetic blocks opt into ownedText before the first quantum runs.
		std::wstring ownedText;
		std::wstring_view text;
		std::wstring marker;
		std::wstring_view body;
		bool segmented = false;
		std::vector<InlineStyleRun> normalizedRuns;
		const std::vector<InlineStyleRun>* preparedRuns = nullptr;
		FontKind font = FontKind::Body;
		LineKind kind = LineKind::Text;
		int left = 0;
		int availableWidth = 1;
		int continuationLeft = -1;
		int continuationWidth = 0;
		std::size_t start = 0;
		std::size_t markerLength{};
		std::size_t nextForcedBreak = std::wstring::npos;
		std::size_t sourceLine = 0;
		std::size_t codeSourceOffset = 0;
	};

	//! UI-thread-owned immutable-layout transaction.  The currently published
	//! vectors remain paintable while this staging generation advances through
	//! short message-queue slices.
	class LayoutBuildState final {
	public:
		LayoutBuildState() = default;
		LayoutBuildState(std::uint64_t revision, int width, int padding,
			std::optional<PreviewScrollAnchor> anchor, const std::vector<CachedImage>& cache, std::size_t pixels)
			: generation(revision), clientWidth(width), top(padding),
			  scrollAnchor(anchor), images(cache), decodedImagePixels(pixels) {}

		void FinishBlock() noexcept
		{
			++nextBlock;
			wrappedText.reset();
			blockTextOffset = 0;
			blockSourceLineOffset = 0;
			blockStage = 0;
		}

	private:
		friend class CMarkdownPreviewWnd;
		std::uint64_t generation = 0;
		int clientWidth = 0;
		int top = 0;
		std::size_t nextBlock = 0;
		std::size_t mathBudget{ 64U * 1024U };
		std::optional<PreviewScrollAnchor> scrollAnchor;
		std::vector<RenderLine> lines;
		std::wstring selectionText;
		std::vector<CachedImage> images;
		std::vector<mermaid::Diagram> diagrams;
		std::size_t decodedImagePixels = 0;
		std::optional<WrappedTextBuildState> wrappedText;
		std::size_t blockTextOffset = 0;
		std::size_t blockSourceLineOffset = 0;
		unsigned int blockStage = 0;
	};

	class WorkerState;
	class PreviewWorkItem final {
	public:
		PreviewWorkItem(PreviewRenderKey renderKey, std::wstring text, ParseOptions parsing, bool clipped,
			std::shared_ptr<IMarkdownRemoteImageFetcher> fetcher)
			: key(renderKey), source(std::move(text)), options(std::move(parsing)),
			  truncated(clipped), workspaceImages(std::move(fetcher)) {}
		PreviewWorkItem(PreviewRenderKey renderKey, std::function<Document()> producer)
			: key(renderKey), prepare(std::move(producer)) {}

	private:
		friend class WorkerState;
		PreviewRenderKey key;
		std::wstring source;
		ParseOptions options;
		bool truncated = false;
		std::function<Document()> prepare;
		std::shared_ptr<IMarkdownRemoteImageFetcher> workspaceImages{};
	};

	class PreviewWorkCompletion final {
	public:
		PreviewWorkCompletion(PreviewRenderKey renderKey, bool clipped)
			: key(renderKey), truncated(clipped) {}

		// A failed publication retains only the request identity. Drop even
		// partially populated resources before re-entering the scheduler lock.
		void Fail()
		{
			*this = PreviewWorkCompletion(key, truncated);
			failed = true;
		}

	private:
		friend class WorkerState;
		friend class CMarkdownPreviewWnd;
		PreviewRenderKey key;
		Document document;
		std::vector<std::optional<CodeHighlightResult>> codeHighlights;
		std::vector<std::vector<InlineStyleRun>> inlineStyleRuns;
		std::vector<CachedImage> decodedImages;
		std::size_t decodedImagePixels = 0;
		bool truncated;
		bool failed = false;
	};

	//! Worker-owned state. It outlives the native window when cancellation is
	//! slow, so the UI-side preview object never has to wait for parsing to stop.
	class WorkerState final {
	public:
		WorkerState(cxx::WindowMessage::Handle target, std::shared_ptr<IMarkdownRemoteImageFetcher> fetcher);
		[[nodiscard]] bool Queue(PreviewWorkItem work);
		void Run(std::stop_token stopToken) noexcept;
		[[nodiscard]] std::optional<PreviewWorkCompletion> TakeCompletion(std::uint64_t epoch);
		[[nodiscard]] bool IsAttached() noexcept;
		void Close() noexcept;

	private:
		[[nodiscard]] bool Prepare(const PreviewWorkItem& work, const std::stop_token& stop,
			PreviewWorkCompletion& completion);
		[[nodiscard]] bool PrepareImages(const Block& block, const PreviewWorkItem& work,
			const platform::request::IRequestCancellation& cancellation, PreviewWorkCompletion& completion);
		std::mutex m_mutex;
		std::condition_variable m_condition;
		MarkdownPreviewAsyncState m_asyncState;
		std::optional<PreviewWorkItem> m_pendingWork;
		std::optional<PreviewWorkCompletion> m_completedWork;
		bool m_completionWakePosted = false;
		cxx::WindowMessage::Handle m_completionTarget;
		std::uint64_t m_lifetimeEpoch = 1;
		const std::shared_ptr<IMarkdownRemoteImageFetcher> m_remoteImageFetcher;
	};

	//! Construct the thread last. A live worker always has a reserved join owner.
	class PreviewWorker final {
	public:
		PreviewWorker(MarkdownPreviewWorkerRetirement::Reservation reservation,
			cxx::WindowMessage::Handle target, std::shared_ptr<IMarkdownRemoteImageFetcher> fetcher);
		~PreviewWorker();
		[[nodiscard]] const std::shared_ptr<WorkerState>& State() const noexcept { return m_state; }

	private:
		MarkdownPreviewWorkerRetirement::Reservation m_retirement;
		std::shared_ptr<WorkerState> m_state;
		std::jthread m_thread;
	};

	static LRESULT CALLBACK WindowProc(cxx::WindowMessage::Handle hwnd, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);
	LRESULT HandleMessage(UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);

	void RetryBackpressuredFrame(std::uint64_t generation);
	void RebuildFonts();
	void DeleteFonts() noexcept;
	void RebuildLayout();
	void ContinueLayoutBuild();
	void CommitLayoutBuild();
	void CancelLayoutBuild() noexcept;
	void ScheduleLayoutBuildContinuation() noexcept;
	void UpdateScrollBar();
	void UpdateOverlayScrollbar();
	void ScrollTo(int position, bool notifySource = false);
	void ScrollBy(int delta, bool notifySource = true);
	void NotifySourceLineForScroll();
	void Paint(HDC dc, const RECT& paintRect);
	void DrawLine(HDC dc, const RenderLine& line, int top) const;
	void DrawSelection(HDC dc, const RenderLine& line, int top) const;
	[[nodiscard]] int TextPositionX(HDC dc, const RenderLine& line, std::size_t position) const;
	[[nodiscard]] std::size_t HitText(POINT point, std::wstring* workspacePath = nullptr) const;
	[[nodiscard]] bool HandleSelectionMessage(UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);
	void ResetTextSelection() noexcept;
	void EndTextSelection() noexcept;
	void AppendWrappedText(HDC dc, const Block& block, FontKind font, LineKind kind,
		int left, int availableWidth, int* top, int continuationLeft = -1,
		int continuationWidth = 0, const CodeHighlightResult* codeHighlight = nullptr,
		std::size_t codeSourceOffset = 0);
	static void BeginWrappedText(LayoutBuildState& build, const Block& block, FontKind font,
		LineKind kind, int left, int availableWidth, int continuationLeft = -1,
		int continuationWidth = 0, std::size_t codeSourceOffset = 0,
		bool retainText = false,
		const std::vector<InlineStyleRun>* preparedRuns = nullptr, std::wstring_view displayMarker = {});
	static void BeginWrappedTextView(LayoutBuildState& build, std::wstring_view text,
		std::size_t sourceLine, FontKind font, LineKind kind, int left,
		int availableWidth, std::size_t codeSourceOffset = 0);
	[[nodiscard]] bool ContinueWrappedText(HDC dc, LayoutBuildState& build,
		const CodeHighlightResult* codeHighlight,
		std::chrono::steady_clock::time_point deadline,
		std::size_t* remainingLineBudget);
	[[nodiscard]] std::optional<math::Layout> MeasureEquation(HDC dc, std::wstring_view source,
		bool display, LayoutBuildState& build) const;
	bool AppendDisplayEquation(HDC dc, const Block& block, int left, int width, LayoutBuildState& build);
	void DrawEquation(HDC dc, const math::Layout& equation, int left, int baseline) const;
	/*!
		@brief Lays a GFM table out as a real grid

		Cells are measured, columns are given widths, cell text wraps inside its
		own column, and the grid rules and row shading are emitted as their own
		render lines. The column-width policy follows comfy-table's dynamic
		arrangement: every column that fits its content keeps its natural width,
		and only the columns too wide for the remaining space share what is left.
	*/
	void AppendTable(HDC dc, const Block& block, int left, int availableWidth, int* top);
	/*!
		@brief Lays out a Mermaid block natively

		@retval false	The block is outside the supported flowchart subset, so
						the caller must keep its notice-plus-literal-source path
	*/
	[[nodiscard]] bool AppendMermaidDiagram(HDC dc, const Block& block, int left,
		int availableWidth, int* top);
	void DrawDiagram(HDC dc, const mermaid::Diagram& diagram, int left, int top) const;
	//! Measured width of one already-laid-out line, honouring its style runs.
	[[nodiscard]] int MeasureRenderLine(HDC dc, const RenderLine& line) const;
	void RebuildPaintResources();
	void DeleteImages() noexcept;
	static void DeleteCachedImages(std::vector<CachedImage>& images) noexcept;
	[[nodiscard]] bool QueueWork(PreviewWorkItem work);
	void CommitCompletedWork(const WorkerState* sender, std::uint64_t epoch);
	[[nodiscard]] bool AdoptPreparation(PreviewWorkCompletion&& completion);
	void NotifyPreparation(PreviewRenderKey key, bool succeeded) noexcept;
	void DetachWindow() noexcept;
	void SwapLayoutBuffers(LayoutBuildState& build) noexcept;
	[[nodiscard]] std::size_t GetOrLoadImage(const ResourceReference& resource);

	[[nodiscard]] HFONT GetFont(FontKind kind, unsigned int style = 0, bool inlineCode = false) const noexcept;
	[[nodiscard]] int GetLineHeight(HDC dc, FontKind kind) const;
	[[nodiscard]] int ScaleDip(int dip) const noexcept;

	cxx::WindowMessage::Handle m_hWnd = nullptr;
	Document m_document;
	std::wstring m_selectionText;
	std::size_t m_selectionAnchor{}, m_selectionCaret{};
	bool m_selecting{}, m_selectionAvailable{}, m_selectionContentCurrent{};
	std::function<void(PreviewFindAction)> m_findCallback;
	std::function<bool(std::wstring_view)> m_copySink;
	std::function<void()> m_copyCommand;
	LOGFONT m_editorFont{};
	unsigned int m_editorFontDpi = 96;
	unsigned int m_dpi = 96;
	bool m_hasEditorFont = false;
	bool m_sourceTruncated = false;
	Colors m_colors;
	std::array<HFONT, math::kFontSizes.size()> m_mathFonts{};
	std::array<HFONT, 16> m_bodyFonts{};
	std::array<std::array<HFONT, 16>, 6> m_headingFonts{};
	std::array<HFONT, 16> m_codeFonts{};
	PaintResources m_paint;
	std::vector<RenderLine> m_lines;
	std::vector<CachedImage> m_images;
	//! Worker-prepared image generation used to seed a new immutable layout.
	std::vector<CachedImage> m_preparedImages;
	std::size_t m_preparedImagePixels = 0;
	bool m_layoutImagesPrepared = false;
	//! Placed geometry for every natively rendered Mermaid block in this layout.
	std::vector<mermaid::Diagram> m_diagrams;
	std::size_t m_decodedImagePixels = 0;
	std::optional<LayoutBuildState> m_layoutBuild;
	std::uint64_t m_layoutGeneration = 0;
	bool m_layoutContinuationPosted = false;
	int m_contentHeight = 0;
	//! Client width used to build m_lines. Height changes never invalidate wrapping.
	int m_layoutWidth = -1;
	int m_scrollY = 0;
	int m_maxScroll = 0;
	bool m_transientLayout = false;
	bool m_suppressSizeLayout = false;
	bool m_layoutDirty = false;
	bool m_fontResourcesDirty = false;
	std::optional<std::size_t> m_revealSourceLine;
	std::optional<std::size_t> m_lastNotifiedSourceLine;
	std::function<void(std::size_t)> m_sourceLineCallback;
	std::function<void(std::wstring)> m_workspaceLink;
	std::wstring m_pressedWorkspacePath;
	std::optional<PreviewWorkCompletion> m_deferredCompletion;
	std::shared_ptr<IMarkdownRemoteImageFetcher> m_remoteImageFetcher;
	using PreparationCallback = std::function<void(PreviewRenderKey, bool)>;
	std::shared_ptr<const PreparationCallback> m_preparationCallback;
	//! Clear the UI owner before releasing any captures in pending work.
	std::unique_ptr<PreviewWorker> m_worker;
	std::vector<std::optional<CodeHighlightResult>> m_codeHighlights;
	//! Width-independent inline normalization prepared by the parser worker.
	std::vector<std::vector<InlineStyleRun>> m_inlineStyleRuns;
	//! Pure logical identity/epoch fence for this native Markdown viewport.
	MarkdownPreviewSurfaceAdapter m_frameSurface;
	workbench::rendering::FrameNativeSurfacePayloadAdapter m_nativeSurface;
	std::optional<NativeSurfaceTarget> m_nativeSurfaceTarget;
	std::function<bool(const NativeSurfaceTarget&)> m_backpressured;
	sakura::win32::WindowTimer m_presentationTimer;
	//! The shared VS Code-style overlay bar presents this window's explicit pixel model.
	workbench::controls::COverlayScrollbar m_overlayScrollbar;
	workbench::controls::OverlayScrollbarColors m_overlayColors;
	workbench::rendering::CGdiBackBuffer m_backBuffer;
};

} // namespace markdown
