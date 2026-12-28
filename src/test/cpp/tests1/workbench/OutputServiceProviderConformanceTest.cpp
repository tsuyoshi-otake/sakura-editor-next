/* Provider-neutral conformance tests for the OutputService authority boundary. */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/output/IOutputService.h"
#include "workbench/output/OutputService.h"
#include "workbench/output/OutputServiceRustProvider.h"
#include "workbench/output/OutputServiceRustSnapshotCodec.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace workbench::output {
namespace {

OutputOwner ConformanceOwner(std::string ownerId, const std::uint64_t generation = 1)
{
	return { std::move(ownerId), generation };
}

OutputOperation ConformanceOperation(
	std::string operationId,
	const std::optional<std::uint64_t> expectedRevision = std::nullopt)
{
	return { .operationId = std::move(operationId), .expectedRevision = expectedRevision };
}

OutputCreateChannelRequest ConformanceCreate(
	std::string operationId,
	OutputOwner owner,
	std::string channelId,
	const EOutputChannelKind kind = EOutputChannelKind::Output)
{
	return {
		.operation = ConformanceOperation(std::move(operationId)),
		.owner = std::move(owner),
		.channelId = std::move(channelId),
		.label = "Conformance channel",
		.kind = kind,
		.metadata = { .languageId = std::string("plaintext"), .source = std::string("conformance") },
	};
}

OutputTextMutationRequest ConformanceText(
	std::string operationId,
	OutputOwner owner,
	std::string channelId,
	std::string text,
	const std::optional<std::uint64_t> expectedRevision = std::nullopt)
{
	return {
		.operation = ConformanceOperation(std::move(operationId), expectedRevision),
		.owner = std::move(owner),
		.channelId = std::move(channelId),
		.text = std::move(text),
	};
}

OutputLogMutationRequest ConformanceLog(
	std::string operationId,
	OutputOwner owner,
	std::string channelId,
	std::vector<OutputLogEntry> entries)
{
	return {
		.operation = ConformanceOperation(std::move(operationId)),
		.owner = std::move(owner),
		.channelId = std::move(channelId),
		.entries = std::move(entries),
	};
}

OutputChannelMutationRequest ConformanceChannel(
	std::string operationId,
	OutputOwner owner,
	std::string channelId)
{
	return {
		.operation = ConformanceOperation(std::move(operationId)),
		.owner = std::move(owner),
		.channelId = std::move(channelId),
	};
}

OutputShowChannelRequest ConformanceShow(
	std::string operationId,
	OutputOwner owner,
	std::string channelId,
	const bool preserveFocus = false)
{
	return {
		.operation = ConformanceOperation(std::move(operationId)),
		.owner = std::move(owner),
		.channelId = std::move(channelId),
		.preserveFocus = preserveFocus,
	};
}

OutputDisposeOwnerRequest ConformanceDisposeOwner(
	std::string operationId,
	OutputOwner owner)
{
	return {
		.operation = ConformanceOperation(std::move(operationId)),
		.owner = std::move(owner),
	};
}

struct ProviderPair final {
	const std::unique_ptr<OutputService> cpp;
	const std::unique_ptr<OutputServiceRustProvider> rust;
};

ProviderPair MakeProviderPair(const OutputServiceLimits& limits = {})
{
	return {
		.cpp = std::make_unique<OutputService>(limits),
		.rust = std::make_unique<OutputServiceRustProvider>(limits),
	};
}

void AssertRustProviderReady(const ProviderPair& providers)
{
	ASSERT_TRUE(OutputServiceRustProvider::IsCompiledIn());
	ASSERT_TRUE(providers.rust->IsAvailable())
		<< "Rust provider diagnostics state="
		<< static_cast<unsigned>(providers.rust->Diagnostics().state)
		<< " fault=" << static_cast<unsigned>(providers.rust->Diagnostics().fault);
}

void ExpectResultParity(
	const OutputOperationResult& expected,
	const OutputOperationResult& actual)
{
	EXPECT_EQ(expected.status, actual.status);
	EXPECT_EQ(expected.reason, actual.reason);
	EXPECT_EQ(expected.revision, actual.revision);
	EXPECT_EQ(expected.callbackDrainDeferred, actual.callbackDrainDeferred);
}

void ExpectExpectedResult(
	const OutputOperationResult& result,
	const EOutputOperationStatus status,
	const EOutputOperationReason reason,
	const std::uint64_t revision)
{
	EXPECT_EQ(status, result.status);
	EXPECT_EQ(reason, result.reason);
	EXPECT_EQ(revision, result.revision);
}

void ExpectSnapshotParity(
	const OutputServiceSnapshot& expected,
	const OutputServiceSnapshot& actual)
{
	EXPECT_EQ(expected.Revision(), actual.Revision());
	EXPECT_EQ(expected.Stopped(), actual.Stopped());
	// droppedNotificationCount is advisory and belongs to the C++ dispatcher
	// owned by each provider. It is intentionally not part of authority parity.
	EXPECT_EQ(expected.ActiveChannelId(), actual.ActiveChannelId());
	ASSERT_EQ(expected.Channels().size(), actual.Channels().size());
	for (std::size_t index = 0; index < expected.Channels().size(); ++index) {
		const auto& expectedChannel = expected.Channels()[index];
		const auto& actualChannel = actual.Channels()[index];
		EXPECT_EQ(expectedChannel.channelId, actualChannel.channelId);
		EXPECT_EQ(expectedChannel.label, actualChannel.label);
		EXPECT_EQ(expectedChannel.owner, actualChannel.owner);
		EXPECT_EQ(expectedChannel.kind, actualChannel.kind);
		EXPECT_EQ(expectedChannel.metadata, actualChannel.metadata);
		EXPECT_EQ(expectedChannel.visible, actualChannel.visible);
		EXPECT_EQ(expectedChannel.lastShowPreservedFocus, actualChannel.lastShowPreservedFocus);
		EXPECT_EQ(expectedChannel.droppedCharacterCount, actualChannel.droppedCharacterCount);
		EXPECT_EQ(expectedChannel.text, actualChannel.text);
		EXPECT_EQ(expectedChannel.logEntries, actualChannel.logEntries);
		EXPECT_EQ(expectedChannel.projectedText, actualChannel.projectedText);
	}
}

void ExpectSnapshotsExactlyEqual(
	const OutputServiceSnapshot& expected,
	const OutputServiceSnapshot& actual)
{
	ExpectSnapshotParity(expected, actual);
	EXPECT_EQ(expected.DroppedNotificationCount(), actual.DroppedNotificationCount());
}

void AppendSnapshotU32(std::vector<std::uint8_t>& bytes, const std::uint32_t value)
{
	for (std::size_t index = 0; index < sizeof(value); ++index) {
		bytes.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
	}
}

void AppendSnapshotU64(std::vector<std::uint8_t>& bytes, const std::uint64_t value)
{
	for (std::size_t index = 0; index < sizeof(value); ++index) {
		bytes.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
	}
}

void ReplaceSnapshotU64(
	std::vector<std::uint8_t>& bytes,
	const std::size_t offset,
	const std::uint64_t value)
{
	for (std::size_t index = 0; index < sizeof(value); ++index) {
		bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8));
	}
}

void ReplaceSnapshotU32(
	std::vector<std::uint8_t>& bytes,
	const std::size_t offset,
	const std::uint32_t value)
{
	for (std::size_t index = 0; index < sizeof(value); ++index) {
		bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8));
	}
}

void AppendSnapshotBytes(
	std::vector<std::uint8_t>& bytes,
	const std::string_view value,
	std::size_t* const dataOffset = nullptr,
	std::size_t* const lengthOffset = nullptr)
{
	if (lengthOffset) *lengthOffset = bytes.size();
	AppendSnapshotU64(bytes, static_cast<std::uint64_t>(value.size()));
	if (dataOffset) *dataOffset = bytes.size();
	bytes.insert(bytes.end(), value.begin(), value.end());
}

void AppendSnapshotOptionalBytes(
	std::vector<std::uint8_t>& bytes,
	const std::string_view value,
	std::size_t* const presenceOffset = nullptr,
	std::size_t* const dataOffset = nullptr)
{
	if (presenceOffset) *presenceOffset = bytes.size();
	bytes.push_back(1);
	AppendSnapshotBytes(bytes, value, dataOffset);
}

struct EncodedSnapshotFixture final {
	const std::vector<std::uint8_t> bytes;
	const std::size_t stoppedOffset{};
	const std::size_t activePresenceOffset{};
	const std::size_t activeDataOffset{};
	const std::size_t channelCountOffset{};
	const std::size_t channelIdDataOffset{};
	const std::size_t labelDataOffset{};
	const std::size_t ownerIdDataOffset{};
	const std::size_t ownerGenerationOffset{};
	const std::size_t channelKindOffset{};
	const std::size_t languagePresenceOffset{};
	const std::size_t visibleOffset{};
	const std::size_t preservedFocusOffset{};
	const std::size_t logLevelOffset{};
	const std::size_t logMessageLengthOffset{};
	const std::size_t logMessageDataOffset{};
};

