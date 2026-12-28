/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "remote/presentation/RemoteMarkdownImages.h"

#include "markdown/MarkdownRemoteImageFetcher.h"
#include "remote/identity/RemoteIdentity.h"

#include <sakura/foundation/CallbackBoundary.h>

#include <condition_variable>
#include <mutex>
#include <utility>

namespace remote {

using markdown::ERemoteImageFetchOutcome;
using markdown::RemoteImageFetchResult;

class RemoteMarkdownImages::Render final : public markdown::IMarkdownRemoteImageFetcher {
public:
	RemoteImageFetchResult Fetch(std::wstring_view path,
		const platform::request::IRequestCancellation* cancellation) override
	{
		if (!RemoteFiles::ValidPath(path)) return RemoteImageFetchResult{ ERemoteImageFetchOutcome::InvalidUrl };
		std::unique_lock lock(m_mutex);
		if (m_phase != Phase::Idle) return RemoteImageFetchResult{ ERemoteImageFetchOutcome::Cancelled };
		if (!m_deadline) m_deadline = Clock::now() + std::chrono::seconds(15);
		m_path = path;
		m_phase = Phase::Queued;
		for (;;) {
			lock.unlock();
			const bool cancelled = cancellation && cancellation->IsCancellationRequested();
			lock.lock();
			if (cancelled || m_phase == Phase::Retired || Clock::now() >= *m_deadline) {
				m_phase = Phase::Retired;
				m_result = {};
				return RemoteImageFetchResult{ ERemoteImageFetchOutcome::Cancelled };
			}
			if (m_phase == Phase::Ready) {
				m_phase = Phase::Idle;
				return std::exchange(m_result, {});
			}
			m_changed.wait_for(lock, std::chrono::milliseconds(40));
		}
	}

	// Claim exactly one request. Never call into RemoteFiles with the lock
	// held: rejection and cancellation may both complete synchronously.
	bool Take(std::wstring& path)
	{
		std::lock_guard lock(m_mutex);
		if (m_phase == Phase::Queued) {
			path = std::move(m_path);
			m_phase = Phase::Reading;
		}
		return m_phase != Phase::Retired;
	}

	void Finish(RemoteImageFetchResult result)
	{
		std::lock_guard lock(m_mutex);
		if (m_phase != Phase::Reading) return;
		m_result = std::move(result);
		m_phase = Phase::Ready;
		m_changed.notify_one();
	}

	void Retire()
	{
		std::lock_guard lock(m_mutex);
		m_phase = Phase::Retired;
		m_changed.notify_one();
	}

private:
	using Clock = std::chrono::steady_clock;
	enum class Phase { Idle, Queued, Reading, Ready, Retired };
	std::mutex m_mutex;
	std::condition_variable m_changed;
	Phase m_phase{ Phase::Idle };
	std::optional<Clock::time_point> m_deadline;
	std::wstring m_path;
	RemoteImageFetchResult m_result;
};

RemoteMarkdownImages::~RemoteMarkdownImages()
{
	Reset();
}

std::shared_ptr<markdown::IMarkdownRemoteImageFetcher> RemoteMarkdownImages::Begin(std::wstring_view sourceUri)
{
	Reset();
	const auto& snapshot = m_session.Snapshot();
	if (!m_session.IsConnected() || snapshot.browsing
		|| !RemoteWorkspaceRelativePath(snapshot.options, sourceUri)) return {};
	m_source = sourceUri;
	m_epoch = snapshot.epoch;
	m_render = std::make_shared<Render>();
	return m_render;
}

bool RemoteMarkdownImages::Matches(std::wstring_view sourceUri) const
{
	return m_render && m_source == sourceUri && m_session.IsConnected()
		&& m_session.Snapshot().epoch == m_epoch;
}

void RemoteMarkdownImages::Poll(std::wstring_view sourceUri)
{
	if (!m_render) return;
	if (!Matches(sourceUri)) return Reset();
	std::wstring path;
	if (!m_render->Take(path)) {
		if (m_read) (void)m_files.Cancel(std::exchange(m_read, 0));
		return;
	}
	if (path.empty()) return;
	// The remote provider pins every chunk to one version and rejects
	// symlink traversal. No Windows filesystem or URL fallback on failure.
	constexpr std::size_t maximumBytes = 8U << 20;
	m_read = m_files.Read(path, std::nullopt, maximumBytes,
		[render = m_render, &session = m_session, path, epoch = m_epoch](RemoteContent content) {
			// Always settle the render, including allocation or snapshot failures.
			// Finish ignores a late result after cancellation or a new epoch.
			auto result = platform::foundation::CallbackBoundary::Invoke([&] {
				if (!content.Succeeded() || content.epoch != epoch || !session.IsConnected()
					|| !content.version.Matches(session.Snapshot(), path) || content.bytes.empty()) {
					return RemoteImageFetchResult{};
				}
				const bool svg = path.size() >= 4 && _wcsicmp(path.c_str() + path.size() - 4, L".svg") == 0;
				return RemoteImageFetchResult::FromBody(std::move(content.bytes), svg ? L"image/svg+xml" : L"");
			}, []() noexcept { return RemoteImageFetchResult{}; });
			render->Finish(std::move(result));
		});
}

void RemoteMarkdownImages::Reset() noexcept
{
	if (auto render = std::exchange(m_render, {})) render->Retire();
	if (m_read) (void)m_files.Cancel(std::exchange(m_read, 0));
	m_source.clear();
	m_epoch = 0;
}

} // namespace remote
