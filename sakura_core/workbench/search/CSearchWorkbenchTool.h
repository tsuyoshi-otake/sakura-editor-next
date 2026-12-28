/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "theme/CThemeService.h"
#include "cxx/WindowMessage.hpp"
#include "workbench/IWorkbenchTool.h"
#include "workbench/rendering/FrameNativeSurfacePayloadAdapter.h"
#include "workbench/search/SearchModel.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace remote {
struct RemoteReplaceResult;
struct RemoteSearchResults;
class RemoteVersion;
class RemoteNativeSearch;
}

namespace workbench::search {

//! Every localized string the Search view renders.
//!
//! The view owns no resource ids: a pure Win32 control that loaded strings
//! itself would be a second localization path beside the composition root's.
//! Each field keeps VS Code's own English text as its fallback, so an
//! unresolved string still renders what upstream renders.
//! Switch languages as one complete catalog, including confirmation and failure text.
struct SearchViewTexts final {
	const std::wstring searchPlaceholder = L"Search";
	const std::wstring replacePlaceholder = L"Replace";
	const std::wstring toggleReplace = L"Toggle Replace";
	const std::wstring matchCase = L"Match Case";
	const std::wstring wholeWord = L"Match Whole Word";
	const std::wstring useRegex = L"Use Regular Expression";
	const std::wstring preserveCase = L"Preserve Case";
	const std::wstring replaceAll = L"Replace All";
	const std::wstring replaceOne = L"Replace";
	const std::wstring replaceInFile = L"Replace All";
	const std::wstring dismiss = L"Dismiss";
	const std::wstring noResults = L"No results found.";
	//! `{0}` matches, `{1}` files.
	const std::wstring resultSummary = L"{0} results in {1} files";
	const std::wstring searching = L"Searching...";
	const std::wstring limitHit = L"The result set only contains a subset of all matches. Narrow your search.";
	const std::wstring regexUnavailable = L"Regular expression support is unavailable.";
	const std::wstring invalidPattern = L"Invalid regular expression.";
	//! Upstream's Search welcome content when no folder is open.
	const std::wstring noWorkspace = L"You have not opened a folder in which to search.";
	const std::wstring replaceFailed = L"{0} files could not be replaced.";
	const std::wstring remoteUnavailable = L"Remote search is unavailable.";
	const std::wstring remoteUnsupported = L"Enter a search pattern of up to 128 UTF-16 units.";
	const std::wstring remoteSkipped = L"{0} entries skipped.";
	const std::wstring remoteConfirm = L"Replace {0} matches in {1}? This optimistic save checks the file version, but concurrent changes can still be overwritten.";
	const std::wstring remoteReplacing = L"Replacing in {0}...";
	const std::wstring remoteReplaced = L"Replaced {0} matches in {1}.";
	const std::wstring remoteReplaceFailed = L"Replace failed for {0}. Search again.";
	const std::wstring remoteActiveFile = L"Close {0} before replacing.";
	const std::wstring remoteUnknown = L"Save unconfirmed for {0}. Verify the file and search again.";
	const std::wstring remoteConfirmAll = L"Replace {0} matches across {1} remote files? Each optimistic save checks the version but can overwrite a concurrent change. On failure or cancellation, files already saved stay changed.";
	const std::wstring remoteProgress = L"{0} of {1} files checked. Press Esc to stop.";
	const std::wstring remoteDone = L"Replaced {0} matches in {1} files.";
	const std::wstring remotePartial = L"{0} of {1} files completed. Later files untouched.";
	const std::wstring remoteCancelling = L"Stopping after the pending save is resolved.";
	const std::wstring remoteCancelled = L"Stopped at {0}. Search again.";
	const std::wstring remoteNoChange = L"No content changed.";
	const std::wstring remoteReplaceInvalid = L"Enter a replacement of up to 4096 UTF-16 units.";
	const std::wstring remoteConflict = L"{0} changed. Search again before replacing.";
	const std::wstring remoteReplaceUnavailable = L"Remote replace is unavailable.";
};

//! All callbacks run on the owning UI thread. Rejection can complete inline.
//! Only reads are cancelled by edits. A submitted write has its own outcome.
struct SearchRemoteOperations {
	std::function<std::uint64_t(SearchQuery, std::function<void(remote::RemoteSearchResults)>)> search;
	std::function<void(std::uint64_t)> cancel;
	//! No file index selects the captured visible result set. Otherwise
	//! both indices refer to the original snapshot, independent of dismissal.
	std::function<std::uint64_t(const remote::RemoteSearchResults&, std::optional<std::size_t>,
		std::optional<std::size_t>, SearchQuery, bool, std::function<void(remote::RemoteReplaceResult)>,
		std::function<void(std::size_t)>)> replace;
	std::function<bool(std::uint64_t)> cancelReplace;
	//! An absent confirmation presenter uses the native warning, default No.
	std::function<bool(cxx::WindowMessage::Handle, std::wstring_view)> confirmReplace;
};

//! DPI-aware geometry for the native equivalent of VS Code's searchWidget.
//!
//! This is deliberately independent of HWND state so that the CSS contract
//! can be tested without creating a window.  `clientRect` is the local client
//! rectangle of the Search view; all returned rectangles use that same local
//! coordinate space.
struct SearchWidgetGeometry final {
	RECT container{};
	RECT queryBox{};
	RECT replaceBox{};
	RECT replaceAll{};
	RECT toggleReplace{};
	RECT queryEdit{};
	RECT replaceEdit{};
};

//! Calculates the Search widget layout using VS Code 1.134.0's CSS constants.
//!
//! `inputLineHeight` is the measured `TEXTMETRICW::tmHeight` of the box font,
//! which decides where the native EDIT's single text line sits inside the
//! painted 26-DIP box.  Pass zero before the font has been measured; the CSS
//! vertical padding is then used as the fallback line height.
[[nodiscard]] SearchWidgetGeometry CalculateSearchWidgetGeometry(
	const RECT& clientRect, unsigned int dpi, bool replaceVisible,
	int inputLineHeight) noexcept;

/*!
	@brief The native `workbench.view.search` ViewContainer.

	Models VS Code's Search view: one search widget (query box with Match Case,
	Match Whole Word, and Use Regular Expression toggles, plus a collapsible
	replace box with Preserve Case and Replace All) over a result tree grouped by
	file. Search runs on a worker thread; results reach the window as an
	immutable snapshot, so the rendered rows never observe a partial walk.
*/
class CSearchWorkbenchTool final : public IWorkbenchTool {
public:
	//! Opens one match: full path, 1-based line, 1-based column, match length.
	using MatchActivationCallback =
		std::function<void(std::wstring_view, std::int64_t, int, int)>;
	//! Linux relative path and the exact matched version, then 1-based UTF-16
	//! line, column and match length. A stale version cannot reopen a later file.
	using RemoteMatchActivationCallback =
		std::function<void(std::wstring_view, const remote::RemoteVersion&, std::int64_t, int, int)>;
	//! Raised after a replace pass rewrote files, so the host can reload any
	//! editor showing them. VS Code's replace goes through the text model for the
	//! same reason: a stale open document must not overwrite the new contents.
	using FilesChangedCallback = std::function<void(const std::vector<std::wstring>&)>;

