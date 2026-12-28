/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"

#include <sakura/request/win32/WinHttpRequestRuntime.h>

#include <atomic>
#include <thread>
#include <vector>

using namespace platform::request;
using namespace platform::request::win32;

namespace {

class Cancelled final : public IRequestCancellation {
public:
	bool IsCancellationRequested() const noexcept override { return true; }
};

TransportRequest ValidRequest(ProxySelection proxy = ProxySelection{ EProxyMode::Direct },
	std::optional<std::chrono::steady_clock::time_point> deadline = {},
	RequestLimits limits = RequestLimits{ std::chrono::seconds(1) })
{
	Request request{ L"GET", L"https://example.invalid/request" };
	request.BoundResponse(limits);
	return { request, std::move(proxy), {}, {}, deadline };
}

TEST(WinHttpRequestTransportTest, RejectsManualProxyUserInfoWithoutOpeningNetwork)
{
	WinHttpRequestTransport transport;
	const auto request = ValidRequest({ EProxyMode::Manual, L"http://username:secret@proxy.example:8080" });

	const auto result = transport.Send(request, nullptr);

	EXPECT_FALSE(result.Response());
	EXPECT_EQ(ETransportFailure::UnsupportedProxyPolicy, result.Failure());
}

TEST(WinHttpRequestTransportTest, RejectsManualProxyWithPathWithoutOpeningNetwork)
{
	WinHttpRequestTransport transport;
	const auto request = ValidRequest({ EProxyMode::Manual, L"http://proxy.example:8080/not-a-proxy-authority" });

	const auto result = transport.Send(request, nullptr);

	EXPECT_FALSE(result.Response());
	EXPECT_EQ(ETransportFailure::UnsupportedProxyPolicy, result.Failure());
}

TEST(WinHttpRequestTransportTest, RejectsTlsToProxySchemeUntilTheTransportSupportsIt)
{
	WinHttpRequestTransport transport;
	const auto request = ValidRequest({ EProxyMode::Manual, L"https://proxy.example:8443" });

	const auto result = transport.Send(request, nullptr);

	EXPECT_FALSE(result.Response());
	EXPECT_EQ(ETransportFailure::UnsupportedProxyPolicy, result.Failure());
}

TEST(WinHttpRequestTransportTest, ReturnsTimeoutForAnExpiredMonotonicDeadline)
{
	WinHttpRequestTransport transport;
	const auto request = ValidRequest(ProxySelection{ EProxyMode::Direct },
		std::chrono::steady_clock::now() - std::chrono::milliseconds(1));

	const auto result = transport.Send(request, nullptr);

	EXPECT_FALSE(result.Response());
	EXPECT_EQ(ETransportFailure::Timeout, result.Failure());
}

TEST(WinHttpRequestTransportTest, RejectsInvalidResponseLimitWithoutOpeningNetwork)
{
	WinHttpRequestTransport transport;
	const auto request = ValidRequest(ProxySelection{ EProxyMode::Direct }, {}, RequestLimits::ForBody(std::chrono::seconds(1), 0));

	const auto result = transport.Send(request, nullptr);

	EXPECT_FALSE(result.Response());
	EXPECT_EQ(ETransportFailure::Protocol, result.Failure());
}

TEST(WinHttpRequestTransportTest, PreservesUnsupportedProxyPolicyAsTypedFailure)
{
	WinHttpRequestTransport transport;
	const auto request = ValidRequest({ EProxyMode::Direct, {}, false, EProxySelectionOutcome::UnsupportedPolicy });

	const auto result = transport.Send(request, nullptr);

	EXPECT_FALSE(result.Response());
	EXPECT_EQ(ETransportFailure::UnsupportedProxyPolicy, result.Failure());
}

TEST(WinHttpRequestTransportTest, ChecksCancellationBeforeAnyTransportWork)
{
	WinHttpRequestTransport transport;
	Cancelled cancellation;

	const auto result = transport.Send(ValidRequest(), &cancellation);

	EXPECT_FALSE(result.Response());
	// IRequestTransport has no cancellation failure variant. RequestService checks this
	// token immediately after Send and publishes its distinct Cancelled terminal result.
	EXPECT_EQ(ETransportFailure::Network, result.Failure());
}

TEST(Win32RequestSchedulerTest, ReturnsFalseForAnAlreadyCancelledWait)
{
	Win32RequestScheduler scheduler(std::chrono::milliseconds(1));
	Cancelled cancellation;

	EXPECT_FALSE(scheduler.WaitFor(std::chrono::seconds(1), &cancellation));
}

TEST(Win32RequestSchedulerTest, CompletesShortWaitWithoutCancellation)
{
	Win32RequestScheduler scheduler(std::chrono::milliseconds(1));

	EXPECT_TRUE(scheduler.WaitFor(std::chrono::milliseconds(1), nullptr));
}

TEST(ThreadSafeRetryJitterSourceTest, ReturnsBoundedValuesAcrossConcurrentCalls)
{
	ThreadSafeRetryJitterSource jitter(1234);
	std::atomic<bool> valid{ true };
	std::vector<std::thread> workers;
	for (int index = 0; index < 4; ++index) {
		workers.emplace_back([&jitter, &valid] {
			for (int sample = 0; sample < 100; ++sample) {
				const auto value = jitter.NextUnitInterval();
				if (value < 0.0 || value > 1.0) valid.store(false, std::memory_order_relaxed);
			}
		});
	}
	for (auto& worker : workers) worker.join();

	EXPECT_TRUE(valid.load(std::memory_order_relaxed));
}

TEST(Win32RequestClockTest, ProvidesBothContractClockDomains)
{
	Win32RequestClock clock;
	const auto beforeSteady = std::chrono::steady_clock::now();
	const auto steady = clock.SteadyNow();
	const auto afterSteady = std::chrono::steady_clock::now();

	EXPECT_LE(beforeSteady, steady);
	EXPECT_LE(steady, afterSteady);
	EXPECT_NE(std::chrono::system_clock::time_point{}, clock.Now());
}

} // namespace
