/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "remote/development/RemoteDevelopment.h"

#include "remote/identity/RemoteIdentity.h"
#include "workbench/scm/GitDiffModel.h"
#include "agent/CSearchAgent.h"
#include "env/DLLSHAREDATA.h"
#include "util/string_ex.h"

#include <algorithm>
#include <bitset>
#include <charconv>
#include <limits>
#include <map>
#include <set>
#include <utility>

namespace remote {
namespace {

using Value = platform::serialization::JsoncValue;
constexpr std::size_t kMaxMatches = 256;

template<class T>
const T* Field(const RemoteObject& object, std::wstring_view name)
{
	const auto it = object.find(name);
	return it == object.end() ? nullptr : std::get_if<T>(&it->second.Value());
}

RemoteFileResult Outcome(const RemoteReply& reply)
{
	return { reply.epoch, reply.errorCode, reply.message };
}

RemoteFileResult Invalid(const RemoteReply& reply)
{
	return { reply.epoch, L"invalid_response", L"Invalid result from the remote workspace." };
}

bool CountStatusRows(std::string_view stream, std::size_t& rows)
{
	// The local parser tolerates partial output. For a remote snapshot every
	// advertised record must survive parsing before the previous rows can be
	// replaced. The v1 producer disables renames and ignored-file records.
	bool oid = false;
	bool head = false;
	while (!stream.empty()) {
		const auto end = stream.find('\0');
		if (!end || end == stream.npos) return false;
		const auto record = stream.substr(0, end);
		stream.remove_prefix(end + 1);
		if (record.starts_with("# branch.oid ")) oid = record.size() > 13;
		else if (record.starts_with("# branch.head ")) head = record.size() > 14;
		else if (record.starts_with("# branch.ab ")) {
			// Protect the signed ahead/behind counters in ParsePorcelainV2.
			const auto counts = record.substr(12);
			const auto separator = counts.find(" -");
			if (!counts.starts_with('+') || separator == counts.npos) return false;
			for (auto number : { counts.substr(1, separator - 1), counts.substr(separator + 2) }) {
				int value = 0;
				const auto limit = number.data() + number.size();
				const auto parsed = std::from_chars(number.data(), limit, value);
				if (parsed.ec != std::errc{} || parsed.ptr != limit || value < 0) return false;
			}
		}
		else if (record.starts_with("# ")) continue;
		else if (record.starts_with("? ") || record.starts_with("1 ") || record.starts_with("u ")) ++rows;
		else return false;
	}
	return oid && head;
}

bool Status(const RemoteObject& result, RemoteGitStatus& status)
{
	const auto* text = Field<std::wstring>(result, L"porcelain");
	const auto* truncated = Field<bool>(result, L"truncated");
	if (!text || text->empty() || !truncated) return false;
	// Reuse the workbench parser, including the two independent XY columns,
	// conflict states, detached HEAD and unborn branch semantics. Counted
	// conversion is essential for the NUL-delimited porcelain -z stream.
	const auto length = static_cast<int>(text->size());
	const auto bytes = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text->data(), length,
		nullptr, 0, nullptr, nullptr);
	if (bytes <= 0) return false;
	std::string porcelain(static_cast<std::size_t>(bytes), '\0');
	if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text->data(), length,
		porcelain.data(), bytes, nullptr, nullptr) != bytes) return false;
	std::size_t rows = 0;
	if (!CountStatusRows(porcelain, rows)) return false;
	auto state = workbench::scm::ParsePorcelainV2(porcelain);
	if (!state.IsRepository() || state.Changes().size() != rows) return false;
	const auto& changes = state.Changes();
	if (!std::all_of(changes.begin(), changes.end(), [](const auto& change) {
		return RemoteFiles::ValidPath(change.Path()) &&
			(change.OriginalPath().empty() || RemoteFiles::ValidPath(change.OriginalPath()));
	})) return false;
	status.state = std::move(state);
	status.truncated = *truncated;
	return true;
}

bool Match(const RemoteObject& hit, workbench::search::SearchMatch& match)
{
	const auto* line = Field<std::int64_t>(hit, L"line");
	const auto* column = Field<std::int64_t>(hit, L"column");
	const auto* length = Field<std::int64_t>(hit, L"length");
	const auto* preview = Field<std::wstring>(hit, L"preview");
	const auto* offset = Field<std::int64_t>(hit, L"previewOffset");
	if (!line || *line <= 0 || !length || *length <= 0 || *length > workbench::search::kSearchPreviewMaxLength ||
		!column || *column <= 0 || *column > (std::numeric_limits<int>::max)() - *length ||
		!preview || preview->size() > workbench::search::kSearchPreviewMaxLength ||
		preview->find_first_of(L"\r\n") != preview->npos || preview->find(L'\0') != preview->npos ||
		!offset || *offset < 0 || *offset >= *column ||
		*offset > static_cast<std::int64_t>(preview->size()) - *length) return false;
	const auto begin = static_cast<std::size_t>(*offset);
	const auto end = begin + static_cast<std::size_t>(*length);
	const auto first = (*preview)[begin];
	const auto last = (*preview)[end - 1];
	if ((first >= 0xdc00 && first <= 0xdfff) || (last >= 0xd800 && last <= 0xdbff)) return false;
	match = { *line, static_cast<int>(*column), static_cast<int>(*length), *preview,
		static_cast<int>(*offset), static_cast<int>(*length) };
	return true;
}

using workbench::search::SearchEncoding;
using workbench::search::SearchFileScope;

