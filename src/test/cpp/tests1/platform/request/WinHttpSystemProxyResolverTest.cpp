/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include <sakura/request/win32/WinHttpSystemProxyResolver.h>

#include <winhttp.h>

#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <utility>

using namespace platform::request::win32;
using platform::request::EProxyMode;
using platform::request::EProxySupport;
using platform::request::ESystemProxyResolutionOutcome;
using platform::request::IRequestCancellation;
using platform::request::ProxyRequest;

namespace {

class Cancelled final : public IRequestCancellation {
public:
	bool IsCancellationRequested() const noexcept override { return cancelled.load(); }
	std::atomic<bool> cancelled{ false };
};

class FakeFacade final : public IWinHttpSystemProxyFacade {
public:
	enum class Failure { None, Open, CreateAfterHandle, SetContext, ReadResult, CloseResolver };

	void StaticProxy(std::wstring proxy) { m_proxy = std::move(proxy); }
	void Bypass(std::wstring bypass) { m_bypass = std::move(bypass); }
	void Automatic(std::wstring pac = {}) { m_detect = true; m_pac = std::move(pac); }
	void ReturnEntries(std::vector<WinHttpSystemProxyEntry> entries) { m_entries = std::move(entries); }
	void FailAt(Failure failure) noexcept { m_failure = failure; }
	void FailStart(unsigned long error) noexcept { beginStatus = error; }
	void RejectCallback(unsigned long error) noexcept
	{
		callbackStatus = EWinHttpSystemProxyCallbackStatus::RequestError;
		callbackError = error;
	}
	void LeavePending(std::atomic<bool>* cancel = nullptr) noexcept
	{
		dispatchCallback = false;
		cancelOnBegin = cancel;
	}
	void DelayClosing() noexcept { delayHandleClosing = true; }
	[[nodiscard]] bool ClosingPending() const noexcept
	{
		return pendingHandleClosing.load(std::memory_order_acquire) != nullptr;
	}
	[[nodiscard]] const auto& Options() const noexcept { return options; }

	bool ReadCurrentUserProxyConfig(WinHttpCurrentUserProxyConfig& value) noexcept override
	{
		value = { m_detect, m_pac, m_proxy, m_bypass };
		return true;
	}
	WinHttpSystemProxyHandle OpenAsyncSession() noexcept override
	{
		++openCalls;
		return m_failure == Failure::Open ? nullptr : &openCalls;
	}
	bool SetHighAutoLogonPolicy(WinHttpSystemProxyHandle) noexcept override { ++highPolicyCalls; return true; }
	bool SetStatusCallback(WinHttpSystemProxyHandle) noexcept override
	{
		setCallbackOrder = ++sequence;
		return true;
	}
	bool CreateProxyResolver(WinHttpSystemProxyHandle, WinHttpSystemProxyHandle& value) noexcept override
	{
		createResolverOrder = ++sequence;
		value = &closeResolverCalls;
		return m_failure != Failure::CreateAfterHandle;
	}
	bool SetHandleContext(WinHttpSystemProxyHandle, IWinHttpSystemProxyCallbackSink& value) noexcept override
	{
		setContextOrder = ++sequence;
		if (m_failure == Failure::SetContext) return false;
		callbackSink = &value;
		return true;
	}
	unsigned long BeginGetProxyForUrl(WinHttpSystemProxyHandle, const std::wstring&, const WinHttpAutoProxyOptions& value,
		IWinHttpSystemProxyCallbackSink& sink) noexcept override
	{
		++beginCalls;
		beginOrder = ++sequence;
		options.emplace(value);
		if (cancelOnBegin) cancelOnBegin->store(true);
		if (dispatchCallback && beginStatus == ERROR_IO_PENDING) {
			sink.OnWinHttpSystemProxyCallback(callbackStatus, callbackError);
		}
		return beginStatus;
	}
	bool GetProxyResult(WinHttpSystemProxyHandle, WinHttpSystemProxyResult& value) noexcept override
	{
		++getResultCalls;
		value = WinHttpSystemProxyResult(m_entries);
		return m_failure != Failure::ReadResult;
	}
	void FreeProxyResult(WinHttpSystemProxyResult& value) noexcept override { ++freeResultCalls; value = {}; }
	bool CloseHandle(WinHttpSystemProxyHandle value) noexcept override
	{
		if (value == &closeResolverCalls) {
			++closeResolverCalls;
			if (auto* sink = std::exchange(callbackSink, nullptr)) {
				if (delayHandleClosing) {
					pendingHandleClosing.store(sink, std::memory_order_release);
				} else if (m_failure != Failure::CloseResolver) {
					sink->OnWinHttpSystemProxyCallback(EWinHttpSystemProxyCallbackStatus::HandleClosing, ERROR_SUCCESS);
				}
			}
			return m_failure != Failure::CloseResolver;
		}
		++closeSessionCalls;
		return true;
	}
	void DispatchPendingHandleClosing() noexcept
	{
		if (auto* sink = pendingHandleClosing.exchange(nullptr, std::memory_order_acq_rel)) {
			sink->OnWinHttpSystemProxyCallback(EWinHttpSystemProxyCallbackStatus::HandleClosing, ERROR_SUCCESS);
		}
	}

