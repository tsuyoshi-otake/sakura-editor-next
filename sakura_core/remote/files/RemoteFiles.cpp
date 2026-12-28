/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "remote/files/RemoteFiles.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <tuple>
#include <utility>
#include <variant>

namespace remote {
namespace {

using Json = platform::serialization::JsoncValue;
using Bytes = std::vector<std::uint8_t>;
using Id = RemoteFiles::Id;
using WatchClock = std::chrono::steady_clock;
using WatchPaths = std::set<std::wstring>;
constexpr std::size_t kPageSize = 128;
constexpr std::size_t kChunkCap = 384U << 10;
constexpr std::size_t kOutstanding = 16;
using Resource = std::tuple<RemoteKind, std::wstring, std::wstring, std::wstring>;

template<class T>
const T* Field(const RemoteObject& object, std::wstring_view key)
{
	const auto it = object.find(key);
	return it == object.end() ? nullptr : std::get_if<T>(&it->second.Value());
}

bool IsHex(std::wstring_view text)
{
	return text.find_first_not_of(L"0123456789abcdef") == std::wstring_view::npos;
}

bool Token(const std::wstring* text)
{
	return text && text->size() == 64 && IsHex(*text);
}

bool ValidName(std::wstring_view part) noexcept
{
	if (part.empty() || part == L"." || part == L".." || part.size() > 255 ||
		part.find(L'/') != std::wstring_view::npos || part.find(L'\0') != std::wstring_view::npos) return false;
	constexpr std::wstring_view prefix = L".sakura-write-";
	if (part.size() == prefix.size() + 32 + 4 && part.starts_with(prefix) && part.ends_with(L".tmp") &&
		IsHex(part.substr(prefix.size(), 32))) return false;
	const auto size = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, part.data(),
		static_cast<int>(part.size()), nullptr, 0, nullptr, nullptr);
	return size > 0 && size <= 255;
}

Json Size(std::size_t size) { return Json(static_cast<std::int64_t>(size)); }

std::wstring Encode(std::span<const std::uint8_t> bytes)
{
	constexpr std::wstring_view alphabet = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::wstring encoded;
	encoded.reserve((bytes.size() + 2) / 3 * 4);
	for (std::size_t i = 0; i < bytes.size(); i += 3) {
		const auto first = bytes[i];
		const auto second = i + 1 < bytes.size() ? bytes[i + 1] : 0;
		const auto third = i + 2 < bytes.size() ? bytes[i + 2] : 0;
		encoded += alphabet[first >> 2];
		encoded += alphabet[((first & 3) << 4) | (second >> 4)];
		encoded += i + 1 < bytes.size() ? alphabet[((second & 15) << 2) | (third >> 6)] : L'=';
		encoded += i + 2 < bytes.size() ? alphabet[third & 63] : L'=';
	}
	return encoded;
}

int Digit(wchar_t ch)
{
	if (L'A' <= ch && ch <= L'Z') return ch - L'A';
	if (L'a' <= ch && ch <= L'z') return ch - L'a' + 26;
	if (L'0' <= ch && ch <= L'9') return ch - L'0' + 52;
	if (ch == L'+') return 62;
	if (ch == L'/') return 63;
	return -1;
}

// Reject whitespace, noncanonical padding and transfers of the wrong length.
// Partial data stays private until every chunk has passed all checks.
bool Append(Bytes& bytes, std::wstring_view encoded, std::size_t expected)
{
	if (encoded.size() != ((expected + 2) / 3) * 4) return false;
	for (std::size_t i = 0; i < encoded.size(); i += 4) {
		const auto remaining = expected - (i / 4) * 3;
		const int a = Digit(encoded[i]);
		const int b = Digit(encoded[i + 1]);
		const int c = remaining < 2 ? 0 : Digit(encoded[i + 2]);
		const int d = remaining < 3 ? 0 : Digit(encoded[i + 3]);
		if (a < 0 || b < 0 || c < 0 || d < 0 ||
			(remaining < 2 && (encoded[i + 2] != L'=' || (b & 15))) ||
			(remaining < 3 && (encoded[i + 3] != L'=' || (c & 3)))) return false;
		bytes.push_back(static_cast<std::uint8_t>((a << 2) | (b >> 4)));
		if (remaining >= 2) bytes.push_back(static_cast<std::uint8_t>((b << 4) | (c >> 2)));
		if (remaining >= 3) bytes.push_back(static_cast<std::uint8_t>((c << 6) | d));
	}
	return true;
}

enum class Step { Stat, List, Read, Begin, Chunk, Commit, Abort, Mkdir, Rename, Delete };

bool Publishing(Step step)
{
	return step == Step::Commit || step == Step::Mkdir || step == Step::Rename || step == Step::Delete;
}

bool Upload(Step step)
{
	return step == Step::Begin || step == Step::Chunk || step == Step::Commit || step == Step::Abort;
}

struct Operation {
	friend class ::remote::RemoteFileOperations;
	friend class ::remote::RemoteFiles;
private:
	Step step;
	std::wstring path;
	std::wstring destination;
	Id id{};
	std::uint64_t epoch{};
	std::wstring session;
	RemoteConnectionOptions origin;
	bool browsing{};
	std::optional<RemoteVersion> version;
	std::optional<RemoteCursor> cursor;
	std::size_t maximum{};
	std::size_t chunkSize{};
	std::size_t total{};
	std::size_t offset{};
	std::size_t sent{};
	std::wstring writeId;
	Bytes bytes;
	bool cancelling{};
	bool done{};
	RemoteFileResult abortReason;
	RemoteMetadata metadata;
	RemotePage page;
	RemoteFiles::ContentCallback onRead;
	RemoteFiles::MetadataCallback onEntry;
	RemoteFiles::PageCallback onPage;
	RemoteFiles::ResultCallback onDelete;

public:
	Operation(Step initial, std::wstring source) : step(initial), path(std::move(source)) {}

