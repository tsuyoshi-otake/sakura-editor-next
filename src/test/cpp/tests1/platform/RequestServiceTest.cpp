/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"

#include <sakura/request/RequestService.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>

using namespace platform::request;

namespace {

HttpResponse Response(int statusCode, std::initializer_list<HttpHeader> headers = {})
{
	return { statusCode, std::vector<HttpHeader>(headers), {}, {} };
}

class FakeTransport final : public IRequestTransport {
public:
	void Respond(TransportResult result) { m_results.push_back(std::move(result)); }
	[[nodiscard]] const auto& Sent() const noexcept { return m_requests; }
	TransportResult Send(const TransportRequest& request, const IRequestCancellation*) override
	{
		m_requests.push_back(request);
		if (m_results.empty()) return { std::nullopt, ETransportFailure::Network };
		auto result = std::move(m_results.front());
		m_results.pop_front();
		return result;
	}

private:
	std::deque<TransportResult> m_results;
	std::vector<TransportRequest> m_requests;
};

// Preserve the exact deadline and cancellation token paired with each
// adapter input, even if the caller changes proxy between attempts.
template<class Input>
struct Invocation final {
	const Input request;
	const std::optional<std::chrono::steady_clock::time_point> deadline;
	const IRequestCancellation* const cancellation{};
};

class FakeProxyService final : public IProxyService {
public:
	void Use(ProxySelection policy) { m_default = std::move(policy); }
	void Next(ProxySelection policy) { m_script.push_back(std::move(policy)); }
	[[nodiscard]] const auto& Calls() const noexcept { return m_calls; }
	ProxySelection SelectProxy(const ProxyRequest& request,
		std::optional<std::chrono::steady_clock::time_point> deadline,
		const IRequestCancellation* cancellation) override
	{
		m_calls.push_back({ request, deadline, cancellation });
		if (m_script.empty()) return m_default;
		auto next = std::move(m_script.front());
		m_script.pop_front();
		return next;
	}

private:
	ProxySelection m_default;
	std::deque<ProxySelection> m_script;
	std::vector<Invocation<ProxyRequest>> m_calls;
};

class FakeCredentialService final : public ICredentialService {
public:
	[[nodiscard]] const auto& Calls() const noexcept { return m_calls; }
	std::optional<RequestCredential> GetCredential(const CredentialRequest& request,
		std::optional<std::chrono::steady_clock::time_point> deadline,
		const IRequestCancellation* cancellation) override
	{
		m_calls.push_back({ request, deadline, cancellation });
		return RequestCredential{ L"test-user", { 0x01, 0x02 } };
	}

private:
	std::vector<Invocation<CredentialRequest>> m_calls;
};

class FakeClock final : public IRequestClock {
public:
	std::chrono::system_clock::time_point now{ std::chrono::seconds(0) };
	std::chrono::steady_clock::time_point steadyNow{ std::chrono::seconds(0) };

	std::chrono::system_clock::time_point Now() const override { return now; }
	std::chrono::steady_clock::time_point SteadyNow() const override { return steadyNow; }
};

class FakeScheduler final : public IRequestScheduler {
public:
	explicit FakeScheduler(FakeClock* clock = nullptr) noexcept : m_clock(clock) {}
	[[nodiscard]] const auto& Waits() const noexcept { return m_waits; }
	bool WaitFor(std::chrono::milliseconds delay, const IRequestCancellation*) override
	{
		m_waits.push_back(delay);
		if (m_clock) m_clock->steadyNow += delay;
		return true;
	}

private:
	FakeClock* const m_clock;
	std::vector<std::chrono::milliseconds> m_waits;
};

class FakeJitterSource final : public IRetryJitterSource {
public:
	double NextUnitInterval() override { return 1.0; }
};

class FakeResponseCache final : public IResponseCache {
public:
	[[nodiscard]] const auto& Reads() const noexcept { return m_reads; }
	[[nodiscard]] bool Empty() const noexcept { return m_values.empty(); }
	std::optional<HttpResponse> Get(std::wstring_view key) override
	{
		m_reads.emplace_back(key);
		const auto found = m_values.find(std::wstring(key));
		return found == m_values.end() ? std::nullopt : std::optional<HttpResponse>(found->second);
	}

	void Put(std::wstring_view key, const HttpResponse& response) override
	{
		m_values.insert_or_assign(std::wstring(key), response);
	}

private:
	std::unordered_map<std::wstring, HttpResponse> m_values;
	std::vector<std::wstring> m_reads;
};

class FakeCancellation final : public IRequestCancellation {
public:
	void Cancel() noexcept { m_cancelled = true; }
	bool IsCancellationRequested() const noexcept override { return m_cancelled; }

private:
	bool m_cancelled = false;
};

bool HasHeader(const TransportRequest& request, std::wstring_view name)
{
	return std::any_of(request.Headers().begin(), request.Headers().end(), [name](const HttpHeader& header) {
		if (header.Name().size() != name.size()) return false;
		for (std::size_t index = 0; index < name.size(); ++index) {
			const auto left = header.Name()[index] >= L'A' && header.Name()[index] <= L'Z' ? header.Name()[index] - L'A' + L'a' : header.Name()[index];
			const auto right = name[index] >= L'A' && name[index] <= L'Z' ? name[index] - L'A' + L'a' : name[index];
			if (left != right) return false;
		}
		return true;
	});
}

class ThrowingProxyService final : public IProxyService {
public:
	ProxySelection SelectProxy(
		const ProxyRequest&,
		std::optional<std::chrono::steady_clock::time_point>,
		const IRequestCancellation*) override
	{
		throw std::runtime_error("proxy adapter failed");
	}
};

class AdvancingTransport final : public IRequestTransport {
public:
	explicit AdvancingTransport(FakeClock& clock) : m_clock(clock) {}