	struct Trace final {
		const int setCallbackOrder;
		const int createResolverOrder;
		const int setContextOrder;
		const int beginOrder;
		const int openCalls;
		const int highPolicyCalls;
		const int beginCalls;
		const int getResultCalls;
		const int freeResultCalls;
		const int closeResolverCalls;
		const int closeSessionCalls;
	};
	[[nodiscard]] Trace Calls() const noexcept
	{
		return { setCallbackOrder, createResolverOrder, setContextOrder, beginOrder, openCalls, highPolicyCalls,
			beginCalls, getResultCalls, freeResultCalls, closeResolverCalls, closeSessionCalls };
	}

private:
	bool m_detect{};
	std::wstring m_pac;
	std::wstring m_proxy;
	std::wstring m_bypass;
	std::vector<WinHttpSystemProxyEntry> m_entries;
	std::optional<WinHttpAutoProxyOptions> options;
	Failure m_failure{ Failure::None };
	bool dispatchCallback = true;
	bool delayHandleClosing = false;
	std::atomic<bool>* cancelOnBegin = nullptr;
	unsigned long beginStatus = ERROR_IO_PENDING;
	unsigned long callbackError = ERROR_SUCCESS;
	EWinHttpSystemProxyCallbackStatus callbackStatus = EWinHttpSystemProxyCallbackStatus::GetProxyForUrlComplete;
	IWinHttpSystemProxyCallbackSink* callbackSink = nullptr;
	std::atomic<IWinHttpSystemProxyCallbackSink*> pendingHandleClosing{ nullptr };
	int sequence = 0;
	int setCallbackOrder = 0;
	int createResolverOrder = 0;
	int setContextOrder = 0;
	int beginOrder = 0;
	int openCalls = 0;
	int highPolicyCalls = 0;
	int beginCalls = 0;
	int getResultCalls = 0;
	int freeResultCalls = 0;
	int closeResolverCalls = 0;
	int closeSessionCalls = 0;
};

ProxyRequest Request(std::wstring url = L"https://service.example.test/resource") { return { std::move(url), EProxySupport::On }; }

} // namespace