	Resource Key(const std::wstring& relative) const
	{
		return { origin.kind, origin.target, origin.workspace, relative };
	}

	void Complete(RemoteFileResult status)
	{
		done = true;
		if (onRead) {
			RemoteContent output;
			if (status.Succeeded()) {
				output.bytes = std::move(bytes);
				output.version = std::move(*version);
			}
			static_cast<RemoteFileResult&>(output) = std::move(status);
			std::exchange(onRead, {})(std::move(output));
		}
		else if (onEntry) {
			if (!status.Succeeded()) metadata.entry = {};
			static_cast<RemoteFileResult&>(metadata) = std::move(status);
			std::exchange(onEntry, {})(std::move(metadata));
		}
		else if (onPage) {
			if (!status.Succeeded()) page = {};
			static_cast<RemoteFileResult&>(page) = std::move(status);
			std::exchange(onPage, {})(std::move(page));
		}
		else if (onDelete) std::exchange(onDelete, {})(std::move(status));
	}
};

using Pending = std::shared_ptr<Operation>;

struct DirectoryWatch {
	friend class ::remote::RemoteFileOperations;
private:
	std::uint64_t epoch{};
	WatchPaths wanted;
	WatchPaths registered;
	RemoteFiles::WatchCallback listener;
	WatchClock::time_point due{};
	std::optional<WatchClock::time_point> overflow;
	unsigned rejected{};
	bool pending{};
	bool suspended{};
};

} // namespace

bool RemoteVersion::Matches(const RemoteSessionSnapshot& session, std::wstring_view path) const noexcept
{
	return session.state == RemoteSessionState::Ready && !session.browsing && !m_browsing &&
		m_epoch == session.epoch && m_session == session.sessionId && m_root == session.canonicalPath &&
		m_path == path && !Empty();
}

bool RemoteFiles::ValidPath(std::wstring_view path, bool allowRoot) noexcept
{
	if (path.empty()) return allowRoot;
	if (path.size() > 4095) return false;
	const auto length = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(),
		static_cast<int>(path.size()), nullptr, 0, nullptr, nullptr);
	if (!length || length > 4095) return false;
	for (;;) {
		const auto slash = path.find(L'/');
		if (!ValidName(path.substr(0, slash))) return false;
		if (slash == std::wstring_view::npos) return true;
		path.remove_prefix(slash + 1);
	}
}

class RemoteFileOperations final : public std::enable_shared_from_this<RemoteFileOperations> {
public:
	explicit RemoteFileOperations(RemoteSession& session) : m_session(session) {}

	Id Begin(const Pending& op);
	void InspectUnconfirmed(RemoteFiles::ResultCallback callback);
	void WatchDirectories(std::vector<std::wstring> paths, RemoteFiles::WatchCallback listener);
	void PollChanges(WatchClock::time_point now);
	bool Cancel(Id id);
	void Shutdown() noexcept;

private:
	void InspectNext(RemoteFileResult result);
	bool Current(const Operation& op) const;
	bool Fits(std::size_t size) const;
	static RemoteVersion Bind(const Operation& op, const std::wstring& path, const std::wstring& token);
	static bool Matches(const Operation& op, const RemoteVersion& handle);
	static bool Entry(const Operation& op, const RemoteObject& body, const std::wstring& path, RemoteEntry& output);
	static bool Page(Operation& op, const RemoteObject& body);
	bool Send(const Pending& op);
	void Receive(const Pending& op, RemoteReply reply);
	void ReadChunk(const Pending& op, const RemoteObject& body);
	void Abort(const Pending& op, RemoteFileResult reason);
	void Invalid(const Pending& op);
	void Finish(const Pending& op, std::wstring code = {}, std::wstring message = {});
	void ForgetUpload(const Operation& op, const std::wstring& id);
	void WatchReply(const WatchPaths& paths, bool replacing, WatchClock::time_point now, RemoteReply reply);
	void SuspendWatch(std::wstring code);

	RemoteSession& m_session;
	DirectoryWatch m_watch;
	std::map<Id, Pending> m_pending;
	std::map<Resource, Id> m_uncertain;
	std::vector<std::wstring> m_inspections;
	RemoteFiles::ResultCallback m_inspected;
	Id m_next{};
	bool m_closed{};
};