std::wstring_view EncodingName(SearchEncoding encoding) noexcept
{
	switch (encoding) {
	case SearchEncoding::Auto: return L"auto";
	case SearchEncoding::Utf8: return L"utf8";
	case SearchEncoding::Utf16LE: return L"utf16le";
	case SearchEncoding::Utf16BE: return L"utf16be";
	case SearchEncoding::Cp932: return L"cp932";
	}
	return {};
}

bool ValidMasks(const std::vector<std::wstring>& masks) noexcept
{
	return masks.size() <= 32 && std::ranges::all_of(masks, [](const auto& mask) {
		return !mask.empty() && mask.size() <= 255 && mask.find_first_of(L"\r\n/\\") == mask.npos
			&& mask.find(L'\0') == mask.npos && ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
				mask.data(), static_cast<int>(mask.size()), nullptr, 0, nullptr, nullptr) > 0;
	});
}

// Verify the requested case-sensitive POSIX scope on the receiving side.
// A '?' consumes one Unicode scalar, including a supplementary character.
bool MatchesMask(std::wstring_view name, std::wstring_view mask) noexcept
{
	const auto next = [name](std::size_t at) {
		return at + ((name[at] >= 0xd800 && name[at] <= 0xdbff) ? 2 : 1);
	};
	std::size_t i = 0, j = 0, star = mask.npos, resume = 0;
	while (i < name.size()) {
		if (j < mask.size() && mask[j] == L'*') {
			star = ++j;
			resume = i;
		} else if (j < mask.size() && mask[j] == L'?') {
			i = next(i);
			++j;
		} else if (j < mask.size() && mask[j] == name[i]) {
			++i;
			++j;
		} else if (star != mask.npos && resume < name.size()) {
			resume = next(resume);
			i = resume;
			j = star;
		} else return false;
	}
	return mask.find_first_not_of(L'*', j) == mask.npos;
}

bool InScope(std::wstring_view path, const SearchFileScope& scope)
{
	const auto& folder = scope.Folder();
	if (!folder.empty()) {
		if (!path.starts_with(folder) || path.size() <= folder.size() || path[folder.size()] != L'/') return false;
		path.remove_prefix(folder.size() + 1);
	}
	const auto matches = [](const auto& masks, std::wstring_view name) {
		return std::ranges::any_of(masks, [name](const auto& mask) { return MatchesMask(name, mask); });
	};
	for (;;) {
		const auto slash = path.find(L'/');
		const auto name = path.substr(0, slash);
		if (name == L".git") return false;
		if (slash == path.npos) return (scope.IncludeFiles().empty() || matches(scope.IncludeFiles(), name))
			&& !matches(scope.ExcludeFiles(), name);
		if (!scope.Recursive() || matches(scope.ExcludeFolders(), name)) return false;
		path.remove_prefix(slash + 1);
	}
}

bool ValidQuery(std::wstring_view text)
{
	return !text.empty() && text.size() <= 128 && text.find_first_of(L"\r\n") == text.npos &&
		text.find(L'\0') == text.npos && ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
			static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr) > 0;
}

bool Utf8Fits(std::wstring_view value, int byteLimit)
{
	if (value.empty()) return true;
	if (value.size() > static_cast<std::size_t>(byteLimit) || value.find(L'\0') != value.npos) return false;
	const int size = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
		static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
	return size > 0 && size <= byteLimit;
}