	TransportResult Send(const TransportRequest& request, const IRequestCancellation*) override
	{
		lastRequest = request;
		// Wall time deliberately moves backwards while monotonic time advances.
		// Request timeout ownership must not depend on a mutable system clock.
		m_clock.now -= std::chrono::hours(1);
		m_clock.steadyNow += std::chrono::milliseconds(100);
		return TransportResult{ Response(200) };
	}

	[[nodiscard]] const auto& LastRequest() const noexcept { return lastRequest; }

private:
	std::optional<TransportRequest> lastRequest;
	FakeClock& m_clock;
};

class BlockingTransport final : public IRequestTransport {
public:
	TransportResult Send(const TransportRequest& request, const IRequestCancellation*) override
	{
		std::unique_lock lock(m_mutex);
		m_requests.push_back(request);
		m_entered = true;
		m_changed.notify_all();
		m_changed.wait_for(lock, std::chrono::seconds(2), [this] { return m_released; });
		return TransportResult{ Response(200) };
	}

	bool WaitUntilEntered()
	{
		std::unique_lock lock(m_mutex);
		return m_changed.wait_for(lock, std::chrono::seconds(1), [this] { return m_entered; });
	}

	void Release()
	{
		std::lock_guard lock(m_mutex);
		m_released = true;
		m_changed.notify_all();
	}

	[[nodiscard]] std::size_t RequestCount()
	{
		std::lock_guard lock(m_mutex);
		return m_requests.size();
	}

private:
	std::vector<TransportRequest> m_requests;
	std::mutex m_mutex;
	std::condition_variable m_changed;
	bool m_entered = false;
	bool m_released = false;
};

// Simulates a transport that streams a fixed sequence of chunks directly into
// request.bodySink, the way WinHttpRequestRuntime does for a 2xx response with
// a sink configured. RequestService itself never reads response bytes when a
// sink is present; it only forwards the sink through TransportRequest, so this
// fake is what lets RequestServiceTest observe streaming/rejection/partial-body
// behavior without depending on WinHTTP or the network.
class SinkStreamingTransport final : public IRequestTransport {
public:
	explicit SinkStreamingTransport(std::vector<std::vector<std::uint8_t>> chunks,
		std::optional<std::size_t> disconnectAfter = {})
		: m_chunks(std::move(chunks)), m_disconnectAfter(disconnectAfter) {}
	[[nodiscard]] std::size_t Delivered() const noexcept { return m_delivered; }

	TransportResult Send(const TransportRequest& request, const IRequestCancellation*) override
	{
		m_delivered = 0;
		for (const auto& chunk : m_chunks) {
			if (!request.BodySink()(chunk.data(), chunk.size())) {
				return { std::nullopt, ETransportFailure::SinkFailure };
			}
			++m_delivered;
			if (m_disconnectAfter && m_delivered == *m_disconnectAfter) {
				return { std::nullopt, ETransportFailure::Network };
			}
		}
		return TransportResult{ Response(200) };
	}

private:
	const std::vector<std::vector<std::uint8_t>> m_chunks;
	const std::optional<std::size_t> m_disconnectAfter;
	std::size_t m_delivered{};
};

// Tracks how many overlapping Send() calls are simultaneously blocked inside
// the transport, so a test can prove two concurrent Execute() calls both
// reached the transport instead of one waiting on the other's in-flight
// deduplication result.
class ConcurrentEntryTransport final : public IRequestTransport {
public:
	[[nodiscard]] std::size_t RequestCount()
	{
		std::lock_guard lock(m_mutex);
		return m_activeCount;
	}

	TransportResult Send(const TransportRequest&, const IRequestCancellation*) override
	{
		std::unique_lock lock(m_mutex);
		++m_activeCount;
		m_changed.notify_all();
		m_changed.wait_for(lock, std::chrono::seconds(2), [this] { return m_released; });
		return TransportResult{ Response(200) };
	}

	bool WaitUntilAtLeast(std::size_t count)
	{
		std::unique_lock lock(m_mutex);
		return m_changed.wait_for(lock, std::chrono::seconds(1), [this, count] { return m_activeCount >= count; });
	}

	void Release()
	{
		std::lock_guard lock(m_mutex);
		m_released = true;
		m_changed.notify_all();
	}

private:
	std::mutex m_mutex;
	std::condition_variable m_changed;
	std::size_t m_activeCount = 0;
	bool m_released = false;
};

RequestService CreateService(
	IRequestTransport& transport,
	FakeProxyService& proxy,
	FakeCredentialService& credentials,
	FakeClock& clock,
	FakeScheduler& scheduler,
	FakeJitterSource& jitter,
	IResponseCache* cache = nullptr,
	RequestServiceOptions options = {}
)
{
	return RequestService(transport, proxy, credentials, clock, scheduler, jitter, cache, options);
}

} // namespace