	CSearchWorkbenchTool();
	~CSearchWorkbenchTool() override;
	CSearchWorkbenchTool(const CSearchWorkbenchTool&) = delete;
	CSearchWorkbenchTool& operator=(const CSearchWorkbenchTool&) = delete;

	bool Create(cxx::WindowMessage::Handle parent) override;
	void Layout(const RECT& contentRect, unsigned int dpi) override;
	void Activate() override;
	void Deactivate() override;
	bool PreTranslateMessage(MSG& message) override;
	void Close() override;

	void SetRoot(std::wstring root);
	//! Local search and replacement stay suspended until ClearRemoteRoot.
	//! A disconnected projection (epoch zero) must never search the local root.
	void SetRemoteRoot(std::uint64_t epoch, SearchRemoteOperations operations, RemoteMatchActivationCallback activate,
		std::weak_ptr<remote::RemoteNativeSearch> native);
	//! Seed a validated Grep scope without invoking the local Grep agent.
	//! True means the window accepted the request, not that results are ready.
	[[nodiscard]] bool RunRemoteGrep(std::uint64_t epoch, SearchQuery query, bool replace);
	[[nodiscard]] SearchEncoding PinnedEncoding() const noexcept;
	void ClearRemoteRoot();
	[[nodiscard]] bool IsRemote() const noexcept;
	void SetPalette(const theme::ThemePalette& palette);
	void SetTexts(SearchViewTexts texts);
	void SetMatchActivationCallback(MatchActivationCallback callback);
	void SetFilesChangedCallback(FilesChangedCallback callback);
	void SetVisible(bool visible);
	//! Re-runs the current query, which is what `workbench.action.refreshSearch` does.
	void Refresh();
	//! Focuses the query box and selects its text, as `workbench.view.search` does.
	void FocusQuery();
	//! Reveals the replace box and focuses it, as `workbench.action.replaceInFiles` does.
	void FocusReplace();
	//! Seeds the query box, e.g. from the editor's selection.
	void SetQueryText(std::wstring text);
	[[nodiscard]] cxx::WindowMessage::Handle GetHwnd() const noexcept;

	//! Installs the asynchronous native presentation boundary. The sink owns
	//! registration and GPU work; this view only publishes retained paint pixels.
	void SetNativeSurfaceSink(rendering::FrameNativeSurfacePayloadSink sink) noexcept;
	[[nodiscard]] rendering::FrameNativeSurfacePayloadResult RegisterNativeSurface(
		const rendering::FrameNativeSurfacePayloadTarget& target) noexcept;
	[[nodiscard]] rendering::FrameNativeSurfacePayloadResult UpdateNativeSurface(
		const rendering::FrameNativeSurfacePayloadTarget& target) noexcept;
	[[nodiscard]] rendering::FrameNativeSurfacePayloadResult SubmitNativeSurface(
		HDC sourceDc, const RECT& dirtyRect) noexcept;
	[[nodiscard]] rendering::FrameNativeSurfacePayloadResult CloseNativeSurface() noexcept;

	static LRESULT CALLBACK WindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);

private:
	static LRESULT CALLBACK EditSubclassProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam,
		cxx::WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR data);
	static LRESULT CALLBACK ListSubclassProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam,
		cxx::WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR data);

	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace workbench::search
