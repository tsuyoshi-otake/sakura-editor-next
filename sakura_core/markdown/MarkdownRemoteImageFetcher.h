/*! @file
 * @brief Strict HTTPS image loading boundary for the native Markdown preview.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "config/CConfigurationNetworkPolicy.h"

#include <sakura/request/RequestService.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace markdown {

//! Remote documents must not silently resolve Linux localhost on Windows.
enum class ImageDocumentOrigin { Local, RemoteWorkspace };

enum class ERemoteImageFetchOutcome : std::uint8_t {
	Loaded,
	InvalidUrl,
	Cancelled,
	RequestFailed,
	HttpStatusRejected,
	UnsupportedMediaType,
	EmptyBody,
};

//! Bytes and their interpretation are one result. LRU hits share the same
//! immutable buffer and carry the media type of that exact response.
class RemoteImageFetchResult final {
public:
	RemoteImageFetchResult() noexcept : RemoteImageFetchResult(ERemoteImageFetchOutcome::RequestFailed) {}
	explicit RemoteImageFetchResult(ERemoteImageFetchOutcome failure) noexcept
		: m_outcome(failure == ERemoteImageFetchOutcome::Loaded ? ERemoteImageFetchOutcome::EmptyBody : failure) {}

	[[nodiscard]] static RemoteImageFetchResult FromBody(std::vector<std::uint8_t> bytes,
		std::wstring mediaType, std::wstring finalUrl = {})
	{
		if (bytes.empty()) return RemoteImageFetchResult{ ERemoteImageFetchOutcome::EmptyBody };
		return RemoteImageFetchResult(std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes)),
			std::move(mediaType), std::move(finalUrl));
	}
	[[nodiscard]] ERemoteImageFetchOutcome Outcome() const noexcept { return m_outcome; }
	[[nodiscard]] const auto& Bytes() const noexcept { return m_bytes; }
	[[nodiscard]] const auto& MediaType() const noexcept { return m_mediaType; }
	[[nodiscard]] const auto& FinalUrl() const noexcept { return m_finalUrl; }
	[[nodiscard]] std::size_t Size() const noexcept { return m_bytes ? m_bytes->size() : 0; }
	explicit operator bool() const noexcept { return m_outcome == ERemoteImageFetchOutcome::Loaded && Size() != 0; }

private:
	RemoteImageFetchResult(std::shared_ptr<const std::vector<std::uint8_t>> bytes, std::wstring type, std::wstring url) noexcept
		: m_outcome(ERemoteImageFetchOutcome::Loaded), m_bytes(std::move(bytes)), m_mediaType(std::move(type)), m_finalUrl(std::move(url)) {}

	ERemoteImageFetchOutcome m_outcome;
	std::shared_ptr<const std::vector<std::uint8_t>> m_bytes;
	std::wstring m_mediaType;
	std::wstring m_finalUrl;
};

class IMarkdownRemoteImageFetcher {
public:
	virtual ~IMarkdownRemoteImageFetcher() = default;
	virtual RemoteImageFetchResult Fetch(
		std::wstring_view url,
		const platform::request::IRequestCancellation* cancellation) = 0;
};

//! Canonicalizes one URL for the Strict preview policy. Only absolute HTTPS
//! URLs without user-info are admitted, and fragments are removed before I/O.
[[nodiscard]] bool NormalizeStrictHttpsImageUrl(
	std::wstring_view url, std::wstring* normalizedUrl);

//! Executes one bounded, anonymous request. Exposed so tests can provide a
//! fake IRequestService without opening a network connection.
[[nodiscard]] RemoteImageFetchResult FetchStrictHttpsImage(
	platform::request::IRequestService& requestService,
	platform::request::EProxySupport proxySupport,
	std::wstring_view url,
	const platform::request::IRequestCancellation* cancellation = nullptr,
	ImageDocumentOrigin origin = ImageDocumentOrigin::Local);

//! Owns the complete detached WinHTTP/request-service stack and a bounded
//! successful-response cache. A non-strict TLS policy fails closed.
[[nodiscard]] std::shared_ptr<IMarkdownRemoteImageFetcher>
	CreateMarkdownRemoteImageFetcher(
		config::ConfigurationNetworkPolicySnapshot networkPolicy,
		ImageDocumentOrigin origin = ImageDocumentOrigin::Local);

} // namespace markdown
