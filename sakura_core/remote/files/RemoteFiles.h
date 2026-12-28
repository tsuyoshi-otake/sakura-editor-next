/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/session/RemoteSession.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace remote {

class RemoteFileOperations;

//! Ephemeral capability, bound to a connection and an exact Linux path.
class RemoteVersion final {
public:
	[[nodiscard]] bool Empty() const noexcept { return m_token.empty(); }
	[[nodiscard]] bool Matches(const RemoteSessionSnapshot& session, std::wstring_view path) const noexcept;
	friend bool operator==(const RemoteVersion&, const RemoteVersion&) = default;
private:
	friend class RemoteFileOperations;
	friend class RemoteDevelopment;
	std::uint64_t m_epoch{};
	std::wstring m_session;
	std::wstring m_root;
	bool m_browsing{};
	std::wstring m_path;
	std::wstring m_token;
};

//! All copies of an opaque continuation share a single use.
class RemoteCursor final {
private:
	friend class RemoteFileOperations;
	RemoteVersion m_handle;
	std::shared_ptr<bool> m_consumed;
};

struct RemoteEntry {
	std::wstring path{}; // Relative to the open Linux folder. Empty denotes root.
	std::wstring name{};
	std::wstring type{}; // file, directory, symlink or other
	std::uint64_t size{};
	std::int64_t mtimeNs{};
	std::uint32_t mode{};
	std::uint64_t links{};
	RemoteVersion version{};
};

struct RemoteFileResult {
	std::uint64_t epoch{};
	std::wstring errorCode{};
	std::wstring message{};
	[[nodiscard]] bool Succeeded() const noexcept { return epoch != 0 && errorCode.empty(); }
	[[nodiscard]] bool OutcomeUnknown() const noexcept { return errorCode == L"outcome_unknown"; }
};

struct RemoteMetadata : RemoteFileResult {
	RemoteEntry entry{};
};

struct RemotePage : RemoteFileResult {
	std::vector<RemoteEntry> entries{};
	std::optional<RemoteCursor> nextCursor{};
	std::size_t unsupportedNames{};
};

struct RemoteContent : RemoteFileResult {
	std::vector<std::uint8_t> bytes{};
	RemoteVersion version{};
};

//! Only directory invalidations. No file content, version or save decision.
struct RemoteChanges : RemoteFileResult {
	std::vector<std::wstring> paths{};
};

//! UI-thread asynchronous operations. The session outlives this service. Poll
//! RemoteSession to advance. Valid callbacks run once, including inline
//! rejection (id 0). A cancelled staged upload waits for abort confirmation.
//! Call Shutdown before destroying callback targets or the underlying session.
class RemoteFiles final {
public:
	using Id = std::uint64_t;
	using MetadataCallback = std::function<void(RemoteMetadata)>;
	using PageCallback = std::function<void(RemotePage)>;
	using ContentCallback = std::function<void(RemoteContent)>;
	using ResultCallback = std::function<void(RemoteFileResult)>;
	using WatchCallback = std::function<void(RemoteChanges)>;
	static constexpr std::size_t kMaximumBytes = 256U << 20;
	static constexpr std::size_t kMaximumWatches = 128;

	explicit RemoteFiles(RemoteSession& session);
	~RemoteFiles();
	RemoteFiles(const RemoteFiles&) = delete;
	RemoteFiles& operator=(const RemoteFiles&) = delete;

	[[nodiscard]] static bool ValidPath(std::wstring_view path, bool allowRoot = false) noexcept;
	//! On explicit refresh, inspect both endpoints of uncertain publications
	//! in the current workspace. One pass, no replay, no cross-session reads.
	void InspectUnconfirmed(ResultCallback callback);
	Id Stat(std::wstring path, MetadataCallback callback);
	Id List(std::wstring path, std::optional<RemoteCursor> cursor, PageCallback callback);
	Id Read(std::wstring path, std::optional<RemoteVersion> pinned, std::size_t maximumBytes, ContentCallback callback);

	//! Replace the single Explorer subscription. Pass empty paths to stop.
	//! The callback receives hints, including one reconciliation on each new
	//! watch, or a terminal error. PollChanges issues at most one outstanding
	//! request, never a periodic directory listing. Drive it on the owner thread.
	void WatchDirectories(std::vector<std::wstring> paths, WatchCallback callback);
	void PollChanges(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

	//! nullopt creates exclusively. Existing files use the agent's optimistic
	//! version check, which is NOT the ConditionalAtomicReplace contract.
	//! On outcome_unknown, re-read and reconcile before a new user decision.
	Id Write(std::wstring path, std::optional<RemoteVersion> expected,
		std::vector<std::uint8_t> bytes, MetadataCallback callback);
	Id Mkdir(std::wstring path, MetadataCallback callback);
	Id Rename(std::wstring path, std::wstring newPath, RemoteVersion expected, MetadataCallback callback);
	//! Explicit permanent, nonrecursive deletion only.
	Id Delete(std::wstring path, RemoteVersion expected, ResultCallback callback);
	bool Cancel(Id id);
	void Shutdown() noexcept;

private:
	std::shared_ptr<RemoteFileOperations> m_operations;
};

} // namespace remote
