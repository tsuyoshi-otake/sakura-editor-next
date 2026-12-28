/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "platform/controlipc/ControlProjectLaunchBroker.h"
#include "platform/controlipc/ControlPlatformRpcServerAdapter.h"
#include "platform/profiles/ControlUserDataProfileRegistry.h"
#include "platform/storage/CInMemoryStorageService.h"

#include <Windows.h>
#include <map>
#include <utility>
#include <vector>

namespace platform::controlipc {
namespace {

using namespace std::chrono_literals;
using Broker = CControlProjectLaunchBroker;
using Status = EControlIpcTerminalStatus;
using Operation = EProjectLaunchOperation;
constexpr std::uint64_t kWall = 5'000'000'000ULL;
constexpr std::uint64_t kParentBirth = kWall - 500'000'000;
constexpr std::uint64_t kChildBirth = kWall - 10;
constexpr auto kRecord = R"({"workspace":"fixture"})";

class TestEnvironment final : public IProjectLaunchEnvironment {
	class Record final {
	public:
		Record(std::uint32_t id, std::uint32_t owner, std::uint64_t stamp) : pid(id), parent(owner), created(stamp) {}
		const std::uint32_t pid;
		const std::uint32_t parent;
		const std::uint64_t created;
		bool Alive() const noexcept { return m_alive; }
		void Exit() noexcept { m_alive = false; }
	private:
		bool m_alive = true;
	};

	class TestPin final : public IProjectLaunchProcess {
	public:
		explicit TestPin(std::shared_ptr<Record> record) : m_record(std::move(record)) {}
		std::uint32_t Pid() const noexcept override { return m_record->pid; }
		std::uint64_t CreationTicks() const noexcept override { return m_record->created; }
		bool Alive() const noexcept override { return m_record->Alive(); }
		bool DirectChildOf(std::uint32_t parent) const noexcept override { return parent == m_record->parent; }
	private:
		std::shared_ptr<Record> m_record;
	};
public:
	void Add(std::uint32_t pid, std::uint32_t parent, std::uint64_t stamp)
	{
		m_processes[pid] = std::make_shared<Record>(pid, parent, stamp);
	}
	void Exit(std::uint32_t pid) { m_processes.at(pid)->Exit(); }
	long Pins(std::uint32_t pid) const { return m_processes.at(pid).use_count() - 1; }
	void OnNextPin(std::function<void()> action) { m_beforePin = std::move(action); }
	std::unique_ptr<IProjectLaunchProcess> PinEditor(std::uint32_t pid) override
	{
		if (auto hook = std::exchange(m_beforePin, {})) hook();
		const auto found = m_processes.find(pid);
		if (found == m_processes.end()) return {};
		return std::make_unique<TestPin>(found->second);
	}

	Clock::time_point Now() const noexcept override { return m_now; }
	std::uint64_t FileTimeTicks() const noexcept override { return m_wall; }

	bool Schedule(std::chrono::milliseconds delay, std::function<void()> expire) override
	{
		if (m_reject || m_alarm || delay <= 0ms) return false;
		m_due = m_now + delay;
		m_alarm = std::move(expire);
		return true;
	}

	void Advance(std::chrono::milliseconds delta)
	{
		m_now += delta;
		m_wall += static_cast<std::uint64_t>(delta.count()) * 10'000ULL;
	}
	bool Fire()
	{
		if (!m_alarm || m_now < m_due) return false;
		auto wake = std::exchange(m_alarm, {});
		wake();
		return true;
	}
	void RejectTimers() noexcept { m_reject = true; }

private:
	std::map<std::uint32_t, std::shared_ptr<Record>> m_processes;
	std::function<void()> m_beforePin;
	Clock::time_point m_now{};
	std::uint64_t m_wall = kWall;
	Clock::time_point m_due{};
	std::function<void()> m_alarm;
	bool m_reject{};
};

ProjectLaunchRequest Publish(std::uint32_t pid = 11, std::uint64_t created = kChildBirth)
{
	return ProjectLaunchRequest{ Operation::Publish, pid, created, ProjectLaunchTarget{ L"default", kRecord } };
}

ProjectLaunchRequest Take() { return ProjectLaunchRequest{ Operation::Take }; }

void Denied(const ProjectLaunchResponse& result, Status expected = Status::AccessDenied)
{
	EXPECT_EQ(expected, result.Status());
	EXPECT_FALSE(result.Target());
}

class ControlProjectLaunchBrokerTest : public ::testing::Test {
protected:
	std::shared_ptr<TestEnvironment> env = std::make_shared<TestEnvironment>();
	Broker broker{ env };
	std::unique_ptr<Broker::Session> parent;

