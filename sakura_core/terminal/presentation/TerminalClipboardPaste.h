/*! @file
	@brief Terminal clipboard helpers: text write, and paste of text, dropped files, and images

	Claude Code, Codex, and Cursor CLI accept image *paths*, not raw clipboard
	bitmaps. When paste finds an image and no useful Unicode text, Sakura writes a
	PNG under the process temp directory and pastes that absolute path through the
	same bracketed-paste encoder used for text. Successful saves keep only the
	newest `kMaxRetainedTerminalPasteImages` PNGs in that folder.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "cxx/WindowMessage.hpp"
#include "remote/terminal/RemoteTransfer.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace terminal {

//! The file paste channel never doubles as a text/VT input channel. A
//! Capturing event reserves the pane binding before any worker starts.
enum class TerminalRemotePasteStatus { Capturing, Ready, Failed, TooLarge, Busy, Cancelled };

struct TerminalRemotePaste {
	TerminalRemotePasteStatus status{ TerminalRemotePasteStatus::Failed };
	std::uint64_t captureId{};
	std::uint64_t inputRevision{};
	remote::RemoteTransferRequest request{};
};

//! Cap on retained paste PNGs under `%TEMP%\\sakura-editor\\terminal-paste\\`.
inline constexpr std::size_t kMaxRetainedTerminalPasteImages = 32;

//! Quotes a Windows path for paste when it contains spaces or special shell characters.
[[nodiscard]] std::wstring FormatTerminalPastePath(std::wstring_view path);

class TerminalPasteImageEntry final {
public:
	//! Timestamps share one file clock. The path breaks ties deterministically.
	TerminalPasteImageEntry(std::wstring path, std::int64_t lastWriteTime)
		: m_path(std::move(path)), m_lastWriteTime(lastWriteTime) {}
	[[nodiscard]] bool NewerThan(const TerminalPasteImageEntry& other) const noexcept
	{
		if (m_lastWriteTime != other.m_lastWriteTime) return m_lastWriteTime > other.m_lastWriteTime;
		return m_path > other.m_path;
	}
	[[nodiscard]] std::wstring TakePath() && noexcept { return std::move(m_path); }

private:
	std::wstring m_path;
	std::int64_t m_lastWriteTime;
};

/*!
	@brief Chooses which paste images to delete after a successful save.

	Entries are sorted newest-first; everything after `keepNewest` is removed.
	`keepPath` is never selected even when the list is larger than the cap.
*/
[[nodiscard]] std::vector<std::wstring> SelectTerminalPasteImagesToRemove(
	std::vector<TerminalPasteImageEntry> entries,
	std::size_t keepNewest,
	std::wstring_view keepPath = {});

enum class TerminalPasteImageFormat { Png, DibV5, Dib };

//! Stage one image in an existing directory. The reader lends each global
//! block until the next read or return. The caller owns the returned file.
[[nodiscard]] std::optional<std::wstring> SaveTerminalPasteImage(
	const std::filesystem::path& directory,
	const std::function<HGLOBAL(TerminalPasteImageFormat)>& read);

/*!
	@brief Saves a clipboard bitmap as a PNG under `%TEMP%\\sakura-editor\\terminal-paste\\`.

	Prefers the registered `PNG` clipboard format, then `CF_DIB` / `CF_DIBV5`.
	Returns the absolute path on success. The clipboard must not already be open
	by the caller. After a successful write, older PNGs beyond
	`kMaxRetainedTerminalPasteImages` are deleted.
*/
[[nodiscard]] std::optional<std::wstring> SaveClipboardImageAsPng(cxx::WindowMessage::Handle owner);

//! Returns absolute paths from `CF_HDROP`, empty when the clipboard has no file drop.
[[nodiscard]] std::vector<std::wstring> ReadClipboardFileDropPaths(cxx::WindowMessage::Handle owner);

//! Replaces the clipboard with `text` as `CF_UNICODETEXT`. Shared by selection
//! copy and OSC 52 writes. The clipboard must not already be open by the caller.
bool WriteTerminalClipboardText(cxx::WindowMessage::Handle owner, std::wstring_view text);

} // namespace terminal
