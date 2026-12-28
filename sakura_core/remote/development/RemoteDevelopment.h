/*! @file
 * @brief Linux Git and Search operations for the workbench.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/files/RemoteFiles.h"
#include "workbench/scm/GitScmModel.h"
#include "workbench/search/SearchModel.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace remote {

struct RemoteGitStatus : RemoteFileResult {
	RemoteConnectionOptions options{};
	workbench::scm::GitScmState state{};
	bool truncated{};
	bool native{};
};

struct RemoteGitDiff : RemoteFileResult {
	std::wstring path{};
	bool staged{};
	std::wstring patch{};
	bool native{};
};

//! A read-only Git object. resourceUri uses the actual resolved index or
//! commit ref, never a working-copy URI or the transient '~' selector.
struct RemoteGitRevision : RemoteFileResult {
	const std::wstring resourceUri;
	const std::wstring title;
	const std::wstring text;
};

//! Same query format as the Windows provider, with the Linux absolute
//! fsPath in both the URI and the query. Only relativePath crosses to Git.
[[nodiscard]] std::wstring RemoteGitRevisionUri(const RemoteConnectionOptions& options,
	std::wstring_view relativePath, std::wstring_view ref);

//! The optional working copy is captured on the UI thread. Its text is
//! never serialized into a Linux request or used for another path.
struct RemoteGitBuffer {
	const std::wstring uri;
	const std::wstring text;
};

struct RemoteGitSide {
	const std::wstring uri;
	const std::optional<std::wstring> ref; // absent = working file, empty = index
	const std::wstring text;
};

struct RemoteGitComparison : RemoteFileResult {
	const RemoteGitSide original;
	const RemoteGitSide modified;
};

enum class RemoteGitAction {
	Authorize, Stage, Unstage, ApplyPatch, Commit, History, Fetch, Pull, PullRebase, Sync, SyncRebase, Push,
	Branches, Checkout, CreateBranch, StashList, StashPush, StashApply, StashPop,
	Submodules, Worktrees,
};

//! The pull half of a user-approved operation is bound to the displayed
//! Linux tracking pair and the effective setting shown at confirmation.
struct RemoteGitPull {
	RemoteGitPull(std::wstring localBranch, std::wstring trackingBranch, bool useAutoStash)
		: branch(std::move(localBranch)), upstream(std::move(trackingBranch)), autoStash(useAutoStash) {}

	const std::wstring branch;
	const std::wstring upstream;
	const bool autoStash;
};

//! The epoch is captured when the user chooses a command. All paths remain
//! relative Linux paths. No shell, executable, arbitrary argv or options.
struct RemoteGitRequest {
	RemoteGitAction action{ RemoteGitAction::Authorize };
	std::uint64_t epoch{};
	std::wstring path{}; // Stage, Unstage or ApplyPatch.
	std::wstring text{}; // Patch, commit/stash message or branch name.
	int index{};       // StashApply or StashPop.
	bool reverse{};    // ApplyPatch on the staged side.
	const std::optional<RemoteGitPull> pull{};
};

struct RemoteGitResult : RemoteFileResult {
	RemoteGitAction action{ RemoteGitAction::Authorize };
	RemoteConnectionOptions scope{};
	std::wstring text{}; // Display-only output of history/list commands.
};

//! The Linux scan only nominates bounded candidates. Native word parsing
//! owns the query terms, case mapping and final range check for read and write.
class RemoteSearchWords final {
public:
	explicit RemoteSearchWords(const workbench::search::SearchQuery& query);
	[[nodiscard]] bool Empty() const noexcept { return m_terms.empty(); }
	void AddTo(RemoteObject& request) const;
	[[nodiscard]] bool Matches(std::wstring_view line, std::size_t offset, std::size_t length) const;
private:
	std::vector<std::wstring> m_terms;
	const bool m_sensitive;
};

//! Shared admission for the native Grep dialog and the Linux provider.
[[nodiscard]] bool IsValidRemoteSearchQuery(const workbench::search::SearchQuery& query) noexcept;

struct RemoteSearchResults : RemoteFileResult {
	//! fullPath is a remote URI. Never pass it to the local search/replace engine.
	workbench::search::SearchResults results{};
	//! Parallel to results.files, for an epoch-bound RemoteFiles::Read.
	std::vector<std::wstring> paths{};
	std::vector<RemoteVersion> versions{};
	std::size_t skipped{};

	//! Native hits may be zero-width or cross lines. Only replay them with
	//! the pattern and decoding policy that created this pinned result.
	void PinNativePattern(const workbench::search::SearchQuery& query) { m_nativePattern = query.PatternOnly(); }
	[[nodiscard]] const auto& NativePattern() const noexcept { return m_nativePattern; }
private:
	std::optional<workbench::search::SearchQuery> m_nativePattern;
};

//! Owner-thread API. The session must outlive this consumer. Valid callbacks
//! run once, including synchronous rejection (id 0) and cancellation. Cancel
//! revokes read delivery. Submitted Git mutations cannot be recalled. Route
//! their scoped terminal outcome to the owning window even if a view closes.
class RemoteDevelopment final {
public:
	using Id = std::uint64_t;
	explicit RemoteDevelopment(RemoteSession& session);
	~RemoteDevelopment();
	RemoteDevelopment(const RemoteDevelopment&) = delete;
	RemoteDevelopment& operator=(const RemoteDevelopment&) = delete;

	Id GitStatus(std::function<void(RemoteGitStatus)> callback);
	Id GitDiff(std::wstring relativePath, bool staged, std::function<void(RemoteGitDiff)> callback);
	//! Status/diff use an isolated snapshot by default. Capture Snapshot() by
	//! value BEFORE asking the user to authorize Linux Git config and hooks.
	//! Trust lasts for this service and verified session only, never a project.
	[[nodiscard]] bool GitAuthorized() const noexcept;
	//! Accept only a Git URI for this authorized Linux workspace. Completion
	//! reports the terminal read result, including synchronous rejection.
	Id GitRevision(std::wstring_view resourceUri, std::function<void(const RemoteGitRevision&)> callback);
	//! At least one Git URI and at most one working URI. All-or-nothing
	//! delivery under one authorized epoch, including the buffered case.
	Id GitCompare(std::wstring_view originalUri, std::wstring_view modifiedUri,
		std::optional<RemoteGitBuffer> buffer, std::function<void(const RemoteGitComparison&)> callback);
	[[nodiscard]] bool GitBusy() const noexcept;
	Id GitAuthorize(const RemoteSessionSnapshot& captured, bool userConfirmed,
		std::function<void(RemoteGitResult)> callback);
	Id GitCommand(RemoteGitRequest request, std::function<void(RemoteGitResult)> callback);
	//! Single-line literal or native word search, up to 128 UTF-16 units and 256 candidates.
	//! Linux enumerates version-pinned candidates, never executes a Windows
	//! expression. A truncated manifest may be searched but cannot authorize edits.
	using CandidateCallback = std::function<void(RemoteFileResult, std::vector<RemoteEntry>, bool, std::size_t)>;
	Id SearchCandidates(const workbench::search::SearchQuery& query, CandidateCallback callback);
	Id Search(workbench::search::SearchQuery query, std::function<void(RemoteSearchResults)> callback);
	bool Cancel(Id id);
	void Shutdown() noexcept;

private:
	struct Impl;
	std::shared_ptr<Impl> m_impl;
};

} // namespace remote
