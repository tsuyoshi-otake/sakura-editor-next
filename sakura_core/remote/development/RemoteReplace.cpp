/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "remote/development/RemoteReplace.h"
#include "remote/development/RemoteNativeSearch.h"

#include "remote/identity/RemoteIdentity.h"
#include "workbench/search/WorkspaceSearchEngine.h"

#include <algorithm>
#include <limits>
#include <set>
#include <string_view>
#include <utility>

namespace remote {
namespace {

using workbench::search::SearchMatch;
using workbench::search::SearchQuery;
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t kMaximumBytes = 2U << 20;
constexpr std::size_t kMaximumHits = 256;

struct Problem {
	const wchar_t* code;
	const wchar_t* message;
};

constexpr Problem kInvalid{ L"invalid_response", L"Inconsistent remote search results." };
constexpr Problem kStale{ L"stale_version", L"Search again in the current remote workspace." };
constexpr Problem kConflict{ L"conflict", L"The selected range no longer matches the original search preview." };
constexpr Problem kUnknown{ L"outcome_unknown", L"Publication was not confirmed. Inspect the remote file before continuing." };
constexpr Problem kTooLarge{ L"too_large", L"Remote replacement is limited to 2 MiB." };
constexpr Problem kEncoding{ L"unsupported", L"Expected strict UTF-8 or BOM-marked UTF-16 without embedded NUL characters." };
constexpr Problem kReconcile{ L"reconciliation_required", L"Inspect the remote file and confirm a new replacement separately." };

bool SingleLine(std::wstring_view value, std::size_t maximum)
{
	return value.size() <= maximum && value.find_first_of(L"\r\n") == value.npos &&
		value.find(L'\0') == value.npos &&
		(value.empty() || ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
			static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr) > 0);
}

bool LiteralMatches(const SearchMatch& hit, const SearchQuery& query, const RemoteSearchWords& words)
{
	if (hit.Line() < 1 || hit.Column() < 1 || hit.Length() < 1 || hit.PreviewLength() != hit.Length() ||
		hit.PreviewOffset() < 0 || hit.PreviewOffset() >= hit.Column() ||
		!SingleLine(hit.Preview(), workbench::search::kSearchPreviewMaxLength) ||
		hit.PreviewOffset() > static_cast<int>(hit.Preview().size()) - hit.Length()) return false;
	if (query.WholeWord()) {
		return (hit.Column() == 1 || hit.PreviewOffset() != 0) && words.Matches(hit.Preview(), hit.PreviewOffset(), hit.Length());
	}
	const auto literal = std::wstring_view(hit.Preview()).substr(hit.PreviewOffset(), hit.Length());
	// Never widen an uncertain Linux case-folded match. The exact preview
	// bytes must also agree with the pinned read, including the original case.
	if (query.MatchCase()) return literal == query.Text();
	return SingleLine(literal, 128) &&
		::CompareStringOrdinal(literal.data(), hit.Length(), query.Text().data(),
			static_cast<int>(query.Text().size()), TRUE) == CSTR_EQUAL;
}

std::optional<Problem> Validate(const RemoteSessionSnapshot& scope, const RemoteSearchResults& source,
	std::optional<std::size_t> fileIndex, std::optional<std::size_t> matchIndex, const SearchQuery& query,
	const RemoteSearchWords& words, bool hasEvaluator)
{
	const auto& native = source.NativePattern();
	if ((native && !hasEvaluator) || (!native && (query.UseRegex() || query.FileScope() ||
		query.Encoding() != workbench::search::SearchEncoding::Auto || (query.WholeWord() && words.Empty())))) {
		return Problem{ L"unsupported", L"Use a fresh search with the requested pattern and encoding." };
	}
	if (native && !query.SamePattern(*native)) return kConflict;
	if (!IsValidRemoteSearchQuery(query) || (!native && !SingleLine(query.Text(), 128))
		|| (!hasEvaluator && !SingleLine(query.ReplaceText(), 4096))) {
		return Problem{ L"invalid_params", L"Invalid search or replacement text." };
	}
	const auto& results = source.results;
	if (!source.Succeeded() || results.Completion() != workbench::search::ESearchCompletion::Complete ||
		!results.FailureText().empty()) {
		return Problem{ L"incomplete_results", L"Run a complete remote search before replacing." };
	}
	if (source.epoch != scope.epoch || scope.browsing || scope.state != RemoteSessionState::Ready) return kStale;
	if (results.MatchCount() > kMaximumHits || results.Files().size() > results.MatchCount() ||
		results.Files().size() != source.paths.size() || source.versions.size() != source.paths.size() ||
		source.paths.empty() || (fileIndex && *fileIndex >= source.paths.size()) ||
		(matchIndex && (!fileIndex || *matchIndex >= results.Files()[*fileIndex].Matches().size()))) {
		return kInvalid;
	}
	std::size_t count = 0;
	std::set<std::wstring_view> paths;
	for (std::size_t i = 0; i < results.Files().size(); ++i) {
		const auto& file = results.Files()[i];
		const auto& path = source.paths[i];
		if (!RemoteFiles::ValidPath(path) || !paths.insert(path).second ||
			file.Matches().empty() || file.Matches().size() > kMaximumHits - count) return kInvalid;
		if (!source.versions[i].Matches(scope, path)) return kStale;
		const auto uri = RemoteFileUri(scope.options, path);
		const auto slash = path.rfind(L'/');
		if (!uri || file.FullPath() != uri->ToString() || file.FileName() != path.substr(slash + 1) ||
			file.FolderLabel() != (slash == path.npos ? L"" : path.substr(0, slash))) return kInvalid;
		const SearchMatch* previous = nullptr;
		for (const auto& hit : file.Matches()) {
			if (native) {
				// Full matching is replayed on the Windows worker after the pinned read.
				if (hit.Line() <= 0 || hit.Column() <= 0 || hit.Length() < 0 ||
					(hit.Length() == 0 && !query.UseRegex()) || hit.PreviewOffset() < 0 ||
					hit.PreviewOffset() >= hit.Column() || hit.PreviewLength() < 0 ||
					hit.PreviewLength() > hit.Length() ||
					hit.Preview().size() > workbench::search::kSearchPreviewMaxLength ||
					hit.PreviewOffset() > static_cast<int>(hit.Preview().size()) - hit.PreviewLength() ||
					(previous && previous->Line() == hit.Line() && previous->Column() == hit.Column()))
					return kInvalid;
			} else if (!LiteralMatches(hit, query, words)) return kConflict;
			if (previous && (hit.Line() < previous->Line() || (hit.Line() == previous->Line() &&
				hit.Column() - previous->Column() < previous->Length()))) return kInvalid;
			previous = &hit;
		}
		count += file.Matches().size();
	}
	if (count != results.MatchCount()) return kInvalid;
	return std::nullopt;
}

// Both endpoints recognize strict UTF-8 and BOM-marked UTF-16. Keep the
// original byte order and BOM even when every selected character is deleted.
enum class Encoding { Utf8, Utf16LE, Utf16BE };

class PinnedText final {
	Encoding encoding{ Encoding::Utf8 };
	std::size_t bom{};

public:
	std::optional<Problem> Decode(const Bytes& bytes, std::wstring& text)
	{
		if (bytes.size() > kMaximumBytes) return kTooLarge;
		if (bytes.size() >= 2 && ((bytes[0] == 0xff && bytes[1] == 0xfe) || (bytes[0] == 0xfe && bytes[1] == 0xff))) {
			bom = 2;
			const bool little = bytes[0] == 0xff;
			encoding = little ? Encoding::Utf16LE : Encoding::Utf16BE;
			if (bytes.size() % 2) return kEncoding;
			text.reserve((bytes.size() - bom) / 2);
			for (auto i = bom; i < bytes.size(); i += 2) {
				const auto unit = little ? bytes[i] | (bytes[i + 1] << 8) : (bytes[i] << 8) | bytes[i + 1];
				text.push_back(static_cast<wchar_t>(unit));
			}
			if (!text.empty() && !::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
				static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr)) return kEncoding;
		} else {
			bom = bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf ? 3 : 0;
			if (bytes.size() == bom) return kConflict;
			text.resize(bytes.size() - bom);
			const int units = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
				reinterpret_cast<const char*>(bytes.data() + bom), static_cast<int>(text.size()),
				text.data(), static_cast<int>(text.size()));
			if (units <= 0) return kEncoding;
			text.resize(units);
		}
		if (text.find(L'\0') != text.npos) return kEncoding;
		return std::nullopt;
	}

	std::optional<Problem> Encode(const Bytes& bytes, std::wstring_view edited, Bytes& updated) const
	{
		if (edited.size() > kMaximumBytes - bom) return kTooLarge;
		updated.assign(bytes.begin(), bytes.begin() + bom);
		if (edited.empty()) return std::nullopt;
		const auto size = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, edited.data(),
			static_cast<int>(edited.size()), nullptr, 0, nullptr, nullptr);
		if (size <= 0) return kEncoding;
		if (encoding != Encoding::Utf8) {
			if (edited.size() > (kMaximumBytes - bom) / 2) return kTooLarge;
			updated.reserve(bom + edited.size() * 2);
			for (wchar_t unit : edited) {
				const auto low = static_cast<std::uint8_t>(unit & 0xff);
				const auto high = static_cast<std::uint8_t>(unit >> 8);
				updated.push_back(encoding == Encoding::Utf16LE ? low : high);
				updated.push_back(encoding == Encoding::Utf16LE ? high : low);
			}
			return std::nullopt;
		}
		if (static_cast<std::size_t>(size) > kMaximumBytes - bom) return kTooLarge;
		updated.resize(bom + size);
		if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, edited.data(), static_cast<int>(edited.size()),
			reinterpret_cast<char*>(updated.data() + bom), size, nullptr, nullptr) != size) return kEncoding;
		return std::nullopt;
	}
};

