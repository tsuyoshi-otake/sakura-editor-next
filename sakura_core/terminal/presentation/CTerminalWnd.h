/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "terminal/session/TerminalSession.h"
#include "cxx/WindowMessage.hpp"
#include "TerminalClipboardPaste.h"
#include "TerminalNativeFrameBridge.h"
#include "TerminalSurfaceAdapter.h"
#include "theme/CThemeService.h"

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace terminal {

class SakuraTerminalInputAdapter;
class TerminalModel;
struct TerminalScrollbackChange;

//! Native GDI terminal viewport. It owns no session or parser.
class CTerminalWnd final {
public:
	// The renderer retains interactive input when the bounded session queue is
	// full. Returning the result makes that pressure visible instead of silently
	// losing a key, paste, mouse report, or IME commit.
	using InputSink = std::function<TerminalQueueInputResult(std::span<const std::uint8_t> bytes)>;
	using ResizeSink = std::function<void(TerminalSize size)>;
	//! Called after this native viewport becomes the focused terminal pane.
	//! The workbench owns session selection; the renderer only reports focus.
	using FocusSink = std::function<void()>;
	//! Receives only detected HTTP(S) targets after a completed Ctrl+click.
	//! Return false on launch failure; an empty override restores the OS browser.
	using LinkOpener = std::function<bool(std::wstring_view uri)>;
	using ImeResultReader = std::function<bool(cxx::WindowMessage::Handle window, std::wstring& result)>;
	//! Long press on the pane body (#415 Phase 6, fork extension). A plain left
	//! press that stays inside the system drag rectangle for
	//! kTerminalPaneLongPressMilliseconds asks `available`; false leaves the press
	//! as the ordinary selection or mouse-report gesture. When it answers true the
	//! viewport first ends its own gesture (a mouse-reporting application receives
	//! the release, a pending selection is dropped, capture is released) and then
	//! calls `grab` with the press point in screen coordinates.
	struct PaneGrabHandler final {
		std::function<bool()> available;
		std::function<void(POINT screenPoint)> grab;
	};
	using FrameSurfaceId = TerminalSurfaceAdapter::SurfaceId;
	using FrameSurfaceResult = TerminalSurfaceAdapter::Result;
	using FrameSurfaceSnapshotType = TerminalSurfaceAdapter::SnapshotType;
	using NativeFrame = workbench::rendering::FrameNativeSurfaceFrame;

	CTerminalWnd();
	explicit CTerminalWnd( ImeResultReader imeResultReader );
	explicit CTerminalWnd( FrameSurfaceId surfaceId );
	CTerminalWnd( FrameSurfaceId surfaceId, ImeResultReader imeResultReader );
	~CTerminalWnd();
	CTerminalWnd( const CTerminalWnd& ) = delete;
	CTerminalWnd& operator=( const CTerminalWnd& ) = delete;

	[[nodiscard]] bool Create( cxx::WindowMessage::Handle parent, HINSTANCE instance );
	void Layout( const RECT& bounds, unsigned int dpi );
	void SetModel( TerminalModel* model );
	void SetInputAdapter( SakuraTerminalInputAdapter* inputAdapter );
	void SetInputSink( InputSink sink );
	//! Receives the reports this viewport generates by itself rather than on the
	//! user's behalf: the focus-in/focus-out reports (DECSET 1004) that ConPTY
	//! requests at startup and consumes without forwarding to the shell. They
	//! must not count as typing at the prompt (#415). Without a report sink they
	//! take the ordinary input sink.
	void SetReportSink( InputSink sink );
	void SetResizeSink( ResizeSink sink );
	void SetFocusSink( FocusSink sink );
	void SetLinkOpener( LinkOpener opener );
	//! An empty sink selects local paste. A remote sink returns false to
	//! decline Capturing. An admitted capture receives one terminal event.
	void SetRemoteFilePasteSink( std::function<bool(TerminalRemotePaste)> sink );
	void SetRemoteInputFence( std::function<void()> sink );
	void CancelRemoteFilePaste() noexcept;
	[[nodiscard]] bool CanPasteRemoteFiles() const noexcept;
	[[nodiscard]] std::uint64_t RemoteInputRevision() const noexcept;
	//! An empty handler disables the long-press grab and disarms a pending one.
	void SetPaneGrabHandler( PaneGrabHandler handler );
	//! Timer id of the long press, for tests that elapse it without waiting.
	static constexpr UINT_PTR kPaneLongPressTimerId = 0x5347;
	//! Drops input and IME state owned by the previously bound session. This must
	//! be called before a renderer is rebound across a workspace/session boundary.
	void ResetSessionInputState() noexcept;
	void SetPalette( const theme::ThemePalette& palette );
	//! Applies one bounded-history coordinate mutation before repaint damage is
	//! mapped. A live-bottom viewport follows output; a scrolled viewport remains
	//! anchored until its retained content is actually discarded.
	void ApplyScrollbackChange( const TerminalScrollbackChange& change, bool invalidate = true );
	void InvalidateDirtyRows( const std::vector<std::size_t>& dirtyScreenRows );
	void InvalidateAll();
	//! Changes the logical frame host without tying publication to an HWND.
	[[nodiscard]] FrameSurfaceResult SetFrameHost( std::string_view hostId ) noexcept;
	//! Fences a visible/hidden transition while retaining the terminal model.
	[[nodiscard]] FrameSurfaceResult SetFrameVisible( bool visible ) noexcept;
	//! Announces one bounded model-drain publication. Bytes never pass through
	//! this surface; the terminal model remains the lossless source of truth.
	[[nodiscard]] FrameSurfaceResult NotifyFrameContent() noexcept;
	//! Announces a geometry/theme/layout boundary.
	[[nodiscard]] FrameSurfaceResult NotifyFrameLayout() noexcept;
	//! Fences a lost/recreated rendering device domain.
	[[nodiscard]] FrameSurfaceResult NotifyFrameDeviceEpoch(std::uint64_t epoch) noexcept;
	//! Commits only after the enclosing owner has reached its post-paint GDI
	//! boundary. This call does not flush GDI or wait for UI work.
	[[nodiscard]] std::optional<FrameSurfaceSnapshotType> CommitGdiFrame() noexcept;
	[[nodiscard]] FrameSurfaceSnapshotType FrameSurfaceSnapshot() const noexcept;
	[[nodiscard]] FrameSurfaceSnapshotType GetFrameSurfaceSnapshot() const noexcept;
	[[nodiscard]] FrameSurfaceId GetFrameSurfaceId() const noexcept;
	[[nodiscard]] FrameSurfaceId StableSurfaceId() const noexcept;
	[[nodiscard]] bool HasPendingFrame() const noexcept;
	//! Binds the optional frame-runtime bridge. Registration and update callbacks
	//! are UI-thread mailbox operations; native payload conversion stays on the
	//! bounded terminal worker.
	void SetNativeFrameBridge(TerminalNativeFrameBridgePtr bridge) noexcept;
	void SetNativeFrameReadySink(std::function<void()> sink) noexcept;
	[[nodiscard]] std::shared_ptr<const NativeFrame> TakeNativeFrame() noexcept;
	[[nodiscard]] bool PreTranslateMessage( MSG& message );
	void Focus();
	void Close() noexcept;

	[[nodiscard]] cxx::WindowMessage::Handle GetHwnd() const noexcept;
	[[nodiscard]] TerminalSize GetTerminalSize() const noexcept;
	[[nodiscard]] TerminalViewportDiagnosticSnapshot GetViewportDiagnostic() const noexcept;
	[[nodiscard]] bool HasSelection() const noexcept;
	//! The selected text without touching the OS clipboard: the same
	//! ExtractTerminalSelection a copy would write.  Empty when nothing is
	//! selected.  Tests use this seam so they never own the clipboard.
	[[nodiscard]] std::wstring SelectedText() const;
	[[nodiscard]] const TerminalModel* Model() const noexcept;
	[[nodiscard]] bool CopySelectionToClipboard();
	[[nodiscard]] bool PasteFromClipboard();

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace terminal
