/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include <sakura/request/RequestService.h>
#include <sakura/request/HttpDate.h>
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cwctype>
#include <limits>
#include <thread>
#include <type_traits>
#include <utility>

namespace platform::request {
namespace {

std::wstring ToLowerAscii(std::wstring_view text)
{
	std::wstring result(text);
	std::ranges::transform(result, result.begin(), [](wchar_t character) {
		return character >= L'A' && character <= L'Z' ? static_cast<wchar_t>(character - L'A' + L'a') : character;
	});
	return result;
}

bool HeaderNameEquals(std::wstring_view name, std::wstring_view expected)
{
	return ToLowerAscii(name) == ToLowerAscii(expected);
}

std::optional<std::wstring_view> FindHeader(const std::vector<HttpHeader>& headers, std::wstring_view name)
{
	const auto found = std::ranges::find_if(headers, [name](const HttpHeader& header) {
		return HeaderNameEquals(header.Name(), name);
	});
	if (found == headers.end()) return std::nullopt;
	return found->Value();
}

bool IsIdempotent(std::wstring_view method)
{
	const auto normalized = ToLowerAscii(method);
	return normalized == L"get" || normalized == L"head" || normalized == L"put" || normalized == L"delete" ||
		normalized == L"options" || normalized == L"trace";
}

bool IsRedirect(int statusCode) noexcept
{
	return statusCode == 301 || statusCode == 302 || statusCode == 303 || statusCode == 307 || statusCode == 308;
}

struct UrlParts final {
	UrlParts(std::wstring_view parsedScheme, std::wstring_view parsedAuthority, std::wstring path)
		: scheme(parsedScheme), authority(parsedAuthority), pathAndQuery(std::move(path)) {}
	const std::wstring scheme;
	const std::wstring authority;
	const std::wstring pathAndQuery;
};

bool IsForbiddenUrlCharacter(wchar_t character) noexcept
{
	return character <= 0x20 || character == 0x7f || character == L'\\';
}

bool IsValidPort(std::wstring_view port) noexcept
{
	if (port.empty()) return false;
	unsigned value = 0;
	for (const auto character : port) {
		if (character < L'0' || character > L'9') return false;
		value = value * 10 + static_cast<unsigned>(character - L'0');
		if (value > 65535) return false;
	}
	return value != 0;
}

bool IsValidAuthority(std::wstring_view authority) noexcept
{
	if (authority.empty() || authority.find(L'@') != std::wstring_view::npos) return false;
	if (std::ranges::any_of(authority, IsForbiddenUrlCharacter)) return false;
	if (authority.front() == L'[') {
		const auto closingBracket = authority.find(L']');
		if (closingBracket == std::wstring_view::npos || closingBracket == 1) return false;
		const auto suffix = authority.substr(closingBracket + 1);
		return suffix.empty() || (suffix.front() == L':' && IsValidPort(suffix.substr(1)));
	}
	const auto firstColon = authority.find(L':');
	if (firstColon == std::wstring_view::npos) return true;
	if (firstColon == 0 || authority.find(L':', firstColon + 1) != std::wstring_view::npos) return false;
	return IsValidPort(authority.substr(firstColon + 1));
}

std::optional<UrlParts> ParseAbsoluteHttpUrl(std::wstring_view url)
{
	if (std::ranges::any_of(url, IsForbiddenUrlCharacter)) return std::nullopt;
	const auto schemeEnd = url.find(L"://");
	if (schemeEnd == std::wstring_view::npos || schemeEnd == 0) {
		return std::nullopt;
	}
	const auto scheme = url.substr(0, schemeEnd);
	const auto normalizedScheme = ToLowerAscii(scheme);
	if (normalizedScheme != L"http" && normalizedScheme != L"https") return std::nullopt;
	const auto authorityBegin = schemeEnd + 3;
	const auto pathBegin = url.find_first_of(L"/?#", authorityBegin);
	const auto authority = url.substr(authorityBegin, pathBegin == std::wstring_view::npos
		? std::wstring_view::npos : pathBegin - authorityBegin);
	if (!IsValidAuthority(authority)) return std::nullopt;
	std::wstring path;
	if (pathBegin != std::wstring_view::npos) {
		const auto fragment = url.find(L'#', pathBegin);
		path.assign(url.substr(pathBegin, fragment == std::wstring_view::npos
			? std::wstring_view::npos : fragment - pathBegin));
	}
	if (path.empty() || path.front() == L'?') path.insert(path.begin(), L'/');
	return std::optional<UrlParts>(std::in_place, scheme, authority, std::move(path));
}

std::wstring NormalizePathAndQuery(std::wstring_view pathAndQuery)
{
	const auto queryOffset = pathAndQuery.find(L'?');
	const auto path = pathAndQuery.substr(0, queryOffset);
	const auto query = queryOffset == std::wstring_view::npos ? std::wstring_view{} : pathAndQuery.substr(queryOffset);
	std::vector<std::wstring_view> segments;
	std::size_t begin = path.starts_with(L'/') ? 1 : 0;
	while (begin <= path.size()) {
		const auto end = path.find(L'/', begin);
		const auto segment = path.substr(begin, end == std::wstring_view::npos ? path.size() - begin : end - begin);
		if (segment == L"..") {
			if (!segments.empty()) segments.pop_back();
		} else if (!segment.empty() && segment != L".") {
			segments.push_back(segment);
		}
		if (end == std::wstring_view::npos) break;
		begin = end + 1;
	}
	std::wstring normalized = L"/";
	for (std::size_t index = 0; index < segments.size(); ++index) {
		if (index != 0) normalized.push_back(L'/');
		normalized.append(segments[index]);
	}
	if (path.size() > 1 && path.ends_with(L'/') && !normalized.ends_with(L'/')) normalized.push_back(L'/');
	normalized.append(query);
	return normalized;
}

std::optional<std::wstring> CanonicalizeAbsoluteHttpUrl(std::wstring_view url)
{
	const auto parts = ParseAbsoluteHttpUrl(url);
	if (!parts) return std::nullopt;
	return parts->scheme + L"://" + parts->authority + NormalizePathAndQuery(parts->pathAndQuery);
}

std::optional<std::wstring> ResolveRedirect(std::wstring_view baseUrl, std::wstring_view location)
{
	if (location.empty() || location.find_first_of(L"\r\n") != std::wstring_view::npos) {
		return std::nullopt;
	}
	const auto base = ParseAbsoluteHttpUrl(baseUrl);
	if (!base) {
		return std::nullopt;
	}
	if (location.find(L"://") != std::wstring_view::npos) {
		return CanonicalizeAbsoluteHttpUrl(location);
	}
	const std::wstring origin = base->scheme + L"://" + base->authority;
	if (location.starts_with(L"//")) {
		return CanonicalizeAbsoluteHttpUrl(base->scheme + L":" + std::wstring(location));
	}
	const auto fragment = location.find(L'#');
	location = location.substr(0, fragment);
	if (location.empty()) return CanonicalizeAbsoluteHttpUrl(baseUrl);
	if (location.starts_with(L"/")) {
		return origin + NormalizePathAndQuery(location);
	}
	if (location.starts_with(L"?")) {
		const auto query = base->pathAndQuery.find(L'?');
		return origin + NormalizePathAndQuery(base->pathAndQuery.substr(0, query) + std::wstring(location));
	}
	const auto query = base->pathAndQuery.find(L'?');
	const auto path = base->pathAndQuery.substr(0, query);
	const auto slash = path.find_last_of(L'/');
	return origin + NormalizePathAndQuery((slash == std::wstring::npos ? L"/" : path.substr(0, slash + 1)) + std::wstring(location));
}

std::wstring NormalizedOrigin(std::wstring_view url)
{
	const auto parts = ParseAbsoluteHttpUrl(url);
	return parts ? ToLowerAscii(parts->scheme) + L"://" + ToLowerAscii(parts->authority) : std::wstring{};
}

void RemoveHeaders(std::vector<HttpHeader>& headers, std::initializer_list<std::wstring_view> names)
{
	std::erase_if(headers, [names](const HttpHeader& header) {
		return std::any_of(names.begin(), names.end(), [&header](std::wstring_view name) {
			return HeaderNameEquals(header.Name(), name);
		});
	});
}

bool IsHttpTokenCharacter(wchar_t character) noexcept
{
	if ((character >= L'0' && character <= L'9') || (character >= L'A' && character <= L'Z') ||
		(character >= L'a' && character <= L'z')) return true;
	switch (character) {
	case L'!': case L'#': case L'$': case L'%': case L'&': case L'\'': case L'*': case L'+':
	case L'-': case L'.': case L'^': case L'_': case L'`': case L'|': case L'~': return true;
	default: return false;
	}
}

bool IsValidRequest(const Request& request)
{
	if (request.Method().empty() || !std::all_of(request.Method().begin(), request.Method().end(), IsHttpTokenCharacter)) return false;
	if (!CanonicalizeAbsoluteHttpUrl(request.Url())) return false;
	if (request.Limits().Timeout() && *request.Limits().Timeout() <= std::chrono::milliseconds::zero()) return false;
	if (request.Limits().MaxResponseHeaderBytes() == 0 || request.Limits().MaxResponseBodyBytes() == 0) return false;
	switch (request.ProxySupport()) {
	case EProxySupport::Off:
	case EProxySupport::On:
	case EProxySupport::Fallback:
	case EProxySupport::Override:
		break;
	default:
		return false;
	}
	// bodySink はストリーミング専用の受け口。dedup（複数待機者へ同じ応答を配ろうとする）
	// や OfflineOnly 以外のキャッシュ利用（sink を経由しないキャッシュ済み本体を返し得る）
	// と組み合わせると sink が呼ばれない経路が生まれるため、ここで明示的に拒否する。
	if (request.BodySink()) {
		if (request.DeduplicationKey() && !request.DeduplicationKey()->empty()) return false;
		if (request.CachePolicy() != ERequestCachePolicy::OnlineOnly) return false;
	}
	return std::all_of(request.Headers().begin(), request.Headers().end(), [](const HttpHeader& header) {
		return !header.Name().empty() &&
			std::all_of(header.Name().begin(), header.Name().end(), IsHttpTokenCharacter) &&
			header.Value().find_first_of(L"\r\n") == std::wstring::npos;
	});
}

bool AreSameDeduplicatedRequest(const Request& left, const Request& right)
{
	if (left.Method() != right.Method() || left.Url() != right.Url() || left.Body() != right.Body() ||
		left.CachePolicy() != right.CachePolicy() || left.AllowRedirects() != right.AllowRedirects() ||
		left.Limits().Timeout() != right.Limits().Timeout() || left.Limits().MaxRedirects() != right.Limits().MaxRedirects() ||
		left.Limits().MaxResponseHeaderBytes() != right.Limits().MaxResponseHeaderBytes() ||
		left.Limits().MaxResponseBodyBytes() != right.Limits().MaxResponseBodyBytes() || left.ProxySupport() != right.ProxySupport() ||
		left.Headers().size() != right.Headers().size()) return false;
	for (std::size_t index = 0; index < left.Headers().size(); ++index) {
		if (!HeaderNameEquals(left.Headers()[index].Name(), right.Headers()[index].Name()) ||
			left.Headers()[index].Value() != right.Headers()[index].Value()) return false;
	}
	return true;
}

std::optional<std::chrono::steady_clock::time_point> DeadlineFor(
	const RequestLimits& limits,
	std::chrono::steady_clock::time_point now
)
{
	if (!limits.Timeout()) return std::nullopt;
	const auto remaining = *limits.Timeout();
	const auto maximum = std::chrono::steady_clock::time_point::max() - now;
	return remaining >= maximum ? std::chrono::steady_clock::time_point::max() : now + remaining;
}

bool HasTimedOut(
	const std::optional<std::chrono::steady_clock::time_point>& deadline,
	const IRequestClock& clock
)
{
	return deadline && clock.SteadyNow() >= *deadline;
}

std::size_t ResponseHeaderBytes(const std::vector<HttpHeader>& headers)
{
	std::size_t total = 0;
	for (const auto& header : headers) {
		const auto units = header.Name().size() + header.Value().size() + 4;
		if (units > (std::numeric_limits<std::size_t>::max() - total) / sizeof(wchar_t)) {
			return std::numeric_limits<std::size_t>::max();
		}
		total += units * sizeof(wchar_t);
	}
	return total;
}

ERequestOutcome OutcomeForTransportFailure(ETransportFailure failure) noexcept
{
	switch (failure) {
	case ETransportFailure::Timeout: return ERequestOutcome::Timeout;
	case ETransportFailure::TlsCertificateFailure: return ERequestOutcome::TlsCertificateFailure;
	case ETransportFailure::ResponseHeaderLimitExceeded: return ERequestOutcome::ResponseHeaderLimitExceeded;
	case ETransportFailure::ResponseBodyLimitExceeded: return ERequestOutcome::ResponseBodyLimitExceeded;
	case ETransportFailure::ProxyAuthenticationRequired: return ERequestOutcome::ProxyAuthenticationRequired;
	case ETransportFailure::UnsupportedProxyPolicy: return ERequestOutcome::UnsupportedProxyPolicy;
	default: return ERequestOutcome::TransportFailure;
	}
}

std::optional<AuthenticationChallenge> AuthenticationChallengeFor(
	const HttpResponse& response,
	ECredentialPurpose purpose
)
{
	const auto header = FindHeader(response.Headers(), purpose == ECredentialPurpose::Proxy ? L"Proxy-Authenticate" : L"WWW-Authenticate");
	if (!header || header->empty()) return std::nullopt;
	const auto schemeEnd = header->find_first_of(L" \t");
	const auto scheme = header->substr(0, schemeEnd);
	if (scheme.empty() || !std::all_of(scheme.begin(), scheme.end(), IsHttpTokenCharacter)) return std::nullopt;
	std::optional<std::wstring> realm;
	const auto realmName = ToLowerAscii(*header).find(L"realm=\"");
	if (realmName != std::wstring::npos) {
		const auto realmStart = realmName + 7;
		const auto realmEnd = header->find(L'\"', realmStart);
		if (realmEnd != std::wstring::npos) {
			realm = std::wstring(header->substr(realmStart, realmEnd - realmStart));
		}
	}
	return AuthenticationChallenge{ response.StatusCode(), std::wstring(scheme), std::move(realm) };
}

bool IsHttpsToHttpDowngrade(std::wstring_view source, std::wstring_view target)
{
	const auto from = ParseAbsoluteHttpUrl(source);
	const auto to = ParseAbsoluteHttpUrl(target);
	return from && to && ToLowerAscii(from->scheme) == L"https" && ToLowerAscii(to->scheme) == L"http";
}

std::optional<std::chrono::milliseconds> ParseDecimalSeconds(std::wstring_view value)
{
	if (value.empty()) {
		return std::nullopt;
	}
	std::uint64_t seconds = 0;
	for (const auto character : value) {
		if (character < L'0' || character > L'9') {
			return std::nullopt;
		}
		if (seconds > (std::numeric_limits<std::uint64_t>::max() - 9) / 10) {
			return std::nullopt;
		}
		seconds = seconds * 10 + static_cast<std::uint64_t>(character - L'0');
	}
	constexpr auto maxMilliseconds = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
	if (seconds > maxMilliseconds / 1000) {
		return std::chrono::milliseconds::max();
	}
	return std::chrono::milliseconds(seconds * 1000);
}

std::optional<std::chrono::milliseconds> RetryAfter(const HttpResponse& response, const IRequestClock& clock)
{
	const auto value = FindHeader(response.Headers(), L"Retry-After");
	if (!value) return std::nullopt;
	if (const auto seconds = ParseDecimalSeconds(*value)) return seconds;
	const auto date = ParseHttpDate(*value);
	if (!date) return std::nullopt;
	const auto delta = std::chrono::duration_cast<std::chrono::milliseconds>(*date - clock.Now());
	return delta > std::chrono::milliseconds::zero() ? delta : std::chrono::milliseconds::zero();
}

std::chrono::milliseconds BoundedBackoff(const RequestServiceOptions& options, std::size_t retryIndex, IRetryJitterSource& jitter)
{
	const auto maximum = std::max(options.maxRetryDelay, std::chrono::milliseconds(1));
	const auto initial = std::clamp(options.initialRetryDelay, std::chrono::milliseconds(1), maximum);
	std::int64_t value = initial.count();
	for (std::size_t index = 0; index < retryIndex && value < maximum.count(); ++index) {
		value = std::min<std::int64_t>(value > maximum.count() / 2 ? maximum.count() : value * 2, maximum.count());
	}
	const double unit = std::clamp(jitter.NextUnitInterval(), 0.0, 1.0);
	const auto jittered = static_cast<std::int64_t>(std::ceil(static_cast<double>(value) * (0.5 + unit * 0.5)));
	return std::chrono::milliseconds(std::clamp<std::int64_t>(jittered, 1, maximum.count()));
}

} // namespace

struct RequestService::InFlightRequest final {
	explicit InFlightRequest(const Request& request) : identity(request) {}

