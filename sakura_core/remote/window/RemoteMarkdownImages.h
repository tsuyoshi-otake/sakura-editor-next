/*! @file
 * @brief Hand off Linux workspace image reads to the remote session's UI thread.
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/files/RemoteFiles.h"

namespace markdown { class IMarkdownRemoteImageFetcher; }

namespace remote {

//! The session and files outlive this UI-thread owner. Each Begin retires the
//! previous render, even if the new source has the same URI. Only the returned
//! fetcher crosses threads. It never owns a window, session or file service.
class RemoteMarkdownImages final {
public:
	RemoteMarkdownImages(RemoteSession& session, RemoteFiles& files)
		: m_session(session), m_files(files) {}
	~RemoteMarkdownImages();
	RemoteMarkdownImages(const RemoteMarkdownImages&) = delete;
	RemoteMarkdownImages& operator=(const RemoteMarkdownImages&) = delete;

	[[nodiscard]] std::shared_ptr<markdown::IMarkdownRemoteImageFetcher> Begin(std::wstring_view sourceUri);
	[[nodiscard]] bool Matches(std::wstring_view sourceUri) const;
	void Poll(std::wstring_view sourceUri);
	void Reset() noexcept;

private:
	class Render;
	RemoteSession& m_session;
	RemoteFiles& m_files;
	std::shared_ptr<Render> m_render;
	std::wstring m_source;
	std::uint64_t m_epoch{};
	RemoteFiles::Id m_read{};
};

} // namespace remote