TEST(WinHttpSystemProxyResolverTest, UsesCurrentUserStaticProxyAndBypassWithoutOpeningWinHttp)
{
	FakeFacade facade;
	facade.StaticProxy(L" https=secure-proxy.example.test:8443; ");
	WinHttpSystemProxyResolver resolver(facade);

	const auto selected = resolver.Resolve(Request(), std::nullopt, nullptr);
	ASSERT_EQ(ESystemProxyResolutionOutcome::Selected, selected.Outcome());
	ASSERT_EQ(EProxyMode::Manual, selected.Selection().Mode());
	ASSERT_TRUE(selected.Selection().ProxyUrl().has_value());
	EXPECT_EQ(L"http://secure-proxy.example.test:8443", *selected.Selection().ProxyUrl());
	EXPECT_EQ(0, facade.Calls().openCalls);

	facade.Bypass(L" unrelated.test ; *.example.test ; ");
	const auto bypassed = resolver.Resolve(Request(), std::nullopt, nullptr);
	EXPECT_EQ(EProxyMode::Direct, bypassed.Selection().Mode());
	EXPECT_TRUE(bypassed.Selection().Bypassed());
	EXPECT_EQ(0, facade.Calls().openCalls);
}

TEST(WinHttpSystemProxyResolverTest, EmptyStaticProxyConfigurationResolvesToNoProxyRequiredAndBypassListStillSelectsDirect)
{
	// Regression for a request-client reachability defect: a machine with no static
	// proxy and no auto-detect/PAC has the system authoritatively answering
	// "no proxy applies", so this must be NoProxyRequired rather than the old
	// conflated Unavailable, and it must do so without ever opening WinHTTP.
	FakeFacade facade;
	WinHttpSystemProxyResolver resolver(facade);

	const auto empty = resolver.Resolve(Request(), std::nullopt, nullptr);
	EXPECT_EQ(ESystemProxyResolutionOutcome::NoProxyRequired, empty.Outcome());
	EXPECT_EQ(0, facade.Calls().openCalls);

	// A configured static proxy whose bypass list matches the target is a
	// different, still-Selected outcome: a direct connection because the
	// system's own bypass rule fired, not because nothing was configured.
	facade.StaticProxy(L"http://proxy.example.test");
	facade.Bypass(L"*.example.test");
	const auto bypassed = resolver.Resolve(Request(), std::nullopt, nullptr);
	EXPECT_EQ(ESystemProxyResolutionOutcome::Selected, bypassed.Outcome());
	EXPECT_EQ(EProxyMode::Direct, bypassed.Selection().Mode());
	EXPECT_TRUE(bypassed.Selection().Bypassed());
	EXPECT_FALSE(bypassed.Selection().ProxyUrl().has_value());
	EXPECT_EQ(0, facade.Calls().openCalls);
}

TEST(WinHttpSystemProxyResolverTest, SupportsDefaultPortAndIPv6BypassIncludingLoopbackOptOut)
{
	FakeFacade facade;
	facade.StaticProxy(L"http://proxy.example.test");
	WinHttpSystemProxyResolver resolver(facade);

	const auto selected = resolver.Resolve(Request(), std::nullopt, nullptr);
	ASSERT_EQ(ESystemProxyResolutionOutcome::Selected, selected.Outcome());
	ASSERT_TRUE(selected.Selection().ProxyUrl().has_value());
	EXPECT_EQ(L"http://proxy.example.test:80", *selected.Selection().ProxyUrl());

	const auto loopback = resolver.Resolve(Request(L"https://[::1]/"), std::nullopt, nullptr);
	EXPECT_EQ(EProxyMode::Direct, loopback.Selection().Mode());
	EXPECT_TRUE(loopback.Selection().Bypassed());

	facade.Bypass(L"<-loopback> ; [::1]:443");
	const auto explicitIpv6 = resolver.Resolve(Request(L"https://[::1]/"), std::nullopt, nullptr);
	EXPECT_EQ(EProxyMode::Direct, explicitIpv6.Selection().Mode());
	EXPECT_TRUE(explicitIpv6.Selection().Bypassed());

	facade.Bypass(L"<-loopback>");
	const auto noImplicitLoopback = resolver.Resolve(Request(L"https://[::1]/"), std::nullopt, nullptr);
	EXPECT_EQ(EProxyMode::Manual, noImplicitLoopback.Selection().Mode());
}

