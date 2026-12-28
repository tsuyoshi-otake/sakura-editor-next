/*! @file
 * @brief Bounded Windows evaluation of version-pinned Linux search candidates.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/development/RemoteDevelopment.h"

namespace remote {

//! UI-thread controller. Session, development and files outlive this object.
//! Poll after the remote session. Exactly one file is submitted to the native
//! worker at once. The worker never owns a session, view or publication right.
class RemoteNativeSearch final {
public:
	using Id = std::uint64_t;
	using Callback = std::function<void(RemoteSearchResults)>;
	RemoteNativeSearch(RemoteSession& session, RemoteDevelopment& development, RemoteFiles& files);
	~RemoteNativeSearch();
	RemoteNativeSearch(const RemoteNativeSearch&) = delete;
	RemoteNativeSearch& operator=(const RemoteNativeSearch&) = delete;

	Id Search(workbench::search::SearchQuery query, Callback callback);
	bool Cancel(Id id);
	void Poll();
	void Shutdown() noexcept;

	//! RemoteReplace owns the read and save. Only a successful re-evaluation
	//! can return replacement bytes. Cancelling this phase publishes nothing.
	enum class Preparation { Changed, Unchanged, Conflict, Unsupported, TooLarge, Failed };
	using Prepared = std::function<void(Preparation, std::vector<std::uint8_t>, std::size_t)>;
	[[nodiscard]] bool Prepare(std::vector<std::uint8_t> bytes, std::vector<workbench::search::SearchMatch> matches,
		std::optional<std::size_t> selected, workbench::search::SearchQuery query, Prepared receive);
	void CancelPreparation() noexcept;

private:
	class Impl;
	std::shared_ptr<Impl> m_impl;
};

} // namespace remote