void RemoteFileOperations::WatchDirectories(std::vector<std::wstring> paths, RemoteFiles::WatchCallback listener)
{
	const auto epoch = m_session.Snapshot().epoch;
	if (m_watch.epoch != epoch) {
		m_watch = {};
		m_watch.epoch = epoch;
	}
	WatchPaths wanted;
	if (!paths.empty() && (!listener || m_closed || !m_session.IsConnected() ||
		paths.size() > RemoteFiles::kMaximumWatches ||
		std::any_of(paths.begin(), paths.end(), [&](const auto& path) {
			return !RemoteFiles::ValidPath(path, true) || !wanted.insert(path).second;
		}))) {
		if (listener) listener({ { epoch, L"invalid_watch", L"Invalid remote directory watch." }, {} });
		return;
	}
	m_watch.listener = wanted.empty() ? RemoteFiles::WatchCallback{} : std::move(listener);
	if (wanted == m_watch.wanted) return;
	m_watch.wanted = std::move(wanted);
	m_watch.suspended = false;
	m_watch.due = {};
	m_watch.rejected = 0;
}

void RemoteFileOperations::SuspendWatch(std::wstring code)
{
	m_watch.suspended = true;
	auto listener = std::exchange(m_watch.listener, {});
	if (listener) listener({ { m_watch.epoch, std::move(code), L"Remote directory watching unavailable." }, {} });
}

void RemoteFileOperations::PollChanges(WatchClock::time_point now)
{
	if (m_closed || m_watch.pending || m_watch.suspended || now < m_watch.due ||
		!m_session.IsConnected() || m_session.Snapshot().epoch != m_watch.epoch) return;
	// Let the Explorer finish reconciling the previous hints (including
	// disappearing child directories) before replacing or polling watches.
	if (std::any_of(m_pending.begin(), m_pending.end(), [](const auto& pending) {
		return pending.second->step == Step::List;
	})) return;
	const bool replacing = m_watch.wanted != m_watch.registered;
	if (!replacing && m_watch.registered.empty()) return;
	if (!m_session.CanSend(L"watchDirectories") || !m_session.CanSend(L"pollChanges")) {
		return SuspendWatch(L"unsupported");
	}

	RemoteObject params;
	if (replacing) {
		Json::Array paths;
		paths.reserve(m_watch.wanted.size());
		for (const auto& path : m_watch.wanted) paths.emplace_back(path);
		params.emplace(L"paths", Json(std::move(paths)));
	}
	const auto self = shared_from_this();
	m_watch.pending = true;
	m_watch.due = now + std::chrono::seconds(1);
	if (m_session.Send(replacing ? L"watchDirectories" : L"pollChanges", std::move(params),
		[self, paths = m_watch.wanted, replacing, now](RemoteReply reply) {
			self->WatchReply(paths, replacing, now, std::move(reply));
		})) {
		m_watch.rejected = 0;
		return;
	}
	m_watch.pending = false;
	if (++m_watch.rejected >= 4) return SuspendWatch(L"busy");
	// Queue contention must not turn a fast UI timer into a retry loop.
	m_watch.due = now + std::chrono::seconds(1U << m_watch.rejected) +
		std::chrono::milliseconds(::GetTickCount64() % 251);
}

void RemoteFileOperations::WatchReply(const WatchPaths& paths, bool replacing, WatchClock::time_point now, RemoteReply reply)
{
	if (m_closed || m_watch.epoch != reply.epoch) return;
	m_watch.pending = false;
	if (!m_session.IsConnected() || reply.epoch != m_session.Snapshot().epoch) return SuspendWatch(L"disconnected");
	if (!reply.Succeeded()) {
		if (replacing && paths != m_watch.wanted) return; // Rejected obsolete subscription; previous one survived.
		return SuspendWatch(std::move(reply.errorCode));
	}
	RemoteChanges hints;
	hints.epoch = reply.epoch;
	if (replacing) {
		const auto* count = Field<std::int64_t>(reply.result, L"count");
		if (!count || *count != static_cast<std::int64_t>(paths.size())) return SuspendWatch(L"invalid_response");
		// An edit between list and registration can leave the parent's mtime
		// unchanged. Verify just the newly covered listings once under watch.
		for (const auto& path : paths) {
			if (!m_watch.registered.contains(path) && m_watch.wanted.contains(path)) hints.paths.push_back(path);
		}
		m_watch.registered = paths;
	}
	else {
		const auto* changed = Field<Json::Array>(reply.result, L"paths");
		const auto* overflow = Field<bool>(reply.result, L"overflow");
		if (!changed || changed->size() > paths.size() || !overflow || (*overflow && !changed->empty())) {
			return SuspendWatch(L"invalid_response");
		}
		if (*overflow) {
			// A removed watched directory drops the entire kernel set. Reload
			// parents first so the new registration omits vanished directories.
			m_watch.registered.clear();
			if (m_watch.overflow && now - *m_watch.overflow < std::chrono::seconds(30)) {
				return SuspendWatch(L"overflow");
			}
			m_watch.overflow = now;
			for (const auto& path : paths) {
				if (m_watch.wanted.contains(path)) hints.paths.push_back(path);
			}
			auto listener = m_watch.listener;
			if (listener && !hints.paths.empty()) listener(std::move(hints));
			return;
		}
		WatchPaths unique;
		for (const auto& item : *changed) {
			const auto* path = std::get_if<std::wstring>(&item.Value());
			if (!path || !paths.contains(*path) || !unique.insert(*path).second) return SuspendWatch(L"invalid_response");
			if (m_watch.wanted.contains(*path)) hints.paths.push_back(*path);
		}
	}
	auto listener = m_watch.listener;
	if (listener && !hints.paths.empty()) listener(std::move(hints));
}