EncodedSnapshotFixture MakeEncodedSnapshotFixture()
{
	std::vector<std::uint8_t> bytes;
	bytes.insert(bytes.end(),
		kOutputServiceRustSnapshotMagicV1.begin(), kOutputServiceRustSnapshotMagicV1.end());
	AppendSnapshotU64(bytes, 7);
	const auto stoppedOffset = bytes.size();
	bytes.push_back(0);
	AppendSnapshotU64(bytes, 3);
	const auto activePresenceOffset = bytes.size();
	bytes.push_back(1);
	std::size_t activeDataOffset{};
	AppendSnapshotBytes(bytes, "z.log", &activeDataOffset);
	const auto channelCountOffset = bytes.size();
	AppendSnapshotU64(bytes, 1);
	std::size_t channelIdDataOffset{};
	AppendSnapshotBytes(bytes, "z.log", &channelIdDataOffset);
	std::size_t labelDataOffset{};
	AppendSnapshotBytes(bytes, "Diagnostics", &labelDataOffset);
	std::size_t ownerIdDataOffset{};
	AppendSnapshotBytes(bytes, "owner.test", &ownerIdDataOffset);
	const auto ownerGenerationOffset = bytes.size();
	AppendSnapshotU64(bytes, 2);
	const auto channelKindOffset = bytes.size();
	bytes.push_back(static_cast<std::uint8_t>(EOutputChannelKind::Log));
	std::size_t languagePresenceOffset{};
	AppendSnapshotOptionalBytes(bytes, "plaintext", &languagePresenceOffset);
	AppendSnapshotOptionalBytes(bytes, "conformance");
	const auto visibleOffset = bytes.size();
	bytes.push_back(1);
	const auto preservedFocusOffset = bytes.size();
	bytes.push_back(1);
	AppendSnapshotU64(bytes, 4);
	AppendSnapshotBytes(bytes, "");
	AppendSnapshotU64(bytes, 1);
	const auto logLevelOffset = bytes.size();
	AppendSnapshotU32(bytes, static_cast<std::uint32_t>(EOutputLogLevel::Warning));
	std::size_t logMessageLengthOffset{};
	std::size_t logMessageDataOffset{};
	AppendSnapshotBytes(bytes, "warning", &logMessageDataOffset,
		&logMessageLengthOffset);
	AppendSnapshotOptionalBytes(bytes, "logger");
	AppendSnapshotBytes(bytes, "warning");
	return {
		.bytes = std::move(bytes),
		.stoppedOffset = stoppedOffset,
		.activePresenceOffset = activePresenceOffset,
		.activeDataOffset = activeDataOffset,
		.channelCountOffset = channelCountOffset,
		.channelIdDataOffset = channelIdDataOffset,
		.labelDataOffset = labelDataOffset,
		.ownerIdDataOffset = ownerIdDataOffset,
		.ownerGenerationOffset = ownerGenerationOffset,
		.channelKindOffset = channelKindOffset,
		.languagePresenceOffset = languagePresenceOffset,
		.visibleOffset = visibleOffset,
		.preservedFocusOffset = preservedFocusOffset,
		.logLevelOffset = logLevelOffset,
		.logMessageLengthOffset = logMessageLengthOffset,
		.logMessageDataOffset = logMessageDataOffset,
	};
}

TEST(OutputServiceRustSnapshotCodec, DecodesValidV1Snapshot)
{
	const auto fixture = MakeEncodedSnapshotFixture();
	const auto decoded = DecodeOutputServiceRustSnapshotV1(fixture.bytes);
	ASSERT_TRUE(decoded.has_value());
	EXPECT_EQ(7U, decoded->Revision());
	EXPECT_FALSE(decoded->Stopped());
	EXPECT_EQ(3U, decoded->DroppedNotificationCount());
	ASSERT_EQ(std::optional<std::string>("z.log"), decoded->ActiveChannelId());
	ASSERT_EQ(1U, decoded->Channels().size());
	const auto& channel = decoded->Channels().front();
	EXPECT_EQ("z.log", channel.channelId);
	EXPECT_EQ("Diagnostics", channel.label);
	EXPECT_EQ("owner.test", channel.owner.Id());
	EXPECT_EQ(2U, channel.owner.Generation());
	EXPECT_EQ(EOutputChannelKind::Log, channel.kind);
	EXPECT_EQ(std::optional<std::string>("plaintext"), channel.metadata.languageId);
	EXPECT_EQ(std::optional<std::string>("conformance"), channel.metadata.source);
	EXPECT_TRUE(channel.visible);
	EXPECT_TRUE(channel.lastShowPreservedFocus);
	EXPECT_EQ(4U, channel.droppedCharacterCount);
	EXPECT_TRUE(channel.text.empty());
	ASSERT_EQ(1U, channel.logEntries.size());
	EXPECT_EQ(EOutputLogLevel::Warning, channel.logEntries.front().level);
	EXPECT_EQ("warning", channel.logEntries.front().message);
	EXPECT_EQ(std::optional<std::string>("logger"), channel.logEntries.front().source);
	EXPECT_EQ("warning", channel.projectedText);
}

TEST(OutputServiceRustSnapshotCodec, RejectsMalformedV1Snapshots)
{
	const auto fixture = MakeEncodedSnapshotFixture();
	const auto expectRejected = [&fixture](const char* const description, auto mutate) {
		SCOPED_TRACE(description);
		auto bytes = fixture.bytes;
		mutate(bytes);
		EXPECT_FALSE(DecodeOutputServiceRustSnapshotV1(bytes).has_value());
	};

	expectRejected("empty input", [&](std::vector<std::uint8_t>& bytes) {
		bytes.clear();
	});
	expectRejected("truncated input", [&](std::vector<std::uint8_t>& bytes) {
		bytes.pop_back();
	});
	expectRejected("wrong magic", [&](std::vector<std::uint8_t>& bytes) {
		bytes.front() ^= 0xff;
	});
	expectRejected("invalid stopped boolean", [&](std::vector<std::uint8_t>& bytes) {
		bytes[fixture.stoppedOffset] = 2;
	});
	expectRejected("invalid active presence", [&](std::vector<std::uint8_t>& bytes) {
		bytes[fixture.activePresenceOffset] = 2;
	});
	expectRejected("invalid visible boolean", [&](std::vector<std::uint8_t>& bytes) {
		bytes[fixture.visibleOffset] = 2;
	});
	expectRejected("invalid preserved-focus boolean", [&](std::vector<std::uint8_t>& bytes) {
		bytes[fixture.preservedFocusOffset] = 2;
	});
	expectRejected("invalid active stable identifier", [&](std::vector<std::uint8_t>& bytes) {
		bytes[fixture.activeDataOffset] = ' ';
	});
	expectRejected("invalid channel stable identifier", [&](std::vector<std::uint8_t>& bytes) {
		bytes[fixture.channelIdDataOffset] = ' ';
	});
	expectRejected("invalid owner stable identifier", [&](std::vector<std::uint8_t>& bytes) {
		bytes[fixture.ownerIdDataOffset] = ' ';
	});
	expectRejected("zero owner generation", [&](std::vector<std::uint8_t>& bytes) {
		ReplaceSnapshotU64(bytes, fixture.ownerGenerationOffset, 0);
	});
	expectRejected("invalid channel kind", [&](std::vector<std::uint8_t>& bytes) {
		bytes[fixture.channelKindOffset] = 2;
	});
	expectRejected("invalid optional presence", [&](std::vector<std::uint8_t>& bytes) {
		bytes[fixture.languagePresenceOffset] = 2;
	});
	expectRejected("invalid UTF-8 label", [&](std::vector<std::uint8_t>& bytes) {
		bytes[fixture.labelDataOffset] = 0xff;
	});
	expectRejected("invalid UTF-8 log message", [&](std::vector<std::uint8_t>& bytes) {
		bytes[fixture.logMessageDataOffset] = 0xff;
	});
	expectRejected("invalid log level", [&](std::vector<std::uint8_t>& bytes) {
		ReplaceSnapshotU32(bytes, fixture.logLevelOffset, 5);
	});
	expectRejected("empty log message", [&](std::vector<std::uint8_t>& bytes) {
		ReplaceSnapshotU64(bytes, fixture.logMessageLengthOffset, 0);
		bytes.erase(
			bytes.begin() + static_cast<std::ptrdiff_t>(fixture.logMessageDataOffset),
			bytes.begin() + static_cast<std::ptrdiff_t>(fixture.logMessageDataOffset + 7));
	});
	expectRejected("channel count exceeds remaining bytes", [&](std::vector<std::uint8_t>& bytes) {
		ReplaceSnapshotU64(bytes, fixture.channelCountOffset,
			std::numeric_limits<std::uint64_t>::max());
	});
	expectRejected("truncated active string", [&](std::vector<std::uint8_t>& bytes) {
		ReplaceSnapshotU64(bytes, fixture.activeDataOffset - sizeof(std::uint64_t), 1000);
	});
	expectRejected("trailing bytes", [&](std::vector<std::uint8_t>& bytes) {
		bytes.push_back(0);
	});
}

template <typename Mutation>
OutputOperationResult CompareMutation(
	ProviderPair& providers,
	const char* description,
	Mutation&& mutation)
{
	SCOPED_TRACE(description);
	const auto cppResult = mutation(*providers.cpp);
	const auto rustResult = mutation(*providers.rust);
	ExpectResultParity(cppResult, rustResult);
	ExpectSnapshotParity(providers.cpp->Snapshot(), providers.rust->Snapshot());
	const auto cppCounters = providers.cpp->Health().counters;
	const auto rustCounters = providers.rust->Health().counters;
	EXPECT_EQ(cppCounters.mutationCalls, rustCounters.mutationCalls);
	EXPECT_EQ(cppCounters.acceptedOperations, rustCounters.acceptedOperations);
	EXPECT_EQ(cppCounters.replayedOperations, rustCounters.replayedOperations);
	EXPECT_EQ(cppCounters.rejectedOperations, rustCounters.rejectedOperations);
	EXPECT_EQ(rustCounters.mutationCalls, rustCounters.acceptedOperations
		+ rustCounters.replayedOperations + rustCounters.rejectedOperations);
	return cppResult;
}

#if defined(SAKURA_OUTPUT_RUST_PROVIDER_COMPILED)

