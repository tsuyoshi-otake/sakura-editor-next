#include "pch.h"

#include <sakura/harnessbridge/HarnessBridgeServiceHost.h>
#include <sakura/harnessbridge/HarnessBridgeSecurity.h>
#include <sakura/harnessbridge/HarnessBridgeTransport.h>

#include <atomic>
#include <functional>
#include <future>
#include <semaphore>
#include <thread>

namespace platform::harnessbridge {
namespace {

TEST(HarnessBridgeServiceHost, RejectsMalformedDescriptorBeforeOpeningEndpoint)
{
	CHarnessBridgeServiceHost host;
	const HarnessEditorEndpointDescriptor descriptor{};
	std::wstring diagnostic;
	EXPECT_EQ(EHarnessBridgeHostStartResult::InvalidDescriptor, host.Start(descriptor, diagnostic));
	EXPECT_EQ(EHarnessBridgeHostState::Stopped, host.State());
}

class StopOnSession final : public IHarnessBridgeSessionFactory {
public:
	void Bind(CHarnessBridgeNamedPipeServer& server) { requestStop = [&server] { server.Stop(); }; }
	void Bind(std::function<void()> callback) { requestStop = std::move(callback); }
	[[nodiscard]] std::future<void> CancellationRequested() { return cancelled.get_future(); }

	std::unique_ptr<IHarnessBridgeSessionHandler> CreateSession(
		const HarnessBridgeSessionContext&, const HarnessBridgeFrame&) override
	{
		requestStop();
		cancelled.set_value();
		return {};
	}

private:
	std::function<void()> requestStop;
	std::promise<void> cancelled;
};

TEST(HarnessBridgeServiceHost, CallbackFaultDisconnectsOnlyTheFailedSession)
{
	class ThrowingFactory final : public IHarnessBridgeSessionFactory {
	public:
		std::unique_ptr<IHarnessBridgeSessionHandler> CreateSession(
			const HarnessBridgeSessionContext&, const HarnessBridgeFrame&) override
		{
			if (++m_attempts == 1) throw 1;
			class ThrowingHandler final : public IHarnessBridgeSessionHandler {
			public:
				HarnessBridgeTransportResult HandleFrame(const HarnessBridgeSessionContext&,
					const HarnessBridgeFrame&, std::vector<HarnessBridgeFrame>& responses) override
				{
					responses.emplace_back();
					throw 2;
				}
			};
			return std::make_unique<ThrowingHandler>();
		}
		int Attempts() const noexcept { return m_attempts.load(); }
	private:
		std::atomic<int> m_attempts{};
	};
	const auto factory = std::make_shared<ThrowingFactory>();
	CHarnessBridgeNamedPipeServer server(factory);
	const auto suffix = std::to_wstring(::GetCurrentProcessId());
	const HarnessBridgeTransportOptions options{ BuildHarnessPipeName(std::wstring(64 - suffix.size(), L'c') + suffix) };
	ASSERT_TRUE(server.Start(options).success);
	constexpr auto deadline = std::chrono::seconds(5);
	const HarnessBridgeFrame hello{ { kHarnessBridgeMajorVersion, 0,
		EHarnessBridgeFrameKind::Hello, EHarnessBridgeFrameFlags::Request, 1, 0 }, {} };
	for (int attempt = 1; attempt <= 2; ++attempt) {
		CHarnessBridgeNamedPipeClient client;
		ASSERT_TRUE(client.Connect(options.pipeName, ::GetCurrentProcessId(), deadline).success);
		std::vector<HarnessBridgeFrame> replies;
		const auto result = client.Exchange(hello, replies, deadline);
		EXPECT_FALSE(result.success);
		EXPECT_NE(EHarnessBridgeDisconnectReason::DeadlineExceeded, result.reason);
		EXPECT_TRUE(replies.empty());
		EXPECT_EQ(attempt, factory->Attempts());
		EXPECT_TRUE(server.IsRunning());
	}
	server.Stop();
	EXPECT_EQ(0u, server.ActiveSessionCount());
}

TEST(HarnessBridgeServiceHost, PublishesAcceptingAndStopsInReverseOrder)
{
	const auto suffix = std::to_wstring(::GetCurrentProcessId());
	const auto hash = std::wstring(64 - suffix.size(), L'b') + suffix;
	FILETIME creation{}, exitTime{}, kernel{}, user{};
	ASSERT_TRUE(::GetProcessTimes(::GetCurrentProcess(), &creation, &exitTime, &kernel, &user));
	ULARGE_INTEGER creationValue{};
	creationValue.LowPart = creation.dwLowDateTime;
	creationValue.HighPart = creation.dwHighDateTime;
	const HarnessEditorEndpointDescriptor descriptor{
		.endpointHash = hash, .profileId = L"unit-profile", .editorId = { 1 }, .bridgeId = { 2 },
		.profileGeneration = 1, .bridgeEpoch = 1, .runtimeGeneration = 1,
		.serverPid = ::GetCurrentProcessId(), .serverProcessCreationTime = creationValue.QuadPart,
		.pipeName = BuildHarnessPipeName(hash),
	};
	CHarnessBridgeServiceHost host;
	std::wstring diagnostic;
	ASSERT_EQ(EHarnessBridgeHostStartResult::Started, host.Start(descriptor, diagnostic)) << diagnostic.c_str();
	EXPECT_EQ(EHarnessBridgeHostState::Accepting, host.State());
	{
		CHarnessBridgeEndpointReader reader;
		const auto mapping = BuildHarnessEndpointMappingName(hash);
		const auto published = reader.Read(mapping, { hash, 1, true });
		ASSERT_EQ(EHarnessBridgeEndpointDisposition::Discovered, published.disposition);
		ASSERT_TRUE(published.descriptor);
		EXPECT_EQ(descriptor.editorId, published.descriptor->editorId);
		EXPECT_EQ(descriptor.bridgeId, published.descriptor->bridgeId);
		EXPECT_EQ(descriptor.pipeName, published.descriptor->pipeName);
		EXPECT_EQ(EHarnessBridgeLifecycle::Accepting, published.descriptor->lifecycle);
		const auto stale = reader.Read(mapping, { hash, 2, true });
		EXPECT_EQ(EHarnessBridgeEndpointDisposition::InvalidDescriptor, stale.disposition);
		EXPECT_FALSE(stale.descriptor);
	}
	host.Stop();
	EXPECT_EQ(EHarnessBridgeHostState::Stopped, host.State());

	// Stop with a pending accept, not just before the worker starts.
	const auto stopWhileWaiting = [&] {
		ASSERT_TRUE(::WaitNamedPipeW(descriptor.pipeName.c_str(), 5000));
		const auto start = std::chrono::steady_clock::now();
		host.Stop();
		EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(5));
		EXPECT_EQ(EHarnessBridgeHostState::Stopped, host.State());
	};
	ASSERT_EQ(EHarnessBridgeHostStartResult::Started, host.Start(descriptor, diagnostic));
	stopWhileWaiting();