TEST(WinHttpSystemProxyResolverTest, RejectsCredentialsSchemesAndAmbiguousStaticProxyWithoutWinHttp)
{
	for (const auto& proxy : { L"user:secret@proxy.example.test:80", L"https://proxy.example.test:443", L"http=a.example.test:80;http=b.example.test:80" }) {
		FakeFacade facade;
		facade.StaticProxy(proxy);
		WinHttpSystemProxyResolver resolver(facade);
		EXPECT_EQ(ESystemProxyResolutionOutcome::InvalidResult, resolver.Resolve(Request(), std::nullopt, nullptr).Outcome());
		EXPECT_EQ(0, facade.Calls().openCalls);
	}
}

TEST(WinHttpSystemProxyResolverTest, RunsPACWithHighAutoLogonDisabledAndSelectsOneHttpResult)
{
	FakeFacade facade;
	facade.Automatic(L"https://pac.example.test/proxy.pac");
	facade.ReturnEntries({ { true, false, INTERNET_SCHEME_HTTP, L"proxy.example.test", 8080 } });
	WinHttpSystemProxyResolver resolver(facade);

	const auto selected = resolver.Resolve(Request(), std::nullopt, nullptr);
	ASSERT_EQ(ESystemProxyResolutionOutcome::Selected, selected.Outcome());
	ASSERT_TRUE(selected.Selection().ProxyUrl().has_value());
	EXPECT_EQ(L"http://proxy.example.test:8080", *selected.Selection().ProxyUrl());
	ASSERT_TRUE(facade.Options());
	EXPECT_TRUE(facade.Options()->autoDetect);
	EXPECT_EQ(L"https://pac.example.test/proxy.pac", facade.Options()->autoConfigUrl);
	EXPECT_FALSE(facade.Options()->autoLogonIfChallenged);
	EXPECT_EQ(1, facade.Calls().highPolicyCalls);
	EXPECT_EQ(1, facade.Calls().closeResolverCalls);
	EXPECT_EQ(1, facade.Calls().closeSessionCalls);
	EXPECT_EQ(1, facade.Calls().freeResultCalls);
	EXPECT_LT(facade.Calls().setCallbackOrder, facade.Calls().createResolverOrder);
	EXPECT_LT(facade.Calls().createResolverOrder, facade.Calls().setContextOrder);
	EXPECT_LT(facade.Calls().setContextOrder, facade.Calls().beginOrder);
}

TEST(WinHttpSystemProxyResolverTest, AutoProxyPrecedesStaticAndKnownAutoFailureFallsBackToStatic)
{
	FakeFacade autoFacade;
	autoFacade.Automatic();
	autoFacade.StaticProxy(L"https=static-proxy.example.test:8443");
	autoFacade.ReturnEntries({ { true, false, INTERNET_SCHEME_HTTP, L"pac-proxy.example.test", 8080 } });
	WinHttpSystemProxyResolver autoResolver(autoFacade);

	const auto fromPac = autoResolver.Resolve(Request(), std::nullopt, nullptr);
	ASSERT_EQ(ESystemProxyResolutionOutcome::Selected, fromPac.Outcome());
	ASSERT_TRUE(fromPac.Selection().ProxyUrl().has_value());
	EXPECT_EQ(L"http://pac-proxy.example.test:8080", *fromPac.Selection().ProxyUrl());
	EXPECT_EQ(1, autoFacade.Calls().openCalls);

	FakeFacade fallbackFacade;
	fallbackFacade.Automatic();
	fallbackFacade.StaticProxy(L"https=static-proxy.example.test:8443");
	fallbackFacade.RejectCallback(ERROR_WINHTTP_UNABLE_TO_DOWNLOAD_SCRIPT);
	WinHttpSystemProxyResolver fallbackResolver(fallbackFacade);

	const auto fallback = fallbackResolver.Resolve(Request(), std::nullopt, nullptr);
	ASSERT_EQ(ESystemProxyResolutionOutcome::Selected, fallback.Outcome());
	ASSERT_TRUE(fallback.Selection().ProxyUrl().has_value());
	EXPECT_EQ(L"http://static-proxy.example.test:8443", *fallback.Selection().ProxyUrl());
}