TEST(RequestService, ResolvesRelativeRedirectWithoutAnyUiOrPlatformTransport)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(302, { { L"Location", L"child" } }) });
	transport.Respond(TransportResult{ Response(200) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);

	const auto result = service.Execute({ L"GET", L"https://example.test/parent/start" });

	ASSERT_TRUE(result);
	EXPECT_EQ(1u, result.RedirectCount());
	ASSERT_EQ(2u, transport.Sent().size());
	EXPECT_EQ(L"https://example.test/parent/child", transport.Sent()[1].Url());
	ASSERT_TRUE(result.Response());
	EXPECT_EQ(L"https://example.test/parent/child", result.Response()->FinalUrl());
}

TEST(RequestService, RejectsHttpsDowngradeBeforeSendingSecondRequest)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(302, { { L"Location", L"http://example.test/plain" } }) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);

	const auto result = service.Execute({ L"GET", L"https://example.test/secure" });

	EXPECT_EQ(ERequestOutcome::HttpsDowngradeRejected, result.Outcome());
	EXPECT_EQ(1u, transport.Sent().size());
}

TEST(RequestService, EnforcesConfiguredRedirectLimit)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(302, { { L"Location", L"/next" } }) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	const RequestServiceOptions options{ .maxRedirects = 0 };
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter, nullptr, options);

	const auto result = service.Execute({ L"GET", L"https://example.test/start" });

	EXPECT_EQ(ERequestOutcome::RedirectLimitExceeded, result.Outcome());
	EXPECT_EQ(0u, result.RedirectCount());
	EXPECT_EQ(1u, transport.Sent().size());
}

TEST(RequestService, CancellationIsAVisibleTerminalOutcomeWithoutTransportWork)
{
	FakeTransport transport;
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);
	FakeCancellation cancellation;
	cancellation.Cancel();

	const auto result = service.Execute({ L"GET", L"https://example.test/cancel" }, &cancellation);

	EXPECT_EQ(ERequestOutcome::Cancelled, result.Outcome());
	EXPECT_TRUE(transport.Sent().empty());
}

TEST(RequestService, OfflinePolicyReturnsCachedResponseAndTypedCacheMissWithoutNetwork)
{
	FakeTransport transport;
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	FakeResponseCache cache;
	cache.Put(L"GET https://example.test/cached", Response(200));
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter, &cache);

	const auto hit = service.Execute({ L"GET", L"https://example.test/cached", {}, {}, ERequestCachePolicy::OfflineOnly });
	const auto miss = service.Execute({ L"GET", L"https://example.test/missing", {}, {}, ERequestCachePolicy::OfflineOnly });

	EXPECT_TRUE(hit);
	EXPECT_TRUE(hit.FromCache());
	ASSERT_TRUE(hit.Response());
	EXPECT_EQ(L"https://example.test/cached", hit.Response()->FinalUrl());
	EXPECT_EQ(ERequestOutcome::OfflineCacheMiss, miss.Outcome());
	EXPECT_TRUE(transport.Sent().empty());
}

TEST(RequestService, Retries429UsingBoundedRetryAfterAndNeverLoopsImmediately)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(429, { { L"Retry-After", L"100000" } }) });
	transport.Respond(TransportResult{ Response(200) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	const RequestServiceOptions options{ .initialRetryDelay = std::chrono::milliseconds(100),
		.maxRetryDelay = std::chrono::milliseconds(500) };
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter, nullptr, options);

	const auto result = service.Execute({ L"GET", L"https://example.test/rate-limited" });

	ASSERT_TRUE(result);
	EXPECT_EQ(1u, result.RetryCount());
	ASSERT_EQ(1u, scheduler.Waits().size());
	EXPECT_EQ(std::chrono::milliseconds(500), scheduler.Waits().front());
	EXPECT_GT(scheduler.Waits().front(), std::chrono::milliseconds::zero());
	EXPECT_EQ(2u, transport.Sent().size());
}

TEST(RequestService, DoesNotRetryNonIdempotentMethodAfter503)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(503, { { L"Retry-After", L"1" } }) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);

	const auto result = service.Execute({ L"POST", L"https://example.test/publish", {}, { 0x7f } });

	ASSERT_TRUE(result);
	EXPECT_EQ(0u, result.RetryCount());
	EXPECT_TRUE(scheduler.Waits().empty());
	EXPECT_EQ(1u, transport.Sent().size());
}