TEST(OutputServiceProviderConformance, EveryAcceptedMutationKindMatchesCppAuthority)
{
	auto providers = MakeProviderPair();
	AssertRustProviderReady(providers);
	const auto owner = ConformanceOwner("all-kinds.owner");

	const auto createOutput = ConformanceCreate(
		"all-kinds.create-output", owner, "z.output", EOutputChannelKind::Output);
	const auto createOutputResult = CompareMutation(providers, "Create output channel", [&](IOutputService& service) {
		return service.CreateChannel(createOutput);
	});
	ExpectExpectedResult(createOutputResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 2);

	const auto createLog = ConformanceCreate(
		"all-kinds.create-log", owner, "a.log", EOutputChannelKind::Log);
	const auto createLogResult = CompareMutation(providers, "Create log channel", [&](IOutputService& service) {
		return service.CreateChannel(createLog);
	});
	ExpectExpectedResult(createLogResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 3);
	const auto twoChannelCppSnapshot = providers.cpp->Snapshot();
	const auto twoChannelRustSnapshot = providers.rust->Snapshot();
	ExpectSnapshotsExactlyEqual(twoChannelCppSnapshot, twoChannelRustSnapshot);
	ASSERT_EQ(2U, twoChannelCppSnapshot.Channels().size());
	EXPECT_EQ("a.log", twoChannelCppSnapshot.Channels()[0].channelId);
	EXPECT_EQ("z.output", twoChannelCppSnapshot.Channels()[1].channelId);

	const auto appendOutput = ConformanceText(
		"all-kinds.append-output", owner, "z.output", "first output");
	const auto appendOutputResult = CompareMutation(providers, "Append output", [&](IOutputService& service) {
		return service.AppendOutput(appendOutput);
	});
	ExpectExpectedResult(appendOutputResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 4);

	const auto replaceOutput = ConformanceText(
		"all-kinds.replace-output", owner, "z.output", "replacement output");
	const auto replaceOutputResult = CompareMutation(providers, "Replace output", [&](IOutputService& service) {
		return service.ReplaceOutput(replaceOutput);
	});
	ExpectExpectedResult(replaceOutputResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 5);

	const auto appendLog = ConformanceLog(
		"all-kinds.append-log", owner, "a.log",
		{ OutputLogEntry{ .level = EOutputLogLevel::Warning,
			.message = "warning", .source = std::string("conformance") } });
	const auto appendLogResult = CompareMutation(providers, "Append structured log", [&](IOutputService& service) {
		return service.AppendLog(appendLog);
	});
	ExpectExpectedResult(appendLogResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 6);

	const auto clearLog = ConformanceChannel("all-kinds.clear", owner, "a.log");
	const auto clearResult = CompareMutation(providers, "Clear log channel", [&](IOutputService& service) {
		return service.Clear(clearLog);
	});
	ExpectExpectedResult(clearResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 7);

	const auto showOutput = ConformanceShow("all-kinds.show", owner, "z.output", true);
	const auto showResult = CompareMutation(providers, "Show output channel", [&](IOutputService& service) {
		return service.Show(showOutput);
	});
	ExpectExpectedResult(showResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 8);

	const auto hideOutput = ConformanceChannel("all-kinds.hide", owner, "z.output");
	const auto hideResult = CompareMutation(providers, "Hide output channel", [&](IOutputService& service) {
		return service.Hide(hideOutput);
	});
	ExpectExpectedResult(hideResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 9);

	const auto disposeOutput = ConformanceChannel("all-kinds.dispose", owner, "z.output");
	const auto disposeResult = CompareMutation(providers, "Dispose output channel", [&](IOutputService& service) {
		return service.Dispose(disposeOutput);
	});
	ExpectExpectedResult(disposeResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 10);

	const auto disposeOwner = ConformanceDisposeOwner("all-kinds.dispose-owner", owner);
	const auto disposeOwnerResult = CompareMutation(providers, "Dispose owner", [&](IOutputService& service) {
		return service.DisposeOwner(disposeOwner);
	});
	ExpectExpectedResult(disposeOwnerResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 11);

	const auto cppSnapshot = providers.cpp->Snapshot();
	const auto rustSnapshot = providers.rust->Snapshot();
	ExpectSnapshotsExactlyEqual(cppSnapshot, rustSnapshot);
	ExpectSnapshotParity(cppSnapshot, rustSnapshot);
	EXPECT_TRUE(cppSnapshot.Channels().empty());
}

TEST(OutputServiceProviderConformance, ReplayCannotRestoreAnObsoleteActiveChannel)
{
	auto providers = MakeProviderPair();
	AssertRustProviderReady(providers);
	const auto owner = ConformanceOwner("selection.owner");
	const auto first = ConformanceCreate("selection.first", owner, "a.first");
	const auto second = ConformanceCreate("selection.second", owner, "z.second");
	ExpectResultParity(providers.cpp->CreateChannel(first), providers.rust->CreateChannel(first));
	ExpectResultParity(providers.cpp->CreateChannel(second), providers.rust->CreateChannel(second));
	const auto show = ConformanceShow("selection.show", owner, first.channelId);
	ExpectResultParity(providers.cpp->Show(show), providers.rust->Show(show));
	const auto original = providers.rust->Snapshot();
	ExpectSnapshotsExactlyEqual(providers.cpp->Snapshot(), original);
	ASSERT_EQ(first.channelId, original.ActiveChannelId());

	// Dispose without subscribers so the adapter has not yet queried Rust's
	// fallback. Avoid a Snapshot between these calls: it would refresh the
	// selection and mask the stale advisory id on the next notification.
	const auto dispose = ConformanceChannel("selection.dispose", owner, first.channelId);
	const auto disposed = providers.rust->Dispose(dispose);
	ExpectResultParity(providers.cpp->Dispose(dispose), disposed);
	ASSERT_EQ(EOutputOperationStatus::Succeeded, disposed.status);
	const auto replayed = providers.rust->Dispose(dispose);
	ExpectResultParity(providers.cpp->Dispose(dispose), replayed);
	ASSERT_EQ(EOutputOperationStatus::Replayed, replayed.status);
	EXPECT_EQ(disposed.revision, replayed.revision);
	const auto queries = providers.rust->Health().counters.activeChannelCalls;

	std::vector<OutputServiceChange> cppChanges;
	std::vector<OutputServiceChange> rustChanges;
	auto cppConnection = providers.cpp->Observe([&](const auto& change) { cppChanges.push_back(change); });
	auto rustConnection = providers.rust->Observe([&](const auto& change) { rustChanges.push_back(change); });
	ASSERT_TRUE(cppConnection);
	ASSERT_TRUE(rustConnection);
	const auto append = ConformanceText("selection.append", owner, second.channelId, "after replay");
	ExpectResultParity(providers.cpp->AppendOutput(append), providers.rust->AppendOutput(append));
	ASSERT_EQ(1U, cppChanges.size());
	ASSERT_EQ(1U, rustChanges.size());
	EXPECT_EQ(cppChanges.front().revision, rustChanges.front().revision);
	EXPECT_EQ(cppChanges.front().ActiveChannelId(), rustChanges.front().ActiveChannelId());
	EXPECT_EQ(second.channelId, rustChanges.front().ActiveChannelId());
	ExpectSnapshotsExactlyEqual(providers.cpp->Snapshot(), providers.rust->Snapshot());
	const auto counters = providers.rust->Health().counters;
	EXPECT_EQ(queries + 1, counters.activeChannelCalls);
	EXPECT_EQ(1U, counters.replayedOperations);
	EXPECT_EQ(counters.mutationCalls,
		counters.acceptedOperations + counters.replayedOperations + counters.rejectedOperations);
	EXPECT_EQ(0U, counters.boundaryFailures);
}

TEST(OutputServiceProviderConformance, ActiveChannelAtStableIdLimitMatchesCppAuthority)
{
	auto providers = MakeProviderPair();
	AssertRustProviderReady(providers);
	std::vector<OutputServiceChange> cppChanges;
	std::vector<OutputServiceChange> rustChanges;
	auto cppConnection = providers.cpp->Observe([&](const auto& change) { cppChanges.push_back(change); });
	ASSERT_TRUE(cppConnection);
	auto rustConnection = providers.rust->Observe([&](const auto& change) { rustChanges.push_back(change); });
	ASSERT_TRUE(rustConnection);
	const auto owner = ConformanceOwner("active-limit.owner");
	const std::string channelId(kMaximumOutputStableIdBytes, 'a');
	const auto create = ConformanceCreate("active-limit.create", owner, channelId);
	const auto cppResult = providers.cpp->CreateChannel(create);
	const auto rustResult = providers.rust->CreateChannel(create);
	ExpectResultParity(cppResult, rustResult);
	ExpectExpectedResult(rustResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 2);
	const auto cppSnapshot = providers.cpp->Snapshot();
	const auto rustSnapshot = providers.rust->Snapshot();
	ExpectSnapshotsExactlyEqual(cppSnapshot, rustSnapshot);
	ASSERT_TRUE(rustSnapshot.ActiveChannelId().has_value());
	EXPECT_EQ(channelId, *rustSnapshot.ActiveChannelId());
	ASSERT_EQ(1U, cppChanges.size());
	ASSERT_EQ(1U, rustChanges.size());
	EXPECT_EQ(cppChanges.front().ActiveChannelId(), rustChanges.front().ActiveChannelId());
	EXPECT_EQ(channelId, rustChanges.front().ActiveChannelId());
	// A known-empty authority has exactly this new channel after acceptance.
	// Reproduce its advisory identity without an active-channel FFI query.
	EXPECT_EQ(0U, providers.rust->Health().counters.activeChannelCalls);

	// Once nonempty, creation may replace a generation and select another
	// owner's fallback. Do not generalize the empty-authority optimization.
	const auto otherOwner = ConformanceOwner("active-limit.other");
	const auto other = ConformanceCreate("active-limit.other-create", otherOwner, "z.other");
	ExpectResultParity(providers.cpp->CreateChannel(other), providers.rust->CreateChannel(other));
	const auto replacement = ConformanceCreate("active-limit.replace", ConformanceOwner(owner.Id(), 2), "zz.replacement");
	ExpectResultParity(providers.cpp->CreateChannel(replacement), providers.rust->CreateChannel(replacement));
	ASSERT_EQ(3U, rustChanges.size());
	EXPECT_EQ(cppChanges.back().ActiveChannelId(), rustChanges.back().ActiveChannelId());
	EXPECT_EQ(std::optional<std::string>("z.other"), rustChanges.back().ActiveChannelId());
	EXPECT_GT(providers.rust->Health().counters.activeChannelCalls, 0U);
	ExpectSnapshotsExactlyEqual(providers.cpp->Snapshot(), providers.rust->Snapshot());
}

