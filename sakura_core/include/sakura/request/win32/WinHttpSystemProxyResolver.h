/*! @file
 * @brief Current-user WinHTTP/PAC system proxy resolver contract and adapter.
 */
/*
    Copyright (C) 2026, Sakura Editor Organization

    SPDX-License-Identifier: Zlib
*/

#pragma once

#include <sakura/request/RequestService.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace platform::request::win32 {

using WinHttpSystemProxyHandle = void*;

enum class EWinHttpSystemProxyCallbackStatus : std::uint8_t {
	GetProxyForUrlComplete,
	RequestError,
	HandleClosing,
};

class IWinHttpSystemProxyCallbackSink {
public:
	virtual ~IWinHttpSystemProxyCallbackSink() = default;
	virtual void OnWinHttpSystemProxyCallback(
		EWinHttpSystemProxyCallbackStatus status,
		unsigned long error
	) noexcept = 0;
};

//! One coherent copy of the current user's automatic and static settings.
class WinHttpCurrentUserProxyConfig final {
public:
	WinHttpCurrentUserProxyConfig() : WinHttpCurrentUserProxyConfig(false) {}
	explicit WinHttpCurrentUserProxyConfig(bool detect) : WinHttpCurrentUserProxyConfig(detect, {}) {}
	WinHttpCurrentUserProxyConfig(bool detect, std::wstring pac,
		std::wstring proxy = {}, std::wstring bypass = {})
		: m_autoDetect(detect), m_autoConfigUrl(std::move(pac)),
		  m_proxy(std::move(proxy)), m_proxyBypass(std::move(bypass)) {}

	[[nodiscard]] bool HasAutomaticProxy() const noexcept { return m_autoDetect || !m_autoConfigUrl.empty(); }
	[[nodiscard]] bool AutoDetect() const noexcept { return m_autoDetect; }
	[[nodiscard]] const std::wstring& AutoConfigUrl() const noexcept { return m_autoConfigUrl; }
	[[nodiscard]] const std::wstring& Proxy() const noexcept { return m_proxy; }
	[[nodiscard]] const std::wstring& ProxyBypass() const noexcept { return m_proxyBypass; }

private:
	bool m_autoDetect;
	std::wstring m_autoConfigUrl;
	std::wstring m_proxy;
	std::wstring m_proxyBypass;
};

struct WinHttpAutoProxyOptions final {
	WinHttpAutoProxyOptions(bool detect, std::wstring url, bool autoLogon)
		: autoDetect(detect), autoConfigUrl(std::move(url)), autoLogonIfChallenged(autoLogon) {}

	const bool autoDetect;
	const std::wstring autoConfigUrl;
	const bool autoLogonIfChallenged;
};

struct WinHttpSystemProxyEntry final {
	WinHttpSystemProxyEntry(bool proxy, bool bypass, unsigned long protocol, std::wstring name, unsigned short number)
		: isProxy(proxy), bypassed(bypass), scheme(protocol), host(std::move(name)), port(number) {}

	const bool isProxy;
	const bool bypassed;
	const unsigned long scheme;
	const std::wstring host;
	const unsigned short port;
};

//! The adapter copies the native result before releasing its WinHTTP buffer.
//! A list of alternatives is not a single authorized route.
class WinHttpSystemProxyResult final {
public:
	WinHttpSystemProxyResult() = default;
	explicit WinHttpSystemProxyResult(std::vector<WinHttpSystemProxyEntry> entries)
		: m_entries(std::move(entries)) {}
	[[nodiscard]] const WinHttpSystemProxyEntry* SingleEntry() const noexcept
	{
		return m_entries.size() == 1 ? &m_entries.front() : nullptr;
	}

private:
	std::vector<WinHttpSystemProxyEntry> m_entries;
};

class IWinHttpSystemProxyFacade {
public:
	virtual ~IWinHttpSystemProxyFacade() = default;

	virtual bool ReadCurrentUserProxyConfig(WinHttpCurrentUserProxyConfig& config) noexcept = 0;
	virtual WinHttpSystemProxyHandle OpenAsyncSession() noexcept = 0;
	virtual bool SetHighAutoLogonPolicy(WinHttpSystemProxyHandle session) noexcept = 0;
	virtual bool SetStatusCallback(WinHttpSystemProxyHandle session) noexcept = 0;
	virtual bool CreateProxyResolver(WinHttpSystemProxyHandle session, WinHttpSystemProxyHandle& resolver) noexcept = 0;
	virtual bool SetHandleContext(
		WinHttpSystemProxyHandle resolver,
		IWinHttpSystemProxyCallbackSink& callbackSink
	) noexcept = 0;
	virtual unsigned long BeginGetProxyForUrl(
		WinHttpSystemProxyHandle resolver,
		const std::wstring& targetUrl,
		const WinHttpAutoProxyOptions& options,
		IWinHttpSystemProxyCallbackSink& callbackSink
	) noexcept = 0;
	virtual bool GetProxyResult(WinHttpSystemProxyHandle resolver, WinHttpSystemProxyResult& result) noexcept = 0;
	virtual void FreeProxyResult(WinHttpSystemProxyResult& result) noexcept = 0;
	virtual bool CloseHandle(WinHttpSystemProxyHandle handle) noexcept = 0;
};

class WinHttpSystemProxyResolver final : public ISystemProxyResolver {
public:
	WinHttpSystemProxyResolver();
	explicit WinHttpSystemProxyResolver(IWinHttpSystemProxyFacade& facade) noexcept;
	~WinHttpSystemProxyResolver() override;

	WinHttpSystemProxyResolver(const WinHttpSystemProxyResolver&) = delete;
	WinHttpSystemProxyResolver& operator=(const WinHttpSystemProxyResolver&) = delete;

	SystemProxyResolution Resolve(
		const ProxyRequest& request,
		std::optional<std::chrono::steady_clock::time_point> deadline,
		const IRequestCancellation* cancellation
	) override;

private:
	class CallbackState;

	std::unique_ptr<IWinHttpSystemProxyFacade> m_ownedFacade;
	IWinHttpSystemProxyFacade* m_facade = nullptr;
};

} // namespace platform::request::win32