	// The default host rejects an unsupported request with a terminal
	// response. Leave the client open while stopping both workers.
	ASSERT_EQ(EHarnessBridgeHostStartResult::Started, host.Start(descriptor, diagnostic));
	CHarnessBridgeNamedPipeClient client;
	constexpr auto deadline = std::chrono::seconds(5);
	ASSERT_TRUE(client.Connect(descriptor.pipeName, descriptor.serverPid, deadline).success);
	const HarnessBridgeFrame hello{ { kHarnessBridgeMajorVersion, 0,
		EHarnessBridgeFrameKind::Hello, EHarnessBridgeFrameFlags::Request, 1, 0 }, {} };
	std::vector<HarnessBridgeFrame> replies;
	ASSERT_TRUE(client.Exchange(hello, replies, deadline).success);
	ASSERT_EQ(1u, replies.size());
	EXPECT_EQ(EHarnessBridgeFrameKind::Error, replies.front().Header().Kind());
	EXPECT_EQ(hello.Header().RequestId(), replies.front().Header().RequestId());
	stopWhileWaiting();
	client.Close();
	host.Stop();

	// A handler can request cancellation without joining its own worker.
	// The external Stop joins both workers and permits a clean rebind.
	auto factory = std::make_shared<StopOnSession>();
	auto cancelled = factory->CancellationRequested();
	CHarnessBridgeNamedPipeServer server(factory);
	factory->Bind(server);
	const HarnessBridgeTransportOptions options{ descriptor.pipeName };
	ASSERT_TRUE(server.Start(options).success);
	ASSERT_TRUE(client.Connect(descriptor.pipeName, descriptor.serverPid, deadline).success);
	auto exchange = std::async(std::launch::async, [&] {
		std::vector<HarnessBridgeFrame> responses;
		return client.Exchange(hello, responses, deadline).success;
	});
	EXPECT_EQ(std::future_status::ready, cancelled.wait_for(deadline));
	EXPECT_FALSE(server.IsRunning());
	server.Stop();
	EXPECT_FALSE(exchange.get());
	EXPECT_EQ(0u, server.ActiveSessionCount());
	client.Close();
	ASSERT_TRUE(server.Start(options).success);
	server.Stop();
	EXPECT_FALSE(server.IsRunning());

	// Exercise the host itself both before and during an external join.
	// The callback can signal cancellation but only an owner may withdraw
	// the endpoint and destroy the transport after the callback has returned.
	for (const bool concurrent : { false, true }) {
		auto reentrant = std::make_shared<StopOnSession>();
		auto returned = reentrant->CancellationRequested();
		std::binary_semaphore entered{ 0 }, proceed{ 0 };
		auto callbackState = EHarnessBridgeHostState::Stopped;
		CHarnessBridgeServiceHost owner(reentrant);
		reentrant->Bind([&] {
			entered.release();
			if (!proceed.try_acquire_for(deadline)) return;
			owner.Stop();
			callbackState = owner.State();
		});
		ASSERT_EQ(EHarnessBridgeHostStartResult::Started, owner.Start(descriptor, diagnostic));
		ASSERT_TRUE(client.Connect(descriptor.pipeName, descriptor.serverPid, deadline).success);
		auto request = std::async(std::launch::async, [&] {
			std::vector<HarnessBridgeFrame> responses;
			return client.Exchange(hello, responses, deadline).success;
		});
		EXPECT_TRUE(entered.try_acquire_for(deadline));
		std::future<void> join;
		if (concurrent) {
			join = std::async(std::launch::async, [&] { owner.Stop(); });
			const auto end = std::chrono::steady_clock::now() + deadline;
			while (owner.State() == EHarnessBridgeHostState::Accepting && std::chrono::steady_clock::now() < end) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			EXPECT_EQ(EHarnessBridgeHostState::Stopping, owner.State());
		}
		proceed.release();
		EXPECT_EQ(std::future_status::ready, returned.wait_for(deadline));
		if (join.valid()) join.get();
		owner.Stop();
		EXPECT_EQ(EHarnessBridgeHostState::Stopping, callbackState);
		EXPECT_EQ(EHarnessBridgeHostState::Stopped, owner.State());
		EXPECT_EQ(EHarnessBrokerState::Stopped, owner.Broker().State());
		EXPECT_FALSE(request.get());
		client.Close();
		ASSERT_EQ(EHarnessBridgeHostStartResult::Started, owner.Start(descriptor, diagnostic));
		owner.Stop();
	}
}

} // namespace
} // namespace platform::harnessbridge