TEST(RequestService, ObtainsProxyCredentialsOnlyForA407Challenge)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(407, { { L"Proxy-Authenticate", L"Basic realm=\"corporate\"" } }) });
	transport.Respond(TransportResult{ Response(200) });
	FakeProxyService proxy;
	proxy.Use({ EProxyMode::Manual, L"http://proxy.example.test:8080", false });
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);

	const auto result = service.Execute({ L"PATCH", L"https://example.test/resource", { { L"X-Request", L"1" } }, { 1, 2, 3 } });

	ASSERT_TRUE(result);
	ASSERT_EQ(2u, transport.Sent().size());
	EXPECT_EQ(EProxyMode::Manual, transport.Sent().front().Proxy().Mode());
	EXPECT_EQ(L"http://proxy.example.test:8080", *transport.Sent().front().Proxy().ProxyUrl());
	EXPECT_FALSE(transport.Sent().front().ProxyCredential());
	ASSERT_TRUE(transport.Sent()[1].ProxyCredential());
	ASSERT_EQ(1u, credentials.Calls().size());
	EXPECT_EQ(ECredentialPurpose::Proxy, credentials.Calls()[0].request.Purpose());
	EXPECT_EQ(407, credentials.Calls()[0].request.Challenge().StatusCode());
	EXPECT_EQ(L"Basic", credentials.Calls()[0].request.Challenge().Scheme());
	ASSERT_TRUE(credentials.Calls()[0].request.Challenge().Realm());
	EXPECT_EQ(L"corporate", *credentials.Calls()[0].request.Challenge().Realm());
	ASSERT_EQ(1u, credentials.Calls().size());
	EXPECT_TRUE(credentials.Calls()[0].deadline.has_value());
	ASSERT_EQ(1u, credentials.Calls().size());
	EXPECT_EQ(nullptr, credentials.Calls()[0].cancellation);
	EXPECT_FALSE(transport.Sent().front().Headers().empty());
	EXPECT_EQ(3u, transport.Sent().front().Body().size());
}

TEST(RequestService, NeverForwardsAProxyCredentialWhenResolutionChangesProxy)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(407, { { L"Proxy-Authenticate", L"Basic realm=\"first\"" } }) });
	transport.Respond(TransportResult{ Response(200) });
	FakeProxyService proxy;
	proxy.Next({ EProxyMode::Manual, L"http://proxy-one.example.test:8080", false });
	proxy.Next({ EProxyMode::Manual, L"http://proxy-two.example.test:8080", false });
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);

	const auto result = service.Execute({ L"GET", L"https://example.test/resource" });

	ASSERT_TRUE(result);
	ASSERT_EQ(2u, transport.Sent().size());
	ASSERT_EQ(2u, proxy.Calls().size());
	ASSERT_TRUE(transport.Sent()[0].Proxy().ProxyUrl());
	ASSERT_TRUE(transport.Sent()[1].Proxy().ProxyUrl());
	EXPECT_NE(transport.Sent()[0].Proxy().ProxyUrl(), transport.Sent()[1].Proxy().ProxyUrl());
	EXPECT_FALSE(transport.Sent()[0].ProxyCredential());
	EXPECT_FALSE(transport.Sent()[1].ProxyCredential());
	EXPECT_EQ(1u, credentials.Calls().size());
}

TEST(RequestService, SurfacesCertificateValidationFailureAsTypedTlsOutcome)
{
	FakeTransport transport;
	transport.Respond({ std::nullopt, ETransportFailure::TlsCertificateFailure });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);

	const auto result = service.Execute({ L"GET", L"https://untrusted.example.test/" });

	EXPECT_EQ(ERequestOutcome::TlsCertificateFailure, result.Outcome());
	EXPECT_EQ(ETransportFailure::TlsCertificateFailure, result.TransportFailure());
	EXPECT_TRUE(result.Response() == std::nullopt);
}

TEST(RequestService, NormalizesRedirectDotSegmentsAndRemovesFragment)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(302, { { L"Location", L"../child/./item#section" } }) });
	transport.Respond(TransportResult{ Response(200) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);

	const auto result = service.Execute({ L"GET", L"https://example.test/parent/start" });

	ASSERT_TRUE(result);
	ASSERT_EQ(2u, transport.Sent().size());
	EXPECT_EQ(L"https://example.test/child/item", transport.Sent()[1].Url());
}

TEST(RequestService, CrossOriginRedirectDoesNotForwardSensitiveCallerHeaders)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(302, { { L"Location", L"https://other.test/final" } }) });
	transport.Respond(TransportResult{ Response(200) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);

	const auto result = service.Execute({ L"GET", L"https://example.test/start", {
		{ L"Authorization", L"Bearer secret" },
		{ L"Cookie", L"session=secret" },
		{ L"Proxy-Authorization", L"Basic secret" },
		{ L"Host", L"example.test" },
		{ L"X-Stays", L"yes" },
	} });

	ASSERT_TRUE(result);
	ASSERT_EQ(2u, transport.Sent().size());
	EXPECT_FALSE(HasHeader(transport.Sent()[1], L"Authorization"));
	EXPECT_FALSE(HasHeader(transport.Sent()[1], L"Cookie"));
	EXPECT_FALSE(HasHeader(transport.Sent()[1], L"Proxy-Authorization"));
	EXPECT_FALSE(HasHeader(transport.Sent()[1], L"Host"));
	EXPECT_TRUE(HasHeader(transport.Sent()[1], L"X-Stays"));
	EXPECT_TRUE(credentials.Calls().empty());
}

TEST(RequestService, RedirectToGetRemovesEntityHeadersAndBody)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(303, { { L"Location", L"/done" } }) });
	transport.Respond(TransportResult{ Response(200) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);

	const auto result = service.Execute({ L"POST", L"https://example.test/submit", {
		{ L"Authorization", L"Bearer same-origin" },
		{ L"Content-Type", L"application/json" },
		{ L"Content-Length", L"3" },
		{ L"Transfer-Encoding", L"chunked" },
	}, { 1, 2, 3 } });

	ASSERT_TRUE(result);
	ASSERT_EQ(2u, transport.Sent().size());
	EXPECT_EQ(L"GET", transport.Sent()[1].Method());
	EXPECT_TRUE(transport.Sent()[1].Body().empty());
	EXPECT_FALSE(HasHeader(transport.Sent()[1], L"Content-Type"));
	EXPECT_FALSE(HasHeader(transport.Sent()[1], L"Content-Length"));
	EXPECT_FALSE(HasHeader(transport.Sent()[1], L"Transfer-Encoding"));
	EXPECT_TRUE(HasHeader(transport.Sent()[1], L"Authorization"));
}

