/*! @file
 * @brief Transport-neutral request contracts and bounded request orchestration.
 */
/*
    Copyright (C) 2026, Sakura Editor Organization

    SPDX-License-Identifier: Zlib
*/

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace platform::request {

class HttpHeader final {
public:
	HttpHeader(std::wstring name, std::wstring value) : m_name(std::move(name)), m_value(std::move(value)) {}
	[[nodiscard]] const std::wstring& Name() const noexcept { return m_name; }
	[[nodiscard]] const std::wstring& Value() const noexcept { return m_value; }

private:
	std::wstring m_name;
	std::wstring m_value;
};

//! A complete response owns its payload. Only the redirect orchestrator
//! may bind the effective URL after the transport returns.
class HttpResponse final {
public:
	HttpResponse() : HttpResponse(0) {}
	explicit HttpResponse(int statusCode) : m_statusCode(statusCode) {}
	HttpResponse(int statusCode, std::vector<HttpHeader> headers,
		std::vector<std::uint8_t> body = {}, std::wstring finalUrl = {})
		: m_statusCode(statusCode), m_headers(std::move(headers)), m_body(std::move(body)),
		  m_finalUrl(std::move(finalUrl)) {}

	[[nodiscard]] int StatusCode() const noexcept { return m_statusCode; }
	[[nodiscard]] const std::vector<HttpHeader>& Headers() const noexcept { return m_headers; }
	[[nodiscard]] const std::vector<std::uint8_t>& Body() const noexcept { return m_body; }
	[[nodiscard]] const std::wstring& FinalUrl() const noexcept { return m_finalUrl; }
	[[nodiscard]] std::vector<std::uint8_t> TakeBody() && noexcept { return std::move(m_body); }

private:
	friend class RequestService;
	int m_statusCode;
	std::vector<HttpHeader> m_headers;
	std::vector<std::uint8_t> m_body;
	std::wstring m_finalUrl;
};

class IRequestCancellation {
public:
	virtual ~IRequestCancellation() = default;
	virtual bool IsCancellationRequested() const noexcept = 0;
};

enum class EProxyMode : std::uint8_t {
	System,
	Direct,
	Manual,
};

enum class EProxySupport : std::uint8_t {
	Off,
	On,
	Fallback,
	Override,
};

struct ProxyRequest final {
	const std::wstring targetUrl;
	const EProxySupport support = EProxySupport::Fallback;
};

enum class EProxySelectionOutcome : std::uint8_t {
	Selected,
	UnsupportedPolicy,
};

//! A complete policy decision. Keep even contradictory decisions intact so
//! the receiving boundary can reject them before exposing any credentials.
class ProxySelection final {
public:
	ProxySelection() noexcept : ProxySelection(EProxyMode::System) {}
	explicit ProxySelection(EProxyMode mode) noexcept : ProxySelection(mode, std::nullopt) {}
	ProxySelection(EProxyMode mode, std::optional<std::wstring> url,
		bool bypassed = false, EProxySelectionOutcome outcome = EProxySelectionOutcome::Selected) noexcept
		: m_mode(mode), m_proxyUrl(std::move(url)), m_bypassed(bypassed), m_outcome(outcome) {}

	[[nodiscard]] EProxyMode Mode() const noexcept { return m_mode; }
	[[nodiscard]] const std::optional<std::wstring>& ProxyUrl() const noexcept { return m_proxyUrl; }
	[[nodiscard]] bool Bypassed() const noexcept { return m_bypassed; }
	[[nodiscard]] EProxySelectionOutcome Outcome() const noexcept { return m_outcome; }

private:
	EProxyMode m_mode;
	std::optional<std::wstring> m_proxyUrl;
	bool m_bypassed;
	EProxySelectionOutcome m_outcome;
};

enum class ESystemProxyResolutionOutcome : std::uint8_t {
	Selected,
	Unavailable,
	Cancelled,
	DeadlineExceeded,
	InvalidResult,
	NoProxyRequired,
};

class SystemProxyResolution final {
public:
	SystemProxyResolution() noexcept : SystemProxyResolution(ESystemProxyResolutionOutcome::Unavailable) {}
	explicit SystemProxyResolution(ESystemProxyResolutionOutcome outcome) noexcept : m_outcome(outcome) {}
	SystemProxyResolution(ESystemProxyResolutionOutcome outcome, ProxySelection selection) noexcept
		: m_outcome(outcome), m_selection(std::move(selection)) {}

	[[nodiscard]] ESystemProxyResolutionOutcome Outcome() const noexcept { return m_outcome; }
	[[nodiscard]] const ProxySelection& Selection() const noexcept { return m_selection; }

private:
	ESystemProxyResolutionOutcome m_outcome;
	ProxySelection m_selection;
};

class ISystemProxyResolver {
public:
	virtual ~ISystemProxyResolver() = default;
	virtual SystemProxyResolution Resolve(
		const ProxyRequest& request,
		std::optional<std::chrono::steady_clock::time_point> deadline,
		const IRequestCancellation* cancellation) = 0;
};

class IProxyService {
public:
	virtual ~IProxyService() = default;
	virtual ProxySelection SelectProxy(
		const ProxyRequest& request,
		std::optional<std::chrono::steady_clock::time_point> deadline,
		const IRequestCancellation* cancellation) = 0;
};

enum class ECredentialPurpose : std::uint8_t {
	Server,
	Proxy,
};

//! Authentication input is scoped to one challenge and its original route.
class AuthenticationChallenge final {
public:
	AuthenticationChallenge(int status, std::wstring scheme, std::optional<std::wstring> realm)
		: m_statusCode(status), m_scheme(std::move(scheme)), m_realm(std::move(realm)) {}
	[[nodiscard]] int StatusCode() const noexcept { return m_statusCode; }
	[[nodiscard]] const std::wstring& Scheme() const noexcept { return m_scheme; }
	[[nodiscard]] const std::optional<std::wstring>& Realm() const noexcept { return m_realm; }

private:
	int m_statusCode;
	std::wstring m_scheme;
	std::optional<std::wstring> m_realm;
};

class CredentialRequest final {
public:
	CredentialRequest(std::wstring target, ECredentialPurpose purpose, std::optional<std::wstring> proxy,
		AuthenticationChallenge challenge)
		: m_targetUrl(std::move(target)), m_purpose(purpose), m_proxyUrl(std::move(proxy)),
		  m_challenge(std::move(challenge)) {}
	[[nodiscard]] const std::wstring& TargetUrl() const noexcept { return m_targetUrl; }
	[[nodiscard]] ECredentialPurpose Purpose() const noexcept { return m_purpose; }
	[[nodiscard]] const std::optional<std::wstring>& ProxyUrl() const noexcept { return m_proxyUrl; }
	[[nodiscard]] const AuthenticationChallenge& Challenge() const noexcept { return m_challenge; }

private:
	std::wstring m_targetUrl;
	ECredentialPurpose m_purpose;
	std::optional<std::wstring> m_proxyUrl;
	AuthenticationChallenge m_challenge;
};

class RequestCredential final {
public:
	RequestCredential(std::wstring user, std::vector<std::uint8_t> secret)
		: m_userName(std::move(user)), m_secret(std::move(secret)) {}
	[[nodiscard]] const std::wstring& UserName() const noexcept { return m_userName; }
	[[nodiscard]] const std::vector<std::uint8_t>& Secret() const noexcept { return m_secret; }

private:
	std::wstring m_userName;
	std::vector<std::uint8_t> m_secret;
};

class ICredentialService {
public:
	virtual ~ICredentialService() = default;
	virtual std::optional<RequestCredential> GetCredential(
		const CredentialRequest& request,
		std::optional<std::chrono::steady_clock::time_point> deadline,
		const IRequestCancellation* cancellation) = 0;
};

enum class ETransportFailure : std::uint8_t {
	None,
	Network,
	Timeout,
	TlsCertificateFailure,
	Protocol,
	ResponseHeaderLimitExceeded,
	ResponseBodyLimitExceeded,
	ProxyAuthenticationRequired,
	UnsupportedProxyPolicy,
	SinkFailure,
};

class RequestLimits final {
public:
	RequestLimits() noexcept : RequestLimits(std::chrono::seconds(30)) {}
	explicit RequestLimits(std::optional<std::chrono::milliseconds> timeout) noexcept
		: RequestLimits(timeout, std::nullopt) {}
	RequestLimits(std::optional<std::chrono::milliseconds> timeout,
		std::optional<std::size_t> redirects, std::size_t headerBytes = 64 * 1024,
		std::size_t bodyBytes = 32 * 1024 * 1024) noexcept
		: m_timeout(timeout), m_maxRedirects(redirects), m_maxHeaderBytes(headerBytes), m_maxBodyBytes(bodyBytes) {}

	[[nodiscard]] static RequestLimits ForBody(std::chrono::milliseconds timeout, std::size_t bodyBytes) noexcept
	{
		return { timeout, {}, 64 * 1024, bodyBytes };
	}
	[[nodiscard]] std::optional<std::chrono::milliseconds> Timeout() const noexcept { return m_timeout; }
	[[nodiscard]] std::optional<std::size_t> MaxRedirects() const noexcept { return m_maxRedirects; }
	[[nodiscard]] std::size_t MaxResponseHeaderBytes() const noexcept { return m_maxHeaderBytes; }
	[[nodiscard]] std::size_t MaxResponseBodyBytes() const noexcept { return m_maxBodyBytes; }

private:
	std::optional<std::chrono::milliseconds> m_timeout;
	std::optional<std::size_t> m_maxRedirects;
	std::size_t m_maxHeaderBytes;
	std::size_t m_maxBodyBytes;
};

//! 応答本体を chunk 単位で受け取る sink。false を返すと転送を打ち切る。
//! 設定されていれば transport は応答本体をメモリー上に溜め込まず、
//! 受信した端から sink へ渡す（HttpResponse::body は空のまま残る）。
using ResponseBodyChunkSink = std::function<bool(const std::uint8_t* data, std::size_t size)>;

enum class ERequestCachePolicy : std::uint8_t {
	OnlineOnly,
	OfflineOnly,
	PreferCache,
};

//! Owned message data shared by a caller's request and one transport
//! attempt. Only RequestService may rewrite a validated redirect.
class RequestMessage {
public:
	[[nodiscard]] const std::wstring& Method() const noexcept { return m_method; }
	[[nodiscard]] const std::wstring& Url() const noexcept { return m_url; }
	[[nodiscard]] const std::vector<HttpHeader>& Headers() const noexcept { return m_headers; }
	[[nodiscard]] const std::vector<std::uint8_t>& Body() const noexcept { return m_body; }
	[[nodiscard]] const RequestLimits& Limits() const noexcept { return m_limits; }
	[[nodiscard]] const ResponseBodyChunkSink& BodySink() const noexcept { return m_bodySink; }

protected:
	RequestMessage(std::wstring method, std::wstring url, std::vector<HttpHeader> headers,
		std::vector<std::uint8_t> body)
		: m_method(std::move(method)), m_url(std::move(url)), m_headers(std::move(headers)), m_body(std::move(body)) {}
	RequestMessage(const RequestMessage&) = default;
	RequestMessage(RequestMessage&&) noexcept = default;
	RequestMessage& operator=(const RequestMessage&) = default;
	RequestMessage& operator=(RequestMessage&&) noexcept = default;
	~RequestMessage() = default;

private:
	friend class RequestService;
	friend class Request;
	std::wstring m_method;
	std::wstring m_url;
	std::vector<HttpHeader> m_headers;
	std::vector<std::uint8_t> m_body;
	RequestLimits m_limits;
	ResponseBodyChunkSink m_bodySink;
};

class Request final : public RequestMessage {
public:
	Request() : Request(L"GET", {}) {}
	explicit Request(std::wstring method) : Request(std::move(method), {}) {}
	Request(std::wstring method, std::wstring url, std::vector<HttpHeader> headers = {},
		std::vector<std::uint8_t> body = {}, ERequestCachePolicy cachePolicy = ERequestCachePolicy::OnlineOnly)
		: RequestMessage(std::move(method), std::move(url), std::move(headers), std::move(body)),
		  m_cachePolicy(cachePolicy) {}

	void Route(EProxySupport support, bool followRedirects = true) noexcept
	{
		m_proxySupport = support;
		m_allowRedirects = followRedirects;
	}
	void BoundResponse(RequestLimits limits) noexcept { m_limits = limits; }
	void Deduplicate(std::wstring key) { m_deduplicationKey = std::move(key); }
	//! Setting a sink requires an online, unshared response. Execute rejects
	//! incompatible policies before making any adapter call.
	void StreamTo(ResponseBodyChunkSink sink) { m_bodySink = std::move(sink); }

	[[nodiscard]] ERequestCachePolicy CachePolicy() const noexcept { return m_cachePolicy; }
	[[nodiscard]] bool AllowRedirects() const noexcept { return m_allowRedirects; }
	[[nodiscard]] const std::optional<std::wstring>& DeduplicationKey() const noexcept { return m_deduplicationKey; }
	[[nodiscard]] EProxySupport ProxySupport() const noexcept { return m_proxySupport; }

private:
	ERequestCachePolicy m_cachePolicy;
	bool m_allowRedirects{ true };
	std::optional<std::wstring> m_deduplicationKey;
	EProxySupport m_proxySupport{ EProxySupport::Fallback };
};

//! The transport receives a complete, isolated attempt with its deadline and
//! credential scope. Caller-side cache and deduplication keys stay private.
class TransportRequest final : public RequestMessage {
public:
	TransportRequest(const Request& request, ProxySelection proxy,
		std::optional<RequestCredential> server = {}, std::optional<RequestCredential> proxyCredential = {},
		std::optional<std::chrono::steady_clock::time_point> deadline = {})
		: RequestMessage(request), m_proxy(std::move(proxy)), m_serverCredential(std::move(server)),
		  m_proxyCredential(std::move(proxyCredential)), m_deadline(deadline) {}
	[[nodiscard]] const ProxySelection& Proxy() const noexcept { return m_proxy; }
	[[nodiscard]] const std::optional<RequestCredential>& ServerCredential() const noexcept { return m_serverCredential; }
	[[nodiscard]] const std::optional<RequestCredential>& ProxyCredential() const noexcept { return m_proxyCredential; }
	[[nodiscard]] auto Deadline() const noexcept { return m_deadline; }

private:
	ProxySelection m_proxy;
	std::optional<RequestCredential> m_serverCredential;
	std::optional<RequestCredential> m_proxyCredential;
	std::optional<std::chrono::steady_clock::time_point> m_deadline;
};

class TransportResult final {
public:
	TransportResult() : TransportResult(std::nullopt) {}
	explicit TransportResult(std::optional<HttpResponse> response)
		: m_response(std::move(response)), m_failure(ETransportFailure::None) {}
	TransportResult(std::optional<HttpResponse> response, ETransportFailure failure)
		: m_response(std::move(response)), m_failure(failure) {}
	[[nodiscard]] ETransportFailure Failure() const noexcept { return m_failure; }
	[[nodiscard]] const std::optional<HttpResponse>& Response() const noexcept { return m_response; }
	[[nodiscard]] HttpResponse TakeResponse() && noexcept { return std::move(*m_response); }

private:
	std::optional<HttpResponse> m_response;
	ETransportFailure m_failure;
};

class IRequestTransport {
public:
	virtual ~IRequestTransport() = default;
	virtual TransportResult Send(const TransportRequest& request, const IRequestCancellation* cancellation) = 0;
};

class IRequestClock {
public:
	virtual ~IRequestClock() = default;
	virtual std::chrono::system_clock::time_point Now() const = 0;
	virtual std::chrono::steady_clock::time_point SteadyNow() const = 0;
};

class IRequestScheduler {
public:
	virtual ~IRequestScheduler() = default;
	virtual bool WaitFor(std::chrono::milliseconds delay, const IRequestCancellation* cancellation) = 0;
};

class IRetryJitterSource {
public:
	virtual ~IRetryJitterSource() = default;
	virtual double NextUnitInterval() = 0;
};

class IResponseCache {
public:
	virtual ~IResponseCache() = default;
	virtual std::optional<HttpResponse> Get(std::wstring_view cacheKey) = 0;
	virtual void Put(std::wstring_view cacheKey, const HttpResponse& response) = 0;
};

enum class ERequestOutcome : std::uint8_t {
	Success,
	Cancelled,
	InvalidRequest,
	OfflineCacheMiss,
	RedirectLimitExceeded,
	HttpsDowngradeRejected,
	InvalidRedirect,
	Timeout,
	ResponseHeaderLimitExceeded,
	ResponseBodyLimitExceeded,
	ServerAuthenticationRequired,
	ProxyAuthenticationRequired,
	UnsupportedProxyPolicy,
	TransportFailure,
	TlsCertificateFailure,
};

//! A terminal receipt is replaced as one value. A caller cannot report a
//! different failure or retry count while retaining the previous response.
class RequestResult final {
public:
	RequestResult() noexcept : RequestResult(ERequestOutcome::TransportFailure) {}
	explicit RequestResult(ERequestOutcome outcome) noexcept : RequestResult(outcome, ETransportFailure::None) {}
	RequestResult(ERequestOutcome outcome, ETransportFailure failure, std::optional<HttpResponse> response = {},
		bool fromCache = false, std::size_t redirects = 0, std::size_t retries = 0) noexcept
		: m_outcome(outcome), m_failure(failure), m_response(std::move(response)), m_fromCache(fromCache),
		  m_redirects(redirects), m_retries(retries) {}

	[[nodiscard]] ERequestOutcome Outcome() const noexcept { return m_outcome; }
	[[nodiscard]] ETransportFailure TransportFailure() const noexcept { return m_failure; }
	[[nodiscard]] const std::optional<HttpResponse>& Response() const noexcept { return m_response; }
	[[nodiscard]] std::optional<HttpResponse> TakeResponse() && noexcept { return std::move(m_response); }
	[[nodiscard]] bool FromCache() const noexcept { return m_fromCache; }
	[[nodiscard]] std::size_t RedirectCount() const noexcept { return m_redirects; }
	[[nodiscard]] std::size_t RetryCount() const noexcept { return m_retries; }
	explicit operator bool() const noexcept { return m_outcome == ERequestOutcome::Success; }

private:
	ERequestOutcome m_outcome;
	ETransportFailure m_failure;
	std::optional<HttpResponse> m_response;
	bool m_fromCache;
	std::size_t m_redirects;
	std::size_t m_retries;
};

struct RequestServiceOptions final {
	const std::size_t maxRedirects = 10;
	const std::size_t maxRetries = 3;
	const std::chrono::milliseconds initialRetryDelay{ 250 };
	const std::chrono::milliseconds maxRetryDelay{ 30000 };
};

class IRequestService {
public:
	virtual ~IRequestService() = default;
	virtual RequestResult Execute(const Request& request, const IRequestCancellation* cancellation = nullptr) = 0;
};

class RequestService final : public IRequestService {
public:
	RequestService(
		IRequestTransport& transport,
		IProxyService& proxyService,
		ICredentialService& credentialService,
		IRequestClock& clock,
		IRequestScheduler& scheduler,
		IRetryJitterSource& jitterSource,
		IResponseCache* responseCache = nullptr,
		RequestServiceOptions options = {}
	);

	RequestResult Execute(const Request& request, const IRequestCancellation* cancellation = nullptr) override;

private:
	struct InFlightRequest;

	RequestResult ExecuteUnshared(const Request& request, const IRequestCancellation* cancellation);

	IRequestTransport& m_transport;
	IProxyService& m_proxyService;
	ICredentialService& m_credentialService;
	IRequestClock& m_clock;
	IRequestScheduler& m_scheduler;
	IRetryJitterSource& m_jitterSource;
	IResponseCache* m_responseCache;
	RequestServiceOptions m_options;
	std::mutex m_inFlightMutex;
	std::unordered_map<std::wstring, std::shared_ptr<InFlightRequest>> m_inFlight;
};

} // namespace platform::request