bool RemoteFileOperations::Fits(std::size_t size) const
{
	auto remaining = RemoteFiles::kMaximumBytes;
	for (const auto& item : m_pending) {
		const auto& op = *item.second;
		const auto held = op.step == Step::Read ? op.total : op.bytes.size();
		if (held > remaining) return false;
		remaining -= held;
	}
	return size <= remaining;
}

bool RemoteFileOperations::Current(const Operation& op) const
{
	const auto& snapshot = m_session.Snapshot();
	return snapshot.state == RemoteSessionState::Ready && snapshot.epoch == op.epoch && snapshot.sessionId == op.session &&
		snapshot.browsing == op.browsing && snapshot.canonicalPath == op.origin.workspace;
}

RemoteVersion RemoteFileOperations::Bind(const Operation& op, const std::wstring& path, const std::wstring& token)
{
	RemoteVersion value;
	value.m_epoch = op.epoch;
	value.m_session = op.session;
	value.m_root = op.origin.workspace;
	value.m_browsing = op.browsing;
	value.m_path = path;
	value.m_token = token;
	return value;
}

bool RemoteFileOperations::Matches(const Operation& op, const RemoteVersion& handle)
{
	return handle.m_epoch == op.epoch && handle.m_session == op.session && handle.m_path == op.path
		&& handle.m_root == op.origin.workspace && handle.m_browsing == op.browsing && Token(&handle.m_token);
}

bool RemoteFileOperations::Entry(const Operation& op, const RemoteObject& body, const std::wstring& path, RemoteEntry& output)
{
	const auto* name = Field<std::wstring>(body, L"name");
	const auto* type = Field<std::wstring>(body, L"type");
	const auto* size = Field<std::int64_t>(body, L"size");
	const auto* mtime = Field<std::int64_t>(body, L"mtimeNs");
	const auto* mode = Field<std::int64_t>(body, L"mode");
	const auto* links = Field<std::int64_t>(body, L"links");
	const auto* version = Field<std::wstring>(body, L"version");
	if (!name || !type || !size || *size < 0 || !mtime || !mode || *mode < 0 || *mode > 07777 ||
		!links || *links < 1 || !Token(version)) return false;
	if (*type != L"file" && *type != L"directory" && *type != L"symlink" && *type != L"other") return false;
	if (path.empty()) {
		if (*type != L"directory" || (*name != L"/" && !ValidName(*name))) return false;
	}
	else if (!RemoteFiles::ValidPath(path) || path.substr(path.rfind(L'/') + 1) != *name) return false;
	output = { path, *name, *type, static_cast<std::uint64_t>(*size), *mtime, static_cast<std::uint32_t>(*mode),
		static_cast<std::uint64_t>(*links), Bind(op, path, *version) };
	return true;
}

bool RemoteFileOperations::Page(Operation& op, const RemoteObject& body)
{
	const auto* entries = Field<Json::Array>(body, L"entries");
	const auto* unsupported = Field<std::int64_t>(body, L"unsupportedNames");
	const auto cursor = body.find(L"nextCursor");
	if (!entries || entries->size() > kPageSize || !unsupported || *unsupported < 0 ||
		static_cast<std::uint64_t>(*unsupported) > kPageSize - entries->size() || cursor == body.end()) return false;
	op.page.unsupportedNames = static_cast<std::size_t>(*unsupported);
	if (!std::holds_alternative<std::monostate>(cursor->second.Value())) {
		const auto* token = std::get_if<std::wstring>(&cursor->second.Value());
		if (!Token(token) || (op.cursor && op.cursor->m_handle.m_token == *token)) return false;
		auto& next = op.page.nextCursor.emplace();
		next.m_handle = Bind(op, op.path, *token);
		next.m_consumed = std::make_shared<bool>(false);
	}
	std::set<std::wstring> names;
	for (const auto& item : *entries) {
		const auto* data = std::get_if<RemoteObject>(&item.Value());
		if (!data) return false;
		const auto* name = Field<std::wstring>(*data, L"name");
		if (!name || !ValidName(*name) || !names.insert(*name).second) return false;
		const auto path = op.path.empty() ? *name : op.path + L"/" + *name;
		if (!Entry(op, *data, path, op.page.entries.emplace_back())) return false;
	}
	return true;
}

