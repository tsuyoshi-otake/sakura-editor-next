/*! @file */
#include <sakura/harnessbridge/HarnessBridgeServiceHost.h>

#include <array>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <utility>

namespace platform::harnessbridge {

namespace {

class UnsupportedSession final : public IHarnessBridgeSessionHandler {
public:
	HarnessBridgeTransportResult HandleFrame(const HarnessBridgeSessionContext&,
		const HarnessBridgeFrame& frame, std::vector<HarnessBridgeFrame>& responses) override
	{
		HarnessBridgeFields fields;
		const std::uint16_t status = static_cast<std::uint16_t>(EHarnessTerminalStatus::UnsupportedCapability);
		std::array<std::uint8_t, 2> bytes{ static_cast<std::uint8_t>(status), static_cast<std::uint8_t>(status >> 8) };
		(void)AddHarnessBridgeBytesField(fields, EHarnessBridgeFieldTag::TerminalStatus, bytes);
		const auto payload = EncodeHarnessBridgeFields(fields);
		if (!payload) return { false, EHarnessBridgeDisconnectReason::CallbackFailed, ERROR_INVALID_DATA };
		responses.push_back({ { kHarnessBridgeMajorVersion, kHarnessBridgeMinorVersion,
			EHarnessBridgeFrameKind::Error,
			EHarnessBridgeFrameFlags::Response | EHarnessBridgeFrameFlags::Terminal,
			frame.Header().RequestId(), frame.Header().BridgeEpoch() == 0 ? 1 : frame.Header().BridgeEpoch() }, *payload });
		return { true, EHarnessBridgeDisconnectReason::None, ERROR_SUCCESS };
	}
};

class UnsupportedFactory final : public IHarnessBridgeSessionFactory {
public:
	std::unique_ptr<IHarnessBridgeSessionHandler> CreateSession(
		const HarnessBridgeSessionContext&, const HarnessBridgeFrame&) override
	{
		return std::make_unique<UnsupportedSession>();
	}
};

} // namespace

class CHarnessBridgeServiceHost::Session final {
	friend class CHarnessBridgeServiceHost;
public:
	explicit Session(std::shared_ptr<IHarnessBridgeSessionFactory> source) : factory(std::move(source)) {}

private:
	void AnnounceShutdown(EHarnessBridgeLifecycle lifecycle) noexcept
	{
		// Stop has no result channel. A failed best-effort announcement
		// cannot transfer responsibility for closing the published mapping.
		try {
			std::wstring ignored;
			(void)endpoint.Publish(lifecycle, ignored);
		} catch (const std::exception&) {
			// Endpoint withdrawal below remains authoritative.
		}
	}

	void Withdraw(std::unique_lock<std::mutex>& lock, CHarnessBridgeBroker& broker, bool wasAccepting) noexcept
	{
		state = EHarnessBridgeHostState::Stopping;
		withdrawing = true;
		// Keep the server alive through the join. A worker must be able to
		// observe Stopping or request cancellation while the owner waits.
		lock.unlock();
		if (pipe) pipe->Stop();
		lock.lock();
		pipe.reset();
		if (wasAccepting) {
			broker.Stop();
			AnnounceShutdown(EHarnessBridgeLifecycle::Stopped);
			endpoint.Close();
		} else {
			endpoint.Close();
			broker.Stop();
		}
		state = EHarnessBridgeHostState::Stopped;
		withdrawing = false;
		withdrawn.notify_all();
	}