std::optional<Problem> Prepare(const Bytes& bytes, const std::vector<SearchMatch>& hits,
	std::optional<std::size_t> selected, const SearchQuery& query, const RemoteSearchWords& words,
	Bytes& updated, std::size_t& changed)
{
	PinnedText document;
	std::wstring text;
	if (const auto problem = document.Decode(bytes, text)) return problem;

	std::wstring edited;
	edited.reserve(text.size());
	std::int64_t line = 1;
	std::size_t start = 0;
	std::size_t end = (std::min)(text.find_first_of(L"\r\n"), text.size());
	std::size_t copied = 0;
	for (std::size_t i = 0; i < hits.size(); ++i) {
		const auto& hit = hits[i];
		while (line < hit.Line()) {
			if (end == text.size()) return kConflict;
			start = end + 1;
			if (text[end] == L'\r' && start < text.size() && text[start] == L'\n') ++start;
			end = (std::min)(text.find_first_of(L"\r\n", start), text.size());
			++line;
		}
		const auto column = static_cast<std::size_t>(hit.Column() - 1);
		const auto offset = column - static_cast<std::size_t>(hit.PreviewOffset());
		const auto row = std::wstring_view(text).substr(start, end - start);
		if (offset > row.size() || row.substr(offset, hit.Preview().size()) != hit.Preview()) return kConflict;
		// A clipped or untrusted preview cannot establish the actual word boundary.
		if (query.WholeWord() && !words.Matches(row, column, hit.Length())) return kConflict;
		if (selected && *selected != i) continue;
		const auto position = start + column;
		edited.append(text, copied, position - copied);
		const auto original = row.substr(column, hit.Length());
		const auto& replacement = query.ReplaceText();
		if (query.PreserveCase()) {
			const auto mapped = workbench::search::ApplyPreserveCase(replacement, original);
			if (mapped != original) ++changed;
			edited.append(mapped);
		} else {
			if (replacement != original) ++changed;
			edited.append(replacement);
		}
		copied = position + hit.Length();
	}
	edited.append(text, copied, text.size() - copied);
	return document.Encode(bytes, edited, updated);
}

} // namespace