Id RemoteFileOperations::Begin(const Pending& op)
{
	const auto& snapshot = m_session.Snapshot();
	op->epoch = snapshot.epoch;
	op->session = snapshot.sessionId;
	op->origin = snapshot.options;
	op->browsing = snapshot.browsing;
	const auto reject = [&](std::wstring code, std::wstring message) -> Id {
		Finish(op, std::move(code), std::move(message));
		return 0;
	};
	if (!op->onEntry && !op->onRead && !op->onPage && !op->onDelete) return 0;
	if (m_closed || !Current(*op)) return reject(L"disconnected", L"The remote folder is not open.");
	if (op->browsing && op->step != Step::List) return reject(L"disconnected", L"No remote folder has been selected.");
	if (!RemoteFiles::ValidPath(op->path, op->step == Step::List || op->step == Step::Stat) ||
		(op->step == Step::Rename && (!RemoteFiles::ValidPath(op->destination) || op->path == op->destination))) {
		return reject(L"invalid_path", L"Expected a Linux path relative to the open folder.");
	}
	if (op->version && !Matches(*op, *op->version)) {
		return reject(L"stale_version", L"The version belongs to another file or connection.");
	}
	if (op->cursor && (!Matches(*op, op->cursor->m_handle) || !op->cursor->m_consumed || *op->cursor->m_consumed)) {
		return reject(L"invalid_cursor", L"The directory cursor is expired or already used.");
	}
	if (op->step == Step::Begin && (!m_session.CanSend(L"writeBegin") ||
		!m_session.CanSend(L"writeChunk") || !m_session.CanSend(L"writeCommit") || !m_session.CanSend(L"writeAbort"))) {
		return reject(L"unsupported", L"The remote agent does not offer the complete upload protocol.");
	}
	const auto* chunkSize = Field<std::int64_t>(snapshot.hello, L"maxChunkBytes");
	const auto* fileSize = Field<std::int64_t>(snapshot.hello, L"maxFileBytes");
	const auto limit = fileSize && *fileSize >= 0
		? static_cast<std::size_t>((std::min<std::int64_t>)(*fileSize, RemoteFiles::kMaximumBytes)) : RemoteFiles::kMaximumBytes;
	if (op->step == Step::Read || op->step == Step::Begin) {
		if (!chunkSize || *chunkSize <= 0) return reject(L"unsupported", L"No transfer size negotiated.");
		op->chunkSize = static_cast<std::size_t>((std::min<std::int64_t>)(*chunkSize, kChunkCap));
		if (op->step == Step::Read) {
			if (op->maximum == 0) return reject(L"invalid_params", L"A read byte limit is required.");
			op->maximum = (std::min)(op->maximum, limit);
		}
		else if (op->bytes.size() > limit) return reject(L"too_large", L"The upload exceeds the transfer limit.");
	}
	if (Publishing(op->step) || op->step == Step::Begin) {
		if (m_uncertain.size() >= 64) return reject(L"outcome_unknown", L"Reconcile outstanding changes before another mutation.");
		if (m_uncertain.contains(op->Key(op->path)) ||
			(!op->destination.empty() && m_uncertain.contains(op->Key(op->destination)))) {
			return reject(L"outcome_unknown", L"Inspect the remote file before deciding whether to try again.");
		}
		unsigned uploads = 0;
		for (const auto& item : m_pending) {
			const auto& other = *item.second;
			if (Upload(other.step)) ++uploads;
			if (!Upload(other.step) && !Publishing(other.step)) continue;
			if (other.path == op->path || other.destination == op->path ||
				(!op->destination.empty() && (other.path == op->destination || other.destination == op->destination))) {
				return reject(L"busy", L"Another change to this path is pending.");
			}
		}
		if (op->step == Step::Begin && (!Fits(op->bytes.size()) || uploads >= 4)) return reject(L"busy", L"Too many pending uploads.");
	}
	if (m_pending.size() >= kOutstanding || m_next == (std::numeric_limits<Id>::max)()) {
		return reject(L"busy", L"Too many remote file requests.");
	}
	op->id = ++m_next;
	m_pending.emplace(op->id, op);
	return Send(op) ? op->id : 0;
}