	void SetUp() override
	{
		env->Add(10, 1, kParentBirth);
		env->Add(11, 10, kChildBirth);
		env->Add(12, 1, kChildBirth);
		parent = broker.Open({ 1, 10 });
		ASSERT_TRUE(parent);
	}
};

TEST_F(ControlProjectLaunchBrokerTest, ObservedChildOnlyAndOneDeliveryEvenWithOverlappingPublishers)
{
	auto secondPipe = broker.Open({ 2, 10 });
	auto other = broker.Open({ 3, 12 });
	ASSERT_TRUE(secondPipe && other);
	// Simulate the second session committing between preflight and pinning.
	env->OnNextPin([&] {
		const auto result = parent->Process(Publish());
		EXPECT_EQ(Status::Succeeded, result.Status());
		EXPECT_FALSE(result.Target());
	});
	Denied(secondPipe->Process(Publish()));
	Denied(secondPipe->Process(ProjectLaunchRequest{ Operation::Revoke, 11, kChildBirth }));
	Denied(parent->Process(Take()));
	Denied(other->Process(Take()));
	Denied(other->Process(ProjectLaunchRequest{ Operation::Take, 11, kChildBirth }), Status::InvalidRequest);
	Broker anotherAuthority(env);
	auto foreign = anotherAuthority.Open({ 4, 11 });
	ASSERT_TRUE(foreign);
	Denied(foreign->Process(Take()));

	auto child = broker.Open({ 5, 11 });
	auto anotherPipe = broker.Open({ 6, 11 });
	ASSERT_TRUE(child && anotherPipe);
	const auto receipt = child->Process(Take());
	ASSERT_EQ(Status::Succeeded, receipt.Status());
	ASSERT_TRUE(receipt.Target());
	EXPECT_EQ(L"default", receipt.Target()->SelectedProfileId());
	EXPECT_TRUE(receipt.Target()->IdentityJson() == kRecord);
	Denied(child->Process(Take()));
	Denied(anotherPipe->Process(Take()));
	Denied(parent->Process(Publish()));
	Denied(parent->Process(ProjectLaunchRequest{ Operation::Revoke, 11, kChildBirth }));
}

TEST_F(ControlProjectLaunchBrokerTest, InvalidEvidenceNeverCreatesAPendingSelection)
{
	EXPECT_FALSE(broker.Open({ 0, 10 }));
	EXPECT_FALSE(broker.Open({ 3, 0 }));
	EXPECT_FALSE(broker.Open({ 4, 40 }));
	Denied(parent->Process(Publish(10, kParentBirth)));
	Denied(parent->Process(Publish(11, kChildBirth + 1)));
	Denied(parent->Process(Publish(12)));
	Denied(parent->Process(Publish(13)));
	Denied(parent->Process(ProjectLaunchRequest{ Operation::Publish, 11, kChildBirth }), Status::InvalidRequest);
	env->Add(14, 10, kParentBirth - 1);
	Denied(parent->Process(Publish(14, kParentBirth - 1)));
	env->Add(15, 10, kWall - 150'000'000);
	Denied(parent->Process(Publish(15, kWall - 150'000'000)), Status::DeadlineExceeded);
	env->Exit(11);
	Denied(parent->Process(Publish()));
	EXPECT_EQ(0, env->Pins(11));
	EXPECT_FALSE(broker.Open({ 5, 11 }));
}

TEST_F(ControlProjectLaunchBrokerTest, RevocationDisconnectAndReusedPidCannotRetarget)
{
	ASSERT_EQ(Status::Succeeded, parent->Process(Publish()).Status());
	EXPECT_EQ(1, env->Pins(11));
	auto result = parent->Process(ProjectLaunchRequest{ Operation::Revoke, 11, kChildBirth });
	EXPECT_EQ(Status::Succeeded, result.Status());
	EXPECT_FALSE(result.Target());
	EXPECT_EQ(0, env->Pins(11));
	Denied(parent->Process(Publish()));

	env->Add(13, 10, kChildBirth);
	ASSERT_EQ(Status::Succeeded, parent->Process(Publish(13)).Status());
	env->Exit(13);
	env->Add(13, 10, kChildBirth + 1);
	auto replacement = broker.Open({ 3, 13 });
	ASSERT_TRUE(replacement);
	Denied(replacement->Process(Take()));

	env->Add(14, 10, kChildBirth);
	ASSERT_EQ(Status::Succeeded, parent->Process(Publish(14)).Status());
	parent.reset();
	EXPECT_EQ(0, env->Pins(10));
	EXPECT_EQ(0, env->Pins(14));
	auto child = broker.Open({ 4, 14 });
	ASSERT_TRUE(child);
	Denied(child->Process(Take()));
}

TEST_F(ControlProjectLaunchBrokerTest, DeadlineReclaimsIdlePinsAndLateTimerCannotExtendIt)
{
	ASSERT_EQ(Status::Succeeded, parent->Process(Publish()).Status());
	env->Advance(1s);
	env->Add(13, 10, kChildBirth);
	ASSERT_EQ(Status::Succeeded, parent->Process(Publish(13)).Status());
	env->Advance(13999ms);
	EXPECT_FALSE(env->Fire());
	EXPECT_EQ(1, env->Pins(11));
	env->Advance(1ms);
	ASSERT_TRUE(env->Fire());
	EXPECT_EQ(0, env->Pins(11));
	EXPECT_EQ(1, env->Pins(13));
	env->Advance(1s);
	auto late = broker.Open({ 3, 13 });
	ASSERT_TRUE(late);
	Denied(late->Process(Take()));
	EXPECT_EQ(1, env->Pins(13));
	EXPECT_TRUE(env->Fire());
	EXPECT_FALSE(env->Fire());
}

TEST_F(ControlProjectLaunchBrokerTest, DeathDuringAdmissionAndTimerFailureDoNotPublish)
{
	env->OnNextPin([&] { env->Exit(10); });
	Denied(parent->Process(Publish()));
	EXPECT_EQ(0, env->Pins(11));
	env->Add(10, 1, kParentBirth + 1);
	Denied(parent->Process(Publish()));
	auto replacement = broker.Open({ 2, 10 });
	ASSERT_TRUE(replacement);
	env->RejectTimers();
	Denied(replacement->Process(Publish()), Status::ResourceExhausted);
	EXPECT_EQ(0, env->Pins(11));
}

TEST_F(ControlProjectLaunchBrokerTest, ConnectionAndGlobalCapacityNeverEvictANewerChild)
{
	std::vector<std::unique_ptr<Broker::Session>> owners;
	for (std::uint32_t number = 0; number < 5; ++number) {
		const auto pid = 20 + number;
		env->Add(pid, 1, kParentBirth);
		owners.push_back(broker.Open({ 10 + number, pid }));
		ASSERT_TRUE(owners.back());
		for (std::uint32_t index = 0; index < 5; ++index) {
			const auto childPid = 100 + 5 * number + index;
			env->Add(childPid, pid, kChildBirth);
			const auto result = owners.back()->Process(Publish(childPid));
			if (number < 4 && index < 4) EXPECT_EQ(Status::Succeeded, result.Status());
			else Denied(result, Status::ResourceExhausted);
		}
	}
	auto child = broker.Open({ 21, 100 });
	ASSERT_TRUE(child);
	EXPECT_EQ(Status::Succeeded, child->Process(Take()).Status());
	EXPECT_EQ(Status::Succeeded, owners.back()->Process(Publish(120)).Status());
	broker.Stop();
	broker.Stop();
	EXPECT_EQ(0, env->Pins(100));
	EXPECT_EQ(0, env->Pins(120));
	EXPECT_EQ(0, env->Pins(20));
	Denied(child->Process(Take()), Status::ServerStopping);
	EXPECT_FALSE(broker.Open({ 22, 120 }));
	env->Advance(15s);
	EXPECT_TRUE(env->Fire());
	EXPECT_FALSE(env->Fire());
}

TEST_F(ControlProjectLaunchBrokerTest, FailedRearmReleasesAllPins)
{
	ASSERT_EQ(Status::Succeeded, parent->Process(Publish()).Status());
	env->Advance(1s);
	env->Add(13, 10, kChildBirth);
	ASSERT_EQ(Status::Succeeded, parent->Process(Publish(13)).Status());
	env->RejectTimers();
	env->Advance(14s);
	ASSERT_TRUE(env->Fire());
	EXPECT_EQ(0, env->Pins(10));
	EXPECT_EQ(0, env->Pins(11));
	EXPECT_EQ(0, env->Pins(13));
	Denied(parent->Process(Take()), Status::ServerStopping);
}

TEST_F(ControlProjectLaunchBrokerTest, StopBetweenProcessDiscoveryAndCommitWithdrawsAdmission)
{
	env->OnNextPin([&] { broker.Stop(); });
	Denied(parent->Process(Publish()), Status::ServerStopping);
	EXPECT_EQ(0, env->Pins(10));
	EXPECT_EQ(0, env->Pins(11));
}

constexpr char kAuthority[] = "0123456789abcdef0123456789abcdef";

void ExpectError(const ControlIpcFrameDispatchResult& result, Status status,
	EControlIpcSessionDecision decision = EControlIpcSessionDecision::Close)
{
	ASSERT_EQ(1U, result.ResponseFrames().size());
	const auto& frame = result.ResponseFrames().front();
	EXPECT_EQ(EControlIpcKind::Error, frame.Header().Kind());
	EXPECT_EQ(result.Decision(), decision);
	const auto error = DecodeControlIpcError(frame.Payload());
	ASSERT_TRUE(error);
	EXPECT_EQ(status, error->Status());
	EXPECT_TRUE(error->Diagnostic().empty());
}

TEST(ControlProjectLaunchAdapterTest, RequiresHelloAndTheSamePeerAndGenerationOnEveryRequest)
{
	auto storageService = std::make_shared<storage::CInMemoryStorageService>(9);
	auto registry = std::make_shared<profiles::ControlUserDataProfileRegistry>(storageService);
	CControlPlatformRpcServerAdapter adapter(ControlStorageRpcSessionIdentity{ kAuthority, 9 }, storageService, registry);
	const auto request = EncodeProjectLaunchRequest(Take(), 42, 9);
	const auto stale = EncodeProjectLaunchRequest(Take(), 43, 8);
	ASSERT_TRUE(request && stale);
	const ControlIpcFrame hello{ { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::Hello,
		EControlIpcFlags::Request, 41, 0 }, *EncodeControlStorageHello(kAuthority) };
	for (unsigned variant = 0; variant < 6; ++variant) {
		SCOPED_TRACE(variant);
		// Never open another process. Control itself is not an editor peer.
		const ControlIpcSessionContext peer{ variant + 1, variant == 0 ? 0U : ::GetCurrentProcessId() };
		auto session = adapter.CreateSession(peer);
		ASSERT_TRUE(session);
		ExpectError(session->HandleFrame(peer, *request), Status::InvalidRequest, EControlIpcSessionDecision::KeepOpen);
		const auto ready = session->HandleFrame(peer, hello);
		ASSERT_EQ(1U, ready.ResponseFrames().size());
		ASSERT_EQ(EControlIpcKind::HelloAck, ready.ResponseFrames().front().Header().Kind());
		if (variant == 0) {
			ExpectError(session->HandleFrame(peer, *request), Status::AccessDenied);
		} else if (variant == 1) {
			ExpectError(session->HandleFrame({ 100, peer.ClientProcessId() }, *request), Status::AccessDenied);
		} else if (variant == 2) {
			ExpectError(session->HandleFrame(peer, *stale), Status::GenerationMismatch);
		} else if (variant == 3) {
			const ControlIpcFrame malformed{ request->Header(), {} };
			ExpectError(session->HandleFrame(peer, malformed), Status::InvalidRequest);
		} else if (variant == 4) {
			const auto result = session->HandleFrame(peer, *request);
			ASSERT_EQ(1U, result.ResponseFrames().size());
			const auto& frame = result.ResponseFrames().front();
			EXPECT_EQ(EControlIpcKind::ProjectLaunchResponse, frame.Header().Kind());
			EXPECT_EQ(42U, frame.Header().RequestId());
			EXPECT_EQ(9U, frame.Header().Generation());
			const auto response = DecodeProjectLaunchResponse(frame);
			ASSERT_TRUE(response);
			Denied(*response);
			continue;
		} else {
			EXPECT_TRUE(adapter.BeginStopping());
			ExpectError(session->HandleFrame(peer, *request), Status::ServerStopping);
		}
		ExpectError(session->HandleFrame(peer, *request), Status::ServerStopping);
	}
	adapter.Stop();
	EXPECT_FALSE(adapter.CreateSession({ 50, 1 }));
}

} // namespace
} // namespace platform::controlipc