TEST(OutputServiceProviderConformance, ReplayConflictStaleRevisionAndNotApplicableAreTyped)
{
	auto providers = MakeProviderPair();
	AssertRustProviderReady(providers);
	const auto owner = ConformanceOwner("result.owner");

	const auto create = ConformanceCreate("result.create", owner, "result.output");
	const auto created = CompareMutation(providers, "Initial create", [&](IOutputService& service) {
		return service.CreateChannel(create);
	});
	ExpectExpectedResult(created, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 2);

	const auto replayed = CompareMutation(providers, "Exact replay", [&](IOutputService& service) {
		return service.CreateChannel(create);
	});
	ExpectExpectedResult(replayed, EOutputOperationStatus::Replayed,
		EOutputOperationReason::None, 2);

	const auto operationConflict = ConformanceCreate(
		"result.create", owner, "different.output");
	const auto conflict = CompareMutation(providers, "Operation ID conflict", [&](IOutputService& service) {
		return service.CreateChannel(operationConflict);
	});
	ExpectExpectedResult(conflict, EOutputOperationStatus::Conflict,
		EOutputOperationReason::OperationIdConflict, 2);

	const auto stale = ConformanceText(
		"result.stale", owner, "result.output", "stale", 1);
	const auto staleResult = CompareMutation(providers, "Stale expected revision", [&](IOutputService& service) {
		return service.AppendOutput(stale);
	});
	ExpectExpectedResult(staleResult, EOutputOperationStatus::StaleRevision,
		EOutputOperationReason::ExpectedRevisionMismatch, 2);

	const auto invalidOwner = ConformanceText(
		"result.invalid-owner", {}, "result.output", "valid payload");
	const auto invalidOwnerResult = CompareMutation(providers, "Rejected invalid owner", [&](IOutputService& service) {
		return service.AppendOutput(invalidOwner);
	});
	ExpectExpectedResult(invalidOwnerResult, EOutputOperationStatus::Rejected,
		EOutputOperationReason::InvalidOwner, 2);

	const auto emptyAppend = ConformanceText(
		"result.empty", owner, "result.output", "");
	const auto emptyResult = CompareMutation(providers, "Not applicable empty append", [&](IOutputService& service) {
		return service.AppendOutput(emptyAppend);
	});
	ExpectExpectedResult(emptyResult, EOutputOperationStatus::NotApplicable,
		EOutputOperationReason::None, 2);

	const auto missingClear = ConformanceChannel(
		"result.missing-clear", owner, "missing.channel");
	const auto missingResult = CompareMutation(providers, "Not applicable missing channel", [&](IOutputService& service) {
		return service.Clear(missingClear);
	});
	ExpectExpectedResult(missingResult, EOutputOperationStatus::NotApplicable,
		EOutputOperationReason::ChannelNotFound, 2);

	const auto createLog = ConformanceCreate(
		"result.create-log", owner, "result.log", EOutputChannelKind::Log);
	const auto logResult = CompareMutation(providers, "Create kind mismatch fixture", [&](IOutputService& service) {
		return service.CreateChannel(createLog);
	});
	ExpectExpectedResult(logResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 3);

	const auto wrongKind = ConformanceText(
		"result.wrong-kind", owner, "result.log", "not output");
	const auto wrongKindResult = CompareMutation(providers, "Rejected channel kind mismatch", [&](IOutputService& service) {
		return service.AppendOutput(wrongKind);
	});
	ExpectExpectedResult(wrongKindResult, EOutputOperationStatus::Rejected,
		EOutputOperationReason::ChannelKindMismatch, 3);
}

TEST(OutputServiceProviderConformance, OwnerGenerationReplacementAndFencingMatch)
{
	auto providers = MakeProviderPair();
	AssertRustProviderReady(providers);
	const auto firstGeneration = ConformanceOwner("generation.owner", 1);
	const auto secondGeneration = ConformanceOwner("generation.owner", 2);
	const auto thirdGeneration = ConformanceOwner("generation.owner", 3);

	const auto createOldOutput = ConformanceCreate(
		"generation.create-old-output", firstGeneration, "old.output");
	const auto oldOutputResult = CompareMutation(providers, "Create generation one output", [&](IOutputService& service) {
		return service.CreateChannel(createOldOutput);
	});
	ExpectExpectedResult(oldOutputResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 2);

	const auto createOldLog = ConformanceCreate(
		"generation.create-old-log", firstGeneration, "old.log", EOutputChannelKind::Log);
	const auto oldLogResult = CompareMutation(providers, "Create second generation one channel", [&](IOutputService& service) {
		return service.CreateChannel(createOldLog);
	});
	ExpectExpectedResult(oldLogResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 3);

	const auto createNewOutput = ConformanceCreate(
		"generation.create-new-output", secondGeneration, "new.output");
	const auto replacementResult = CompareMutation(providers, "Replace all channels on new generation", [&](IOutputService& service) {
		return service.CreateChannel(createNewOutput);
	});
	ExpectExpectedResult(replacementResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 4);
	ASSERT_EQ(1U, providers.cpp->Snapshot().Channels().size());
	EXPECT_EQ("new.output", providers.cpp->Snapshot().Channels().front().channelId);

	const auto lateOldAppend = ConformanceText(
		"generation.late-old-append", firstGeneration, "old.output", "fenced");
	const auto lateOldAppendResult = CompareMutation(providers, "Removed old channel is fenced", [&](IOutputService& service) {
		return service.AppendOutput(lateOldAppend);
	});
	ExpectExpectedResult(lateOldAppendResult, EOutputOperationStatus::NotApplicable,
		EOutputOperationReason::ChannelNotFound, 4);

	const auto lateOldCreate = ConformanceCreate(
		"generation.late-old-create", firstGeneration, "late.old");
	const auto lateOldCreateResult = CompareMutation(providers, "Old generation create is fenced", [&](IOutputService& service) {
		return service.CreateChannel(lateOldCreate);
	});
	ExpectExpectedResult(lateOldCreateResult, EOutputOperationStatus::Conflict,
		EOutputOperationReason::OwnerGenerationConflict, 4);

	const auto wrongDispose = ConformanceDisposeOwner(
		"generation.wrong-dispose", firstGeneration);
	const auto wrongDisposeResult = CompareMutation(providers, "Old generation dispose is fenced", [&](IOutputService& service) {
		return service.DisposeOwner(wrongDispose);
	});
	ExpectExpectedResult(wrongDisposeResult, EOutputOperationStatus::Conflict,
		EOutputOperationReason::OwnerGenerationConflict, 4);

	const auto disposeNew = ConformanceDisposeOwner(
		"generation.dispose-new", secondGeneration);
	const auto disposeNewResult = CompareMutation(providers, "Dispose current generation", [&](IOutputService& service) {
		return service.DisposeOwner(disposeNew);
	});
	ExpectExpectedResult(disposeNewResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 5);

	const auto repeatedDispose = ConformanceDisposeOwner(
		"generation.repeated-dispose", secondGeneration);
	const auto repeatedDisposeResult = CompareMutation(providers, "Repeated owner dispose is not applicable", [&](IOutputService& service) {
		return service.DisposeOwner(repeatedDispose);
	});
	ExpectExpectedResult(repeatedDisposeResult, EOutputOperationStatus::NotApplicable,
		EOutputOperationReason::ChannelNotFound, 5);

	const auto sameGenerationCreate = ConformanceCreate(
		"generation.same-generation-create", secondGeneration, "same-generation");
	const auto sameGenerationResult = CompareMutation(providers, "Disposed generation cannot be reused", [&](IOutputService& service) {
		return service.CreateChannel(sameGenerationCreate);
	});
	ExpectExpectedResult(sameGenerationResult, EOutputOperationStatus::Conflict,
		EOutputOperationReason::OwnerGenerationConflict, 5);

	const auto createNewest = ConformanceCreate(
		"generation.create-newest", thirdGeneration, "newest.output");
	const auto newestResult = CompareMutation(providers, "Adopt a newer generation", [&](IOutputService& service) {
		return service.CreateChannel(createNewest);
	});
	ExpectExpectedResult(newestResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 6);
}