	std::mutex mutex;
	std::condition_variable withdrawn;
	bool withdrawing = false;
	const std::shared_ptr<IHarnessBridgeSessionFactory> factory;
	std::unique_ptr<CHarnessBridgeNamedPipeServer> pipe;
	CHarnessBridgeEndpointPublisher endpoint;
	EHarnessBridgeHostState state = EHarnessBridgeHostState::Stopped;
};

CHarnessBridgeServiceHost::CHarnessBridgeServiceHost(std::shared_ptr<IHarnessBridgeSessionFactory> factory)
	: m_broker(std::make_unique<CHarnessBridgeBroker>()),
	  m_session(std::make_unique<Session>(factory ? std::move(factory) : std::make_shared<UnsupportedFactory>()))
{
}

CHarnessBridgeServiceHost::~CHarnessBridgeServiceHost()
{
	Stop();
}

EHarnessBridgeHostStartResult CHarnessBridgeServiceHost::Start(
	const HarnessEditorEndpointDescriptor& descriptor, std::wstring& diagnostic)
{
	auto& session = *m_session;
	std::unique_lock lock(session.mutex);
	if (session.state == EHarnessBridgeHostState::Accepting) {
		diagnostic.clear();
		return EHarnessBridgeHostStartResult::AlreadyStarted;
	}
	if (session.state != EHarnessBridgeHostState::Stopped) {
		diagnostic = L"Harness Bridge host is busy";
		return EHarnessBridgeHostStartResult::EndpointFailed;
	}
	const HarnessBridgeEndpointReadRequirements requirements{ descriptor.endpointHash, 0, false };
	if (!ValidateHarnessBridgeEndpointDescriptor(descriptor, requirements)
		|| descriptor.lifecycle != EHarnessBridgeLifecycle::Starting) {
		diagnostic = L"Invalid Harness Bridge endpoint descriptor";
		return EHarnessBridgeHostStartResult::InvalidDescriptor;
	}
	session.state = EHarnessBridgeHostState::Starting;
	if (m_broker->Start() != EHarnessBrokerStatus::Accepted) {
		session.state = EHarnessBridgeHostState::Stopped;
		diagnostic = L"Harness Bridge broker failed to start";
		return EHarnessBridgeHostStartResult::BrokerFailed;
	}
	try {
		if (session.endpoint.Create(descriptor, diagnostic)) {
			session.pipe = std::make_unique<CHarnessBridgeNamedPipeServer>(session.factory);
			const HarnessBridgeTransportOptions pipeOptions{
				.pipeName = descriptor.pipeName, .maximumSessions = 32,
				.maximumQueuedBytes = kHarnessBridgeMaximumFrameBytes,
				.readBufferBytes = 16 * 1024, .ioTimeout = std::chrono::seconds(5),
			};
			if (!session.pipe->Start(pipeOptions).success) {
				diagnostic = L"Harness Bridge named pipe failed to start";
			} else if (session.endpoint.Publish(EHarnessBridgeLifecycle::Accepting, diagnostic)) {
				session.state = EHarnessBridgeHostState::Accepting;
				diagnostic.clear();
				return EHarnessBridgeHostStartResult::Started;
			}
		}
	} catch (const std::exception&) {
		session.Withdraw(lock, *m_broker, false);
		diagnostic = L"Harness Bridge endpoint initialization failed";
		return EHarnessBridgeHostStartResult::EndpointFailed;
	}
	session.Withdraw(lock, *m_broker, false);
	return EHarnessBridgeHostStartResult::EndpointFailed;
}

void CHarnessBridgeServiceHost::Stop() noexcept
{
	auto& session = *m_session;
	std::unique_lock lock(session.mutex);
	if (session.state == EHarnessBridgeHostState::Stopped) return;
	if (session.state != EHarnessBridgeHostState::Stopping) {
		session.state = EHarnessBridgeHostState::Stopping;
		session.AnnounceShutdown(EHarnessBridgeLifecycle::Stopping);
	}
	if (session.pipe && session.pipe->OnSessionThread()) {
		// A worker can signal the transport but can never destroy or join it.
		session.pipe->Stop();
		return;
	}
	if (session.withdrawing) {
		session.withdrawn.wait(lock, [&] { return !session.withdrawing; });
		return;
	}
	session.Withdraw(lock, *m_broker, true);
}

EHarnessBridgeHostState CHarnessBridgeServiceHost::State() const noexcept
{
	std::lock_guard lock(m_session->mutex);
	return m_session->state;
}

} // namespace platform::harnessbridge