TEST(RequestService, RejectsMalformedRequestsBeforeCallingAdapters)
{
	FakeTransport transport;
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);

	const auto invalidMethod = service.Execute({ L"GET\r\nInjected", L"https://example.test/" });
	const auto embeddedCredential = service.Execute({ L"GET", L"https://user@example.test/" });
	const auto invalidHeader = service.Execute({ L"GET", L"https://example.test/", { { L"X-Test", L"ok\r\nInjected: yes" } } });

	EXPECT_EQ(ERequestOutcome::InvalidRequest, invalidMethod.Outcome());
	EXPECT_EQ(ERequestOutcome::InvalidRequest, embeddedCredential.Outcome());
	EXPECT_EQ(ERequestOutcome::InvalidRequest, invalidHeader.Outcome());
	EXPECT_TRUE(proxy.Calls().empty());
	EXPECT_TRUE(transport.Sent().empty());
}

TEST(RequestService, ContainsAdapterExceptionsForNonDeduplicatedCalls)
{
	FakeTransport transport;
	ThrowingProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	RequestService service(transport, proxy, credentials, clock, scheduler, jitter);

	const auto result = service.Execute({ L"GET", L"https://example.test/" });

	EXPECT_EQ(ERequestOutcome::TransportFailure, result.Outcome());
	EXPECT_EQ(ETransportFailure::Network, result.TransportFailure());
}

TEST(RequestService, ReentrantOwnerCannotJoinItselfAndAThrownRequestReleasesItsKey)
{
	class ReentrantTransport final : public IRequestTransport {
	public:
		explicit ReentrantTransport(std::function<void()> onFirst) : m_onFirst(std::move(onFirst)) {}
		TransportResult Send(const TransportRequest&, const IRequestCancellation*) override
		{
			if (auto action = std::exchange(m_onFirst, {})) {
				action();
				throw 17;
			}
			return TransportResult{ Response(200) };
		}

	private:
		std::function<void()> m_onFirst;
	};

	Request request{ L"GET", L"https://example.test/reentrant" };
	request.Deduplicate(L"reentrant-owner");
	RequestService* owner{};
	std::optional<RequestResult> nested;
	ReentrantTransport transport([&] { nested = owner->Execute(request); });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	RequestService service(transport, proxy, credentials, clock, scheduler, jitter);
	owner = &service;
	const auto failed = service.Execute(request);
	ASSERT_TRUE(nested);
	EXPECT_EQ(ERequestOutcome::InvalidRequest, nested->Outcome());
	EXPECT_EQ(ERequestOutcome::TransportFailure, failed.Outcome());
	EXPECT_EQ(ETransportFailure::Network, failed.TransportFailure());
	const auto retried = service.Execute(request);
	ASSERT_TRUE(retried);
	ASSERT_TRUE(retried.Response());
	EXPECT_EQ(200, retried.Response()->StatusCode());
}

TEST(RequestService, RejectsConcurrentDeduplicationKeyReuseForDifferentRequestIdentity)
{
	BlockingTransport transport;
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	RequestService service(transport, proxy, credentials, clock, scheduler, jitter);
	RequestResult firstResult;
	Request first{ L"GET", L"https://example.test/first" };
	first.Deduplicate(L"logical-operation");
	std::jthread firstCaller([&] { firstResult = service.Execute(first); });
	ASSERT_TRUE(transport.WaitUntilEntered());
	Request second{ L"GET", L"https://example.test/second" };
	second.Deduplicate(*first.DeduplicationKey());

	const auto secondResult = service.Execute(second);
	transport.Release();
	firstCaller.join();

	EXPECT_EQ(ERequestOutcome::InvalidRequest, secondResult.Outcome());
	EXPECT_TRUE(firstResult);
	EXPECT_EQ(1u, transport.RequestCount());
}

TEST(RequestService, ProxySupportOffUsesDirectTransportWithoutResolvingProxy)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(200) });
	FakeProxyService proxy;
	proxy.Use({ EProxyMode::Manual, L"http://must-not-be-used.example.test:8080", false });
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);
	Request request{ L"GET", L"https://example.test/direct" };
	request.Route(EProxySupport::Off);

	const auto result = service.Execute(request);

	ASSERT_TRUE(result);
	EXPECT_TRUE(proxy.Calls().empty());
	ASSERT_EQ(1u, transport.Sent().size());
	EXPECT_EQ(EProxyMode::Direct, transport.Sent().front().Proxy().Mode());
	EXPECT_TRUE(transport.Sent().front().Proxy().Bypassed());
}

