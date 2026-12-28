/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "platform/controlipc/ControlStorageRpc.h"
#include "platform/storage/CInMemoryStorageService.h"

#include <stdexcept>
#include <utility>

namespace platform::controlipc {
namespace {

ControlIpcFrame Request(EControlIpcKind kind, std::uint64_t requestId, std::uint64_t generation,
	std::vector<std::uint8_t> payload = {})
{
	return { { kControlIpcMajorVersion, kControlIpcMinorVersion, kind, EControlIpcFlags::Request,
		requestId, generation }, std::move(payload) };
}

storage::StorageAddress Address(std::string key)
{
	return { storage::EStorageScope::Profile, "profile-a", "tests", std::move(key) };
}

storage::StorageMutationRequest Put(std::string operationId, std::string key, std::string value,
	std::optional<std::uint64_t> expected = std::nullopt)
{
	return { std::move(operationId), expected,
		{ { Address(std::move(key)), storage::EStorageTarget::User, std::move(value) } } };
}

ControlStorageRpcSessionIdentity Identity()
{
	return { "profile-a", 9 };
}

void Handshake(CControlStorageRpcSession& session)
{
	const auto hello = EncodeControlStorageHello("profile-a");
	ASSERT_TRUE(hello);
	const auto response = session.Process(Request(EControlIpcKind::Hello, 1, 0, *hello));
	EXPECT_EQ(EControlIpcKind::HelloAck, response.Header().Kind());
	EXPECT_EQ(9u, response.Header().Generation());
	EXPECT_TRUE(session.IsHandshaken());
}

class CThrowingStorage final : public storage::IStorageService {
public:
	storage::StorageMutationResult Apply(const storage::StorageMutationRequest&) override { throw std::runtime_error("apply"); }
	storage::StorageSnapshot Snapshot() const override { throw std::runtime_error("snapshot"); }
	storage::StorageChangeWatch WatchChanges(storage::StorageChangeCallback) override
	{
		return storage::StorageChangeWatch(storage::EStorageWatchRejection::Unsupported);
	}
};

TEST(ControlStorageRpc, RequiresExactHelloProfileAndAuthoritativeGeneration)
{
	storage::CInMemoryStorageService storage(9);
	CControlStorageRpcSession session(Identity(), storage);
	const auto snapshotBeforeHello = session.Process(Request(EControlIpcKind::StorageSnapshotRequest, 51, 9));
	ASSERT_EQ(EControlIpcKind::Error, snapshotBeforeHello.Header().Kind());
	const auto beforeHelloError = DecodeControlIpcError(snapshotBeforeHello.Payload());
	ASSERT_TRUE(beforeHelloError);
	EXPECT_EQ(EControlIpcTerminalStatus::InvalidRequest, beforeHelloError->Status());

	const auto other = EncodeControlStorageHello("profile-b");
	ASSERT_TRUE(other);
	const auto mismatch = session.Process(Request(EControlIpcKind::Hello, 52, 0, *other));
	ASSERT_EQ(EControlIpcKind::Error, mismatch.Header().Kind());
	const auto mismatchError = DecodeControlIpcError(mismatch.Payload());
	ASSERT_TRUE(mismatchError);
	EXPECT_EQ(EControlIpcTerminalStatus::ProfileMismatch, mismatchError->Status());
	EXPECT_FALSE(session.IsHandshaken());

	Handshake(session);
	const auto stale = session.Process(Request(EControlIpcKind::StorageSnapshotRequest, 53, 8));
	ASSERT_EQ(EControlIpcKind::Error, stale.Header().Kind());
	const auto staleError = DecodeControlIpcError(stale.Payload());
	ASSERT_TRUE(staleError);
	EXPECT_EQ(EControlIpcTerminalStatus::GenerationMismatch, staleError->Status());
}

TEST(ControlStorageRpc, AcceptsForwardMinorHelloAndPinsTheCompletedSession)
{
	storage::CInMemoryStorageService storage(9);
	CControlStorageRpcSession session(Identity(), storage);
	const auto helloPayload = EncodeControlStorageHello("profile-a");
	ASSERT_TRUE(helloPayload);
	const ControlIpcFrame hello{ { kControlIpcMajorVersion, kControlIpcMinorVersion + 1,
		EControlIpcKind::Hello, EControlIpcFlags::Request, 54, 0 }, *helloPayload };
	const auto acknowledged = session.Process(hello);
	EXPECT_EQ(EControlIpcKind::HelloAck, acknowledged.Header().Kind());
	EXPECT_EQ(54u, acknowledged.Header().RequestId());
	EXPECT_EQ(9u, acknowledged.Header().Generation());
	EXPECT_TRUE(session.IsHandshaken());

	const auto second = session.Process(Request(EControlIpcKind::Hello, 55, 0, *helloPayload));
	ASSERT_EQ(EControlIpcKind::Error, second.Header().Kind());
	EXPECT_EQ(55u, second.Header().RequestId());
	EXPECT_EQ(9u, second.Header().Generation());
	const auto secondError = DecodeControlIpcError(second.Payload());
	ASSERT_TRUE(secondError);
	EXPECT_EQ(EControlIpcTerminalStatus::InvalidRequest, secondError->Status());
	EXPECT_TRUE(session.IsHandshaken());
	EXPECT_EQ(EControlIpcKind::StorageSnapshotResponse,
		session.Process(Request(EControlIpcKind::StorageSnapshotRequest, 56, 9)).Header().Kind());
}

TEST(ControlStorageRpc, RejectsInvalidLocalIdentityWithoutHandshaking)
{
	storage::CInMemoryStorageService storage(9);
	const auto helloPayload = EncodeControlStorageHello("profile-a");
	ASSERT_TRUE(helloPayload);
	CControlStorageRpcSession emptyProfile({ "", 9 }, storage);
	const auto emptyResponse = emptyProfile.Process(Request(EControlIpcKind::Hello, 57, 0, *helloPayload));
	ASSERT_EQ(EControlIpcKind::Error, emptyResponse.Header().Kind());
	EXPECT_EQ(9u, emptyResponse.Header().Generation());
	const auto emptyError = DecodeControlIpcError(emptyResponse.Payload());
	ASSERT_TRUE(emptyError);
	EXPECT_EQ(EControlIpcTerminalStatus::InternalError, emptyError->Status());
	EXPECT_FALSE(emptyProfile.IsHandshaken());

	CControlStorageRpcSession zeroGeneration({ "profile-a", 0 }, storage);
	const auto zeroResponse = zeroGeneration.Process(Request(EControlIpcKind::Hello, 58, 0, *helloPayload));
	ASSERT_EQ(EControlIpcKind::Error, zeroResponse.Header().Kind());
	EXPECT_NE(0u, zeroResponse.Header().Generation());
	EXPECT_FALSE(zeroGeneration.IsHandshaken());
}

TEST(ControlStorageRpc, SnapshotAndResponseCodecRoundTrip)
{
	storage::CInMemoryStorageService storage(9);
	ASSERT_EQ(storage::EStorageMutationStatus::Succeeded, storage.Apply(Put("seed", "window", "wide", 0)).Status());
	CControlStorageRpcSession session(Identity(), storage);
	Handshake(session);
	const auto response = session.Process(Request(EControlIpcKind::StorageSnapshotRequest, 61, 9));
	EXPECT_EQ(EControlIpcKind::StorageSnapshotResponse, response.Header().Kind());
	EXPECT_EQ(61u, response.Header().RequestId());
	EXPECT_TRUE(HasFlag(response.Header().Flags(), EControlIpcFlags::Terminal));
	const auto snapshot = DecodeControlStorageSnapshotResponse(response.Payload());
	ASSERT_TRUE(snapshot);
	EXPECT_EQ(9u, snapshot->Generation());
	ASSERT_EQ(1u, snapshot->Entries().size());
	EXPECT_EQ("wide", snapshot->Entries()[0].Value());
}

TEST(ControlStorageRpc, ApplyCarriesOperationReplayAndConflictAsApplicationResult)
{
	storage::CInMemoryStorageService storage(9);
	CControlStorageRpcSession session(Identity(), storage);
	Handshake(session);
	const auto firstPayload = EncodeControlStorageApplyRequest(Put("durable-op", "panel", "left", 0));
	ASSERT_TRUE(firstPayload);
	const auto first = session.Process(Request(EControlIpcKind::StorageApplyRequest, 71, 9, *firstPayload));
	ASSERT_EQ(EControlIpcKind::StorageApplyResponse, first.Header().Kind());
	const auto firstResult = DecodeControlStorageApplyResponse(first.Payload());
	ASSERT_TRUE(firstResult);
	EXPECT_EQ(storage::EStorageMutationStatus::Succeeded, firstResult->Status());
	EXPECT_FALSE(firstResult->Replayed());

	const auto replay = session.Process(Request(EControlIpcKind::StorageApplyRequest, 72, 9, *firstPayload));
	const auto replayResult = DecodeControlStorageApplyResponse(replay.Payload());
	ASSERT_TRUE(replayResult);
	EXPECT_TRUE(replayResult->Replayed());
	EXPECT_EQ(firstResult->Revision(), replayResult->Revision());

	const auto conflictPayload = EncodeControlStorageApplyRequest(Put("other-op", "panel", "right", 0));
	ASSERT_TRUE(conflictPayload);
	const auto conflict = session.Process(Request(EControlIpcKind::StorageApplyRequest, 73, 9, *conflictPayload));
	EXPECT_EQ(EControlIpcKind::StorageApplyResponse, conflict.Header().Kind());
	const auto conflictResult = DecodeControlStorageApplyResponse(conflict.Payload());
	ASSERT_TRUE(conflictResult);
	EXPECT_EQ(storage::EStorageMutationStatus::Conflict, conflictResult->Status());
}

TEST(ControlStorageRpc, RejectsMalformedDuplicateAndInvalidEnumPayloads)
{
	storage::CInMemoryStorageService storage(9);
	CControlStorageRpcSession session(Identity(), storage);
	Handshake(session);
	const auto valid = EncodeControlStorageApplyRequest(Put("one", "key", "value", 0));
	ASSERT_TRUE(valid);
	auto invalidEnum = *valid;
	// First TLV is StorageMutation. Its nested record begins at byte 6: u32 count then scope.
	ASSERT_GE(invalidEnum.size(), 11u);
	invalidEnum[10] = 0xff;
	const auto invalid = session.Process(Request(EControlIpcKind::StorageApplyRequest, 81, 9, invalidEnum));
	ASSERT_EQ(EControlIpcKind::Error, invalid.Header().Kind());
	const auto invalidError = DecodeControlIpcError(invalid.Payload());
	ASSERT_TRUE(invalidError);
	EXPECT_EQ(EControlIpcTerminalStatus::InvalidRequest, invalidError->Status());
	const auto malformed = session.Process(Request(EControlIpcKind::StorageApplyRequest, 811, 9, { 9, 0, 1 }));
	EXPECT_EQ(EControlIpcKind::Error, malformed.Header().Kind());
	std::vector<std::uint8_t> oversize(kControlIpcMaximumFrameBytes - kControlIpcHeaderBytes + 1);
	const auto tooLarge = session.Process(Request(EControlIpcKind::StorageApplyRequest, 812, 9, std::move(oversize)));
	EXPECT_EQ(EControlIpcKind::Error, tooLarge.Header().Kind());

	std::vector<std::uint8_t> duplicateWire{ 3, 0, 9, 0, 0, 0, 'p', 'r', 'o', 'f', 'i', 'l', 'e', '-', 'a',
		3, 0, 9, 0, 0, 0, 'p', 'r', 'o', 'f', 'i', 'l', 'e', '-', 'a' };
	CControlStorageRpcSession duplicateSession(Identity(), storage);
	const auto duplicate = duplicateSession.Process(Request(EControlIpcKind::Hello, 82, 0, duplicateWire));
	EXPECT_EQ(EControlIpcKind::Error, duplicate.Header().Kind());
	const auto duplicateError = DecodeControlIpcError(duplicate.Payload());
	ASSERT_TRUE(duplicateError);
	EXPECT_EQ(EControlIpcTerminalStatus::InvalidRequest, duplicateError->Status());
}

TEST(ControlStorageRpc, BoundsAndValidatesExternalProfileAndOperationIdentifiers)
{
	EXPECT_FALSE(EncodeControlStorageHello(""));
	EXPECT_FALSE(EncodeControlStorageHello(std::string("profile\0bad", 11)));
	EXPECT_FALSE(EncodeControlStorageHello(std::string(kControlStorageRpcMaximumStringBytes + 1, 'p')));
	const auto emptyProfileWire = EncodeControlIpcFields({ { static_cast<std::uint16_t>(EControlIpcFieldTag::ProfileId), {} } });
	ASSERT_TRUE(emptyProfileWire);
	EXPECT_FALSE(DecodeControlStorageHello(*emptyProfileWire));

	auto maximumOperation = Put(std::string(kControlStorageRpcMaximumStringBytes, 'o'), "key", "value", 0);
	EXPECT_TRUE(EncodeControlStorageApplyRequest(maximumOperation));
	EXPECT_FALSE(EncodeControlStorageApplyRequest(Put("", "key", "value", 0)));
	EXPECT_FALSE(EncodeControlStorageApplyRequest(Put(std::string("op\0id", 5), "key", "value", 0)));
	EXPECT_FALSE(EncodeControlStorageApplyRequest(Put(std::string(kControlStorageRpcMaximumStringBytes + 1, 'o'), "key", "value", 0)));

	const auto valid = EncodeControlStorageApplyRequest(Put("valid", "key", "value", 0));
	ASSERT_TRUE(valid);
	auto fields = DecodeControlIpcFields(*valid);
	ASSERT_EQ(EControlIpcFieldDecodeOutcome::Decoded, fields.Outcome());
	auto malformed = std::move(fields).TakeFields();
	for (auto& field : malformed) {
		if (field.Tag() == static_cast<std::uint16_t>(EControlIpcFieldTag::OperationId)) {
			field = { field.Tag(), { 'o', 0, 'p' } };
		}
	}
	const auto nulOperationWire = EncodeControlIpcFields(malformed);
	ASSERT_TRUE(nulOperationWire);
	EXPECT_FALSE(DecodeControlStorageApplyRequest(*nulOperationWire));
}

TEST(ControlStorageRpc, MapsThrowingServiceAndSynchronousCancelToSingleTerminalError)
{
	CThrowingStorage storage;
	CControlStorageRpcSession session(Identity(), storage);
	Handshake(session);
	const auto snapshot = session.Process(Request(EControlIpcKind::StorageSnapshotRequest, 91, 9));
	ASSERT_EQ(EControlIpcKind::Error, snapshot.Header().Kind());
	EXPECT_EQ(91u, snapshot.Header().RequestId());
	const auto snapshotError = DecodeControlIpcError(snapshot.Payload());
	ASSERT_TRUE(snapshotError);
	EXPECT_EQ(EControlIpcTerminalStatus::InternalError, snapshotError->Status());

	const auto cancelPayload = EncodeControlStorageCancelRequest(123);
	ASSERT_TRUE(cancelPayload);
	const auto cancel = session.Process(Request(EControlIpcKind::CancelRequest, 92, 9, *cancelPayload));
	ASSERT_EQ(EControlIpcKind::Error, cancel.Header().Kind());
	EXPECT_EQ(92u, cancel.Header().RequestId());
	const auto cancelError = DecodeControlIpcError(cancel.Payload());
	ASSERT_TRUE(cancelError);
	EXPECT_EQ(EControlIpcTerminalStatus::InvalidRequest, cancelError->Status());
}

} // namespace
} // namespace platform::controlipc