RemoteReplaceReceipt::RemoteReplaceReceipt(std::wstring path, RemoteVersion version, std::size_t replaced,
	std::size_t checked)
	: m_path(std::move(path)), m_version(std::move(version)), m_replaced(replaced), m_checked(checked) {}

void RemoteReplaceResult::RecordConfirmed(RemoteVersion committed, std::size_t changes, std::size_t checked)
{
	m_completed.emplace_back(path, std::move(committed), changes, checked);
	replaced += changes;
}

struct RemoteReplace::Impl final : std::enable_shared_from_this<Impl> {
	Impl(RemoteSession& owner, RemoteFiles& service, RemoteNativeSearch* evaluator)
		: session(owner), files(service), native(evaluator) {}

	struct Target {
		const std::wstring path;
		const RemoteVersion version;
		const std::vector<SearchMatch> hits;
	};
	struct Operation {
		Operation(std::vector<Target> files, std::optional<std::size_t> match, SearchQuery edit, RemoteSearchWords terms)
			: targets(std::move(files)), selection(match), query(std::move(edit)), words(std::move(terms)) {}
		Id id{};
		RemoteFiles::Id transfer{};
	private:
		friend struct Impl;
		friend class RemoteReplace;
		Callback callback;
		RemoteReplaceResult result;
		const std::vector<Target> targets;
		const std::optional<std::size_t> selection;
		const SearchQuery query;
		const RemoteSearchWords words;
		std::function<void(std::size_t)> progress;
		std::size_t changed{};
		bool stopAfterCommit{};
		const Target& Current() const { return targets[result.Completed().size()]; }
		std::size_t outputSize{};
		bool replayNative{};
		bool preparing{};
		bool writing{};
		bool cancelling{};
	};
	using Pending = std::shared_ptr<Operation>;