TEST(RequestService, PropagatesProxySupportAndReturnsTypedUnsupportedPolicy)
{
	FakeTransport transport;
	FakeProxyService proxy;
	proxy.Use({ EProxyMode::System, {}, false, EProxySelectionOutcome::UnsupportedPolicy });
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);
	Request request{ L"GET", L"https://example.test/policy" };
	request.Route(EProxySupport::Override);

	const auto result = service.Execute(request);

	EXPECT_EQ(ERequestOutcome::UnsupportedProxyPolicy, result.Outcome());
	EXPECT_EQ(ETransportFailure::UnsupportedProxyPolicy, result.TransportFailure());
	ASSERT_EQ(1u, proxy.Calls().size());
	EXPECT_EQ(L"https://example.test/policy", proxy.Calls().front().request.targetUrl);
	EXPECT_EQ(EProxySupport::Override, proxy.Calls().front().request.support);
	ASSERT_EQ(1u, proxy.Calls().size());
	EXPECT_TRUE(proxy.Calls().front().deadline.has_value());
	ASSERT_EQ(1u, proxy.Calls().size());
	EXPECT_EQ(nullptr, proxy.Calls().front().cancellation);
	EXPECT_TRUE(transport.Sent().empty());
}

TEST(RequestService, CapsRetryWaitAtTheOverallMonotonicDeadline)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(429, { { L"Retry-After", L"10" } }) });
	transport.Respond(TransportResult{ Response(200) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler(&clock);
	FakeJitterSource jitter;
	const RequestServiceOptions options{ .maxRetryDelay = std::chrono::seconds(30) };
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter, nullptr, options);
	Request request{ L"GET", L"https://example.test/deadline" };
	request.BoundResponse(RequestLimits{ std::chrono::milliseconds(75) });

	const auto result = service.Execute(request);

	EXPECT_EQ(ERequestOutcome::Timeout, result.Outcome());
	EXPECT_EQ(ETransportFailure::Timeout, result.TransportFailure());
	ASSERT_EQ(1u, scheduler.Waits().size());
	EXPECT_EQ(std::chrono::milliseconds(75), scheduler.Waits().front());
	EXPECT_EQ(1u, transport.Sent().size());
}

TEST(RequestService, EnforcesResponseHeaderAndBodyLimitsWithTypedResults)
{
	FakeTransport headerTransport;
	headerTransport.Respond(TransportResult{ Response(200, { { L"X-Long", L"header" } }) });
	FakeTransport bodyTransport;
	HttpResponse largeBody{ 200, {}, { 1, 2 } };
	bodyTransport.Respond(TransportResult{ std::move(largeBody) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto headerService = CreateService(headerTransport, proxy, credentials, clock, scheduler, jitter);
	auto bodyService = CreateService(bodyTransport, proxy, credentials, clock, scheduler, jitter);
	Request headerRequest{ L"GET", L"https://example.test/headers" };
	headerRequest.BoundResponse({ std::chrono::seconds(30), {}, 1 });
	Request bodyRequest{ L"GET", L"https://example.test/body" };
	bodyRequest.BoundResponse(RequestLimits::ForBody(std::chrono::seconds(30), 1));

	const auto headerResult = headerService.Execute(headerRequest);
	const auto bodyResult = bodyService.Execute(bodyRequest);

	EXPECT_EQ(ERequestOutcome::ResponseHeaderLimitExceeded, headerResult.Outcome());
	EXPECT_EQ(ETransportFailure::ResponseHeaderLimitExceeded, headerResult.TransportFailure());
	EXPECT_EQ(ERequestOutcome::ResponseBodyLimitExceeded, bodyResult.Outcome());
	EXPECT_EQ(ETransportFailure::ResponseBodyLimitExceeded, bodyResult.TransportFailure());
}

TEST(RequestService, PassesDeadlineToTransportAndTimesOutAfterLateResponse)
{
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	AdvancingTransport transport(clock);
	RequestService service(transport, proxy, credentials, clock, scheduler, jitter);
	Request request{ L"GET", L"https://example.test/timeout" };
	request.BoundResponse(RequestLimits{ std::chrono::milliseconds(50) });

	const auto result = service.Execute(request);

	EXPECT_EQ(ERequestOutcome::Timeout, result.Outcome());
	EXPECT_EQ(ETransportFailure::Timeout, result.TransportFailure());
	ASSERT_TRUE(transport.LastRequest());
	ASSERT_TRUE(transport.LastRequest()->Deadline());
	EXPECT_EQ(std::chrono::milliseconds(50), *transport.LastRequest()->Deadline() - std::chrono::steady_clock::time_point{});
}

TEST(RequestService, RejectsUnsafePerRequestLimitsBeforeCallingAdapters)
{
	FakeTransport transport;
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);
	Request zeroTimeout{ L"GET", L"https://example.test/timeout" };
	zeroTimeout.BoundResponse(RequestLimits{ std::chrono::milliseconds::zero() });
	Request zeroBodyLimit{ L"GET", L"https://example.test/body" };
	zeroBodyLimit.BoundResponse(RequestLimits::ForBody(std::chrono::seconds(30), 0));

	const auto timeoutResult = service.Execute(zeroTimeout);
	const auto bodyResult = service.Execute(zeroBodyLimit);

	EXPECT_EQ(ERequestOutcome::InvalidRequest, timeoutResult.Outcome());
	EXPECT_EQ(ERequestOutcome::InvalidRequest, bodyResult.Outcome());
	EXPECT_TRUE(proxy.Calls().empty());
	EXPECT_TRUE(transport.Sent().empty());
}

// --- IsValidRequest: bodySink vs. deduplication/cache guard -----------------

TEST(RequestService, RejectsBodySinkCombinedWithANonEmptyDeduplicationKey)
{
	FakeTransport transport;
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);
	Request request{ L"GET", L"https://example.test/stream" };
	request.Deduplicate(L"logical-operation");
	request.StreamTo([](const std::uint8_t*, std::size_t) { return true; });

	const auto result = service.Execute(request);

	EXPECT_EQ(ERequestOutcome::InvalidRequest, result.Outcome());
	EXPECT_TRUE(proxy.Calls().empty());
	EXPECT_TRUE(transport.Sent().empty());
}