bool RemoteFileOperations::Send(const Pending& op)
{
	RemoteObject params;
	std::wstring method;
	switch (op->step) {
	case Step::Stat: method = L"stat"; break;
	case Step::Mkdir: method = L"mkdir"; break;
	case Step::Delete: method = L"delete"; break;
	case Step::Rename:
		method = L"rename";
		params.emplace(L"newPath", Json(op->destination));
		break;
	case Step::List:
		method = L"list";
		params.emplace(L"limit", Size(kPageSize));
		if (op->cursor) params.emplace(L"cursor", Json(op->cursor->m_handle.m_token));
		break;
	case Step::Read:
		method = L"read";
		op->sent = (std::min)(op->chunkSize, op->maximum - op->offset);
		params.emplace(L"offset", Size(op->offset));
		params.emplace(L"length", Size((std::max)(op->sent, std::size_t{1})));
		break;
	case Step::Begin:
		method = L"writeBegin";
		params.emplace(L"size", Size(op->bytes.size()));
		if (!op->version) params.emplace(L"version", Json(nullptr));
		break;
	case Step::Chunk:
		method = L"writeChunk";
		op->sent = (std::min)(op->chunkSize, op->bytes.size() - op->offset);
		params.emplace(L"offset", Size(op->offset));
		params.emplace(L"data", Json(Encode(std::span<const std::uint8_t>(op->bytes).subspan(op->offset, op->sent))));
		break;
	case Step::Commit: method = L"writeCommit"; break;
	case Step::Abort: method = L"writeAbort"; break;
	}
	if (op->writeId.empty()) {
		params.emplace(L"path", Json(op->path));
		if (op->version) params.emplace(L"version", Json(op->version->m_token));
	}
	else params.emplace(L"writeId", Json(op->writeId));

	const auto self = shared_from_this();
	const bool supported = m_session.CanSend(method);
	if (!Current(*op) || !supported || !m_session.Send(std::move(method), std::move(params), [self, op](RemoteReply reply) {
		if (!platform::foundation::CallbackBoundary::Try([&] {
			self->Receive(op, std::move(reply));
		})) {
			if (!op->done) self->Invalid(op);
		}
	})) {
		if (op->step == Step::Abort) Finish(op, L"cleanup_failed", L"Remote upload cleanup was not confirmed.");
		else if (!op->writeId.empty()) Abort(op, { op->epoch, L"rejected", L"Remote upload request was rejected." });
		else if (!supported) Finish(op, L"unsupported", L"The remote agent does not offer this operation.");
		else Finish(op, L"rejected", L"The remote service rejected this request.");
		return false;
	}
	if (op->cursor) *op->cursor->m_consumed = true;
	return true;
}

void RemoteFileOperations::ReadChunk(const Pending& op, const RemoteObject& body)
{
	const auto* encoded = Field<std::wstring>(body, L"data");
	const auto* offset = Field<std::int64_t>(body, L"offset");
	const auto* total = Field<std::int64_t>(body, L"size");
	const auto* eof = Field<bool>(body, L"eof");
	const auto* token = Field<std::wstring>(body, L"version");
	if (!encoded || !offset || *offset != static_cast<std::int64_t>(op->offset) || !total || *total < 0 ||
		!eof || !Token(token)) return Invalid(op);
	if (static_cast<std::uint64_t>(*total) > op->maximum) {
		return Finish(op, L"too_large", L"The remote file exceeds the selected read limit.");
	}
	if ((op->version && op->version->m_token != *token) ||
		(op->offset && op->total != static_cast<std::size_t>(*total))) {
		return Finish(op, L"conflict", L"The file changed while it was being read.");
	}
	if (!op->offset) {
		op->version = Bind(*op, op->path, *token);
		if (!Fits(static_cast<std::size_t>(*total))) return Finish(op, L"busy", L"The remote transfer budget is in use.");
		op->total = static_cast<std::size_t>(*total);
		op->bytes.reserve(op->total);
	}
	const auto wanted = (std::min)(op->sent, op->total - op->offset);
	if (*eof != (op->offset + wanted == op->total) || !Append(op->bytes, *encoded, wanted)) return Invalid(op);
	op->offset += wanted;
	if (*eof) Finish(op);
	else (void)Send(op);
}

void RemoteFileOperations::Abort(const Pending& op, RemoteFileResult reason)
{
	op->abortReason = std::move(reason);
	op->step = Step::Abort;
	(void)Send(op);
}

void RemoteFileOperations::Invalid(const Pending& op)
{
	if (op->step == Step::Chunk) {
		Abort(op, { op->epoch, L"invalid_response", L"Invalid acknowledgement for uploaded bytes." });
	}
	else if (Publishing(op->step)) {
		Finish(op, L"outcome_unknown", L"Publication could not be confirmed. Inspect the remote path.");
	}
	else if (op->step == Step::Begin || op->step == Step::Abort) {
		Finish(op, L"cleanup_failed", L"The remote staging handle could not be verified.");
	}
	else Finish(op, L"invalid_response", L"Invalid remote file response.");
}