	RemoteSession& session;
	RemoteFiles& files;
private:
	friend class RemoteReplace;
	RemoteNativeSearch* const native;
	Pending active;
	Id next{};
	bool closed{};
	std::vector<std::pair<std::wstring, RemoteVersion>> uncertain;

	// Observers do not own the transfer. A detached view must not turn
	// progress into an implicit retry or keep a completed operation busy.
	template<class Observer, class Value>
	static void Notify(Observer& observer, Value&& value) noexcept
	{
		/* No transport state is delegated to the observer. */
		(void)platform::foundation::CallbackBoundary::Try([&] { observer(std::forward<Value>(value)); });
	}

	void Complete(const Pending& op, std::wstring code = {}, std::wstring message = {})
	{
		if (!op->callback) return;
		if (active == op) active.reset();
		auto callback = std::move(op->callback);
		op->result.errorCode = std::move(code);
		op->result.message = std::move(message);
		if (!closed && op->writing && op->result.OutcomeUnknown()) {
			uncertain.emplace_back(op->result.path, op->Current().version);
		}
		Notify(callback, std::move(op->result));
	}

	void Fail(const Pending& op, Problem error)
	{
		Complete(op, error.code, error.message);
	}

	// Inline rejection, file reads and write acknowledgements can all
	// advance to a new transfer. A submission exception must settle the
	// current operation without affecting a successor started by a callback.
	template<class Step>
	void Advance(const Pending& op, Step step)
	{
		if (active != op) return;
		platform::foundation::CallbackBoundary::Invoke(step, [this, &op] {
			// An inline completion can already have released this operation.
			if (active != op) return;
			if (closed) Complete(op, op->writing ? L"outcome_unknown" : L"cancelled");
			else Fail(op, op->writing ? kUnknown : Problem{ L"internal", L"Could not advance replacement." });
		});
	}

	void Next(const Pending& op)
	{
		const auto& target = op->Current();
		op->result.path = target.path;
		op->changed = 0;
		op->writing = false;
		op->transfer = 0;
		if (closed || op->stopAfterCommit) return Fail(op, { L"cancelled", L"Replacement stopped." });
		if (!session.IsConnected() || !target.version.Matches(session.Snapshot(), target.path))
			return Fail(op, kStale);
		if (uncertain.size() >= 64 && std::none_of(uncertain.begin(), uncertain.end(),
			[&](const auto& item) { return item.first == target.path; })) return Fail(op, kReconcile);

		const auto transfer = files.Read(target.path, target.version, kMaximumBytes,
			[self = shared_from_this(), op](RemoteContent content) {
				self->Advance(op, [&] { self->Read(op, std::move(content)); });
			});
		if (active != op) return; // inline rejection
		op->transfer = transfer;
		if (!transfer) return Fail(op, kStale);
		if (op->progress && !op->result.Completed().empty()) {
			Notify(op->progress, op->result.Completed().size());
		}
	}

