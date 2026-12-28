/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "markdown/MarkdownRemoteImageFetcher.h"

#include "config/CConfigurationProxyService.h"
#include <sakura/request/win32/WinHttpRequestRuntime.h>
#include <sakura/request/win32/WinHttpSystemProxyResolver.h>
#include <sakura/uri/UriIdentity.h>

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <list>
#include <mutex>
#include <optional>
#include <utility>

namespace markdown {
namespace {

constexpr std::size_t kMaximumRemoteImageBytes = 8U * 1024U * 1024U;
constexpr std::size_t kMaximumCachedImages = 16;
constexpr std::size_t kMaximumCachedBytes = 32U * 1024U * 1024U;
constexpr std::size_t kMaximumRedirects = 3;
constexpr std::size_t kMaximumRetries = 1;
constexpr auto kRequestTimeout = std::chrono::seconds(5);

[[nodiscard]] bool EqualsAsciiInsensitive(std::wstring_view left, std::wstring_view right) noexcept
{
	if (left.size() != right.size()) return false;
	for (std::size_t index = 0; index < left.size(); ++index) {
		const auto leftValue = static_cast<wchar_t>(std::towlower(left[index]));
		const auto rightValue = static_cast<wchar_t>(std::towlower(right[index]));
		if (leftValue != rightValue) return false;
	}
	return true;
}

[[nodiscard]] std::wstring NormalizeMediaType(std::wstring_view value)
{
	const auto delimiter = value.find(L';');
	if (delimiter != std::wstring_view::npos) value = value.substr(0, delimiter);
	while (!value.empty() && std::iswspace(value.front())) value.remove_prefix(1);
	while (!value.empty() && std::iswspace(value.back())) value.remove_suffix(1);
	std::wstring result(value);
	std::ranges::transform(result, result.begin(), [](wchar_t character) {
		return static_cast<wchar_t>(std::towlower(character));
	});
	return result;
}

[[nodiscard]] std::optional<std::wstring> FindHeader(
	const std::vector<platform::request::HttpHeader>& headers, std::wstring_view name)
{
	const auto match = std::ranges::find_if(headers, [name](const auto& header) {
		return EqualsAsciiInsensitive(header.Name(), name);
	});
	if (match == headers.end()) return std::nullopt;
	return match->Value();
}

[[nodiscard]] bool IsImageMediaType(std::wstring_view mediaType) noexcept
{
	return mediaType.size() > 6 && mediaType.starts_with(L"image/");
}

class NoCredentialService final : public platform::request::ICredentialService {
public:
	std::optional<platform::request::RequestCredential> GetCredential(
		const platform::request::CredentialRequest&,
		std::optional<std::chrono::steady_clock::time_point>,
		const platform::request::IRequestCancellation*) override
	{
		return std::nullopt;
	}
};

// A remote document cannot assume that a local service belongs to its host.
// Admit direct HTTPS DNS names only. The request service cannot apply this
// authority check to intermediate redirects, so do not follow them here.
bool IsRemoteDocumentImageHost(std::wstring_view url)
{
	const auto parsed = platform::uri::Uri::Parse(url);
	if (!parsed) return false;
	auto host = std::wstring_view(parsed.Value()->Authority());
	const auto port = host.find(L':');
	if (port != host.npos) {
		const auto digits = host.substr(port + 1);
		if (digits.empty() || digits.find_first_not_of(L"0123456789") != digits.npos) return false;
		host = host.substr(0, port);
	}
	if (host.ends_with(L'.')) host.remove_suffix(1);
	const auto dot = host.rfind(L'.');
	if (dot == host.npos || !dot || host.starts_with(L'.') || host.find(L"..") != host.npos) return false;
	const auto suffix = host.substr(dot + 1);
	return !suffix.empty() && !EqualsAsciiInsensitive(suffix, L"localhost")
		&& std::ranges::all_of(suffix, [](wchar_t ch) {
			return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z');
		}) && host.find_first_not_of(
			L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") == host.npos;
}

class MarkdownRemoteImageFetcher final : public IMarkdownRemoteImageFetcher {
public:
	MarkdownRemoteImageFetcher(config::ConfigurationNetworkPolicySnapshot networkPolicy, ImageDocumentOrigin origin)
		: m_origin(origin)
		, m_proxySupport(networkPolicy.proxySupport)
		, m_proxyService(std::move(networkPolicy), m_systemProxyResolver)
		, m_requestService(
			m_transport,
			m_proxyService,
			m_credentialService,
			m_clock,
			m_scheduler,
			m_jitterSource,
			nullptr,
			{ kMaximumRedirects, kMaximumRetries,
				std::chrono::milliseconds(250), std::chrono::seconds(2) })
	{
	}

	RemoteImageFetchResult Fetch(std::wstring_view url,
		const platform::request::IRequestCancellation* cancellation) override
	{
		std::wstring normalized;
		if (!NormalizeStrictHttpsImageUrl(url, &normalized)) {
			return RemoteImageFetchResult{ ERemoteImageFetchOutcome::InvalidUrl };
		}
		{
			std::lock_guard lock(m_cacheMutex);
			const auto cached = std::ranges::find_if(m_cache,
				[&normalized](const CacheEntry& entry) { return entry.url == normalized; });
			if (cached != m_cache.end()) {
				const auto value = cached->result;
				m_cache.splice(m_cache.begin(), m_cache, cached);
				return value;
			}
		}

		auto result = FetchStrictHttpsImage(
			m_requestService, m_proxySupport, normalized, cancellation, m_origin);
		if (!result) return result;

		std::lock_guard lock(m_cacheMutex);
		m_cache.emplace_front(std::move(normalized), result);
		m_cachedBytes += result.Size();
		while (m_cache.size() > kMaximumCachedImages || m_cachedBytes > kMaximumCachedBytes) {
			m_cachedBytes -= m_cache.back().result.Size();
			m_cache.pop_back();
		}
		return result;
	}

private:
	struct CacheEntry final {
		CacheEntry(std::wstring source, RemoteImageFetchResult image)
			: url(std::move(source)), result(std::move(image)) {}
		const std::wstring url;
		const RemoteImageFetchResult result;
	};

	ImageDocumentOrigin m_origin;
	platform::request::EProxySupport m_proxySupport;
	platform::request::win32::WinHttpRequestTransport m_transport;
	platform::request::win32::WinHttpSystemProxyResolver m_systemProxyResolver;
	config::CConfigurationProxyService m_proxyService;
	NoCredentialService m_credentialService;
	platform::request::win32::Win32RequestClock m_clock;
	platform::request::win32::Win32RequestScheduler m_scheduler;
	platform::request::win32::ThreadSafeRetryJitterSource m_jitterSource;
	platform::request::RequestService m_requestService;
	std::mutex m_cacheMutex;
	std::list<CacheEntry> m_cache;
	std::size_t m_cachedBytes = 0;
};

} // namespace

bool NormalizeStrictHttpsImageUrl(std::wstring_view url, std::wstring* normalizedUrl)
{
	if (normalizedUrl == nullptr) return false;
	normalizedUrl->clear();
	const auto parsed = platform::uri::Uri::Parse(url);
	if (!parsed || !parsed.Value()->HasAuthority()
		|| !EqualsAsciiInsensitive(parsed.Value()->Scheme(), L"https")
		|| parsed.Value()->Authority().empty()
		|| parsed.Value()->Authority().find(L'@') != std::wstring::npos) return false;
	const auto withoutFragment = platform::uri::Uri::FromComponents(
		parsed.Value()->Scheme(), parsed.Value()->Authority(), parsed.Value()->Path(),
		parsed.Value()->Query(), std::nullopt, true);
	if (!withoutFragment) return false;
	*normalizedUrl = withoutFragment.Value()->ToString();
	return !normalizedUrl->empty();
}

RemoteImageFetchResult FetchStrictHttpsImage(
	platform::request::IRequestService& requestService,
	platform::request::EProxySupport proxySupport,
	std::wstring_view url,
	const platform::request::IRequestCancellation* cancellation, ImageDocumentOrigin origin)
{
	std::wstring normalized;
	const bool remote = origin == ImageDocumentOrigin::RemoteWorkspace;
	if (!NormalizeStrictHttpsImageUrl(url, &normalized)
		|| (remote && !IsRemoteDocumentImageHost(normalized))) {
		return RemoteImageFetchResult{ ERemoteImageFetchOutcome::InvalidUrl };
	}
	platform::request::Request request{ L"GET", normalized, {
		{ L"Accept", L"image/avif,image/webp,image/apng,image/svg+xml,image/*;q=0.8" },
		{ L"User-Agent", L"Sakura-Editor-NEXT-Markdown-Preview" },
	} };
	request.Route(proxySupport, !remote);
	request.Deduplicate(L"markdown-preview-image " + normalized);
	request.BoundResponse({ kRequestTimeout, kMaximumRedirects, 32U * 1024U, kMaximumRemoteImageBytes });
	auto fetched = requestService.Execute(request, cancellation);
	if (!fetched) {
		return RemoteImageFetchResult{ fetched.Outcome() == platform::request::ERequestOutcome::Cancelled
			? ERemoteImageFetchOutcome::Cancelled : ERemoteImageFetchOutcome::RequestFailed };
	}
	auto payload = std::move(fetched).TakeResponse();
	if (!payload) return RemoteImageFetchResult{ ERemoteImageFetchOutcome::RequestFailed };
	auto& response = *payload;
	std::wstring finalUrl;
	if (response.StatusCode() != 200) {
		return RemoteImageFetchResult{ ERemoteImageFetchOutcome::HttpStatusRejected };
	}
	if (!NormalizeStrictHttpsImageUrl(response.FinalUrl(), &finalUrl)
		|| (remote && !IsRemoteDocumentImageHost(finalUrl))) {
		return RemoteImageFetchResult{ ERemoteImageFetchOutcome::InvalidUrl };
	}
	const auto rawMediaType = FindHeader(response.Headers(), L"Content-Type");
	auto mediaType = rawMediaType ? NormalizeMediaType(*rawMediaType) : std::wstring{};
	if (!IsImageMediaType(mediaType)) {
		return RemoteImageFetchResult{ ERemoteImageFetchOutcome::UnsupportedMediaType };
	}
	return RemoteImageFetchResult::FromBody(std::move(response).TakeBody(), std::move(mediaType), std::move(finalUrl));
}

std::shared_ptr<IMarkdownRemoteImageFetcher> CreateMarkdownRemoteImageFetcher(
	config::ConfigurationNetworkPolicySnapshot networkPolicy, ImageDocumentOrigin origin)
{
	// The WinHTTP transport always validates the server certificate. Refusing a
	// disabled proxy TLS check keeps the complete redirect/proxy path strict too.
	if (!networkPolicy.proxyStrictSSL) return {};
	return platform::foundation::CallbackBoundary::Invoke([&]() -> std::shared_ptr<IMarkdownRemoteImageFetcher> {
		return std::make_shared<MarkdownRemoteImageFetcher>(std::move(networkPolicy), origin);
	}, [&]() -> std::shared_ptr<IMarkdownRemoteImageFetcher> {
		return {};
	});
}

} // namespace markdown
