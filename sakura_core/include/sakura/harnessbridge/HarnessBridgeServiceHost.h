/*! @file
    @brief Lifecycle owner for the editor-side Harness Bridge broker.
*/
#pragma once

#include <sakura/harnessbridge/HarnessBridgeBroker.h>
#include <sakura/harnessbridge/HarnessBridgeEndpoint.h>
#include <sakura/harnessbridge/HarnessBridgeTransport.h>

#include <memory>
#include <string>

namespace platform::harnessbridge {

enum class EHarnessBridgeHostState : std::uint8_t {
	Stopped,
	Starting,
	Accepting,
	Stopping,
};

enum class EHarnessBridgeHostStartResult : std::uint8_t {
	Started,
	AlreadyStarted,
	InvalidDescriptor,
	BrokerFailed,
	EndpointFailed,
};

//! Composes endpoint publication, named-pipe admission, and the bounded
//! in-process broker. The injected factory owns capability/terminal dispatch;
//! this owner never owns HWND, terminal model, or Control IPC state.
class CHarnessBridgeServiceHost final {
public:
	explicit CHarnessBridgeServiceHost(std::shared_ptr<IHarnessBridgeSessionFactory> factory = {});
	~CHarnessBridgeServiceHost();
	CHarnessBridgeServiceHost(const CHarnessBridgeServiceHost&) = delete;
	CHarnessBridgeServiceHost& operator=(const CHarnessBridgeServiceHost&) = delete;

	[[nodiscard]] EHarnessBridgeHostStartResult Start(
		const HarnessEditorEndpointDescriptor& descriptor, std::wstring& diagnostic);
	//! A session callback requests cancellation and returns to its worker.
	//! The external host owner calls Stop to join before restart or destruction.
	void Stop() noexcept;
	[[nodiscard]] EHarnessBridgeHostState State() const noexcept;
	[[nodiscard]] CHarnessBridgeBroker& Broker() noexcept { return *m_broker; }
	[[nodiscard]] const CHarnessBridgeBroker& Broker() const noexcept { return *m_broker; }

private:
	class Session;
	const std::unique_ptr<CHarnessBridgeBroker> m_broker;
	const std::unique_ptr<Session> m_session;
};

} // namespace platform::harnessbridge