	void Confirmed(const Pending& op, RemoteVersion version)
	{
		op->result.RecordConfirmed(std::move(version), op->changed,
			op->selection ? 1 : op->Current().hits.size());
		op->writing = false;
		if (op->result.Completed().size() == op->targets.size()) {
			if (op->targets.size() == 1) op->result.version = op->result.Completed().front().Version();
			return Complete(op);
		}
		Next(op);
	}

	void Written(const Pending& op, RemoteMetadata response)
	{
		if (active != op) return;
		if (!response.Succeeded()) {
			return Complete(op, std::move(response.errorCode), std::move(response.message));
		}
		const auto& entry = response.entry;
		if (response.epoch != op->result.epoch || entry.path != op->result.path || entry.type != L"file" ||
			entry.size != op->outputSize || !entry.version.Matches(session.Snapshot(), entry.path)) {
			return Fail(op, kUnknown);
		}
		Confirmed(op, std::move(response.entry.version));
	}

	void Read(const Pending& op, RemoteContent content)
	{
		if (active != op) return;
		if (!content.Succeeded()) {
			return Complete(op, std::move(content.errorCode), std::move(content.message));
		}
		if (content.epoch != op->result.epoch || content.version != op->Current().version ||
			!content.version.Matches(session.Snapshot(), op->result.path)) return Fail(op, kStale);

		// The read confirms the observed bytes, never the outcome of a lost
		// acknowledgement. A repeated token needs a separate user decision.
		const auto earlier = std::find_if(uncertain.begin(), uncertain.end(),
			[&](const auto& item) { return item.first == op->result.path; });
		if (earlier != uncertain.end()) {
			const bool same = earlier->second == content.version;
			uncertain.erase(earlier);
			if (same) return Fail(op, kReconcile);
		}
		if (op->replayNative) {
			op->preparing = true;
			op->transfer = 0;
			const bool admitted = native->Prepare(std::move(content.bytes), op->Current().hits, op->selection, op->query,
				[weak = weak_from_this(), op](RemoteNativeSearch::Preparation state, Bytes bytes, std::size_t changes) {
					if (const auto self = weak.lock()) self->Advance(op, [&] {
						using Preparation = RemoteNativeSearch::Preparation;
						op->preparing = false;
						const auto& target = op->Current();
						if (!self->session.IsConnected() || !target.version.Matches(self->session.Snapshot(), target.path))
							return self->Fail(op, kStale);
						op->changed = changes;
						switch (state) {
						case Preparation::Unchanged: return self->Confirmed(op, target.version);
						case Preparation::Changed: return self->Publish(op, std::move(bytes));
						case Preparation::TooLarge: return self->Fail(op, kTooLarge);
						case Preparation::Conflict: return self->Fail(op, kConflict);
						case Preparation::Unsupported:
							return self->Fail(op, { L"unsupported", L"Invalid expression or lossy conversion." });
						case Preparation::Failed:
							return self->Fail(op, { L"internal", L"Native replacement did not finish." });
						}
					});
				});
			if (!admitted) Fail(op, { L"busy", L"The native search worker is unavailable." });
			return;
		}
		Bytes updated;
		if (const auto error = Prepare(content.bytes, op->Current().hits, op->selection, op->query, op->words, updated, op->changed)) {
			return Fail(op, *error);
		}
		if (updated == content.bytes) {
			return Confirmed(op, std::move(content.version));
		}
		Publish(op, std::move(updated));
	}

	void Publish(const Pending& op, Bytes updated)
	{
		op->writing = true;
		op->outputSize = updated.size();
		op->transfer = files.Write(op->result.path, op->Current().version, std::move(updated),
			[self = shared_from_this(), op](RemoteMetadata result) {
				self->Advance(op, [&] { self->Written(op, std::move(result)); });
			});
	}

