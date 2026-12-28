/*! @file
 * @brief Bounded Windows evaluation of version-pinned Linux search candidates.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "remote/development/RemoteNativeSearch.h"
#include "charset/CCodeFactory.h"
#include "env/DLLSHAREDATA.h"
#include "remote/identity/RemoteIdentity.h"
#include "workbench/RetiringWorker.h"
#include "workbench/search/WorkspaceSearchEngine.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <utility>

namespace remote {
namespace {

using platform::foundation::CallbackBoundary;
using workbench::search::ESearchCompletion;
using workbench::search::SearchCancelPredicate;
using workbench::search::SearchEncoding;
using workbench::search::SearchMatch;
using workbench::search::SearchQuery;
using workbench::search::WorkspaceTextSearch;
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t kMaxBytes = 2U << 20;
constexpr std::size_t kMaxHits = 256;

// The same converters used by RemoteEditor must reproduce every source byte
// and every output UTF-16 unit. Never accept a best-fit CP932 substitution.
class SearchDocument final {
public:
	[[nodiscard]] const auto& Text() const noexcept { return m_text; }

	bool Decode(const Bytes& bytes, SearchEncoding requested)
	{
		if (bytes.size() > kMaxBytes) return false;
		const auto source = bytes.empty() ? std::string_view{}
			: std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		const bool le = source.starts_with("\xff\xfe");
		const bool be = source.starts_with("\xfe\xff");
		m_bom = le || be || source.starts_with("\xef\xbb\xbf");
		auto kind = le ? SearchEncoding::Utf16LE : be ? SearchEncoding::Utf16BE : SearchEncoding::Utf8;
		if (requested == SearchEncoding::Cp932 && !m_bom) kind = SearchEncoding::Cp932;
		if (requested != SearchEncoding::Auto && requested != kind) return false;
		m_code = le ? CODE_UNICODE : be ? CODE_UNICODEBE : kind == SearchEncoding::Cp932 ? CODE_SJIS : CODE_UTF8;
		if (source.empty()) return true;
		const auto decoded = CCodeFactory::LoadFromCode(m_code, source);
		if (!decoded || decoded.Destination().empty() || !Valid(decoded.Destination())) return false;
		const auto encoded = CCodeFactory::ConvertToCode(m_code, decoded.Destination());
		if (!encoded || encoded.Destination() != source || (m_bom && decoded.Destination().front() != 0xfeff))
			return false;
		m_text = decoded.Destination().substr(m_bom ? 1 : 0);
		return true;
	}

	RemoteNativeSearch::Preparation Encode(std::wstring text, Bytes& bytes) const
	{
		using Result = RemoteNativeSearch::Preparation;
		if (text == m_text) return Result::Unchanged;
		if (m_bom) text.insert(text.begin(), 0xfeff);
		if (text.size() > kMaxBytes) return Result::TooLarge;
		if (!Valid(text)) return Result::Unsupported;
		if (text.empty()) return Result::Changed;
		const auto encoded = CCodeFactory::ConvertToCode(m_code, text);
		if (!encoded || encoded.Destination().empty()) return Result::Unsupported;
		if (encoded.Destination().size() > kMaxBytes) return Result::TooLarge;
		const auto decoded = CCodeFactory::LoadFromCode(m_code, encoded.Destination());
		if (!decoded || decoded.Destination() != text) return Result::Unsupported;
		bytes.assign(encoded.Destination().begin(), encoded.Destination().end());
		return Result::Changed;
	}

private:
	static bool Valid(const std::wstring& text)
	{
		return text.find(L'\0') == text.npos && (text.empty() ||
			::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
				static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr) > 0);
	}

	ECodeType m_code = CODE_UTF8;
	bool m_bom = false;
	std::wstring m_text;
};

// A cancellation withdraws the owner-side continuation immediately. The
// worker can finish the current library call, then drops the stale packet.
class Computation final {
public:
	using Work = std::function<void(const SearchCancelPredicate&)>;
	explicit Computation(Work work) : m_work(std::move(work)) {}
	void Run() noexcept
	{
		m_succeeded = CallbackBoundary::Try([&] {
			if (!m_cancelled.load(std::memory_order_acquire))
				m_work([this] { return m_cancelled.load(std::memory_order_acquire); });
		});
		m_ready.store(true, std::memory_order_release);
	}

	void Cancel() noexcept { m_cancelled.store(true, std::memory_order_release); }
	[[nodiscard]] bool Ready() const noexcept { return m_ready.load(std::memory_order_acquire); }
	[[nodiscard]] bool Succeeded() const noexcept { return m_succeeded; }

private:
	Work m_work;
	std::atomic<bool> m_cancelled{ false };
	std::atomic<bool> m_ready{ false };
	bool m_succeeded = false;
};

class Channel final {
public:
	void Submit(const std::shared_ptr<Computation>& job)
	{
		const std::lock_guard lock(m_mutex);
		m_pending = job;
		m_changed.notify_one();
	}

	void Stop()
	{
		const std::lock_guard lock(m_mutex);
		m_stopped = true;
		m_pending.reset();
		m_changed.notify_one();
	}

	void Run()
	{
		for (;;) {
			std::shared_ptr<Computation> next;
			{
				std::unique_lock lock(m_mutex);
				m_changed.wait(lock, [this] { return m_pending || m_stopped; });
				if (m_stopped) return;
				next = std::move(m_pending);
			}
			next->Run();
		}
	}

private:
	std::mutex m_mutex;
	std::condition_variable m_changed;
	std::shared_ptr<Computation> m_pending;
	bool m_stopped = false;
};

} // namespace

class RemoteNativeSearch::Impl final : public std::enable_shared_from_this<Impl> {
public:
	Impl(RemoteSession& session, RemoteDevelopment& development, RemoteFiles& files)
		: m_session(session), m_development(development), m_files(files) {}

private:
	friend class RemoteNativeSearch;
	// UI-owned operation and worker-owned packet never share mutable fields.
	class Scan final {
	public:
		Scan(Id ticket, std::uint64_t epoch, SearchQuery query, Callback receive)
			: m_ticket(ticket), m_pattern(std::move(query)), m_receive(std::move(receive))
		{
			m_result.epoch = epoch;
			m_result.PinNativePattern(m_pattern);
		}
	private:
		friend class Impl;
		const Id m_ticket;
		const SearchQuery m_pattern;
		Callback m_receive;
		RemoteSearchResults m_result;
		std::vector<RemoteEntry> m_entries;
		std::shared_ptr<WorkspaceTextSearch> m_expression;
		std::size_t m_index = 0;
		RemoteDevelopment::Id m_listing = 0;
		RemoteFiles::Id m_reading = 0;
	};

	using Pending = std::shared_ptr<Scan>;
	class Matches final {
		friend class Impl;
		std::shared_ptr<WorkspaceTextSearch> m_expression;
		ESearchCompletion m_status = ESearchCompletion::Complete;
		std::vector<SearchMatch> m_hits;
		bool m_skipped = false;
	};

	class Edit final {
		friend class Impl;
		Preparation m_status = Preparation::Failed;
		Bytes m_bytes;
		std::size_t m_changed = 0;
	};

	RemoteSession& m_session;
	RemoteDevelopment& m_development;
	RemoteFiles& m_files;
	std::shared_ptr<Channel> m_channel = std::make_shared<Channel>();
	workbench::RetiringWorker m_worker;
	std::shared_ptr<Computation> m_running;
	std::function<void(bool)> m_completed;
	Pending m_scan;
	Id m_last = 0;
	bool m_closed = false;

	bool Submit(Computation::Work work, std::function<void(bool)> completed)
	{
		if (m_closed || m_running) return false;
		if (!m_worker.Started() && !m_worker.TryStart([](const std::shared_ptr<Channel>& channel) {
			channel->Run();
		}, m_channel)) return false;
		auto job = std::make_shared<Computation>(std::move(work));
		m_channel->Submit(job);
		m_running = std::move(job);
		m_completed = std::move(completed);
		return true;
	}

	void Withdraw() noexcept
	{
		if (m_running) m_running->Cancel();
		m_running.reset();
		m_completed = {};
	}

	void Poll()
	{
		if (!m_running || !m_running->Ready()) return;
		const bool succeeded = m_running->Succeeded();
		m_running.reset();
		auto completed = std::exchange(m_completed, {});
		completed(succeeded);
	}

	void Finish(const Pending& op, std::wstring error = {}, std::wstring message = {})
	{
		if (op != m_scan) return;
		m_scan.reset();
		op->m_result.errorCode = std::move(error);
		op->m_result.message = std::move(message);
		auto receive = std::move(op->m_receive);
		(void)CallbackBoundary::Try([&] { receive(std::move(op->m_result)); });
	}

	template<class Step>
	void Advance(const Pending& op, Step step)
	{
		if (op != m_scan) return;
		if (m_closed || !m_session.IsConnected() || m_session.Snapshot().epoch != op->m_result.epoch)
			return Finish(op, L"disconnected");
		if (!CallbackBoundary::Try(step)) Finish(op, L"internal");
	}

	void List(const Pending& op)
	{
		const auto ticket = m_development.SearchCandidates(op->m_pattern,
			[weak = weak_from_this(), op](RemoteFileResult status, std::vector<RemoteEntry> entries,
				bool truncated, std::size_t skipped) {
				if (const auto self = weak.lock()) self->Advance(op, [&] {
					op->m_listing = 0;
					if (!status.Succeeded()) return self->Finish(op, std::move(status.errorCode), std::move(status.message));
					if (status.epoch != op->m_result.epoch) return self->Finish(op, L"stale_version");
					op->m_result.skipped = skipped;
					if (truncated) op->m_result.results.Finish(ESearchCompletion::LimitHit);
					op->m_entries = std::move(entries);
					self->Next(op);
				});
			});
		if (op == m_scan) op->m_listing = ticket;
	}

	void Next(const Pending& op)
	{
		if (op->m_index == op->m_entries.size()) return Finish(op);
		const auto& entry = op->m_entries[op->m_index];
		if (!entry.version.Matches(m_session.Snapshot(), entry.path)) return Finish(op, L"stale_version");
		const auto ticket = m_files.Read(entry.path, entry.version, kMaxBytes,
			[weak = weak_from_this(), op](RemoteContent file) {
				if (const auto self = weak.lock()) self->Advance(op, [&] {
					op->m_reading = 0;
					if (!file.Succeeded()) return self->Finish(op, std::move(file.errorCode), std::move(file.message));
					const auto& expected = op->m_entries[op->m_index];
					if (file.epoch != op->m_result.epoch || file.version != expected.version || file.bytes.size() != expected.size)
						return self->Finish(op, L"stale_version");
					self->Evaluate(op, std::move(file.bytes));
				});
			});
		if (op == m_scan) op->m_reading = ticket;
	}

	void Evaluate(const Pending& op, Bytes bytes)
	{
		const auto packet = std::make_shared<Matches>();
		const auto remaining = kMaxHits - op->m_result.results.MatchCount();
		const bool admitted = Submit([packet, pattern = op->m_expression, encoding = op->m_pattern.Encoding(),
			bytes = std::move(bytes), remaining](const SearchCancelPredicate& cancelled) {
			SearchDocument document;
			if (!document.Decode(bytes, encoding)) {
				packet->m_skipped = true;
				return;
			}
			packet->m_status = pattern->Collect(document.Text(), remaining, cancelled, packet->m_hits);
		}, [weak = weak_from_this(), op, packet](bool succeeded) {
			if (const auto self = weak.lock()) self->Advance(op, [&] {
				if (!succeeded) return self->Finish(op, L"internal");
				auto& result = op->m_result;
				const auto& item = op->m_entries[op->m_index++];
				if (packet->m_skipped) ++result.skipped;
				if (!packet->m_hits.empty()) {
					const auto uri = RemoteFileUri(self->m_session.Snapshot().options, item.path);
					if (!uri) return self->Finish(op, L"invalid_response");
					const auto slash = item.path.rfind(L'/');
					result.results.AddFile({ uri->ToString(), slash == item.path.npos ? L"" : item.path.substr(0, slash),
						item.path.substr(slash + 1), std::move(packet->m_hits) });
					result.paths.push_back(item.path);
					result.versions.push_back(item.version);
				}
				if (packet->m_status != ESearchCompletion::Complete) {
					result.results.Finish(packet->m_status, op->m_expression->FailureText());
					return self->Finish(op);
				}
				self->Next(op);
			});
		});
		if (!admitted) Finish(op, L"busy");
	}

	Id Start(SearchQuery query, Callback receive)
	{
		if (!receive) return 0;
		const auto reject = [&](const wchar_t* reason) -> Id {
			RemoteSearchResults result;
			result.epoch = m_session.Snapshot().epoch;
			result.errorCode = reason;
			receive(std::move(result));
			return 0;
		};
		if (m_closed || !m_session.IsConnected()) return reject(L"disconnected");
		if (m_scan || m_running || m_last == (std::numeric_limits<Id>::max)()) return reject(L"busy");
		if ((query.UseRegex() || query.WholeWord()) && !GetDllShareDataPtr()) return reject(L"unsupported");
		if (!IsValidRemoteSearchQuery(query) || !query.ReplaceText().empty() || query.PreserveCase())
			return reject(L"invalid_params");
		const auto op = std::make_shared<Scan>(++m_last, m_session.Snapshot().epoch, std::move(query), std::move(receive));
		m_scan = op;
		Advance(op, [&] {
			const auto packet = std::make_shared<Matches>();
			const bool admitted = Submit([packet, pattern = op->m_pattern](const SearchCancelPredicate&) {
				packet->m_expression = std::make_shared<WorkspaceTextSearch>(pattern);
			}, [weak = weak_from_this(), op, packet](bool succeeded) {
				if (const auto self = weak.lock()) self->Advance(op, [&] {
					if (!succeeded) return self->Finish(op, L"internal");
					op->m_expression = std::move(packet->m_expression);
					if (op->m_expression->Status() != ESearchCompletion::Complete) {
						op->m_result.results.Finish(op->m_expression->Status(), op->m_expression->FailureText());
						return self->Finish(op);
					}
					self->List(op);
				});
			});
			if (!admitted) Finish(op, L"busy");
		});
		return m_scan == op ? op->m_ticket : 0;
	}

	bool Cancel(Id id)
	{
		const auto op = m_scan;
		if (!op || op->m_ticket != id) return false;
		Withdraw();
		const auto listing = op->m_listing;
		const auto reading = op->m_reading;
		op->m_result.results.Finish(ESearchCompletion::Cancelled);
		// Revoke the operation before either transport cancellation can invoke
		// an inline reply. Notify the owner only after the last borrowed access.
		m_scan.reset();
		if (listing) m_development.Cancel(listing);
		if (reading) m_files.Cancel(reading);
		op->m_result.errorCode = L"cancelled";
		auto receive = std::move(op->m_receive);
		(void)CallbackBoundary::Try([&] { receive(std::move(op->m_result)); });
		return true;
	}

	bool Prepare(Bytes bytes, std::vector<SearchMatch> matches, std::optional<std::size_t> selected,
		SearchQuery query, Prepared receive)
	{
		if (!receive || m_scan || !IsValidRemoteSearchQuery(query)) return false;
		const auto packet = std::make_shared<Edit>();
		return Submit([packet, bytes = std::move(bytes), matches = std::move(matches), selected,
			query = std::move(query)](const SearchCancelPredicate& cancelled) {
			SearchDocument document;
			if (!document.Decode(bytes, query.Encoding())) {
				packet->m_status = Preparation::Unsupported;
				return;
			}
			WorkspaceTextSearch pattern(query, true);
			std::wstring output;
			switch (pattern.Rebuild(document.Text(), matches, selected, kMaxHits, kMaxBytes, cancelled, output, packet->m_changed)) {
			case WorkspaceTextSearch::Edit::Ready:
				packet->m_status = document.Encode(std::move(output), packet->m_bytes);
				break;
			case WorkspaceTextSearch::Edit::Conflict: packet->m_status = Preparation::Conflict; break;
			case WorkspaceTextSearch::Edit::TooLarge: packet->m_status = Preparation::TooLarge; break;
			case WorkspaceTextSearch::Edit::InvalidPattern: packet->m_status = Preparation::Unsupported; break;
			case WorkspaceTextSearch::Edit::Cancelled: break; // Withdraw already revoked the continuation.
			}
		}, [packet, receive = std::move(receive)](bool succeeded) {
			receive(succeeded ? packet->m_status : Preparation::Failed, std::move(packet->m_bytes), packet->m_changed);
		});
	}

	void Shutdown() noexcept
	{
		if (m_closed) return;
		m_closed = true;
		if (m_scan) Cancel(m_scan->m_ticket);
		Withdraw();
		m_channel->Stop();
		m_worker.Retire();
	}
};

RemoteNativeSearch::RemoteNativeSearch(RemoteSession& session, RemoteDevelopment& development, RemoteFiles& files)
	: m_impl(std::make_shared<Impl>(session, development, files)) {}
RemoteNativeSearch::~RemoteNativeSearch() { Shutdown(); }
RemoteNativeSearch::Id RemoteNativeSearch::Search(SearchQuery query, Callback callback)
{
	const auto self = m_impl;
	return self->Start(std::move(query), std::move(callback));
}

bool RemoteNativeSearch::Prepare(Bytes bytes, std::vector<SearchMatch> matches,
	std::optional<std::size_t> selected, SearchQuery query, Prepared receive)
{
	return m_impl->Prepare(std::move(bytes), std::move(matches), selected, std::move(query), std::move(receive));
}

void RemoteNativeSearch::CancelPreparation() noexcept
{
	if (!m_impl->m_scan) m_impl->Withdraw();
}

bool RemoteNativeSearch::Cancel(Id id) { const auto self = m_impl; return self->Cancel(id); }
void RemoteNativeSearch::Poll() { const auto self = m_impl; self->Poll(); }
void RemoteNativeSearch::Shutdown() noexcept { const auto self = m_impl; self->Shutdown(); }

} // namespace remote