	// The owner can reenter through any adapter. It cannot synchronously
	// wait for its own result, including via another, differently keyed call.
	[[nodiscard]] bool CanJoin(const Request& request) const
	{
		return m_owner != std::this_thread::get_id() && AreSameDeduplicatedRequest(request, identity);
	}

	void Wait(std::unique_lock<std::mutex>& lock)
	{
		m_completed.wait(lock, [this] { return m_terminal.has_value(); });
	}

	// Called once by the admitted owner under the registry mutex. Publishing
	// must not copy a response body or allocate while another caller waits.
	void Complete(RequestResult result) noexcept
	{
		static_assert(std::is_nothrow_move_constructible_v<RequestResult>);
		m_terminal.emplace(std::move(result));
		m_completed.notify_all();
	}

	[[nodiscard]] const RequestResult& Result() const noexcept { return *m_terminal; }
	const Request identity;

private:
	const std::thread::id m_owner = std::this_thread::get_id();
	std::condition_variable m_completed;
	std::optional<RequestResult> m_terminal;
};

RequestService::RequestService(
	IRequestTransport& transport,
	IProxyService& proxyService,
	ICredentialService& credentialService,
	IRequestClock& clock,
	IRequestScheduler& scheduler,
	IRetryJitterSource& jitterSource,
	IResponseCache* responseCache,
	RequestServiceOptions options
) :
	m_transport(transport),
	m_proxyService(proxyService),
	m_credentialService(credentialService),
	m_clock(clock),
	m_scheduler(scheduler),
	m_jitterSource(jitterSource),
	m_responseCache(responseCache),
	m_options{ options.maxRedirects, options.maxRetries,
		std::max(options.initialRetryDelay, std::chrono::milliseconds(1)),
		std::max(options.maxRetryDelay, std::chrono::milliseconds(1)) }
{
}

RequestResult RequestService::Execute(const Request& request, const IRequestCancellation* cancellation)
{
	const auto failed = []() noexcept {
		return RequestResult{ ERequestOutcome::TransportFailure, ETransportFailure::Network };
	};
	// Validation, admission and caller-owned copies can all allocate. They
	// run outside the interval in which an admitted owner owes a result.
	return foundation::CallbackBoundary::Invoke([&]() -> RequestResult {
		if (!IsValidRequest(request)) return RequestResult{ ERequestOutcome::InvalidRequest };
		if (!request.DeduplicationKey() || request.DeduplicationKey()->empty() || cancellation || !IsIdempotent(request.Method())) {
			return ExecuteUnshared(request, cancellation);
		}

		std::shared_ptr<InFlightRequest> inFlight;
		{
			std::unique_lock lock(m_inFlightMutex);
			const auto existing = m_inFlight.find(*request.DeduplicationKey());
			if (existing != m_inFlight.end()) {
				inFlight = existing->second;
				if (!inFlight->CanJoin(request)) return RequestResult{ ERequestOutcome::InvalidRequest };
				inFlight->Wait(lock);
				lock.unlock();
				return inFlight->Result();
			}
			inFlight = std::make_shared<InFlightRequest>(request);
			m_inFlight.emplace(*inFlight->identity.DeduplicationKey(), inFlight);
		}

		// No adapter call runs under the registry lock. Every admitted owner
		// publishes one result, including on non-standard adapter exceptions.
		auto result = foundation::CallbackBoundary::Invoke([&] {
			return ExecuteUnshared(inFlight->identity, nullptr);
		}, failed);
		{
			std::lock_guard lock(m_inFlightMutex);
			inFlight->Complete(std::move(result));
			m_inFlight.erase(*inFlight->identity.DeduplicationKey());
		}
		return inFlight->Result();
	}, failed);
}

RequestResult RequestService::ExecuteUnshared(const Request& request, const IRequestCancellation* cancellation)
{
	if (cancellation && cancellation->IsCancellationRequested()) {
		return RequestResult{ ERequestOutcome::Cancelled };
	}
	if (request.Url().empty() || !ParseAbsoluteHttpUrl(request.Url())) {
		return RequestResult{ ERequestOutcome::InvalidRequest };
	}

	const auto canonicalUrl = CanonicalizeAbsoluteHttpUrl(request.Url());
	if (!canonicalUrl) return RequestResult{ ERequestOutcome::InvalidRequest };
	const auto cacheKey = request.Method() + L" " + *canonicalUrl;
	if (request.CachePolicy() != ERequestCachePolicy::OnlineOnly && m_responseCache) {
		if (auto cached = m_responseCache->Get(cacheKey)) {
			if (cached->FinalUrl().empty()) cached->m_finalUrl = *canonicalUrl;
			return { ERequestOutcome::Success, ETransportFailure::None, std::move(cached), true };
		}
	}
	if (request.CachePolicy() == ERequestCachePolicy::OfflineOnly) {
		return RequestResult{ ERequestOutcome::OfflineCacheMiss };
	}

	Request current = request;
	current.m_url = *canonicalUrl;
	std::size_t redirects = 0;
	std::size_t retries = 0;
	const auto deadline = DeadlineFor(request.Limits(), m_clock.SteadyNow());
	std::optional<RequestCredential> serverCredential;
	std::optional<RequestCredential> proxyCredential;
	std::optional<std::wstring> credentialProxyUrl;
	bool attemptedServerAuthentication = false;
	bool attemptedProxyAuthentication = false;
	for (;;) {
		if (cancellation && cancellation->IsCancellationRequested()) {
			return { ERequestOutcome::Cancelled, ETransportFailure::None, std::nullopt, false, redirects, retries };
		}
		if (HasTimedOut(deadline, m_clock)) {
			return { ERequestOutcome::Timeout, ETransportFailure::Timeout, std::nullopt, false, redirects, retries };
		}

		ProxySelection proxy;
		if (current.ProxySupport() == EProxySupport::Off) {
			proxy = { EProxyMode::Direct, std::nullopt, true };
		} else {
			proxy = m_proxyService.SelectProxy({ current.Url(), current.ProxySupport() }, deadline, cancellation);
			if (cancellation && cancellation->IsCancellationRequested()) {
				return { ERequestOutcome::Cancelled, ETransportFailure::None, std::nullopt, false, redirects, retries };
			}
			if (HasTimedOut(deadline, m_clock)) {
				return { ERequestOutcome::Timeout, ETransportFailure::Timeout, std::nullopt, false, redirects, retries };
			}
			if (proxy.Outcome() != EProxySelectionOutcome::Selected) {
				return { ERequestOutcome::UnsupportedProxyPolicy, ETransportFailure::UnsupportedProxyPolicy, std::nullopt, false, redirects, retries };
			}
		}
		// A proxy resolver may return a different endpoint after a retry or a
		// network-policy change. Never forward credentials challenged by one proxy
		// to another proxy (or to a direct connection).
		if (proxyCredential && credentialProxyUrl != proxy.ProxyUrl()) {
			proxyCredential.reset();
			credentialProxyUrl.reset();
			attemptedProxyAuthentication = false;
		}
		const TransportRequest transportRequest(current, proxy, serverCredential, proxyCredential, deadline);
		auto transportResult = m_transport.Send(transportRequest, cancellation);
		if (cancellation && cancellation->IsCancellationRequested()) {
			return { ERequestOutcome::Cancelled, ETransportFailure::None, std::nullopt, false, redirects, retries };
		}
		if (HasTimedOut(deadline, m_clock)) {
			return { ERequestOutcome::Timeout, ETransportFailure::Timeout, std::nullopt, false, redirects, retries };
		}
		if (!transportResult.Response()) {
			return { OutcomeForTransportFailure(transportResult.Failure()), transportResult.Failure(), std::nullopt, false, redirects, retries };
		}

		auto response = std::move(transportResult).TakeResponse();
		response.m_finalUrl = current.Url();
		if (ResponseHeaderBytes(response.Headers()) > current.Limits().MaxResponseHeaderBytes()) {
			return { ERequestOutcome::ResponseHeaderLimitExceeded, ETransportFailure::ResponseHeaderLimitExceeded, std::move(response), false, redirects, retries };
		}
		if (response.Body().size() > current.Limits().MaxResponseBodyBytes()) {
			return { ERequestOutcome::ResponseBodyLimitExceeded, ETransportFailure::ResponseBodyLimitExceeded, std::move(response), false, redirects, retries };
		}

		if (response.StatusCode() == 401 || response.StatusCode() == 407) {
			const auto purpose = response.StatusCode() == 407 ? ECredentialPurpose::Proxy : ECredentialPurpose::Server;
			auto& attempted = purpose == ECredentialPurpose::Proxy ? attemptedProxyAuthentication : attemptedServerAuthentication;
			auto challenge = AuthenticationChallengeFor(response, purpose);
			if (!attempted && challenge) {
				attempted = true;
				auto& credential = purpose == ECredentialPurpose::Proxy ? proxyCredential : serverCredential;
				credential = m_credentialService.GetCredential(
					{ current.Url(), purpose, proxy.ProxyUrl(), std::move(*challenge) }, deadline, cancellation);
				if (credential) {
					if (purpose == ECredentialPurpose::Proxy) credentialProxyUrl = proxy.ProxyUrl();
					continue;
				}
			}
			const auto outcome = purpose == ECredentialPurpose::Proxy
				? ERequestOutcome::ProxyAuthenticationRequired : ERequestOutcome::ServerAuthenticationRequired;
			const auto failure = purpose == ECredentialPurpose::Proxy
				? ETransportFailure::ProxyAuthenticationRequired : ETransportFailure::None;
			return { outcome, failure, std::move(response), false, redirects, retries };
		}
		if (current.AllowRedirects() && IsRedirect(response.StatusCode())) {
			const auto location = FindHeader(response.Headers(), L"Location");
			const auto nextUrl = location ? ResolveRedirect(current.Url(), *location) : std::nullopt;
			if (!nextUrl) {
				return { ERequestOutcome::InvalidRedirect, ETransportFailure::None, std::move(response), false, redirects, retries };
			}
			if (IsHttpsToHttpDowngrade(current.Url(), *nextUrl)) {
				return { ERequestOutcome::HttpsDowngradeRejected, ETransportFailure::None, std::move(response), false, redirects, retries };
			}
			const auto redirectLimit = current.Limits().MaxRedirects().value_or(m_options.maxRedirects);
			if (redirects >= redirectLimit) {
				return { ERequestOutcome::RedirectLimitExceeded, ETransportFailure::None, std::move(response), false, redirects, retries };
			}
			++redirects;
			const bool changesOrigin = NormalizedOrigin(current.Url()) != NormalizedOrigin(*nextUrl);
			if (changesOrigin) {
				RemoveHeaders(current.m_headers, { L"Authorization", L"Proxy-Authorization", L"Cookie", L"Cookie2", L"Referer" });
			}
			RemoveHeaders(current.m_headers, { L"Host" });
			if (response.StatusCode() == 303 || ((response.StatusCode() == 301 || response.StatusCode() == 302) && !IsIdempotent(current.Method()))) {
				current.m_method = L"GET";
				current.m_body.clear();
				RemoveHeaders(current.m_headers, { L"Content-Length", L"Content-Type", L"Content-Encoding", L"Content-Language", L"Content-Location", L"Transfer-Encoding", L"Digest" });
			}
			current.m_url = *nextUrl;
			serverCredential.reset();
			proxyCredential.reset();
			credentialProxyUrl.reset();
			attemptedServerAuthentication = false;
			attemptedProxyAuthentication = false;
			continue;
		}

		if ((response.StatusCode() == 429 || response.StatusCode() == 503) && IsIdempotent(current.Method()) && retries < m_options.maxRetries) {
			auto delay = BoundedBackoff(m_options, retries, m_jitterSource);
			if (const auto retryAfter = RetryAfter(response, m_clock)) {
				delay = std::min(m_options.maxRetryDelay, std::max(delay, *retryAfter));
			}
			if (deadline) {
				const auto now = m_clock.SteadyNow();
				if (now >= *deadline) {
					return { ERequestOutcome::Timeout, ETransportFailure::Timeout, std::nullopt, false, redirects, retries };
				}
				delay = std::min(delay, std::chrono::ceil<std::chrono::milliseconds>(*deadline - now));
			}
			++retries;
			if (!m_scheduler.WaitFor(delay, cancellation) || (cancellation && cancellation->IsCancellationRequested())) {
				return { ERequestOutcome::Cancelled, ETransportFailure::None, std::nullopt, false, redirects, retries };
			}
			if (HasTimedOut(deadline, m_clock)) {
				return { ERequestOutcome::Timeout, ETransportFailure::Timeout, std::nullopt, false, redirects, retries };
			}
			continue;
		}

		if (m_responseCache && !request.BodySink() && request.CachePolicy() != ERequestCachePolicy::OfflineOnly && response.StatusCode() >= 200 && response.StatusCode() < 300) {
			m_responseCache->Put(cacheKey, response);
		}
		return { ERequestOutcome::Success, ETransportFailure::None, std::move(response), false, redirects, retries };
	}
}

} // namespace platform::request