TEST(RequestService, RejectsBodySinkCombinedWithOfflineOnlyCachePolicy)
{
	FakeTransport transport;
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);
	Request request{ L"GET", L"https://example.test/stream", {}, {}, ERequestCachePolicy::OfflineOnly };
	request.StreamTo([](const std::uint8_t*, std::size_t) { return true; });

	const auto result = service.Execute(request);

	EXPECT_EQ(ERequestOutcome::InvalidRequest, result.Outcome());
	EXPECT_TRUE(transport.Sent().empty());
}

TEST(RequestService, RejectsBodySinkCombinedWithPreferCacheCachePolicy)
{
	FakeTransport transport;
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);
	Request request{ L"GET", L"https://example.test/stream", {}, {}, ERequestCachePolicy::PreferCache };
	request.StreamTo([](const std::uint8_t*, std::size_t) { return true; });

	const auto result = service.Execute(request);

	EXPECT_EQ(ERequestOutcome::InvalidRequest, result.Outcome());
	EXPECT_TRUE(transport.Sent().empty());
}

TEST(RequestService, AllowsBodySinkWithAnEmptyDeduplicationKeyAtTheGuardBoundary)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(200) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);
	Request request{ L"GET", L"https://example.test/stream" };
	// A present-but-empty deduplicationKey is not rejected: IsValidRequest's bodySink guard
	// tests `!deduplicationKey->empty()`, matching Execute()'s own dedup-eligibility test
	// (`!deduplicationKey || deduplicationKey->empty()` also treats "" as "no dedup key").
	request.Deduplicate(L"");
	request.StreamTo([](const std::uint8_t*, std::size_t) { return true; });

	const auto result = service.Execute(request);

	ASSERT_TRUE(result);
	ASSERT_EQ(1u, transport.Sent().size());
	EXPECT_TRUE(static_cast<bool>(transport.Sent().front().BodySink()));
}

// --- bodySink streaming behavior ---------------------------------------------

TEST(RequestService, StreamsResponseBodyToSinkAcrossMultipleChunksAndLeavesHttpResponseBodyEmpty)
{
	SinkStreamingTransport transport({ { 0x01, 0x02 }, { 0x03 }, { 0x04, 0x05, 0x06 } });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);
	Request request{ L"GET", L"https://example.test/stream" };
	std::vector<std::uint8_t> received;
	std::size_t invocationCount = 0;
	request.StreamTo([&received, &invocationCount](const std::uint8_t* data, std::size_t size) {
		++invocationCount;
		received.insert(received.end(), data, data + size);
		return true;
	});

	const auto result = service.Execute(request);

	ASSERT_TRUE(result);
	EXPECT_EQ(3u, invocationCount);
	const std::vector<std::uint8_t> expected = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06 };
	EXPECT_EQ(expected, received);
	ASSERT_TRUE(result.Response());
	EXPECT_TRUE(result.Response()->Body().empty());
}

TEST(RequestService, NeverCachesASuccessfulResponseWhenBodySinkIsSet)
{
	SinkStreamingTransport transport({ { 0x01 } });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	FakeResponseCache cache;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter, &cache);
	Request request{ L"GET", L"https://example.test/no-cache-stream" };
	request.StreamTo([](const std::uint8_t*, std::size_t) { return true; });

	const auto result = service.Execute(request);

	ASSERT_TRUE(result);
	EXPECT_TRUE(cache.Empty());
}

TEST(RequestService, ReportsSinkFailureAndStopsStreamingWhenTheSinkRejectsAChunk)
{
	SinkStreamingTransport transport({ { 0x01 }, { 0x02 }, { 0x03 } });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);
	Request request{ L"GET", L"https://example.test/stream-reject" };
	std::size_t invocationCount = 0;
	request.StreamTo([&invocationCount](const std::uint8_t*, std::size_t) {
		++invocationCount;
		return invocationCount < 2; // accept the first chunk, reject the second
	});

	const auto result = service.Execute(request);

	EXPECT_EQ(ERequestOutcome::TransportFailure, result.Outcome());
	EXPECT_EQ(ETransportFailure::SinkFailure, result.TransportFailure());
	EXPECT_EQ(2u, invocationCount);
	// Only the accepted chunk was recorded as delivered; the third chunk was never attempted.
	EXPECT_EQ(1u, transport.Delivered());
}