bool GitPath(std::wstring_view path)
{
	if (!RemoteFiles::ValidPath(path) || path.starts_with(L"\\\\") ||
		std::ranges::any_of(path, [](wchar_t c) { return c < 32; }) ||
		(path.size() >= 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/'))) return false;
	for (;;) {
		const auto slash = path.find(L'/');
		if (path.substr(0, slash) == L".git") return false;
		if (slash == path.npos) return true;
		path.remove_prefix(slash + 1);
	}
}

bool RevisionRef(std::wstring_view ref)
{
	if (ref.empty() || ref == L"~") return true;
	if (ref.size() > 128) return false;
	if (ref.size() == 2 && (ref[0] == L'~' || ref[0] == L':')) return ref[1] >= L'0' && ref[1] <= L'3';
	const auto base = ref.substr(0, ref.find_first_of(L"~^"));
	if (base != L"HEAD" && (base.size() < 4 || base.size() > 64 ||
		base.find_first_not_of(L"0123456789abcdefABCDEF") != base.npos)) return false;
	return ref.substr(base.size()).find_first_not_of(L"~^0123456789") == ref.npos;
}

struct RevisionTarget {
	const std::wstring relativePath;
	const std::wstring ref;
};

std::optional<RevisionTarget> ResolveRevisionTarget(
	const RemoteConnectionOptions& options, std::wstring_view resource)
{
	const auto uri = platform::uri::Uri::Parse(resource);
	if (!uri || uri.Value()->Scheme() != workbench::scm::kGitUriScheme || uri.Value()->Fragment() ||
		!uri.Value()->Query() || !uri.Value()->HasAuthority()) return std::nullopt;
	auto target = workbench::scm::ParseGitUriQuery(*uri.Value()->Query());
	if (!target || target->path != uri.Value()->Path() || !RevisionRef(target->ref)) return std::nullopt;
	// Preserve the original escaped path. Reconstructing from a decoded path
	// here would accept encoded separators and other noncanonical spellings.
	const auto file = L"vscode-remote" + std::wstring(resource.substr(
		workbench::scm::kGitUriScheme.size(), resource.find(L'?') - workbench::scm::kGitUriScheme.size()));
	auto relative = RemoteWorkspaceRelativePath(options, file);
	if (!relative || !GitPath(*relative)) return std::nullopt;
	return RevisionTarget{ std::move(*relative), std::move(target->ref) };
}

bool MatchesRevision(std::wstring_view requested, std::wstring_view resolved)
{
	return requested == L"~" ? resolved.empty() || resolved == L"HEAD" : requested == resolved;
}

struct CompareTarget {
	const std::wstring path;
	const std::optional<std::wstring> ref;
};

std::optional<CompareTarget> ComparisonTarget(const RemoteConnectionOptions& options, std::wstring_view uri)
{
	if (const auto file = RemoteWorkspaceRelativePath(options, uri); file && GitPath(*file))
		return CompareTarget{ *file, std::nullopt };
	if (const auto git = ResolveRevisionTarget(options, uri)) return CompareTarget{ git->relativePath, git->ref };
	return std::nullopt;
}

std::optional<RemoteGitSide> ComparisonSide(const RemoteConnectionOptions& options, const CompareTarget& target,
	const RemoteObject& reply, std::wstring_view textKey, std::wstring_view refKey)
{
	const auto* text = Field<std::wstring>(reply, textKey);
	if (!text || !Utf8Fits(*text, 128 << 10)) return std::nullopt;
	if (!target.ref) {
		const auto file = RemoteFileUri(options, target.path);
		if (!file || reply.contains(refKey)) return std::nullopt;
		return RemoteGitSide{ file->ToString(), std::nullopt, *text };
	}
	const auto* ref = Field<std::wstring>(reply, refKey);
	if (!ref || !MatchesRevision(*target.ref, *ref)) return std::nullopt;
	auto uri = RemoteGitRevisionUri(options, target.path, *ref);
	if (uri.empty()) return std::nullopt;
	return RemoteGitSide{ std::move(uri), *ref, *text };
}

bool BranchName(std::wstring_view name)
{
	if (!GitPath(name) || !Utf8Fits(name, 255) || name.starts_with(L'-') || name.ends_with(L'.') ||
		name == L"HEAD" || name == L"@" || name.find(L"..") != name.npos || name.find(L"@{") != name.npos ||
		name.find_first_of(L"~^:?*[\\") != name.npos ||
		std::ranges::any_of(name, [](wchar_t c) { return c <= 32 || c == 127; })) return false;
	for (;;) {
		const auto slash = name.find(L'/');
		const auto component = name.substr(0, slash);
		if (component.starts_with(L'.') || component.ends_with(L".lock")) return false;
		if (slash == name.npos) return true;
		name.remove_prefix(slash + 1);
	}
}

enum class Operation { Read, NativeProjection, Authorize, GitList, GitMutation };

struct GitInvocation {
	std::wstring method{};
	RemoteObject params{};
	Operation operation{ Operation::GitMutation };
};

bool Command(const RemoteGitRequest& request, GitInvocation& call)
{
	using Action = RemoteGitAction;
	const auto action = request.action;
	if (action == Action::Stage || action == Action::Unstage || action == Action::ApplyPatch) {
		if (!GitPath(request.path)) return false;
		call.params.emplace(L"path", Value(request.path));
	}
	else if (!request.path.empty()) return false;
	if (action != Action::ApplyPatch && request.reverse) return false;
	if (action != Action::StashApply && action != Action::StashPop && request.index) return false;
	const bool sync = action == Action::Sync || action == Action::SyncRebase;
	const bool rebase = action == Action::PullRebase || action == Action::SyncRebase;
	if (request.pull) {
		const auto& target = *request.pull;
		if ((!sync && !rebase && action != Action::Pull) || !BranchName(target.branch) ||
			!BranchName(target.upstream) || !request.text.empty()) return false;
		call.params.emplace(L"branch", Value(target.branch));
		call.params.emplace(L"upstream", Value(target.upstream));
		call.params.emplace(L"rebase", Value(rebase));
		call.params.emplace(L"autoStash", Value(target.autoStash));
	}
	else if (sync || rebase) return false;
	switch (action) {
	case Action::Authorize:
		return false; // Only GitAuthorize receives the captured consent scope.
	case Action::Stage: call.method = L"gitStage"; break;
	case Action::Unstage: call.method = L"gitUnstage"; break;
	case Action::ApplyPatch:
		if (!Utf8Fits(request.text, 128 << 10) || !request.text.starts_with(L"diff --git ") ||
			request.text.find(L"\n@@ ") == request.text.npos) return false;
		call.method = L"gitApplyPatch";
		call.params.emplace(L"patch", Value(request.text));
		call.params.emplace(L"reverse", Value(request.reverse));
		return true;
	case Action::Commit:
		if (request.text.find_first_not_of(L" \t\r\n") == request.text.npos || !Utf8Fits(request.text, 8192)) return false;
		call.method = L"gitCommit";
		call.params.emplace(L"message", Value(request.text));
		return true;
	case Action::Fetch: call.method = L"gitFetch"; break;
	case Action::Pull:
	case Action::PullRebase: call.method = L"gitPull"; break;
	case Action::Sync:
	case Action::SyncRebase: call.method = L"gitSync"; break;
	case Action::Push: call.method = L"gitPush"; break;
	case Action::Checkout:
	case Action::CreateBranch:
		if (!BranchName(request.text)) return false;
		call.method = L"gitBranch";
		call.params.emplace(L"name", Value(request.text));
		call.params.emplace(L"create", Value(action == Action::CreateBranch));
		return true;
	case Action::StashPush:
		if (!Utf8Fits(request.text, 8192)) return false;
		call.method = L"gitStash";
		call.params.emplace(L"action", Value(std::wstring(L"push")));
		if (!request.text.empty()) call.params.emplace(L"message", Value(request.text));
		return true;
	case Action::StashApply:
	case Action::StashPop:
		if (request.index < 0 || request.index > 9999) return false;
		call.method = L"gitStash";
		call.params.emplace(L"action", Value(std::wstring(action == Action::StashApply ? L"apply" : L"pop")));
		call.params.emplace(L"index", Value(static_cast<std::int64_t>(request.index)));
		break;
	case Action::History: call.method = L"gitHistory"; call.operation = Operation::GitList; break;
	case Action::Branches: call.method = L"gitBranches"; call.operation = Operation::GitList; break;
	case Action::StashList: call.method = L"gitStashList"; call.operation = Operation::GitList; break;
	case Action::Submodules: call.method = L"gitSubmodules"; call.operation = Operation::GitList; break;
	case Action::Worktrees: call.method = L"gitWorktrees"; call.operation = Operation::GitList; break;
	default: return false;
	}
	return request.text.empty();
}

} // namespace

struct RemoteDevelopment::Impl final : std::enable_shared_from_this<Impl> {
	explicit Impl(RemoteSession& owner) : session(owner) {}
	using Completion = std::function<void(RemoteReply)>;
	struct Pending {
		Pending(std::uint64_t generation, std::wstring session, Operation request, Completion callback)
			: epoch(generation), sessionId(std::move(session)), operation(request), complete(std::move(callback)) {}
	private:
		friend struct Impl;
		friend class RemoteDevelopment;
		const std::uint64_t epoch{};
		std::wstring sessionId;
		const Operation operation;
		Completion complete;
	};

	bool Authorized() const noexcept
	{
		const auto& current = session.Snapshot();
		return !closed && session.IsConnected() && authorizedEpoch && authorizedEpoch == current.epoch &&
			authorizedSession == current.sessionId && authorizedRoot == current.canonicalPath;
	}

	bool GitBusy() const noexcept
	{
		return std::ranges::any_of(pending, [](const auto& pair) {
			const auto kind = pair.second.operation;
			return kind == Operation::Authorize || kind == Operation::GitList || kind == Operation::GitMutation;
		});
	}

	Id Start(std::wstring method, RemoteObject params, Completion complete, std::wstring validationError = {},
		Operation operation = Operation::Read)
	{
		const auto& snapshot = session.Snapshot();
		const auto reject = [&](std::wstring code, std::wstring message) -> Id {
			complete({ snapshot.epoch, 0, {}, std::move(code), std::move(message) });
			return 0;
		};
		if (closed) return reject(L"cancelled", L"The remote development service has stopped.");
		if (!session.IsConnected()) return reject(L"disconnected", L"Open a Linux workspace first.");
		if (!validationError.empty()) return reject(std::move(validationError), L"Unsupported or invalid remote request.");
		if (operation != Operation::Read && GitBusy()) {
			return reject(L"busy", L"A Linux Git command is already pending.");
		}
		if (!session.CanSend(method)) return reject(L"unsupported", L"The remote agent does not offer this operation.");
		if (next == (std::numeric_limits<Id>::max)()) return reject(L"busy", L"Remote request ids exhausted.");
		const auto id = ++next;
		pending.emplace(id, Pending{ snapshot.epoch, snapshot.sessionId, operation, std::move(complete) });
		auto receive = [weak = weak_from_this(), id](RemoteReply reply) {
			if (auto self = weak.lock()) self->Finish(id, std::move(reply));
		};
		const bool sent = operation == Operation::Read
			? session.Send(std::move(method), std::move(params), std::move(receive))
			: session.SendGit(std::move(method), std::move(params), std::move(receive));
		if (!sent) {
			Finish(id, { snapshot.epoch, 0, {}, L"busy", L"The remote queue is unavailable." });
			return 0;
		}
		return id;
	}

	void Finish(Id id, RemoteReply reply)
	{
		auto node = pending.extract(id);
		if (node.empty()) return; // Cancellation already delivered the terminal outcome.
		auto& op = node.mapped();
		const auto& now = session.Snapshot();
		// A completed ACK belongs to the original action even when Disconnect
		// delivers it after marking the session Closing. Never turn a confirmed
		// mutation into a retryable disconnect, or accept a different epoch.
		if (op.operation == Operation::GitMutation) {
			if (reply.epoch != op.epoch || (reply.Succeeded() && !reply.result.empty())) {
				reply = { op.epoch, reply.id, {}, L"outcome_unknown", L"Inspect the Linux repository before continuing." };
			}
			if (reply.errorCode == L"outcome_unknown" && authorizedEpoch == op.epoch) authorizedEpoch = 0;
		}
		else if (reply.Succeeded() && (!session.IsConnected() || reply.epoch != op.epoch ||
			now.epoch != op.epoch || now.sessionId != op.sessionId)) {
			reply = { op.epoch, reply.id, {}, L"disconnected", L"The remote workspace changed." };
		}
		if (reply.errorCode == L"authorization_required") reply.errorCode = L"trust_required";
		if (op.epoch == authorizedEpoch && (reply.errorCode == L"trust_required" ||
			reply.errorCode == L"stale_session" || reply.errorCode == L"not_repository")) authorizedEpoch = 0;
		/* A detached view cannot prevent delivery of other terminal outcomes. */
		(void)platform::foundation::CallbackBoundary::Try([&] { op.complete(std::move(reply)); });
	}

	bool Cancel(Id id)
	{
		const auto it = pending.find(id);
		if (it == pending.end() || it->second.operation == Operation::GitMutation) return false;
		Finish(id, { it->second.epoch, 0, {}, L"cancelled", L"Remote request cancelled." });
		return true;
	}

	RemoteSession& session;
	std::uint64_t authorizedEpoch{};
private:
	friend class RemoteDevelopment;
	std::wstring authorizedSession;
	std::wstring authorizedRoot;
	Id next = 0;
	std::map<Id, Pending> pending;
	bool closed = false;
};

RemoteDevelopment::RemoteDevelopment(RemoteSession& session) : m_impl(std::make_shared<Impl>(session)) {}
RemoteDevelopment::~RemoteDevelopment() { Shutdown(); }

bool RemoteDevelopment::GitAuthorized() const noexcept { return m_impl->Authorized(); }
bool RemoteDevelopment::GitBusy() const noexcept { return m_impl->GitBusy(); }

RemoteDevelopment::Id RemoteDevelopment::GitAuthorize(const RemoteSessionSnapshot& captured, bool userConfirmed,
	std::function<void(RemoteGitResult)> callback)
{
	if (!callback) return 0;
	auto self = m_impl;
	const auto& current = self->session.Snapshot();
	std::wstring validation;
	RemoteObject params;
	if (!userConfirmed) validation = L"trust_required";
	else if (captured.epoch != current.epoch || captured.sessionId != current.sessionId ||
		captured.browsing || current.browsing) validation = L"stale_session";
	else {
		const auto binding = BuildRemoteProjectIdentity(captured);
		if (!binding || !MatchesRemoteReconnect(*binding, current)) validation = L"stale_session";
		else {
			params.emplace(L"sessionId", Value(current.sessionId));
			params.emplace(L"path", Value(current.canonicalPath));
			// Preserve exact integer/string device and inode representations.
			params.emplace(L"device", current.folder.at(L"device"));
			params.emplace(L"inode", current.folder.at(L"inode"));
		}
	}
	return self->Start(L"gitAuthorize", std::move(params),
		[owner = self.get(), options = current.options, callback = std::move(callback)](RemoteReply reply) {
			RemoteGitResult result;
			static_cast<RemoteFileResult&>(result) = Outcome(reply);
			result.action = RemoteGitAction::Authorize;
			result.scope = options;
			if (reply.Succeeded()) {
				const auto* granted = Field<bool>(reply.result, L"authorized");
				if (!granted || !*granted || reply.result.size() != 1) {
					static_cast<RemoteFileResult&>(result) = Invalid(reply);
				}
				else {
					const auto& scope = owner->session.Snapshot();
					owner->authorizedSession = scope.sessionId;
					owner->authorizedRoot = scope.canonicalPath;
					owner->authorizedEpoch = reply.epoch;
				}
			}
			callback(std::move(result));
		}, std::move(validation), Operation::Authorize);
}

RemoteDevelopment::Id RemoteDevelopment::GitCommand(RemoteGitRequest request,
	std::function<void(RemoteGitResult)> callback)
{
	if (!callback) return 0;
	auto self = m_impl;
	const auto& current = self->session.Snapshot();
	std::wstring validation;
	GitInvocation call;
	if (!request.epoch || request.epoch != current.epoch) validation = L"stale_session";
	else if (!self->Authorized()) validation = L"trust_required";
	else if (!Command(request, call)) validation = L"invalid_params";
	return self->Start(std::move(call.method), std::move(call.params),
		[options = current.options, action = request.action, list = call.operation == Operation::GitList,
			callback = std::move(callback)](RemoteReply reply) {
			RemoteGitResult result;
			static_cast<RemoteFileResult&>(result) = Outcome(reply);
			result.scope = options;
			result.action = action;
			if (reply.Succeeded() && list) {
				const auto* text = Field<std::wstring>(reply.result, L"text");
				if (!text || reply.result.size() != 1 || !Utf8Fits(*text, 128 << 10)) {
					static_cast<RemoteFileResult&>(result) = Invalid(reply);
				}
				else result.text = *text;
			}
			callback(std::move(result));
		}, std::move(validation), call.operation);
}

std::wstring RemoteGitRevisionUri(const RemoteConnectionOptions& options,
	std::wstring_view relativePath, std::wstring_view ref)
{
	if (!GitPath(relativePath) || !RevisionRef(ref)) return {};
	const auto file = RemoteFileUri(options, relativePath);
	if (!file) return {};
	auto query = workbench::scm::BuildGitUriQuery({ file->Path(), std::wstring(ref) });
	if (query.empty()) return {};
	const auto git = platform::uri::Uri::FromComponents(std::wstring(workbench::scm::kGitUriScheme),
		file->Authority(), file->Path(), std::move(query), std::nullopt, true);
	return git ? git.Value()->ToString() : std::wstring{};
}

RemoteDevelopment::Id RemoteDevelopment::GitRevision(std::wstring_view resourceUri,
	std::function<void(const RemoteGitRevision&)> callback)
{
	if (!callback) return 0;
	auto self = m_impl;
	const auto& options = self->session.Snapshot().options;
	auto target = ResolveRevisionTarget(options, resourceUri);
	RemoteObject params;
	std::wstring error;
	if (!target) error = L"invalid_params";
	else if (!self->Authorized()) error = L"trust_required";
	else params = { { L"path", Value(target->relativePath) }, { L"ref", Value(target->ref) } };
	return self->Start(L"gitRevision", std::move(params), [options, target = std::move(target),
		callback = std::move(callback)](RemoteReply reply) {
		if (!reply.Succeeded()) return callback({ Outcome(reply) });
		const auto* text = Field<std::wstring>(reply.result, L"text");
		const auto* ref = Field<std::wstring>(reply.result, L"ref");
		if (!target || !ref || !text || !Utf8Fits(*text, 128 << 10)) return callback({ Invalid(reply) });
		if (!MatchesRevision(target->ref, *ref)) return callback({ Invalid(reply) });
		auto uri = RemoteGitRevisionUri(options, target->relativePath, *ref);
		if (uri.empty()) return callback({ Invalid(reply) });
		auto title = target->relativePath.substr(target->relativePath.rfind(L'/') + 1);
		title.append(L" (").append(ref->empty() ? L"Index" : *ref).append(L")");
		callback({ Outcome(reply), std::move(uri), std::move(title), *text });
	}, std::move(error), Operation::GitList);
}

RemoteDevelopment::Id RemoteDevelopment::GitCompare(std::wstring_view originalUri, std::wstring_view modifiedUri,
	std::optional<RemoteGitBuffer> buffer, std::function<void(const RemoteGitComparison&)> callback)
{
	if (!callback) return 0;
	auto self = m_impl;
	const auto& options = self->session.Snapshot().options;
	const auto left = ComparisonTarget(options, originalUri);
	const auto right = ComparisonTarget(options, modifiedUri);
	RemoteObject params;
	std::wstring error;
	if (!left || !right || (!left->ref && !right->ref)) error = L"invalid_params";
	else if (!self->Authorized()) error = L"trust_required";
	else if (buffer) {
		// The open document is authoritative. Do not even read a potentially
		// deleted or replaced working file while comparing unsaved edits.
		const auto& git = left->ref ? *left : *right;
		if ((left->ref && right->ref) || buffer->uri != (left->ref ? modifiedUri : originalUri))
			error = L"invalid_params";
		else if (!Utf8Fits(buffer->text, 128 << 10)) error = L"too_large";
		else params = { { L"path", Value(git.path) }, { L"ref", Value(*git.ref) } };
	}
	else {
		params = { { L"originalPath", Value(left->path) }, { L"modifiedPath", Value(right->path) } };
		if (left->ref) params.emplace(L"originalRef", Value(*left->ref));
		if (right->ref) params.emplace(L"modifiedRef", Value(*right->ref));
	}
	const auto method = buffer ? L"gitRevision" : L"gitCompare";
	return self->Start(method, std::move(params),
		[options, left, right, buffer = std::move(buffer), callback = std::move(callback)](RemoteReply reply) {
			if (!reply.Succeeded()) return callback({ Outcome(reply) });
			if (!left || !right) return callback({ Invalid(reply) });
			if (buffer) {
				const auto git = ComparisonSide(options, left->ref ? *left : *right, reply.result, L"text", L"ref");
				if (!git || reply.result.size() != 2) return callback({ Invalid(reply) });
				RemoteGitSide working{ buffer->uri, std::nullopt, buffer->text };
				return callback({ Outcome(reply), left->ref ? *git : working, left->ref ? working : *git });
			}
			const auto a = ComparisonSide(options, *left, reply.result, L"original", L"originalRef");
			const auto b = ComparisonSide(options, *right, reply.result, L"modified", L"modifiedRef");
			if (!a || !b || reply.result.size() != 2u + left->ref.has_value() + right->ref.has_value())
				return callback({ Invalid(reply) });
			callback({ Outcome(reply), *a, *b });
		}, std::move(error), Operation::GitList);
}

RemoteDevelopment::Id RemoteDevelopment::GitStatus(std::function<void(RemoteGitStatus)> callback)
{
	if (!callback) return 0;
	auto self = m_impl;
	const bool native = self->Authorized();
	RemoteObject params;
	if (native) params.emplace(L"native", Value(true));
	return self->Start(L"gitStatus", std::move(params), [options = self->session.Snapshot().options, native,
		callback = std::move(callback)](RemoteReply reply) {
		RemoteGitStatus result;
		result.native = native;
		static_cast<RemoteFileResult&>(result) = Outcome(reply);
		if (reply.Succeeded()) {
			if (Status(reply.result, result)) result.options = options;
			else static_cast<RemoteFileResult&>(result) = Invalid(reply);
		}
		callback(std::move(result));
	}, {}, native ? Operation::NativeProjection : Operation::Read);
}

RemoteDevelopment::Id RemoteDevelopment::GitDiff(std::wstring relativePath, bool staged,
	std::function<void(RemoteGitDiff)> callback)
{
	if (!callback) return 0;
	auto self = m_impl;
	const bool valid = GitPath(relativePath);
	const bool native = self->Authorized();
	RemoteObject params{ { L"path", Value(relativePath) }, { L"staged", Value(staged) } };
	if (native) params.emplace(L"native", Value(true));
	return self->Start(L"gitDiff", std::move(params), [path = std::move(relativePath), staged, native,
		callback = std::move(callback)](RemoteReply reply) {
		RemoteGitDiff result;
		result.native = native;
		result.path = path;
		result.staged = staged;
		static_cast<RemoteFileResult&>(result) = Outcome(reply);
		if (reply.Succeeded()) {
			const auto* patch = Field<std::wstring>(reply.result, L"patch");
			if (!patch || !Utf8Fits(*patch, 128 << 10)) static_cast<RemoteFileResult&>(result) = Invalid(reply);
			else result.patch = *patch;
		}
		callback(std::move(result));
	}, valid ? L"" : L"invalid_params", native ? Operation::NativeProjection : Operation::Read);
}

RemoteSearchWords::RemoteSearchWords(const workbench::search::SearchQuery& query)
	: m_sensitive(query.MatchCase())
{
	// The native word parser consults the current editor profile and font
	// metrics. A headless service without that profile cannot infer them.
	if (!query.WholeWord() || query.UseRegex() || !ValidQuery(query.Text()) || !GetDllShareDataPtr()) return;
	std::vector<std::pair<const wchar_t*, CLogicInt>> terms;
	CSearchAgent::CreateWordList(terms, query.Text().c_str(), static_cast<int>(query.Text().size()));
	m_terms.reserve(terms.size());
	for (const auto& [text, length] : terms) m_terms.emplace_back(text, static_cast<int>(length));
}

void RemoteSearchWords::AddTo(RemoteObject& request) const
{
	Value::Array terms;
	std::bitset<65536> folded;
	for (const auto& word : m_terms) {
		terms.emplace_back(word);
		if (!m_sensitive) {
			for (wchar_t c : word) folded.set(static_cast<wchar_t>(skr_towlower(c)));
		}
	}
	request.emplace(L"words", Value(std::move(terms)));
	if (m_sensitive) return;
	// wmemicmp folds one UTF-16 unit at a time. Only transmit mappings
	// capable of matching the requested terms, without Python re.IGNORECASE.
	std::wstring pairs;
	for (int c = 1; c <= 0xffff; ++c) {
		if (c >= 0xd800 && c <= 0xdfff) continue;
		const auto lower = static_cast<wchar_t>(skr_towlower(c));
		if (lower != c && folded.test(lower)) {
			pairs.push_back(static_cast<wchar_t>(c));
			pairs.push_back(lower);
		}
	}
	if (!pairs.empty()) request.emplace(L"foldPairs", Value(std::move(pairs)));
}

bool RemoteSearchWords::Matches(std::wstring_view line, std::size_t offset, std::size_t length) const
{
	if (!GetDllShareDataPtr() || offset >= line.size() || !length || length > line.size() - offset) return false;
	// Include the adjacent character and its potential variation selector.
	// SearchStringWord may scan ahead when the candidate is inside a word.
	// A different position is never an acceptable substitute.
	const auto end = (std::min)(line.size(), offset + length + 4);
	std::vector<std::pair<const wchar_t*, CLogicInt>> terms;
	for (const auto& term : m_terms) {
		if (term.size() == length) terms.emplace_back(term.data(), CLogicInt(static_cast<int>(length)));
	}
	if (terms.empty()) return false;
	int foundLength = 0;
	const auto* found = CSearchAgent::SearchStringWord(line.data(), static_cast<int>(end),
		static_cast<int>(offset), terms, m_sensitive, &foundLength);
	return found == line.data() + offset && foundLength == static_cast<int>(length);
}

bool IsValidRemoteSearchQuery(const workbench::search::SearchQuery& query) noexcept
{
	const auto validText = [](const std::wstring& text, std::size_t limit) noexcept {
		return text.size() <= limit && text.find(L'\0') == text.npos &&
			(text.empty() || ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
				static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr) > 0);
	};
	if (query.Text().empty() || !validText(query.Text(), 128) || !validText(query.ReplaceText(), 4096)
		|| EncodingName(query.Encoding()).empty()) return false;
	if (!query.FileScope()) return true;
	const auto& scope = *query.FileScope();
	std::wstring_view folder = scope.Folder();
	if (!RemoteFiles::ValidPath(folder, true) || !ValidMasks(scope.IncludeFiles())
		|| !ValidMasks(scope.ExcludeFiles()) || !ValidMasks(scope.ExcludeFolders())) return false;
	while (!folder.empty()) {
		const auto slash = folder.find(L'/');
		if (folder.substr(0, slash) == L".git") return false;
		if (slash == folder.npos) break;
		folder.remove_prefix(slash + 1);
	}
	return true;
}