TEST(WinHttpSystemProxyResolverTest, RejectsFailoverSocksHttpsAndMalformedPACResultsAndAlwaysFreesThem)
{
	for (const auto scheme : { static_cast<unsigned long>(INTERNET_SCHEME_HTTPS), static_cast<unsigned long>(INTERNET_SCHEME_SOCKS) }) {
		FakeFacade facade;
		facade.Automatic();
		facade.ReturnEntries({ { true, false, scheme, L"proxy.example.test", 8080 } });
		WinHttpSystemProxyResolver resolver(facade);
		EXPECT_EQ(ESystemProxyResolutionOutcome::InvalidResult, resolver.Resolve(Request(), std::nullopt, nullptr).Outcome());
		EXPECT_EQ(1, facade.Calls().freeResultCalls);
	}
	FakeFacade failover;
	failover.Automatic();
	failover.ReturnEntries({ { true, false, INTERNET_SCHEME_HTTP, L"a.example.test", 80 }, { false, false, 0, L"", 0 } });
	WinHttpSystemProxyResolver resolver(failover);
	EXPECT_EQ(ESystemProxyResolutionOutcome::InvalidResult, resolver.Resolve(Request(), std::nullopt, nullptr).Outcome());
	EXPECT_EQ(1, failover.Calls().freeResultCalls);

	FakeFacade malformed;
	malformed.Automatic();
	malformed.ReturnEntries({ { true, false, INTERNET_SCHEME_HTTP, L"bad@proxy.example.test", 80 } });
	WinHttpSystemProxyResolver malformedResolver(malformed);
	EXPECT_EQ(ESystemProxyResolutionOutcome::InvalidResult, malformedResolver.Resolve(Request(), std::nullopt, nullptr).Outcome());
	EXPECT_EQ(1, malformed.Calls().freeResultCalls);
}

TEST(WinHttpSystemProxyResolverTest, SelectsAWellFormedDirectPACResult)
{
	FakeFacade facade;
	facade.Automatic();
	facade.ReturnEntries({ { false, true, 0, L"", 0 } });
	WinHttpSystemProxyResolver resolver(facade);

	const auto selected = resolver.Resolve(Request(), std::nullopt, nullptr);
	EXPECT_EQ(ESystemProxyResolutionOutcome::Selected, selected.Outcome());
	EXPECT_EQ(EProxyMode::Direct, selected.Selection().Mode());
	EXPECT_TRUE(selected.Selection().Bypassed());
	EXPECT_EQ(1, facade.Calls().freeResultCalls);
}

TEST(WinHttpSystemProxyResolverTest, ClassifiesKnownAndUnknownCallbackFailuresAndAlwaysFreesResults)
{
	FakeFacade callbackFailure;
	callbackFailure.Automatic();
	callbackFailure.RejectCallback(ERROR_WINHTTP_BAD_AUTO_PROXY_SCRIPT);
	WinHttpSystemProxyResolver callbackResolver(callbackFailure);
	// A PAC script that fails to parse/download only fails the auto-proxy attempt.
	// WinHTTP's documented fallback is the static configuration, and an empty
	// static configuration is still the system authoritatively answering "no
	// proxy applies" (matching what a browser and VS Code both do), so the
	// end-to-end answer here is NoProxyRequired, not a policy-level Unavailable.
	EXPECT_EQ(ESystemProxyResolutionOutcome::NoProxyRequired, callbackResolver.Resolve(Request(), std::nullopt, nullptr).Outcome());
	EXPECT_EQ(0, callbackFailure.Calls().getResultCalls);
	EXPECT_EQ(0, callbackFailure.Calls().freeResultCalls);
	EXPECT_EQ(1, callbackFailure.Calls().closeResolverCalls);

	FakeFacade unknownFailure;
	unknownFailure.Automatic();
	unknownFailure.RejectCallback(ERROR_ACCESS_DENIED);
	WinHttpSystemProxyResolver unknownResolver(unknownFailure);
	EXPECT_EQ(ESystemProxyResolutionOutcome::InvalidResult, unknownResolver.Resolve(Request(), std::nullopt, nullptr).Outcome());
	EXPECT_EQ(0, unknownFailure.Calls().getResultCalls);

	FakeFacade resultFailure;
	resultFailure.Automatic();
	resultFailure.FailAt(FakeFacade::Failure::ReadResult);
	WinHttpSystemProxyResolver resultResolver(resultFailure);
	EXPECT_EQ(ESystemProxyResolutionOutcome::InvalidResult, resultResolver.Resolve(Request(), std::nullopt, nullptr).Outcome());
	EXPECT_EQ(1, resultFailure.Calls().getResultCalls);
	EXPECT_EQ(1, resultFailure.Calls().freeResultCalls);
}