TEST(RequestService, PreservesPartiallyStreamedChunksWhenTheRequestSubsequentlyFails)
{
	SinkStreamingTransport transport({ { 0x01, 0x02 }, { 0x03, 0x04 } }, 1);
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter);
	Request request{ L"GET", L"https://example.test/stream-drop" };
	std::vector<std::uint8_t> received;
	request.StreamTo([&received](const std::uint8_t* data, std::size_t size) {
		received.insert(received.end(), data, data + size);
		return true;
	});

	const auto result = service.Execute(request);

	EXPECT_EQ(ERequestOutcome::TransportFailure, result.Outcome());
	EXPECT_EQ(ETransportFailure::Network, result.TransportFailure());
	EXPECT_FALSE(result.Response().has_value());
	// The sink already consumed the first chunk before the simulated connection drop.
	// RequestService streams as bytes arrive and cannot retract data a caller-owned sink
	// has already accepted, even though the overall request ends in failure.
	const std::vector<std::uint8_t> expected = { 0x01, 0x02 };
	EXPECT_EQ(expected, received);
}

// --- deduplication guard: exactly which requests are coalesced --------------

TEST(RequestService, DoesNotCoalesceANonIdempotentMethodEvenWithAMatchingDeduplicationKey)
{
	ConcurrentEntryTransport transport;
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	RequestService service(transport, proxy, credentials, clock, scheduler, jitter);
	Request request{ L"POST", L"https://example.test/publish", {}, { 0x01 } };
	request.Deduplicate(L"logical-operation");

	RequestResult firstResult;
	RequestResult secondResult;
	std::jthread firstCaller([&] { firstResult = service.Execute(request); });
	ASSERT_TRUE(transport.WaitUntilAtLeast(1));
	std::jthread secondCaller([&] { secondResult = service.Execute(request); });
	// If POST were coalesced like an idempotent method, the second call would block on the
	// first's in-flight result instead of ever reaching the transport, and this would time out.
	ASSERT_TRUE(transport.WaitUntilAtLeast(2));

	transport.Release();
	firstCaller.join();
	secondCaller.join();

	EXPECT_TRUE(firstResult);
	EXPECT_TRUE(secondResult);
	EXPECT_EQ(2u, transport.RequestCount());
}

TEST(RequestService, DoesNotCoalesceWhenTheCallerSuppliesACancellationTokenEvenWithAMatchingDeduplicationKey)
{
	ConcurrentEntryTransport transport;
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	RequestService service(transport, proxy, credentials, clock, scheduler, jitter);
	Request request{ L"GET", L"https://example.test/shared" };
	request.Deduplicate(L"logical-operation");
	FakeCancellation firstCancellation;
	FakeCancellation secondCancellation;

	RequestResult firstResult;
	RequestResult secondResult;
	std::jthread firstCaller([&] { firstResult = service.Execute(request, &firstCancellation); });
	ASSERT_TRUE(transport.WaitUntilAtLeast(1));
	std::jthread secondCaller([&] { secondResult = service.Execute(request, &secondCancellation); });
	// Supplying any cancellation token — even one that is never actually cancelled — routes
	// through ExecuteUnshared directly, bypassing the in-flight map entirely.
	ASSERT_TRUE(transport.WaitUntilAtLeast(2));

	transport.Release();
	firstCaller.join();
	secondCaller.join();

	EXPECT_TRUE(firstResult);
	EXPECT_TRUE(secondResult);
	EXPECT_EQ(2u, transport.RequestCount());
}

// --- cache guard: exactly which policies read/write the cache ---------------

TEST(RequestService, IgnoresAnAvailableCacheEntryUnderOnlineOnlyPolicy)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(200) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	FakeResponseCache cache;
	cache.Put(L"GET https://example.test/online-only", Response(200));
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter, &cache);
	Request request{ L"GET", L"https://example.test/online-only", {}, {}, ERequestCachePolicy::OnlineOnly };

	const auto result = service.Execute(request);

	ASSERT_TRUE(result);
	EXPECT_FALSE(result.FromCache());
	EXPECT_TRUE(cache.Reads().empty());
	EXPECT_EQ(1u, transport.Sent().size());
}

TEST(RequestService, ServesFromCacheUnderPreferCachePolicyWithoutCallingTransport)
{
	FakeTransport transport;
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	FakeResponseCache cache;
	cache.Put(L"GET https://example.test/prefer-cache", Response(200));
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter, &cache);
	Request request{ L"GET", L"https://example.test/prefer-cache", {}, {}, ERequestCachePolicy::PreferCache };

	const auto result = service.Execute(request);

	ASSERT_TRUE(result);
	EXPECT_TRUE(result.FromCache());
	EXPECT_TRUE(transport.Sent().empty());
	ASSERT_EQ(1u, cache.Reads().size());
	EXPECT_EQ(L"GET https://example.test/prefer-cache", cache.Reads().front());
}

TEST(RequestService, FallsBackToNetworkOnPreferCacheMissInsteadOfATypedCacheMiss)
{
	FakeTransport transport;
	transport.Respond(TransportResult{ Response(200) });
	FakeProxyService proxy;
	FakeCredentialService credentials;
	FakeClock clock;
	FakeScheduler scheduler;
	FakeJitterSource jitter;
	FakeResponseCache cache;
	auto service = CreateService(transport, proxy, credentials, clock, scheduler, jitter, &cache);
	Request request{ L"GET", L"https://example.test/prefer-cache-miss", {}, {}, ERequestCachePolicy::PreferCache };

	const auto result = service.Execute(request);

	ASSERT_TRUE(result);
	EXPECT_FALSE(result.FromCache());
	EXPECT_EQ(1u, transport.Sent().size());
}