TEST(OutputServiceProviderConformance, BoundedLimitsAndUtf8TruncationMatch)
{
	OutputServiceLimits limits;
	limits.maximumOwners = 1;
	limits.maximumChannels = 2;
	limits.maximumTextBytesPerChannel = 5;
	limits.maximumPayloadBytes = 4;
	limits.maximumLogEntriesPerChannel = 1;
	limits.maximumRememberedOperations = 32;
	auto providers = MakeProviderPair(limits);
	AssertRustProviderReady(providers);
	const auto owner = ConformanceOwner("bounded.owner");

	const auto createOutput = ConformanceCreate(
		"bounded.create-output", owner, "bounded.output");
	const auto createOutputResult = CompareMutation(providers, "Create bounded output", [&](IOutputService& service) {
		return service.CreateChannel(createOutput);
	});
	ExpectExpectedResult(createOutputResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 2);

	const auto firstText = ConformanceText(
		"bounded.first-text", owner, "bounded.output", "ab");
	const auto firstTextResult = CompareMutation(providers, "Append initial text", [&](IOutputService& service) {
		return service.AppendOutput(firstText);
	});
	ExpectExpectedResult(firstTextResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 3);

	const auto unicodeText = ConformanceText(
		"bounded.unicode-text", owner, "bounded.output", "\xE3\x81\x82");
	const auto unicodeTextResult = CompareMutation(providers, "Append UTF-8 text", [&](IOutputService& service) {
		return service.AppendOutput(unicodeText);
	});
	ExpectExpectedResult(unicodeTextResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 4);

	const auto suffixText = ConformanceText(
		"bounded.suffix-text", owner, "bounded.output", "x");
	const auto suffixTextResult = CompareMutation(providers, "Truncate at UTF-8 boundary", [&](IOutputService& service) {
		return service.AppendOutput(suffixText);
	});
	ExpectExpectedResult(suffixTextResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 5);
	const auto truncated = providers.cpp->Snapshot();
	ASSERT_EQ(1U, truncated.Channels().size());
	EXPECT_EQ("b\xE3\x81\x82x", truncated.Channels().front().text);
	EXPECT_EQ(1U, truncated.Channels().front().droppedCharacterCount);

	const auto oversizedText = ConformanceText(
		"bounded.oversized", owner, "bounded.output", "12345");
	const auto oversizedResult = CompareMutation(providers, "Reject oversized payload", [&](IOutputService& service) {
		return service.AppendOutput(oversizedText);
	});
	ExpectExpectedResult(oversizedResult, EOutputOperationStatus::Rejected,
		EOutputOperationReason::PayloadLimitExceeded, 5);

	const auto invalidUtf8 = ConformanceText(
		"bounded.invalid-utf8", owner, "bounded.output", std::string("\xC3", 1));
	const auto invalidUtf8Result = CompareMutation(providers, "Reject invalid UTF-8", [&](IOutputService& service) {
		return service.AppendOutput(invalidUtf8);
	});
	ExpectExpectedResult(invalidUtf8Result, EOutputOperationStatus::Rejected,
		EOutputOperationReason::InvalidPayload, 5);

	const auto createLog = ConformanceCreate(
		"bounded.create-log", owner, "bounded.log", EOutputChannelKind::Log);
	const auto createLogResult = CompareMutation(providers, "Create bounded log", [&](IOutputService& service) {
		return service.CreateChannel(createLog);
	});
	ExpectExpectedResult(createLogResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 6);

	const auto tooManyLogs = ConformanceLog(
		"bounded.too-many-logs", owner, "bounded.log",
		{ OutputLogEntry{ .message = "one" }, OutputLogEntry{ .message = "two" } });
	const auto tooManyLogsResult = CompareMutation(providers, "Reject excessive log entries", [&](IOutputService& service) {
		return service.AppendLog(tooManyLogs);
	});
	ExpectExpectedResult(tooManyLogsResult, EOutputOperationStatus::Rejected,
		EOutputOperationReason::LogEntryLimitExceeded, 6);

	const auto oneLog = ConformanceLog(
		"bounded.one-log", owner, "bounded.log",
		{ OutputLogEntry{ .level = EOutputLogLevel::Info, .message = "one" } });
	const auto oneLogResult = CompareMutation(providers, "Accept one bounded log entry", [&](IOutputService& service) {
		return service.AppendLog(oneLog);
	});
	ExpectExpectedResult(oneLogResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 7);

	const auto secondLog = ConformanceLog(
		"bounded.second-log", owner, "bounded.log",
		{ OutputLogEntry{ .level = EOutputLogLevel::Error, .message = "two" } });
	const auto secondLogResult = CompareMutation(providers, "Bound log retention to one entry", [&](IOutputService& service) {
		return service.AppendLog(secondLog);
	});
	ExpectExpectedResult(secondLogResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 8);

	const auto channelLimit = ConformanceCreate(
		"bounded.channel-limit", owner, "third.channel");
	const auto channelLimitResult = CompareMutation(providers, "Reject channel limit", [&](IOutputService& service) {
		return service.CreateChannel(channelLimit);
	});
	ExpectExpectedResult(channelLimitResult, EOutputOperationStatus::Rejected,
		EOutputOperationReason::ChannelLimitExceeded, 8);

	const auto ownerLimit = ConformanceCreate(
		"bounded.owner-limit", ConformanceOwner("other.owner"), "other.channel");
	const auto ownerLimitResult = CompareMutation(providers, "Reject owner limit", [&](IOutputService& service) {
		return service.CreateChannel(ownerLimit);
	});
	ExpectExpectedResult(ownerLimitResult, EOutputOperationStatus::Rejected,
		EOutputOperationReason::OwnerLimitExceeded, 8);
}

TEST(OutputServiceProviderConformance, SnapshotDeterminismStopAndPostStopResultsMatch)
{
	auto providers = MakeProviderPair();
	AssertRustProviderReady(providers);
	const auto owner = ConformanceOwner("stop.owner");
	const auto create = ConformanceCreate("stop.create", owner, "stop.output");
	const auto createResult = CompareMutation(providers, "Create before stop", [&](IOutputService& service) {
		return service.CreateChannel(create);
	});
	ExpectExpectedResult(createResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 2);
	const auto append = ConformanceText("stop.append", owner, "stop.output", "before stop");
	const auto appendResult = CompareMutation(providers, "Append before stop", [&](IOutputService& service) {
		return service.AppendOutput(append);
	});
	ExpectExpectedResult(appendResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 3);

	const auto cppBeforeStop = providers.cpp->Snapshot();
	const auto cppRepeatedBeforeStop = providers.cpp->Snapshot();
	ExpectSnapshotsExactlyEqual(cppBeforeStop, cppRepeatedBeforeStop);
	const auto rustBeforeStop = providers.rust->Snapshot();
	const auto rustRepeatedBeforeStop = providers.rust->Snapshot();
	ExpectSnapshotsExactlyEqual(rustBeforeStop, rustRepeatedBeforeStop);
	ExpectSnapshotParity(cppBeforeStop, rustBeforeStop);

	const auto stopResult = CompareMutation(providers, "First Stop", [&](IOutputService& service) {
		return service.Stop();
	});
	ExpectExpectedResult(stopResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 4);
	EXPECT_FALSE(stopResult.callbackDrainDeferred);

	const auto repeatedStopResult = CompareMutation(providers, "Repeated Stop", [&](IOutputService& service) {
		return service.Stop();
	});
	ExpectExpectedResult(repeatedStopResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 4);
	EXPECT_FALSE(repeatedStopResult.callbackDrainDeferred);

	const auto postStopCreate = ConformanceCreate("stop.post-create", owner, "post-create");
	const auto postStopCreateResult = CompareMutation(providers, "Post-stop CreateChannel", [&](IOutputService& service) {
		return service.CreateChannel(postStopCreate);
	});
	ExpectExpectedResult(postStopCreateResult, EOutputOperationStatus::Stopped,
		EOutputOperationReason::None, 4);

	const auto postStopAppend = ConformanceText("stop.post-append", owner, "stop.output", "ignored");
	const auto postStopAppendResult = CompareMutation(providers, "Post-stop AppendOutput", [&](IOutputService& service) {
		return service.AppendOutput(postStopAppend);
	});
	ExpectExpectedResult(postStopAppendResult, EOutputOperationStatus::Stopped,
		EOutputOperationReason::None, 4);

	const auto postStopReplace = ConformanceText("stop.post-replace", owner, "stop.output", "ignored");
	const auto postStopReplaceResult = CompareMutation(providers, "Post-stop ReplaceOutput", [&](IOutputService& service) {
		return service.ReplaceOutput(postStopReplace);
	});
	ExpectExpectedResult(postStopReplaceResult, EOutputOperationStatus::Stopped,
		EOutputOperationReason::None, 4);

	const auto postStopLog = ConformanceLog(
		"stop.post-log", owner, "stop.log", { OutputLogEntry{ .message = "ignored" } });
	const auto postStopLogResult = CompareMutation(providers, "Post-stop AppendLog", [&](IOutputService& service) {
		return service.AppendLog(postStopLog);
	});
	ExpectExpectedResult(postStopLogResult, EOutputOperationStatus::Stopped,
		EOutputOperationReason::None, 4);

	const auto postStopChannel = ConformanceChannel("stop.post-channel", owner, "stop.output");
	const auto postStopClearResult = CompareMutation(providers, "Post-stop Clear", [&](IOutputService& service) {
		return service.Clear(postStopChannel);
	});
	ExpectExpectedResult(postStopClearResult, EOutputOperationStatus::Stopped,
		EOutputOperationReason::None, 4);

	const auto postStopShow = ConformanceShow("stop.post-show", owner, "stop.output");
	const auto postStopShowResult = CompareMutation(providers, "Post-stop Show", [&](IOutputService& service) {
		return service.Show(postStopShow);
	});
	ExpectExpectedResult(postStopShowResult, EOutputOperationStatus::Stopped,
		EOutputOperationReason::None, 4);

	const auto postStopHideResult = CompareMutation(providers, "Post-stop Hide", [&](IOutputService& service) {
		return service.Hide(postStopChannel);
	});
	ExpectExpectedResult(postStopHideResult, EOutputOperationStatus::Stopped,
		EOutputOperationReason::None, 4);

	const auto postStopDisposeResult = CompareMutation(providers, "Post-stop Dispose", [&](IOutputService& service) {
		return service.Dispose(postStopChannel);
	});
	ExpectExpectedResult(postStopDisposeResult, EOutputOperationStatus::Stopped,
		EOutputOperationReason::None, 4);

	const auto postStopDisposeOwner = ConformanceDisposeOwner("stop.post-dispose-owner", owner);
	const auto postStopDisposeOwnerResult = CompareMutation(providers, "Post-stop DisposeOwner", [&](IOutputService& service) {
		return service.DisposeOwner(postStopDisposeOwner);
	});
	ExpectExpectedResult(postStopDisposeOwnerResult, EOutputOperationStatus::Stopped,
		EOutputOperationReason::None, 4);

	const auto cppStopped = providers.cpp->Snapshot();
	const auto rustStopped = providers.rust->Snapshot();
	ExpectSnapshotsExactlyEqual(cppStopped, rustStopped);
	ExpectSnapshotParity(cppStopped, rustStopped);
	EXPECT_TRUE(cppStopped.Stopped());
	EXPECT_TRUE(cppStopped.Channels().empty());
}