TEST(WinHttpSystemProxyResolverTest, SetupAndImmediateApiFailuresHaveExplicitInvalidTerminalsAndCloseReturnedHandles)
{
	FakeFacade openFailure;
	openFailure.Automatic();
	openFailure.FailAt(FakeFacade::Failure::Open);
	WinHttpSystemProxyResolver openResolver(openFailure);
	EXPECT_EQ(ESystemProxyResolutionOutcome::InvalidResult, openResolver.Resolve(Request(), std::nullopt, nullptr).Outcome());

	FakeFacade createFailure;
	createFailure.Automatic();
	createFailure.FailAt(FakeFacade::Failure::CreateAfterHandle);
	WinHttpSystemProxyResolver createResolver(createFailure);
	EXPECT_EQ(ESystemProxyResolutionOutcome::InvalidResult, createResolver.Resolve(Request(), std::nullopt, nullptr).Outcome());
	EXPECT_EQ(1, createFailure.Calls().closeResolverCalls);
	EXPECT_EQ(1, createFailure.Calls().closeSessionCalls);
	EXPECT_EQ(0, createFailure.Calls().beginCalls);

	FakeFacade contextFailure;
	contextFailure.Automatic();
	contextFailure.FailAt(FakeFacade::Failure::SetContext);
	WinHttpSystemProxyResolver contextResolver(contextFailure);
	EXPECT_EQ(ESystemProxyResolutionOutcome::InvalidResult, contextResolver.Resolve(Request(), std::nullopt, nullptr).Outcome());
	EXPECT_EQ(1, contextFailure.Calls().closeResolverCalls);
	EXPECT_EQ(1, contextFailure.Calls().closeSessionCalls);
	EXPECT_EQ(0, contextFailure.Calls().beginCalls);

	FakeFacade beginFailure;
	beginFailure.Automatic();
	beginFailure.FailStart(ERROR_INVALID_HANDLE);
	WinHttpSystemProxyResolver beginResolver(beginFailure);
	EXPECT_EQ(ESystemProxyResolutionOutcome::InvalidResult, beginResolver.Resolve(Request(), std::nullopt, nullptr).Outcome());
	EXPECT_EQ(1, beginFailure.Calls().closeResolverCalls);
	EXPECT_EQ(1, beginFailure.Calls().closeSessionCalls);

	// A failed CloseHandle must override a successful result. A late closing
	// callback still owns its state after both Resolve and the resolver end.
	FakeFacade closeFailure;
	closeFailure.Automatic();
	closeFailure.FailAt(FakeFacade::Failure::CloseResolver);
	closeFailure.DelayClosing();
	closeFailure.ReturnEntries({ { false, false, 0, L"", 0 } });
	{
		WinHttpSystemProxyResolver resolver(closeFailure);
		EXPECT_EQ(ESystemProxyResolutionOutcome::InvalidResult, resolver.Resolve(Request(), std::nullopt, nullptr).Outcome());
	}
	EXPECT_EQ(1, closeFailure.Calls().freeResultCalls);
	EXPECT_EQ(1, closeFailure.Calls().closeResolverCalls);
	EXPECT_EQ(1, closeFailure.Calls().closeSessionCalls);
	ASSERT_TRUE(closeFailure.ClosingPending());
	closeFailure.DispatchPendingHandleClosing();
	EXPECT_FALSE(closeFailure.ClosingPending());
}