RemoteDevelopment::Id RemoteDevelopment::SearchCandidates(const workbench::search::SearchQuery& query,
	CandidateCallback callback)
{
	if (!callback) return 0;
	const auto self = m_impl;
	if (!IsValidRemoteSearchQuery(query) || !query.ReplaceText().empty() || query.PreserveCase()) {
		callback({ self->session.Snapshot().epoch, L"invalid_params", L"Invalid native search." }, {}, false, 0);
		return 0;
	}
	const auto masks = [](const std::vector<std::wstring>& items) {
		// Masks cannot contain CR/LF. Keep the v1 search envelope flat.
		std::wstring list;
		for (const auto& item : items) {
			if (!list.empty()) list.push_back(L'\n');
			list += item;
		}
		return Value(std::move(list));
	};
	auto scope = query.FileScope().value_or(SearchFileScope({}, {}, {}, {}, true));
	RemoteObject params{
		{ L"mode", Value(std::wstring(L"nativeCandidates")) },
		{ L"encoding", Value(std::wstring(EncodingName(query.Encoding()))) },
		{ L"folder", Value(scope.Folder()) }, { L"recursive", Value(scope.Recursive()) },
		{ L"include", masks(scope.IncludeFiles()) }, { L"exclude", masks(scope.ExcludeFiles()) },
		{ L"excludeFolders", masks(scope.ExcludeFolders()) }
	};
	return self->Start(L"search", std::move(params), [owner = &self->session, scope = std::move(scope),
		callback = std::move(callback)](RemoteReply reply) {
		std::vector<RemoteEntry> files;
		const auto* listed = Field<Value::Array>(reply.result, L"files");
		const auto* partial = Field<bool>(reply.result, L"truncated");
		const auto* skipped = Field<std::int64_t>(reply.result, L"skipped");
		const auto decode = [&]() -> bool {
			if (!listed || listed->size() > 16384 || !partial || !skipped || *skipped < 0 || *skipped > 16384)
				return false;
			const auto& session = owner->Snapshot();
			std::set<std::wstring_view> unique;
			std::int64_t available = 64 << 20;
			files.reserve(listed->size());
			for (const auto& value : *listed) {
				const auto* object = std::get_if<RemoteObject>(&value.Value());
				if (!object) return false;
				const auto* path = Field<std::wstring>(*object, L"path");
				const auto* token = Field<std::wstring>(*object, L"version");
				const auto* size = Field<std::int64_t>(*object, L"size");
				if (!path || !RemoteFiles::ValidPath(*path) || !InScope(*path, scope) || !unique.insert(*path).second
					|| !token || token->size() != 64 || token->find_first_not_of(L"0123456789abcdef") != token->npos
					|| !size || *size < 0 || *size > (2 << 20) || *size > available) return false;
				available -= *size;
				auto& entry = files.emplace_back();
				entry.path = *path;
				entry.size = static_cast<std::uint64_t>(*size);
				entry.type = L"file";
				entry.version.m_root = session.canonicalPath;
				entry.version.m_session = session.sessionId;
				entry.version.m_epoch = session.epoch;
				entry.version.m_path = *path;
				entry.version.m_token = *token;
			}
			return true;
		};
		if (!reply.Succeeded()) return callback(Outcome(reply), {}, false, 0);
		bool valid = false;
		if (!platform::foundation::CallbackBoundary::Try([&] { valid = decode(); }) || !valid)
			return callback(Invalid(reply), {}, false, 0);
		callback(Outcome(reply), std::move(files), *partial, static_cast<std::size_t>(*skipped));
	});
}