void VerifyConcurrentSnapshotRetirement(IOutputService& service)
{
	using namespace std::chrono_literals;
	constexpr std::size_t readerCount = 4;
	constexpr std::size_t readCount = 96;
	constexpr std::size_t appendCount = 32;
	constexpr std::size_t initialBytes = 32U << 10;
	const auto owner = ConformanceOwner("snapshot-readers.owner");
	ASSERT_EQ(EOutputOperationStatus::Succeeded, service.CreateChannel(
		ConformanceCreate("snapshot-readers.create", owner, "snapshot-readers.output")).status);
	ASSERT_EQ(EOutputOperationStatus::Succeeded, service.AppendOutput(
		ConformanceText("snapshot-readers.seed", owner, "snapshot-readers.output",
			std::string(initialBytes, 'x'))).status);
	const auto pinned = service.Snapshot();
	ASSERT_EQ(3U, pinned.Revision());
	ASSERT_EQ(1U, pinned.Channels().size());

	const auto verify = [&](const OutputServiceSnapshot& snapshot) {
		if (snapshot.Stopped()) {
			EXPECT_EQ(4U + appendCount, snapshot.Revision());
			EXPECT_TRUE(snapshot.Channels().empty());
			EXPECT_FALSE(snapshot.ActiveChannelId());
			return;
		}
		EXPECT_GE(snapshot.Revision(), 3U);
		EXPECT_LE(snapshot.Revision(), 3U + appendCount);
		if (snapshot.Channels().size() != 1 || snapshot.Revision() < 3U) {
			ADD_FAILURE() << "Snapshot must contain one complete committed revision";
			return;
		}
		const auto& channel = snapshot.Channels().front();
		EXPECT_EQ("snapshot-readers.output", channel.channelId);
		EXPECT_EQ(initialBytes + snapshot.Revision() - 3U, channel.text.size());
		EXPECT_EQ(channel.text, channel.projectedText);
		EXPECT_TRUE(std::all_of(channel.text.begin(), channel.text.end(), [](char c) { return c == 'x'; }));
	};

	std::mutex gateMutex;
	std::condition_variable gateCondition;
	std::size_t ready{};
	bool start{};
	std::vector<OutputServiceSnapshot> retained(readerCount);
	std::vector<std::jthread> readers;
	readers.reserve(readerCount);
	for (std::size_t index = 0; index < readerCount; ++index) {
		readers.emplace_back([&, index] {
			if (!platform::foundation::CallbackBoundary::Try([&] {
				retained[index] = service.Snapshot();
				verify(retained[index]);
				{
					std::unique_lock lock(gateMutex);
					++ready;
					gateCondition.notify_all();
					if (!gateCondition.wait_for(lock, 2s, [&] { return start; })) {
						ADD_FAILURE() << "Snapshot reader start deadline expired";
						return;
					}
				}
				std::uint64_t lastRevision = retained[index].Revision();
				for (std::size_t read = 0; read < readCount; ++read) {
					const auto snapshot = service.Snapshot();
					verify(snapshot);
					EXPECT_GE(snapshot.Revision(), lastRevision);
					lastRevision = snapshot.Revision();
				}
			})) {
				ADD_FAILURE() << "Concurrent snapshot reader threw";
			}
		});
	}
	{
		std::unique_lock lock(gateMutex);
		EXPECT_TRUE(gateCondition.wait_for(lock, 2s, [&] { return ready == readerCount; }));
		start = true;
	}
	gateCondition.notify_all();
	for (std::size_t index = 0; index < appendCount; ++index) {
		EXPECT_EQ(EOutputOperationStatus::Succeeded, service.AppendOutput(
			ConformanceText("snapshot-readers.append-" + std::to_string(index),
				owner, "snapshot-readers.output", "x")).status);
	}
	EXPECT_EQ(EOutputOperationStatus::Succeeded, service.Stop().status);
	for (auto& reader : readers) reader.join();
	verify(service.Snapshot());
	// Cache replacement and terminal token destruction must not mutate copies
	// retained by readers, including the revision captured before they started.
	for (const auto& snapshot : retained) ExpectSnapshotsExactlyEqual(pinned, snapshot);
	verify(pinned);
	EXPECT_EQ(3U, pinned.Revision());
}

TEST(OutputServiceProviderConformance, RustDecodedSnapshotCachePreservesValuesAndInvalidates)
{
	auto providers = MakeProviderPair();
	AssertRustProviderReady(providers);
	const auto owner = ConformanceOwner("snapshot-cache.owner");
	const auto create = ConformanceCreate("snapshot-cache.create", owner, "snapshot-cache.output");
	const auto cppCreateResult = providers.cpp->CreateChannel(create);
	const auto rustCreateResult = providers.rust->CreateChannel(create);
	ExpectResultParity(cppCreateResult, rustCreateResult);
	ExpectExpectedResult(rustCreateResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 2);

	const auto cppCold = providers.cpp->Snapshot();
	const auto rustCold = providers.rust->Snapshot();
	ExpectSnapshotParity(cppCold, rustCold);
	ASSERT_EQ(1U, rustCold.Channels().size());
	const auto coldHealth = providers.rust->Health();

	const auto rustWarm = providers.rust->Snapshot();
	const auto warmHealth = providers.rust->Health();
	ExpectSnapshotsExactlyEqual(rustCold, rustWarm);
	EXPECT_EQ(coldHealth.counters.snapshotCalls + 1, warmHealth.counters.snapshotCalls);
	EXPECT_EQ(coldHealth.counters.ffiCalls, warmHealth.counters.ffiCalls);

	// Replacing the caller-owned value must leave the cached observation intact.
	auto callerOwned = rustCold;
	callerOwned = { callerOwned.Revision(), callerOwned.Stopped(), callerOwned.DroppedNotificationCount(), {}, {} };
	EXPECT_TRUE(callerOwned.Channels().empty());
	EXPECT_FALSE(callerOwned.ActiveChannelId());
	const auto afterCallerMutation = providers.rust->Snapshot();
	ExpectSnapshotsExactlyEqual(rustWarm, afterCallerMutation);

	const auto append = ConformanceText(
		"snapshot-cache.append", owner, "snapshot-cache.output", "cached append");
	const auto cppAppendResult = providers.cpp->AppendOutput(append);
	const auto rustAppendResult = providers.rust->AppendOutput(append);
	ExpectResultParity(cppAppendResult, rustAppendResult);
	ExpectExpectedResult(rustAppendResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 3);
	const auto beforeRefresh = providers.rust->Health();
	const auto rustRefreshed = providers.rust->Snapshot();
	const auto afterRefresh = providers.rust->Health();
	EXPECT_EQ(beforeRefresh.counters.snapshotCalls + 1, afterRefresh.counters.snapshotCalls);
	EXPECT_GT(afterRefresh.counters.ffiCalls, beforeRefresh.counters.ffiCalls);
	ASSERT_EQ(1U, rustRefreshed.Channels().size());
	EXPECT_EQ("cached append", rustRefreshed.Channels().front().text);
	ExpectSnapshotParity(providers.cpp->Snapshot(), rustRefreshed);

	const auto rustRewarmed = providers.rust->Snapshot();
	const auto afterRewarm = providers.rust->Health();
	ExpectSnapshotsExactlyEqual(rustRefreshed, rustRewarmed);
	EXPECT_EQ(afterRefresh.counters.ffiCalls, afterRewarm.counters.ffiCalls);

	// A validated replay does not change authority state, so the retained
	// observation can become eligible again after the apply boundary.
	const auto replayResult = providers.rust->AppendOutput(append);
	ExpectExpectedResult(replayResult, EOutputOperationStatus::Replayed,
		EOutputOperationReason::None, 3);
	const auto beforeReplaySnapshot = providers.rust->Health();
	const auto replaySnapshot = providers.rust->Snapshot();
	const auto afterReplaySnapshot = providers.rust->Health();
	ExpectSnapshotsExactlyEqual(rustRefreshed, replaySnapshot);
	EXPECT_EQ(beforeReplaySnapshot.counters.ffiCalls, afterReplaySnapshot.counters.ffiCalls);

	// Invalid payload rejection also leaves the Rust observation unchanged.
	const auto rejectedResult = providers.rust->AppendOutput(
		ConformanceText("snapshot-cache.reject", {}, "snapshot-cache.output", "ignored"));
	ExpectExpectedResult(rejectedResult, EOutputOperationStatus::Rejected,
		EOutputOperationReason::InvalidOwner, 3);
	const auto beforeRejectedSnapshot = providers.rust->Health();
	const auto rejectedSnapshot = providers.rust->Snapshot();
	const auto afterRejectedSnapshot = providers.rust->Health();
	ExpectSnapshotsExactlyEqual(rustRefreshed, rejectedSnapshot);
	EXPECT_EQ(beforeRejectedSnapshot.counters.ffiCalls, afterRejectedSnapshot.counters.ffiCalls);

	const auto beforeStop = providers.rust->Health();
	const auto stopResult = providers.rust->Stop();
	ExpectExpectedResult(stopResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 4);
	const auto afterStop = providers.rust->Health();
	const auto stopped = providers.rust->Snapshot();
	const auto afterFirstStoppedSnapshot = providers.rust->Health();
	EXPECT_TRUE(stopped.Stopped());
	EXPECT_TRUE(stopped.Channels().empty());
	// A validated Stop result is the terminal snapshot receipt: Stop and token
	// destruction are the only ABI calls; no post-stop snapshot round-trip is
	// needed to establish the same empty/stopped observation.
	EXPECT_EQ(beforeStop.counters.ffiCalls + 2, afterStop.counters.ffiCalls);
	EXPECT_EQ(beforeStop.counters.snapshotCalls, afterStop.counters.snapshotCalls);
	EXPECT_EQ(afterStop.counters.ffiCalls, afterFirstStoppedSnapshot.counters.ffiCalls);

	const auto stoppedAgain = providers.rust->Snapshot();
	const auto afterSecondStoppedSnapshot = providers.rust->Health();
	ExpectSnapshotsExactlyEqual(stopped, stoppedAgain);
	EXPECT_EQ(afterFirstStoppedSnapshot.counters.ffiCalls,
		afterSecondStoppedSnapshot.counters.ffiCalls);

	auto concurrentProviders = MakeProviderPair();
	AssertRustProviderReady(concurrentProviders);
	VerifyConcurrentSnapshotRetirement(*concurrentProviders.cpp);
	VerifyConcurrentSnapshotRetirement(*concurrentProviders.rust);
}