void RemoteFileOperations::Receive(const Pending& op, RemoteReply reply)
{
	if (op->done) {
		// Shutdown raced with an accepted writeBegin. Its handle only exists
		// now. Dispose it in the original session without a second callback.
		if (op->step == Step::Begin && reply.Succeeded() && reply.epoch == op->epoch) {
			const auto* id = Field<std::wstring>(reply.result, L"writeId");
			if (Token(id)) ForgetUpload(*op, *id);
		}
		return;
	}
	if (reply.epoch != op->epoch || !Current(*op)) {
		if (reply.epoch == op->epoch && !reply.Succeeded()) {
			// The session distinguishes an unsent request from a lost commit
			// acknowledgement even when both complete during Disconnect().
			return Finish(op, std::move(reply.errorCode), std::move(reply.message));
		}
		if (Publishing(op->step)) {
			return Finish(op, L"outcome_unknown", L"Connection changed before publication was confirmed.");
		}
		return Finish(op, L"disconnected", L"Connection closed during a remote file operation.");
	}
	if (op->step == Step::Abort) {
		if ((!reply.Succeeded() && reply.errorCode != L"unknown_write") || (reply.Succeeded() && !reply.result.empty())) {
			return Finish(op, L"cleanup_failed", L"Remote upload cleanup was not confirmed.");
		}
		return Finish(op, std::move(op->abortReason.errorCode), std::move(op->abortReason.message));
	}
	if (!reply.Succeeded()) {
		if ((op->step == Step::Chunk || op->step == Step::Commit) && reply.errorCode == L"timeout") {
			// Queue deadline expired before sending. The staged handle remains.
			return Abort(op, { op->epoch, std::move(reply.errorCode), std::move(reply.message) });
		}
		return Finish(op, std::move(reply.errorCode), std::move(reply.message));
	}
	const auto& body = reply.result;
	switch (op->step) {
	case Step::List:
		if (!Page(*op, body)) return Invalid(op);
		break;
	case Step::Read:
		return ReadChunk(op, body);
	case Step::Begin:
	case Step::Chunk: {
		if (op->step == Step::Begin) {
			const auto* id = Field<std::wstring>(body, L"writeId");
			if (!Token(id)) return Invalid(op);
			op->writeId = *id;
		}
		else {
			const auto* next = Field<std::int64_t>(body, L"offset");
			if (!next || *next != static_cast<std::int64_t>(op->offset + op->sent)) return Invalid(op);
			op->offset += op->sent;
		}
		if (op->cancelling) return Abort(op, { op->epoch, L"cancelled", L"Upload cancelled." });
		op->step = op->offset == op->bytes.size() ? Step::Commit : Step::Chunk;
		(void)Send(op);
		return;
	}
	case Step::Delete:
		if (!body.empty()) return Invalid(op);
		break;
	case Step::Stat:
	case Step::Mkdir:
	case Step::Rename:
	case Step::Commit: {
		const auto& path = op->step == Step::Rename ? op->destination : op->path;
		auto& entry = op->metadata.entry;
		if (!Entry(*op, body, path, entry)) return Invalid(op);
		if (op->step == Step::Mkdir && entry.type != L"directory") return Invalid(op);
		if (op->step == Step::Commit &&
			(entry.type != L"file" || entry.links != 1 || entry.size != op->bytes.size())) return Invalid(op);
		break;
	}
	case Step::Abort: return;
	}
	Finish(op);
}

void RemoteFileOperations::Finish(const Pending& op, std::wstring code, std::wstring message)
{
	if (op->done) return;
	m_pending.erase(op->id);
	if (op->id) {
		if (Publishing(op->step) && code == L"outcome_unknown") {
			// Fence both endpoints until an observation initiated *after* this
			// terminal reply. An earlier queued read cannot reconcile a write.
			m_uncertain[op->Key(op->path)] = m_next;
			if (!op->destination.empty()) m_uncertain[op->Key(op->destination)] = m_next;
		}
		else if ((op->step == Step::Read || op->step == Step::Stat) &&
			(code.empty() || code == L"not_found")) {
			const auto blocked = m_uncertain.find(op->Key(op->path));
			if (blocked != m_uncertain.end() && blocked->second < op->id) m_uncertain.erase(blocked);
		}
	}
	if (!code.empty() || op->step != Step::Read) Bytes{}.swap(op->bytes);
	// A failing consumer cannot retain the operation or cancel other listeners.
	(void)platform::foundation::CallbackBoundary::Try([&] {
		op->Complete({ op->epoch, std::move(code), std::move(message) });
	});
}

void RemoteFileOperations::InspectUnconfirmed(RemoteFiles::ResultCallback callback)
{
	if (!callback) return;
	const auto& snapshot = m_session.Snapshot();
	if (m_closed || !m_session.IsConnected() || snapshot.browsing) return callback({ snapshot.epoch, L"disconnected" });
	if (m_inspected) return callback({ snapshot.epoch, L"busy" });
	// Freeze the scope and set of paths. A later lost acknowledgement must
	// wait for another decision, even when it belongs to the same folder.
	const auto& scope = snapshot.options;
	for (const auto& [resource, id] : m_uncertain) {
		const auto& [kind, target, folder, path] = resource;
		if (kind == scope.kind && target == scope.target && folder == scope.workspace) m_inspections.push_back(path);
	}
	m_inspected = std::move(callback);
	InspectNext({ snapshot.epoch });
}

void RemoteFileOperations::InspectNext(RemoteFileResult result)
{
	if (m_closed || !m_session.IsConnected() || result.epoch != m_session.Snapshot().epoch) {
		result.errorCode = L"disconnected";
	}
	if (!result.Succeeded() || m_inspections.empty()) {
		m_inspections.clear();
		return std::exchange(m_inspected, {})(std::move(result));
	}
	auto op = std::make_shared<Operation>(Step::Stat, std::move(m_inspections.back()));
	m_inspections.pop_back();
	op->onEntry = [weak = weak_from_this()](RemoteMetadata reply) {
		if (const auto self = weak.lock()) {
			// ENOENT is positive evidence after a rename or deletion.
			if (reply.errorCode == L"not_found") reply.errorCode.clear();
			self->InspectNext(std::move(reply));
		}
	};
	Begin(op);
}