RemoteDevelopment::Id RemoteDevelopment::Search(workbench::search::SearchQuery query,
	std::function<void(RemoteSearchResults)> callback)
{
	if (!callback) return 0;
	auto self = m_impl;
	std::wstring validation;
	RemoteSearchWords words(query);
	if (query.UseRegex() || query.Encoding() != SearchEncoding::Auto || query.FileScope() ||
		query.PreserveCase() || !query.ReplaceText().empty()) validation = L"unsupported";
	else if (!ValidQuery(query.Text())) validation = L"invalid_params";
	else if (query.WholeWord() && words.Empty()) validation = L"unsupported";
	RemoteObject params{ { L"query", Value(std::move(query).TakeText()) }, { L"caseSensitive", Value(query.MatchCase()) },
		{ L"limit", Value(static_cast<std::int64_t>(kMaxMatches)) } };
	if (validation.empty() && !words.Empty()) words.AddTo(params);
	return self->Start(L"search", std::move(params), [owner = &self->session, words = std::move(words),
			callback = std::move(callback)](RemoteReply reply) {
		RemoteSearchResults output;
		static_cast<RemoteFileResult&>(output) = Outcome(reply);
		const auto decode = [&]() -> bool {
			const auto& scope = owner->Snapshot();
			const auto* hits = Field<Value::Array>(reply.result, L"matches");
			const auto* truncated = Field<bool>(reply.result, L"truncated");
			const auto* skipped = Field<std::int64_t>(reply.result, L"skipped");
			if (!hits || hits->size() > kMaxMatches || !truncated || !skipped || *skipped < 0 ||
				static_cast<std::uint64_t>(*skipped) > (std::numeric_limits<std::size_t>::max)()) return false;
			output.skipped = static_cast<std::size_t>(*skipped);
			auto& results = output.results;
			if (*truncated) results.Finish(workbench::search::ESearchCompletion::LimitHit);
			std::map<std::wstring, std::size_t> groups;
			for (const auto& hit : *hits) {
				const auto* object = std::get_if<RemoteObject>(&hit.Value());
				if (!object) return false;
				const auto* path = Field<std::wstring>(*object, L"path");
				const auto* token = Field<std::wstring>(*object, L"version");
				workbench::search::SearchMatch match;
				if (!path || !RemoteFiles::ValidPath(*path) || !token || token->size() != 64 ||
					token->find_first_not_of(L"0123456789abcdef") != token->npos || !Match(*object, match)) return false;
				if (!words.Empty()) {
					if (!GetDllShareDataPtr() || (match.Column() > 1 && !match.PreviewOffset())) return false;
					if (!words.Matches(match.Preview(), match.PreviewOffset(), match.Length())) continue;
				}
				const auto [it, added] = groups.try_emplace(*path, results.Files().size());
				if (added) {
					const auto uri = RemoteFileUri(scope.options, *path);
					if (!uri) return false;
					RemoteVersion version;
					version.m_root = scope.canonicalPath;
					version.m_epoch = scope.epoch;
					version.m_session = scope.sessionId;
					version.m_path = *path;
					version.m_token = *token;
					output.paths.push_back(*path);
					output.versions.push_back(std::move(version));
					const auto slash = path->rfind(L'/');
					results.AddFile({ uri->ToString(),
						slash == path->npos ? std::wstring() : path->substr(0, slash),
						slash == path->npos ? *path : path->substr(slash + 1), {} });
				}
				else if (output.versions[it->second].m_token != *token) return false;
				results.AppendMatch(it->second, std::move(match));
			}
			return true;
		};
		if (reply.Succeeded() && !decode()) {
			output = {};
			static_cast<RemoteFileResult&>(output) = Invalid(reply);
		}
		if (output.errorCode == L"cancelled") output.results.Finish(workbench::search::ESearchCompletion::Cancelled);
		callback(std::move(output));
	}, std::move(validation));
}

bool RemoteDevelopment::Cancel(Id id)
{
	const auto self = m_impl;
	return self->Cancel(id);
}

void RemoteDevelopment::Shutdown() noexcept
{
	const auto self = m_impl;
	self->closed = true;
	self->authorizedEpoch = 0;
	auto remaining = std::exchange(self->pending, {});
	for (auto& [id, operation] : remaining) {
		// Detach all callbacks before invoking UI code, including callbacks
		// that throw or shut down another consumer recursively.
		(void)platform::foundation::CallbackBoundary::Try([&] {
			if (operation.operation == Operation::GitMutation) {
				operation.complete({ operation.epoch, id, {}, L"outcome_unknown", L"Git completion was not confirmed." });
			}
			else operation.complete({ operation.epoch, id, {}, L"cancelled", L"Remote service stopped." });
		});
	}
}

} // namespace remote
