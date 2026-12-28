/*! @file
 * @brief Typed GitHub repository HTTP-envelope read boundary.
 */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#pragma once

#include "senp/github/GhConnectionLifecycle.h"

#include <sakura/serialization/JsoncDocument.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace senp::github {

//! Largest page body a read can succeed with: the strict parser admits no
//! more, and this boundary has no streaming parser - one DOM per read lane.
inline constexpr std::size_t kMaximumRepositoryPageBodyBytes
	= platform::serialization::CJsoncDocument::kMaximumInputBytes;

//! `gh api --include` prints a status line and the response headers ahead of
//! the body in one stdout stream, so every repository-read capture is bounded
//! at the page-body limit plus a fixed 64 KiB header allowance. Both launch
//! paths pass this same bound to the process runner: the credential seam in
//! CGhRepositoryReader::Read and the policy's CGhToolPolicy::ReadRepository.
inline constexpr std::size_t kMaximumRepositoryReadOutputBytes
	= kMaximumRepositoryPageBodyBytes + 64u * 1024u;

enum class GhRepositoryResponseStatus : std::uint8_t {
	Succeeded,
	NotModified,
	RateLimited,
	Forbidden,
	NotFound,
	Unauthorized,
	InvalidRequest,
	ToolUnavailable,
	UnsupportedVersion,
	Failed,
	TimedOut,
	Cancelled,
	OutputLimitExceeded,
	InvalidEnvelope,
	InvalidJson,
};

class GhRepositoryResponse final {
public:
	GhRepositoryResponse(GhRepositoryResponseStatus status, int httpStatus,
		std::vector<std::uint8_t> body, std::optional<std::string> etag,
		std::uint32_t currentPage, std::optional<std::uint32_t> nextPage,
		std::optional<std::uint32_t> retryAfterSeconds = std::nullopt,
		std::optional<std::uint64_t> rateLimitResetUnixSeconds
			= std::nullopt,
		std::optional<std::uint64_t> retryAfterUnixSeconds = std::nullopt
	);
	[[nodiscard]] GhRepositoryResponseStatus Status() const noexcept { return m_status; }
	[[nodiscard]] int HttpStatus() const noexcept { return m_httpStatus; }
	[[nodiscard]] const std::vector<std::uint8_t>& Body() const noexcept { return m_body; }
	[[nodiscard]] const std::optional<std::string>& ETag() const noexcept { return m_etag; }
	[[nodiscard]] std::uint32_t CurrentPage() const noexcept { return m_currentPage; }
	[[nodiscard]] const std::optional<std::uint32_t>& NextPage() const noexcept { return m_nextPage; }
	[[nodiscard]] bool HasNextPage() const noexcept { return m_nextPage.has_value(); }
	[[nodiscard]] const std::optional<std::uint32_t>& RetryAfterSeconds() const noexcept { return m_retryAfterSeconds; }
	[[nodiscard]] const std::optional<std::uint64_t>& RateLimitResetUnixSeconds() const noexcept { return m_rateLimitResetUnixSeconds; }
	//! An HTTP-date Retry-After stored as the absolute instant it names, so the
	//! scheduler can treat it exactly like an X-RateLimit-Reset timestamp.
	[[nodiscard]] const std::optional<std::uint64_t>& RetryAfterUnixSeconds() const noexcept { return m_retryAfterUnixSeconds; }
	//! The DOM the validating parse built, moved out so the projection parses
	//! the page zero additional times. Present only on `Succeeded`.
	//! The DOM owns a map whose move may allocate on MSVC. Allocate its owner
	//! while the read can still fail, then transfer it without moving the DOM.
	void SetDocument(platform::serialization::JsoncValue document)
	{
		m_document = std::make_unique<platform::serialization::JsoncValue>(std::move(document));
	}
	[[nodiscard]] auto TakeDocument() noexcept { return std::move(m_document); }
private:
	GhRepositoryResponseStatus m_status{ GhRepositoryResponseStatus::InvalidRequest };
	int m_httpStatus{};
	std::vector<std::uint8_t> m_body;
	std::optional<std::string> m_etag;
	std::uint32_t m_currentPage{ 1 };
	std::optional<std::uint32_t> m_nextPage;
	std::optional<std::uint32_t> m_retryAfterSeconds;
	std::optional<std::uint64_t> m_rateLimitResetUnixSeconds;
	std::optional<std::uint64_t> m_retryAfterUnixSeconds;
	std::unique_ptr<platform::serialization::JsoncValue> m_document;
};

//! Executes a policy-built request through a verified account lease, then
//! validates one HTTP envelope and one JSON page. It never follows Link URLs.
class CGhRepositoryReader final {
public:
	explicit CGhRepositoryReader(const CGhToolPolicy& policy) noexcept : m_policy(policy) {}
	[[nodiscard]] GhRepositoryResponse Read(GhAuthenticatedAccount& account,
		const GhToolProbe& probe, const GhRepositoryReadRequest& request, HANDLE stop) const;
private:
	const CGhToolPolicy& m_policy;
};

} // namespace senp::github