bool RemoteFileOperations::Cancel(Id id)
{
	const auto it = m_pending.find(id);
	if (it == m_pending.end() || Publishing(it->second->step) || it->second->step == Step::Abort) return false;
	auto op = it->second;
	if (Upload(op->step)) op->cancelling = true;
	else Finish(op, L"cancelled", L"Remote file operation cancelled.");
	return true;
}

void RemoteFileOperations::ForgetUpload(const Operation& op, const std::wstring& id)
{
	if (Current(op)) {
		(void)m_session.Send(L"writeAbort", { { L"writeId", Json(id) } }, [](RemoteReply) {});
	}
}

void RemoteFileOperations::Shutdown() noexcept
{
	if (m_closed) return;
	m_closed = true;
	m_watch = {};
	while (!m_pending.empty()) {
		auto op = m_pending.begin()->second;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (Publishing(op->step)) {
				Finish(op, L"outcome_unknown", L"Service stopped before publication was confirmed.");
			}
			else if (Upload(op->step)) {
				if (op->step == Step::Chunk) ForgetUpload(*op, op->writeId);
				Finish(op, L"cleanup_failed", L"Service stopped before remote staging cleanup was confirmed.");
			}
			else Finish(op, L"cancelled", L"Remote file service stopped.");
		})) {
			m_pending.erase(op->id);
			if (!op->done) {
				(void)platform::foundation::CallbackBoundary::Try([&] { op->Complete({ op->epoch, Publishing(op->step) ? L"outcome_unknown" : L"cancelled", {} }); });
			}
		}
	}
}

RemoteFiles::RemoteFiles(RemoteSession& session) : m_operations(std::make_shared<RemoteFileOperations>(session)) {}
RemoteFiles::~RemoteFiles() { Shutdown(); }

void RemoteFiles::InspectUnconfirmed(ResultCallback callback)
{
	m_operations->InspectUnconfirmed(std::move(callback));
}

RemoteFiles::Id RemoteFiles::Stat(std::wstring path, MetadataCallback callback)
{
	auto op = std::make_shared<Operation>(Step::Stat, std::move(path));
	op->onEntry = std::move(callback);
	return m_operations->Begin(op);
}

RemoteFiles::Id RemoteFiles::List(std::wstring path, std::optional<RemoteCursor> cursor, PageCallback callback)
{
	auto op = std::make_shared<Operation>(Step::List, std::move(path));
	op->cursor = std::move(cursor);
	op->onPage = std::move(callback);
	return m_operations->Begin(op);
}

RemoteFiles::Id RemoteFiles::Read(std::wstring path, std::optional<RemoteVersion> pinned, std::size_t maximumBytes,
	ContentCallback callback)
{
	auto op = std::make_shared<Operation>(Step::Read, std::move(path));
	op->version = std::move(pinned);
	op->maximum = maximumBytes;
	op->onRead = std::move(callback);
	return m_operations->Begin(op);
}

RemoteFiles::Id RemoteFiles::Write(std::wstring path, std::optional<RemoteVersion> expected,
	std::vector<std::uint8_t> bytes, MetadataCallback callback)
{
	if (!callback) return 0;
	auto op = std::make_shared<Operation>(Step::Begin, std::move(path));
	op->version = std::move(expected);
	op->bytes = std::move(bytes);
	op->onEntry = std::move(callback);
	return m_operations->Begin(op);
}

RemoteFiles::Id RemoteFiles::Mkdir(std::wstring path, MetadataCallback callback)
{
	if (!callback) return 0;
	auto op = std::make_shared<Operation>(Step::Mkdir, std::move(path));
	op->onEntry = std::move(callback);
	return m_operations->Begin(op);
}

RemoteFiles::Id RemoteFiles::Rename(std::wstring path, std::wstring newPath, RemoteVersion expected,
	MetadataCallback callback)
{
	if (!callback) return 0;
	auto op = std::make_shared<Operation>(Step::Rename, std::move(path));
	op->destination = std::move(newPath);
	op->version = std::move(expected);
	op->onEntry = std::move(callback);
	return m_operations->Begin(op);
}

RemoteFiles::Id RemoteFiles::Delete(std::wstring path, RemoteVersion expected, ResultCallback callback)
{
	if (!callback) return 0;
	auto op = std::make_shared<Operation>(Step::Delete, std::move(path));
	op->version = std::move(expected);
	op->onDelete = std::move(callback);
	return m_operations->Begin(op);
}

void RemoteFiles::WatchDirectories(std::vector<std::wstring> paths, WatchCallback listener)
{
	m_operations->WatchDirectories(std::move(paths), std::move(listener));
}

void RemoteFiles::PollChanges(std::chrono::steady_clock::time_point now)
{
	m_operations->PollChanges(now);
}

bool RemoteFiles::Cancel(Id id)
{
	return m_operations->Cancel(id);
}

void RemoteFiles::Shutdown() noexcept
{
	auto operations = m_operations;
	operations->Shutdown();
}

} // namespace remote
