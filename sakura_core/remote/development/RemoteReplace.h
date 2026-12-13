/*! @file
 * @brief Version-pinned replacement of selected Linux literal or whole-word hits.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/development/RemoteDevelopment.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace remote {

//! One pinned path after publication or a verified no-op.
class RemoteReplaceReceipt final {
public:
	RemoteReplaceReceipt(std::wstring path, RemoteVersion version, std::size_t replaced);
	[[nodiscard]] const std::wstring& Path() const noexcept { return m_path; }
	[[nodiscard]] const RemoteVersion& Version() const noexcept { return m_version; }
	[[nodiscard]] std::size_t Replaced() const noexcept { return m_replaced; }
private:
	std::wstring m_path;
	RemoteVersion m_version;
	std::size_t m_replaced;
};

struct RemoteReplaceResult : RemoteFileResult {
	//! The originating scope survives view detachment, cancellation and disconnect.
	RemoteConnectionOptions scope;
	//! Last attempted path, or the first unstarted file on cancellation between files.
	std::wstring path;
	std::size_t replaced{}; // total changed hits across completed files
	RemoteVersion version; // single-file callers
	//! In request order. On failure the current file and all later files
	//! are excluded. An unknown outcome is never a receipt.
	[[nodiscard]] std::span<const RemoteReplaceReceipt> Completed() const noexcept { return m_completed; }
	//! Append the acknowledgement for path and advance the changed-hit count together.
	void RecordConfirmed(RemoteVersion committed, std::size_t changes);
private:
	friend class RemoteReplace;
	std::vector<RemoteReplaceReceipt> m_completed;
};

//! UI-thread owner. Session and files must outlive this service. The host
//! fences editor opens and excludes files already held by an editor.
//! A valid callback runs once, including inline rejection (id 0). Route
//! terminal outcomes to the originating window even after its search view
//! closes. Shutdown before RemoteFiles or callback targets are destroyed.
class RemoteReplace final {
public:
	using Id = std::uint64_t;
	using Callback = std::function<void(RemoteReplaceResult)>;

	RemoteReplace(RemoteSession& session, RemoteFiles& files);
	~RemoteReplace();
	RemoteReplace(const RemoteReplace&) = delete;
	RemoteReplace& operator=(const RemoteReplace&) = delete;

	//! No file selects all displayed files, no match selects every displayed
	//! hit in a file. Each snapshot has to be complete and version-pinned.
	//! One consent, one transfer at a time, stop on the first failure.
	//! The progress observer receives the number of confirmed files.
	Id Replace(const RemoteSearchResults& source, std::optional<std::size_t> fileIndex,
		std::optional<std::size_t> matchIndex, workbench::search::SearchQuery query,
		bool acceptOptimisticSave, Callback callback, std::function<void(std::size_t)> progress = {});
	[[nodiscard]] bool Busy() const noexcept;
	//! A submitted commit runs to its terminal reply. Only later files can still be stopped.
	bool Cancel(Id id);
	void Shutdown() noexcept;

private:
	struct Impl;
	std::shared_ptr<Impl> m_impl;
};

} // namespace remote