TEST(WinHttpSystemProxyResolverTest, CancellationAndDeadlineHaveExplicitTerminalsWithoutStartingAResolver)
{
	FakeFacade facade;
	facade.Automatic();
	WinHttpSystemProxyResolver resolver(facade);
	Cancelled cancellation;
	cancellation.cancelled.store(true);
	EXPECT_EQ(ESystemProxyResolutionOutcome::Cancelled, resolver.Resolve(Request(), std::nullopt, &cancellation).Outcome());
	EXPECT_EQ(ESystemProxyResolutionOutcome::DeadlineExceeded,
		resolver.Resolve(Request(), std::chrono::steady_clock::now() - std::chrono::milliseconds(1), nullptr).Outcome());
	EXPECT_EQ(0, facade.Calls().openCalls);
}

TEST(WinHttpSystemProxyResolverTest, CancellationDuringPendingPACResolutionClosesOnlyTheCallOwnedResolverThenQuiesces)
{
	FakeFacade facade;
	facade.Automatic();
	Cancelled cancellation;
	facade.LeavePending(&cancellation.cancelled);
	WinHttpSystemProxyResolver resolver(facade);

	EXPECT_EQ(ESystemProxyResolutionOutcome::Cancelled, resolver.Resolve(Request(), std::nullopt, &cancellation).Outcome());
	EXPECT_EQ(1, facade.Calls().beginCalls);
	EXPECT_EQ(1, facade.Calls().closeResolverCalls);
	EXPECT_EQ(1, facade.Calls().closeSessionCalls);
	EXPECT_EQ(0, facade.Calls().getResultCalls);
}

TEST(WinHttpSystemProxyResolverTest, DeadlineDuringPendingPACResolutionClosesResolverAndReturnsDeadlineTerminal)
{
	FakeFacade facade;
	facade.Automatic();
	facade.LeavePending();
	WinHttpSystemProxyResolver resolver(facade);

	EXPECT_EQ(ESystemProxyResolutionOutcome::DeadlineExceeded,
		resolver.Resolve(Request(), std::chrono::steady_clock::now() + std::chrono::milliseconds(5), nullptr).Outcome());
	EXPECT_EQ(1, facade.Calls().closeResolverCalls);
	EXPECT_EQ(1, facade.Calls().closeSessionCalls);
}

TEST(WinHttpSystemProxyResolverTest, WaitsForFinalHandleClosingBeforeCallbackStateCanBeReleased)
{
	FakeFacade facade;
	facade.Automatic();
	facade.DelayClosing();
	facade.ReturnEntries({ { false, false, 0, L"", 0 } });
	WinHttpSystemProxyResolver resolver(facade);

	auto resolved = std::async(std::launch::async, [&] { return resolver.Resolve(Request(), std::nullopt, nullptr); });
	const auto observationDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
	while (!facade.ClosingPending()
		&& std::chrono::steady_clock::now() < observationDeadline) {
		std::this_thread::yield();
	}
	const bool closeWasPending = facade.ClosingPending();
	EXPECT_TRUE(closeWasPending);
	if (closeWasPending) {
		EXPECT_EQ(std::future_status::timeout, resolved.wait_for(std::chrono::milliseconds(10)));
	}
	facade.DispatchPendingHandleClosing();
	ASSERT_EQ(std::future_status::ready, resolved.wait_for(std::chrono::seconds(1)));
	EXPECT_EQ(ESystemProxyResolutionOutcome::Selected, resolved.get().Outcome());
}