void RunAdvisoryFifoAndReentrancyConformance(IOutputService& service)
{
	std::vector<OutputServiceChange> changes;
	std::size_t callbackDepth{};
	std::size_t maximumCallbackDepth{};
	bool reentrantMutationStarted{};
	OutputOperationResult reentrantMutationResult{};
	const auto owner = ConformanceOwner("advisory.owner");

	auto throwingConnection = service.Observe([](const OutputServiceChange&) {
		throw std::runtime_error("advisory listener failure");
	});
	ASSERT_TRUE(throwingConnection);
	auto recordingSubscription = service.Observe([&](const OutputServiceChange& change) {
		++callbackDepth;
		maximumCallbackDepth = std::max(maximumCallbackDepth, callbackDepth);
		changes.push_back(change);
		if (!reentrantMutationStarted && change.revision == 2) {
			reentrantMutationStarted = true;
			reentrantMutationResult = service.AppendOutput(
				ConformanceText("advisory.reentrant-append", owner, "advisory.output", "reentrant"));
		}
		--callbackDepth;
	});
	ASSERT_TRUE(recordingSubscription);

	const auto createResult = service.CreateChannel(
		ConformanceCreate("advisory.create", owner, "advisory.output"));
	ASSERT_EQ(EOutputOperationStatus::Succeeded, createResult.status);
	EXPECT_EQ(EOutputOperationReason::None, createResult.reason);
	EXPECT_TRUE(reentrantMutationStarted);
	ExpectExpectedResult(reentrantMutationResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 3);
	EXPECT_EQ(1U, maximumCallbackDepth);
	ASSERT_EQ(2U, changes.size());
	EXPECT_EQ(2U, changes[0].revision);
	EXPECT_EQ(EOutputChangeKind::ChannelCreated, changes[0].kind);
	EXPECT_EQ("advisory.output", changes[0].ChannelId());
	EXPECT_EQ(3U, changes[1].revision);
	EXPECT_EQ(EOutputChangeKind::ContentAppended, changes[1].kind);
	EXPECT_EQ("advisory.output", changes[1].ChannelId());
	EXPECT_EQ(std::optional<std::string>("advisory.output"), changes[0].ActiveChannelId());
	EXPECT_EQ(std::optional<std::string>("advisory.output"), changes[1].ActiveChannelId());

	recordingSubscription.reset();
	EXPECT_EQ(EOutputOperationStatus::Succeeded, service.Stop().status);
}

void RunCallbackOriginStopConformance(IOutputService& service)
{
	std::optional<OutputOperationResult> callbackStop;
	std::optional<OutputOperationResult> callbackRepeatedStop;
	std::size_t callbacks{};
	const auto subscription = service.Observe([&](const OutputServiceChange&) {
		++callbacks;
		if (callbacks != 1) return;
		callbackStop = service.Stop();
		callbackRepeatedStop = service.Stop();
	});
	ASSERT_TRUE(subscription);

	const auto create = service.CreateChannel(
		ConformanceCreate("callback-stop.create", ConformanceOwner("callback-stop.owner"), "callback-stop.output"));
	ASSERT_EQ(EOutputOperationStatus::Succeeded, create.status);
	ASSERT_TRUE(callbackStop.has_value());
	ASSERT_TRUE(callbackRepeatedStop.has_value());
	ExpectExpectedResult(*callbackStop, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 3);
	ExpectExpectedResult(*callbackRepeatedStop, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 3);
	EXPECT_TRUE(callbackStop->callbackDrainDeferred);
	EXPECT_TRUE(callbackRepeatedStop->callbackDrainDeferred);
	EXPECT_EQ(1U, callbacks);

	// The callback-origin call is deliberately deferred. An external retry is
	// the quiescent terminal observation and must no longer report deferral.
	const auto externalRetry = service.Stop();
	ExpectExpectedResult(externalRetry, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 3);
	EXPECT_FALSE(externalRetry.callbackDrainDeferred);
}

TEST(OutputServiceProviderConformance, AdvisoryCallbacksAreFifoNonRecursiveAndContainThrowingListeners)
{
	auto providers = MakeProviderPair();
	AssertRustProviderReady(providers);
	RunAdvisoryFifoAndReentrancyConformance(*providers.cpp);
	RunAdvisoryFifoAndReentrancyConformance(*providers.rust);
	const auto expectHealth = [](const OutputProviderHealthSnapshot& health) {
		EXPECT_EQ(EOutputProviderLifecycle::Stopped, health.lifecycle);
		EXPECT_EQ(EOutputProviderFault::None, health.fault);
		EXPECT_EQ(2U, health.counters.advisoryListenerFailures);
		EXPECT_EQ(0U, health.counters.advisoryDroppedNotifications);
		EXPECT_EQ(2U, health.counters.mutationCalls);
		EXPECT_EQ(2U, health.counters.acceptedOperations);
		EXPECT_EQ(1U, health.counters.stopCalls);
		EXPECT_TRUE(health.hasLastOperation);
		EXPECT_EQ(EOutputOperationStatus::Succeeded, health.lastOperationStatus);
	};
	const auto cppHealth = providers.cpp->Health();
	const auto rustHealth = providers.rust->Health();
	expectHealth(cppHealth);
	expectHealth(rustHealth);
	EXPECT_EQ(0U, cppHealth.counters.destroyCalls);
	EXPECT_EQ(1U, rustHealth.counters.destroyCalls);
	EXPECT_EQ(EOutputProviderBoundary::Destroy, rustHealth.lastBoundary);
	EXPECT_EQ(EOutputProviderBoundaryStatus::Ok, rustHealth.lastBoundaryStatus);
}

TEST(OutputServiceProviderConformance, ObserverCopyAndFinalReleaseCanInspectProvider)
{
	auto providers = MakeProviderPair();
	AssertRustProviderReady(providers);
	const auto exercise = [](IOutputService& service) {
		class Capture final {
		public:
			Capture(IOutputService& provider, bool& released) : m_provider(provider), m_released(released) {}
			~Capture()
			{
				m_released = m_provider.Snapshot().Stopped();
			}
			void Inspect() const { EXPECT_EQ(EOutputProviderLifecycle::Ready, m_provider.Health().lifecycle); }

		private:
			IOutputService& m_provider;
			bool& m_released;
		};
		class Observer final {
		public:
			Observer(std::shared_ptr<Capture> capture, bool& delivered)
				: m_capture(std::move(capture)), m_delivered(delivered) {}
			Observer(const Observer& other) : m_capture(other.m_capture), m_delivered(other.m_delivered)
			{
				m_capture->Inspect();
			}
			Observer(Observer&&) noexcept = default;
			void operator()(const OutputServiceChange&) const { m_delivered = true; }

		private:
			std::shared_ptr<Capture> m_capture;
			bool& m_delivered;
		};
		bool delivered = false;
		bool released = false;
		auto registration = service.Observe(Observer(std::make_shared<Capture>(service, released), delivered));
		ASSERT_TRUE(registration);
		const auto create = service.CreateChannel(
			ConformanceCreate("observe.create", ConformanceOwner("observe.owner"), "observe.output"));
		ASSERT_EQ(EOutputOperationStatus::Succeeded, create.status);
		EXPECT_TRUE(delivered);
		EXPECT_FALSE(released);
		EXPECT_EQ(EOutputOperationStatus::Succeeded, service.Stop().status);
		EXPECT_TRUE(released);
	};
	exercise(*providers.cpp);
	exercise(*providers.rust);
}

TEST(OutputServiceProviderConformance, CallbackOriginStopDefersAndExternalRetryCompletes)
{
	auto providers = MakeProviderPair();
	AssertRustProviderReady(providers);
	RunCallbackOriginStopConformance(*providers.cpp);
	RunCallbackOriginStopConformance(*providers.rust);
}

struct BoundedNotificationOutcome final {
	const OutputOperationResult createResult{};
	const OutputOperationResult appendResult{};
	const OutputOperationResult replaceResult{};
	const OutputOperationResult stopResult{};
	const std::size_t blockerCallbackCount{};
	const std::size_t unsubscribedCallbackCount{};
	const bool externalStopBlocked{};
	const OutputProviderHealthSnapshot healthBeforeTimedMutations;
	const OutputProviderHealthSnapshot healthAfterTimedMutations;
	const OutputServiceSnapshot snapshot;
};