	Id Begin(const RemoteSearchResults& source, std::optional<std::size_t> fileIndex,
		std::optional<std::size_t> matchIndex, SearchQuery query, bool confirmed,
		Callback callback, std::function<void(std::size_t)> progress)
	{
		if (!callback) return 0;
		const auto& scope = session.Snapshot();
		const auto first = fileIndex.value_or(0);
		RemoteSearchWords words(query);
		auto makeOperation = [&](std::vector<Target> targets) {
			auto op = std::make_shared<Operation>(std::move(targets), matchIndex, std::move(query), std::move(words));
			op->callback = std::move(callback);
			op->result.epoch = scope.epoch;
			op->result.scope = scope.options;
			if (first < source.paths.size()) op->result.path = source.paths[first];
			return op;
		};
		const auto reject = [&](Problem reason) -> Id { Fail(makeOperation({}), reason); return 0; };
		if (closed || !session.IsConnected()) return reject({ L"disconnected", L"Remote replacement unavailable." });
		if (active || next == (std::numeric_limits<Id>::max)()) return reject({ L"busy", L"A replacement is pending." });
		if (!confirmed) return reject({ L"consent_required", L"Confirm this optimistic remote save." });
		if (const auto error = Validate(scope, source, fileIndex, matchIndex, query, words, native != nullptr)) return reject(*error);
		std::erase_if(uncertain, [&](const auto& item) { return !item.second.Matches(scope, item.first); });
		const auto end = fileIndex ? first + 1 : source.paths.size();
		std::vector<Target> targets;
		targets.reserve(end - first);
		for (auto i = first; i < end; ++i) {
			targets.emplace_back(source.paths[i], source.versions[i], source.results.Files()[i].Matches());
		}
		const auto op = makeOperation(std::move(targets));
		op->replayNative = source.NativePattern().has_value();
		op->result.m_completed.reserve(end - first);
		op->progress = std::move(progress);
		op->id = ++next;
		active = op;
		Advance(op, [&] { Next(op); });
		return active == op ? op->id : 0;
	}

	bool Cancel(Id id)
	{
		auto op = active;
		if (!op || op->id != id || op->cancelling || op->stopAfterCommit) return false;
		if (op->preparing) {
			native->CancelPreparation();
			op->preparing = false;
			Fail(op, { L"cancelled", L"Replacement stopped before staging." });
			return true;
		}
		if (!files.Cancel(op->transfer)) {
			if (!op->writing || op->result.Completed().size() + 1 >= op->targets.size()) return false;
			op->stopAfterCommit = true;
			return true;
		}
		op->cancelling = true;
		return true;
	}

	void Shutdown() noexcept
	{
		if (closed) return;
		closed = true;
		auto op = active;
		if (!op) return;
		Advance(op, [&] {
			Cancel(op->id);
			if (active != op) return;
			if (!op->writing) return Fail(op, { L"cancelled", L"Remote replacement stopped." });
			if (op->cancelling) return Fail(op, { L"cleanup_failed", L"Staging cleanup was not confirmed." });
			Fail(op, kUnknown);
		});
	}
};

RemoteReplace::RemoteReplace(RemoteSession& session, RemoteFiles& files, RemoteNativeSearch* evaluator)
	: m_impl(std::make_shared<Impl>(session, files, evaluator)) {}

RemoteReplace::~RemoteReplace() { Shutdown(); }

RemoteReplace::Id RemoteReplace::Replace(const RemoteSearchResults& source, std::optional<std::size_t> fileIndex,
	std::optional<std::size_t> matchIndex, SearchQuery query, bool acceptOptimisticSave, Callback callback,
	std::function<void(std::size_t)> progress)
{
	const auto self = m_impl;
	return self->Begin(source, fileIndex, matchIndex, std::move(query), acceptOptimisticSave,
		std::move(callback), std::move(progress));
}

bool RemoteReplace::Busy() const noexcept { return m_impl->active != nullptr; }
bool RemoteReplace::Cancel(Id id) { const auto self = m_impl; return self->Cancel(id); }
void RemoteReplace::Shutdown() noexcept { const auto self = m_impl; self->Shutdown(); }

} // namespace remote
