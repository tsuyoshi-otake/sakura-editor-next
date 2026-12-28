#include "pch.h"

#include <sakura/harnessbridge/HarnessBridgeBroker.h>

namespace platform::harnessbridge {
namespace {

HarnessOpaqueId Id(const std::uint8_t value)
{
	HarnessOpaqueId id;
	id.value[0] = value;
	return id;
}

HarnessEndpointRegistration Endpoint(const std::uint8_t value)
{
	return { Id(value), "endpoint-" + std::to_string(value), "same-session", EHarnessGrant::Message, 4 };
}

HarnessBridgeTargetDescriptor Target(const std::uint8_t value)
{
	return { "profile", 1, { value }, 1, 1, 1, value, value, value, value };
}

TEST(HarnessBridgeBroker, RegistersListsSendsDeduplicatesAndAcknowledges)
{
	CHarnessBridgeBroker broker({ 4, 4, 4, 1024, 8, 8, 4096 });
	EXPECT_EQ(EHarnessBrokerStatus::Accepted, broker.Start());
	ASSERT_EQ(EHarnessBrokerStatus::Accepted, broker.RegisterEndpoint(Endpoint(1), Target(1)).status);
	ASSERT_EQ(EHarnessBrokerStatus::Accepted, broker.RegisterEndpoint(Endpoint(2), Target(2)).status);
	const auto work = [](std::uint8_t id) {
		return HarnessMessage{ Id(id), {}, Id(1), Id(2), {}, 0, "work", { 1, 2, 3 } };
	};
	const auto message = work(3);
	ASSERT_EQ(EHarnessBrokerStatus::Accepted, broker.SendEndpointMessage(message, Target(1)).status);
	EXPECT_EQ(EHarnessBrokerStatus::AccessDenied, broker.SendEndpointMessage(message, Target(2)).status);
	EXPECT_EQ(EHarnessBrokerStatus::Duplicate, broker.SendEndpointMessage(message, Target(1)).status);
	const HarnessMessage conflicting{ Id(3), {}, Id(1), Id(2), {}, 0, "work", { 1, 2, 3, 4 } };
	EXPECT_EQ(EHarnessBrokerStatus::Conflict, broker.SendEndpointMessage(conflicting, Target(1)).status);
	EXPECT_EQ(EHarnessBrokerStatus::AccessDenied, broker.ReceiveMessages(Id(2), 1,
		std::chrono::steady_clock::now() + std::chrono::seconds(1), Target(1)).status);
	const auto received = broker.ReceiveMessages(Id(2), 1,
		std::chrono::steady_clock::now() + std::chrono::seconds(1), Target(2));
	ASSERT_EQ(EHarnessBrokerStatus::Succeeded, received.status);
	ASSERT_EQ(1u, received.messages.size());
	EXPECT_EQ(1u, received.messages[0].DeliveryAttempt());
	EXPECT_EQ(message.Payload(), received.messages[0].Message().Payload());
	const auto redelivered = broker.ReceiveMessages(Id(2), 1,
		std::chrono::steady_clock::now() + std::chrono::seconds(1), Target(2));
	ASSERT_EQ(EHarnessBrokerStatus::Succeeded, redelivered.status);
	ASSERT_EQ(1u, redelivered.messages.size());
	EXPECT_EQ(2u, redelivered.messages[0].DeliveryAttempt());
	EXPECT_EQ(message.MessageId(), redelivered.messages[0].Message().MessageId());
	EXPECT_EQ(EHarnessBrokerStatus::AccessDenied,
		broker.AcknowledgeMessage(Id(2), message.MessageId(), Target(1)).status);
	EXPECT_EQ(EHarnessBrokerStatus::Succeeded,
		broker.AcknowledgeMessage(Id(2), message.MessageId(), Target(2)).status);
	EXPECT_EQ(EHarnessBrokerStatus::Succeeded,
		broker.AcknowledgeMessage(Id(2), message.MessageId(), Target(2)).status);

	// A stop with one unacknowledged and one queued message must retire
	// both dedupe entries. The next session gets the full bounded budget.
	const HarnessBrokerLimits limits{ .maximumDedupeRecords = 2 };
	CHarnessBridgeBroker limited(limits);
	for (const auto start : { 4, 6 }) {
		ASSERT_EQ(EHarnessBrokerStatus::Accepted, limited.Start());
		ASSERT_EQ(EHarnessBrokerStatus::Accepted, limited.RegisterEndpoint(Endpoint(1), Target(1)).status);
		ASSERT_EQ(EHarnessBrokerStatus::Accepted, limited.RegisterEndpoint(Endpoint(2), Target(2)).status);
		for (const auto offset : { 0, 1 }) {
			const auto queued = work(static_cast<std::uint8_t>(start + offset));
			ASSERT_EQ(EHarnessBrokerStatus::Accepted, limited.SendEndpointMessage(queued, Target(1)).status);
		}
		EXPECT_EQ(EHarnessBrokerStatus::ResourceExhausted, limited.SendEndpointMessage(work(10), Target(1)).status);
		const auto one = limited.ReceiveMessages(Id(2), 1, {}, Target(2));
		ASSERT_EQ(1u, one.messages.size());
		EXPECT_EQ(Id(static_cast<std::uint8_t>(start)), one.messages.front().Message().MessageId());
		if (start == 6) {
			const auto both = limited.ReceiveMessages(Id(2), 2, {}, Target(2));
			ASSERT_EQ(2u, both.messages.size());
			EXPECT_EQ(Id(6), both.messages[0].Message().MessageId());
			EXPECT_EQ(2u, both.messages[0].DeliveryAttempt());
			EXPECT_EQ(Id(7), both.messages[1].Message().MessageId());
			EXPECT_EQ(1u, both.messages[1].DeliveryAttempt());
		}
		limited.Stop();
	}
}

TEST(HarnessBridgeBroker, PublishesExactlyOneTerminalRunResultAndStopsAdmission)
{
	CHarnessBridgeBroker broker;
	ASSERT_EQ(EHarnessBrokerStatus::Accepted, broker.Start());
	const auto run = Id(8);
	ASSERT_EQ(EHarnessBrokerStatus::Accepted, broker.BeginRun(run).status);
	const HarnessRunResult result{ run, EHarnessRunTerminalStatus::Succeeded, 0, 1 };
	EXPECT_EQ(EHarnessBrokerStatus::Accepted, broker.PublishRunResult(result).status);
	EXPECT_EQ(EHarnessBrokerStatus::AlreadyTerminal, broker.PublishRunResult(result).status);
	const auto waited = broker.WaitRun(run, std::chrono::steady_clock::now() + std::chrono::seconds(1));
	ASSERT_EQ(EHarnessBrokerStatus::Succeeded, waited.status);
	ASSERT_TRUE(waited.run);
	EXPECT_EQ(EHarnessRunTerminalStatus::Succeeded, waited.run->Status());
	ASSERT_EQ(EHarnessBrokerStatus::Accepted, broker.BeginRun(Id(9)).status);
	broker.Stop();
	EXPECT_EQ(EHarnessBrokerState::Stopped, broker.State());
	EXPECT_EQ(EHarnessBrokerStatus::BrokerStopping, broker.PublishRunResult({ Id(9), EHarnessRunTerminalStatus::Failed, 1, 2 }).status);
	const auto stopped = broker.WaitRun(Id(9), {});
	ASSERT_TRUE(stopped.run);
	EXPECT_EQ(EHarnessRunTerminalStatus::Cancelled, stopped.run->Status());
	ASSERT_EQ(EHarnessBrokerStatus::Accepted, broker.Start());
	EXPECT_EQ(EHarnessBrokerStatus::AlreadyTerminal,
		broker.PublishRunResult({ Id(9), EHarnessRunTerminalStatus::Succeeded, 0, 3 }).status);
	EXPECT_EQ(EHarnessBrokerStatus::AlreadyTerminal, broker.PublishRunResult(result).status);
}

} // namespace
} // namespace platform::harnessbridge