std::optional<BoundedNotificationOutcome> RunBoundedNotificationConformance(
	IOutputService& service)
{
	using namespace std::chrono_literals;
	std::mutex callbackMutex;
	std::condition_variable callbackCondition;
	bool callbackEntered{};
	bool releaseCallback{};
	std::size_t blockerCallbackCount{};
	std::size_t unsubscribedCallbackCount{};

	auto blocker = service.Observe([&](const OutputServiceChange&) {
		std::unique_lock lock(callbackMutex);
		++blockerCallbackCount;
		if (blockerCallbackCount == 1) {
			callbackEntered = true;
			callbackCondition.notify_all();
			callbackCondition.wait(lock, [&] { return releaseCallback; });
		}
	});
	if (!blocker) {
		ADD_FAILURE() << "bounded notification blocker subscription failed";
		return std::nullopt;
	}
	auto toUnsubscribe = service.Observe([&](const OutputServiceChange&) {
		++unsubscribedCallbackCount;
	});
	if (!toUnsubscribe) {
		ADD_FAILURE() << "bounded notification unsubscribe subscription failed";
		blocker.reset();
		return std::nullopt;
	}

	OutputOperationResult createResult{};
	const auto owner = ConformanceOwner("bounded-notification.owner");
	std::thread creator([&] {
		createResult = service.CreateChannel(
			ConformanceCreate("bounded-notification.create", owner, "bounded-notification.output"));
	});
	bool enteredInTime{};
	{
		std::unique_lock lock(callbackMutex);
		enteredInTime = callbackCondition.wait_for(lock, 2s, [&] { return callbackEntered; });
	}
	if (!enteredInTime) {
		{
			std::lock_guard lock(callbackMutex);
			releaseCallback = true;
		}
		callbackCondition.notify_all();
		creator.join();
		blocker.reset();
		toUnsubscribe.reset();
		(void)service.Stop();
		ADD_FAILURE() << "bounded notification callback did not start in time";
		return std::nullopt;
	}

	// The first callback is active. The second mutation occupies the one
	// pending slot, while the third accepted mutation drops only its advisory
	// notification. Removing the second listener while the first callback is
	// active must prevent its copied subscription ID from being invoked.
	toUnsubscribe.reset();
	const auto healthBeforeTimedMutations = service.Health();
	const auto appendResult = service.AppendOutput(
		ConformanceText("bounded-notification.append", owner,
			"bounded-notification.output", "append"));
	const auto replaceResult = service.ReplaceOutput(
		ConformanceText("bounded-notification.replace", owner,
			"bounded-notification.output", "replace"));
	const auto healthAfterTimedMutations = service.Health();

	std::mutex stopMutex;
	std::condition_variable stopCondition;
	bool stopStarted{};
	bool stopFinished{};
	std::optional<OutputOperationResult> stopResult;
	std::thread stopper([&] {
		{
			std::lock_guard lock(stopMutex);
			stopStarted = true;
		}
		stopCondition.notify_all();
		const auto result = service.Stop();
		{
			std::lock_guard lock(stopMutex);
			stopResult = result;
			stopFinished = true;
		}
		stopCondition.notify_all();
	});
	bool stopBlocked{};
	{
		std::unique_lock lock(stopMutex);
		const auto started = stopCondition.wait_for(lock, 2s, [&] { return stopStarted; });
		if (!started) {
			lock.unlock();
			{
				std::lock_guard callbackLock(callbackMutex);
				releaseCallback = true;
			}
			callbackCondition.notify_all();
			creator.join();
			stopper.join();
			ADD_FAILURE() << "external Stop did not start in time";
			return std::nullopt;
		}
		stopBlocked = !stopCondition.wait_for(lock, 100ms, [&] { return stopFinished; });
	}

	{
		std::lock_guard lock(callbackMutex);
		releaseCallback = true;
	}
	callbackCondition.notify_all();
	creator.join();
	stopper.join();
	if (!stopResult) {
		ADD_FAILURE() << "external Stop did not return";
		return std::nullopt;
	}

	return BoundedNotificationOutcome{
		.createResult = createResult,
		.appendResult = appendResult,
		.replaceResult = replaceResult,
		.stopResult = *stopResult,
		.blockerCallbackCount = blockerCallbackCount,
		.unsubscribedCallbackCount = unsubscribedCallbackCount,
		.externalStopBlocked = stopBlocked,
		.healthBeforeTimedMutations = healthBeforeTimedMutations,
		.healthAfterTimedMutations = healthAfterTimedMutations,
		.snapshot = service.Snapshot(),
	};
}

TEST(OutputServiceProviderConformance, BoundedAdvisoryDropUnsubscribeAndExternalStopMatch)
{
	OutputServiceLimits limits;
	limits.maximumPendingNotifications = 1;
	limits.maximumSubscriptions = 4;
	auto providers = MakeProviderPair(limits);
	AssertRustProviderReady(providers);
	const auto cpp = RunBoundedNotificationConformance(*providers.cpp);
	const auto rust = RunBoundedNotificationConformance(*providers.rust);
	ASSERT_TRUE(cpp.has_value());
	ASSERT_TRUE(rust.has_value());

	ExpectResultParity(cpp->createResult, rust->createResult);
	ExpectResultParity(cpp->appendResult, rust->appendResult);
	ExpectResultParity(cpp->replaceResult, rust->replaceResult);
	ExpectResultParity(cpp->stopResult, rust->stopResult);
	ExpectExpectedResult(cpp->createResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 2);
	ExpectExpectedResult(cpp->appendResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 3);
	ExpectExpectedResult(cpp->replaceResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 4);
	ExpectExpectedResult(cpp->stopResult, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 5);
	EXPECT_TRUE(cpp->externalStopBlocked);
	EXPECT_TRUE(rust->externalStopBlocked);
	EXPECT_EQ(1U, cpp->blockerCallbackCount);
	EXPECT_EQ(1U, rust->blockerCallbackCount);
	EXPECT_EQ(0U, cpp->unsubscribedCallbackCount);
	EXPECT_EQ(0U, rust->unsubscribedCallbackCount);
	EXPECT_EQ(1U, cpp->snapshot.DroppedNotificationCount());
	EXPECT_EQ(cpp->snapshot.DroppedNotificationCount(), rust->snapshot.DroppedNotificationCount());
	const auto& rustBefore = rust->healthBeforeTimedMutations.counters;
	const auto& rustAfter = rust->healthAfterTimedMutations.counters;
	EXPECT_EQ(2U, rustAfter.mutationCalls - rustBefore.mutationCalls);
	EXPECT_EQ(2U, rustAfter.acceptedOperations - rustBefore.acceptedOperations);
	EXPECT_EQ(2U, rustAfter.ffiCalls - rustBefore.ffiCalls);
	EXPECT_EQ(0U, rustAfter.activeChannelCalls - rustBefore.activeChannelCalls);
	EXPECT_EQ(0U, rustAfter.snapshotCalls - rustBefore.snapshotCalls);
	EXPECT_EQ(1U, rustAfter.advisoryDroppedNotifications
		- rustBefore.advisoryDroppedNotifications);
	ExpectSnapshotsExactlyEqual(cpp->snapshot, rust->snapshot);
	EXPECT_TRUE(cpp->snapshot.Stopped());
	EXPECT_TRUE(cpp->snapshot.Channels().empty());
}

#endif

TEST(OutputServiceRustProvider, ReportsCompileSelectedAvailabilityWithoutFunctionalFallback)
{
#if defined(SAKURA_OUTPUT_RUST_PROVIDER_COMPILED)
	// This exercises the provider directly in both builds that compile it.
	static_assert(OutputServiceRustProvider::IsCompiledIn());
	OutputServiceRustProvider provider;
	ASSERT_TRUE(provider.IsAvailable());
	const auto health = provider.Health();
	EXPECT_EQ(EOutputProviderKind::Rust, health.kind);
	EXPECT_EQ(EOutputProviderLifecycle::Ready, health.lifecycle);
	EXPECT_TRUE(health.compiledIn);
	EXPECT_TRUE(health.available);
	EXPECT_EQ(EOutputProviderFault::None, health.fault);
	EXPECT_EQ(1U, health.counters.initializationAttempts);
	EXPECT_EQ(1U, provider.Snapshot().Revision());
	const auto stop = provider.Stop();
	ExpectExpectedResult(stop, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 2);
	const auto terminal = provider.Health();
	EXPECT_EQ(EOutputProviderKind::Rust, terminal.kind);
	EXPECT_EQ(EOutputProviderLifecycle::Stopped, terminal.lifecycle);
	EXPECT_FALSE(provider.IsAvailable());
	EXPECT_TRUE(provider.Snapshot().Stopped());
	EXPECT_EQ(2U, provider.Snapshot().Revision());
#else
	static_assert(!OutputServiceRustProvider::IsCompiledIn());
	OutputServiceRustProvider provider;
	EXPECT_FALSE(provider.IsCompiledIn());
	EXPECT_FALSE(provider.IsAvailable());
	const auto diagnostics = provider.Diagnostics();
	EXPECT_EQ(EOutputServiceRustProviderAvailability::Unavailable, diagnostics.availability);
	EXPECT_EQ(EOutputServiceRustProviderState::Unavailable, diagnostics.state);
	EXPECT_EQ(EOutputServiceRustProviderFault::Unavailable, diagnostics.fault);
	const auto health = provider.Health();
	EXPECT_EQ(EOutputProviderKind::Rust, health.kind);
	EXPECT_EQ(EOutputProviderFactoryStatus::Unavailable, health.factoryStatus);
	EXPECT_EQ(EOutputProviderLifecycle::Unavailable, health.lifecycle);
	EXPECT_EQ(EOutputProviderFault::Unavailable, health.fault);
	EXPECT_FALSE(health.compiledIn);
	EXPECT_FALSE(health.available);
	EXPECT_EQ(0U, health.abiVersion);
	EXPECT_EQ(1U, health.counters.initializationAttempts);

	const auto before = provider.Snapshot();
	const auto create = provider.CreateChannel(
		ConformanceCreate("unavailable.create", ConformanceOwner("unavailable.owner"), "unavailable.output"));
	ExpectExpectedResult(create, EOutputOperationStatus::Rejected,
		EOutputOperationReason::InvalidPayload, 1);
	const auto after = provider.Snapshot();
	ExpectSnapshotsExactlyEqual(before, after);
	EXPECT_TRUE(after.Channels().empty());
	const auto stop = provider.Stop();
	ExpectExpectedResult(stop, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 1);
	const auto terminal = provider.Snapshot();
	EXPECT_TRUE(terminal.Stopped());
	EXPECT_EQ(1U, terminal.Revision());
	const auto repeatedStop = provider.Stop();
	ExpectExpectedResult(repeatedStop, EOutputOperationStatus::Succeeded,
		EOutputOperationReason::None, 1);
	const auto postStop = provider.AppendOutput(
		ConformanceText("unavailable.post-stop", ConformanceOwner("unavailable.owner"),
			"unavailable.output", "ignored"));
	ExpectExpectedResult(postStop, EOutputOperationStatus::Stopped,
		EOutputOperationReason::None, 1);
	EXPECT_FALSE(provider.Observe([](const OutputServiceChange&) {}));
	const auto stoppedHealth = provider.Health();
	EXPECT_EQ(EOutputProviderLifecycle::Stopped, stoppedHealth.lifecycle);
	EXPECT_EQ(EOutputProviderFault::Unavailable, stoppedHealth.fault);
	EXPECT_FALSE(stoppedHealth.available);
	EXPECT_TRUE(stoppedHealth.hasLastOperation);
	EXPECT_EQ(EOutputOperationStatus::Stopped, stoppedHealth.lastOperationStatus);
	EXPECT_EQ(2U, stoppedHealth.counters.mutationCalls);
	EXPECT_EQ(0U, stoppedHealth.counters.acceptedOperations);
	EXPECT_EQ(0U, stoppedHealth.counters.replayedOperations);
	EXPECT_EQ(2U, stoppedHealth.counters.rejectedOperations);
#endif
}

} // namespace
} // namespace workbench::output
