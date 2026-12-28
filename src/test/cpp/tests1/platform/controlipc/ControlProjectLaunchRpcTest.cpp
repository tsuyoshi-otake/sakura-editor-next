/*! @file @brief Project launch payload v1, independent of a real process or endpoint. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "platform/controlipc/ControlProjectLaunchRpc.h"
#include "platform/profiles/UserDataProfileIdentity.h"

#include <gtest/gtest.h>
#include <limits>
#include <vector>

namespace platform::controlipc {
namespace {

using LaunchOp = EProjectLaunchOperation;
using LaunchStatus = EControlIpcTerminalStatus;
using LaunchBytes = std::vector<std::uint8_t>;

constexpr auto kLaunchReplyFlags = EControlIpcFlags::Response | EControlIpcFlags::Terminal;

ControlIpcFrame WithLaunchRecord(const ControlIpcHeader& header, LaunchBytes record)
{
	const auto encoded = EncodeControlIpcFields({ { 21, std::move(record) } });
	EXPECT_TRUE(encoded);
	return { header, encoded.value_or(LaunchBytes{}) };
}

TEST(ControlProjectLaunchRpc, PinsEveryRequestShapeAndExactChildCoordinates)
{
	const ProjectLaunchTarget target{ L"A", "{}" };
	const auto publish = EncodeProjectLaunchRequest(
		{ LaunchOp::Publish, 0x01020304, 0x0102030405060708ULL, target }, 41, 9);
	ASSERT_TRUE(publish);
	EXPECT_EQ(EControlIpcKind::ProjectLaunchRequest, publish->Header().Kind());
	EXPECT_EQ(EControlIpcFlags::Request, publish->Header().Flags());
	EXPECT_EQ(41U, publish->Header().RequestId());
	EXPECT_EQ(9U, publish->Header().Generation());
	EXPECT_EQ((LaunchBytes{ 21, 0, 25, 0, 0, 0, 1, 1, 4, 3, 2, 1, 8, 7, 6, 5, 4, 3, 2, 1,
		1, 0, 0, 0, 'A', 2, 0, 0, 0, '{', '}' }), publish->Payload());
	const auto published = DecodeProjectLaunchRequest(*publish);
	ASSERT_TRUE(published);
	EXPECT_EQ(LaunchOp::Publish, published->Operation());
	EXPECT_EQ(0x01020304U, published->ChildPid());
	EXPECT_EQ(0x0102030405060708ULL, published->CreationTicks());
	ASSERT_TRUE(published->Target());
	EXPECT_EQ(L"A", published->Target()->SelectedProfileId());
	EXPECT_EQ("{}", published->Target()->IdentityJson());

	const auto take = EncodeProjectLaunchRequest({ LaunchOp::Take }, 42, 9);
	ASSERT_TRUE(take);
	EXPECT_EQ((LaunchBytes{ 21, 0, 2, 0, 0, 0, 1, 2 }), take->Payload());
	const auto taken = DecodeProjectLaunchRequest(*take);
	ASSERT_TRUE(taken);
	EXPECT_EQ(LaunchOp::Take, taken->Operation());
	EXPECT_EQ(0U, taken->ChildPid());
	EXPECT_EQ(0U, taken->CreationTicks());
	EXPECT_FALSE(taken->Target());

	const auto revoke = EncodeProjectLaunchRequest({ LaunchOp::Revoke, 1, 2 }, 43, 9);
	ASSERT_TRUE(revoke);
	EXPECT_EQ((LaunchBytes{ 21, 0, 14, 0, 0, 0, 1, 3, 1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0 }),
		revoke->Payload());
	const auto revoked = DecodeProjectLaunchRequest(*revoke);
	ASSERT_TRUE(revoked);
	EXPECT_EQ(LaunchOp::Revoke, revoked->Operation());
	EXPECT_EQ(1U, revoked->ChildPid());
	EXPECT_EQ(2U, revoked->CreationTicks());
	EXPECT_FALSE(revoked->Target());
}

TEST(ControlProjectLaunchRpc, PinsTerminalOutcomesAndNeverCarriesDataOnFailure)
{
	const ProjectLaunchTarget target{ L"A", "{}" };
	const auto success = EncodeProjectLaunchResponse({ LaunchStatus::Succeeded, target }, 41, 9);
	ASSERT_TRUE(success);
	EXPECT_EQ(EControlIpcKind::ProjectLaunchResponse, success->Header().Kind());
	EXPECT_EQ(kLaunchReplyFlags, success->Header().Flags());
	EXPECT_EQ(41U, success->Header().RequestId());
	EXPECT_EQ(9U, success->Header().Generation());
	EXPECT_EQ((LaunchBytes{ 21, 0, 15, 0, 0, 0, 1, 0, 0, 1,
		1, 0, 0, 0, 'A', 2, 0, 0, 0, '{', '}' }), success->Payload());
	const auto decoded = DecodeProjectLaunchResponse(*success);
	ASSERT_TRUE(decoded);
	EXPECT_EQ(LaunchStatus::Succeeded, decoded->Status());
	ASSERT_TRUE(decoded->Target());
	EXPECT_EQ(L"A", decoded->Target()->SelectedProfileId());
	EXPECT_EQ("{}", decoded->Target()->IdentityJson());

	for (std::uint16_t value = 0; value <= 11; ++value) {
		const auto status = static_cast<LaunchStatus>(value);
		const auto reply = EncodeProjectLaunchResponse({ status }, 41, 9);
		ASSERT_TRUE(reply);
		EXPECT_EQ((LaunchBytes{ 21, 0, 4, 0, 0, 0, 1, static_cast<std::uint8_t>(value), 0, 0 }),
			reply->Payload());
		const auto plain = DecodeProjectLaunchResponse(*reply);
		ASSERT_TRUE(plain);
		EXPECT_EQ(status, plain->Status());
		EXPECT_FALSE(plain->Target());
		if (value != 0) {
			EXPECT_FALSE(EncodeProjectLaunchResponse({ status, target }, 41, 9));
			auto withData = success->Payload();
			withData[7] = static_cast<std::uint8_t>(value);
			EXPECT_FALSE(DecodeProjectLaunchResponse({ success->Header(), std::move(withData) }));
		}
	}
	EXPECT_FALSE(EncodeProjectLaunchResponse({ static_cast<LaunchStatus>(12) }, 41, 9));
	const auto& header = success->Header();
	EXPECT_FALSE(DecodeProjectLaunchResponse(WithLaunchRecord(header, { 1, 12, 0, 0 })));
	EXPECT_FALSE(DecodeProjectLaunchResponse(WithLaunchRecord(header, { 1, 0, 1, 0 })));
	EXPECT_FALSE(DecodeProjectLaunchResponse(WithLaunchRecord(header, { 1, 0, 0, 2 })));
	EXPECT_FALSE(DecodeProjectLaunchResponse(WithLaunchRecord(header, { 1, 0, 0, 1 })));
	EXPECT_FALSE(DecodeProjectLaunchResponse(WithLaunchRecord(header, { 1, 0, 0, 0, 0 })));
}

TEST(ControlProjectLaunchRpc, RefusesForeignFieldsZeroCoordinatesAndIncompletePublish)
{
	const ProjectLaunchTarget target{ L"default", "{}" };
	const std::vector<ProjectLaunchRequest> rejected{
		{ LaunchOp::Take, 1 }, { LaunchOp::Take, 0, 2 }, { LaunchOp::Take, 0, 0, target },
		{ LaunchOp::Publish, 0, 2, target }, { LaunchOp::Publish, 1, 0, target }, { LaunchOp::Publish, 1, 2 },
		{ LaunchOp::Revoke, 1, 2, target }, { LaunchOp::Revoke, 0, 2 }, { LaunchOp::Revoke, 1, 0 },
		{ static_cast<LaunchOp>(0) }, { static_cast<LaunchOp>(4), 1, 2, target },
	};
	for (const auto& bad : rejected) EXPECT_FALSE(EncodeProjectLaunchRequest(bad, 41, 9));
	const ControlIpcHeader header{ 1, 0, EControlIpcKind::ProjectLaunchRequest, EControlIpcFlags::Request, 41, 9 };
	const std::vector<LaunchBytes> malformed{
		{}, { 1 }, { 1, 0 }, { 1, 4 }, { 2, 2 }, { 1, 2, 0 },
		{ 1, 3, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0 },
		{ 1, 3, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
		{ 1, 1, 1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0 },
		{ 1, 3, 1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0 },
		{ 1, 2, 1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0 },
	};
	for (const auto& record : malformed) EXPECT_FALSE(DecodeProjectLaunchRequest(WithLaunchRecord(header, record)));
	const auto publish = EncodeProjectLaunchRequest({ LaunchOp::Publish, 1, 2, target }, 41, 9);
	ASSERT_TRUE(publish);
	LaunchBytes record(publish->Payload().begin() + 6, publish->Payload().end());
	for (const auto index : { 2U, 6U }) {
		auto zero = record;
		zero[index] = 0;
		EXPECT_FALSE(DecodeProjectLaunchRequest(WithLaunchRecord(header, std::move(zero))));
	}
	record[1] = 3;
	EXPECT_FALSE(DecodeProjectLaunchRequest(WithLaunchRecord(header, record)));
	record[1] = 1;
	while (!record.empty()) {
		record.pop_back();
		EXPECT_FALSE(DecodeProjectLaunchRequest(WithLaunchRecord(header, record)));
	}
}

TEST(ControlProjectLaunchRpc, RejectsUnpinnedMetadataDuplicateEnvelopesAndUnknownVersions)
{
	const ProjectLaunchRequest take{ LaunchOp::Take };
	const ProjectLaunchResponse answer{ LaunchStatus::AccessDenied };
	EXPECT_FALSE(EncodeProjectLaunchRequest(take, 0, 9));
	EXPECT_FALSE(EncodeProjectLaunchRequest(take, 41, 0));
	EXPECT_FALSE(EncodeProjectLaunchResponse(answer, 0, 9));
	EXPECT_FALSE(EncodeProjectLaunchResponse(answer, 41, 0));
	const auto request = EncodeProjectLaunchRequest(take, 41, 9);
	const auto reply = EncodeProjectLaunchResponse(answer, 41, 9);
	ASSERT_TRUE(request);
	ASSERT_TRUE(reply);
	EXPECT_FALSE(DecodeProjectLaunchResponse(*request));
	EXPECT_FALSE(DecodeProjectLaunchRequest(*reply));
	const auto reject = [](const ControlIpcFrame& original, const auto& decode) {
		const auto kind = original.Header().Kind();
		const auto flags = original.Header().Flags();
		const auto& bytes = original.Payload();
		const auto wrong = kind == EControlIpcKind::ProjectLaunchRequest
			? EControlIpcKind::ProfileRequest : EControlIpcKind::ProfileResponse;
		const auto reversed = flags == EControlIpcFlags::Request ? kLaunchReplyFlags : EControlIpcFlags::Request;
		EXPECT_FALSE(decode({ { 2, 0, kind, flags, 41, 9 }, bytes }));
		EXPECT_FALSE(decode({ { 1, 1, kind, flags, 41, 9 }, bytes }));
		EXPECT_FALSE(decode({ { 1, 0, wrong, flags, 41, 9 }, bytes }));
		EXPECT_FALSE(decode({ { 1, 0, kind, reversed, 41, 9 }, bytes }));
		EXPECT_FALSE(decode({ { 1, 0, kind, EControlIpcFlags::Response, 41, 9 }, bytes }));
		EXPECT_FALSE(decode({ { 1, 0, kind, flags, 0, 9 }, bytes }));
		EXPECT_FALSE(decode({ { 1, 0, kind, flags, 41, 0 }, bytes }));
		EXPECT_FALSE(decode({ original.Header(), {} }));
		auto repeated = bytes;
		repeated.insert(repeated.end(), bytes.begin(), bytes.end());
		EXPECT_FALSE(decode({ original.Header(), std::move(repeated) }));
		auto trailing = bytes;
		trailing.push_back(0);
		EXPECT_FALSE(decode({ original.Header(), std::move(trailing) }));
		for (const auto index : { 0U, 1U, 2U, 5U, 6U }) {
			auto changed = bytes;
			changed[index] = 0xff;
			EXPECT_FALSE(decode({ original.Header(), std::move(changed) }));
		}
	};
	reject(*request, DecodeProjectLaunchRequest);
	reject(*reply, DecodeProjectLaunchResponse);
}

TEST(ControlProjectLaunchRpc, PreservesOpaqueUtf8AtBoundsAndRejectsInvalidTextInBothDirections)
{
	constexpr auto maxId = profiles::kMaximumUserDataProfileIdCharacters;
	constexpr auto maxText = kControlIpcMaximumUtf8FieldBytes;
	constexpr auto maxPid = (std::numeric_limits<std::uint32_t>::max)();
	constexpr auto max64 = (std::numeric_limits<std::uint64_t>::max)();
	const ProjectLaunchTarget maximal{ std::wstring(maxId, L'X'), std::string(maxText, 'x') };
	const ProjectLaunchTarget unicode{ L"Editor_9-A", "{\"path\":\"/src/\xe7\x8c\xab\"}" };
	for (const auto& target : { maximal, unicode, ProjectLaunchTarget{ L"default", "x" } }) {
		const auto request = EncodeProjectLaunchRequest({ LaunchOp::Publish, maxPid, max64, target }, max64, max64);
		const auto reply = EncodeProjectLaunchResponse({ LaunchStatus::Succeeded, target }, max64, max64);
		ASSERT_TRUE(request);
		ASSERT_TRUE(reply);
		const auto published = DecodeProjectLaunchRequest(*request);
		const auto taken = DecodeProjectLaunchResponse(*reply);
		ASSERT_TRUE(published);
		ASSERT_TRUE(taken);
		EXPECT_EQ(maxPid, published->ChildPid());
		EXPECT_EQ(max64, published->CreationTicks());
		ASSERT_TRUE(published->Target());
		ASSERT_TRUE(taken->Target());
		EXPECT_EQ(target.SelectedProfileId(), published->Target()->SelectedProfileId());
		EXPECT_EQ(target.IdentityJson(), published->Target()->IdentityJson());
		EXPECT_EQ(target.SelectedProfileId(), taken->Target()->SelectedProfileId());
		EXPECT_EQ(target.IdentityJson(), taken->Target()->IdentityJson());
	}
	const std::vector<ProjectLaunchTarget> invalid{
		{ L"", "{}" }, { std::wstring(maxId + 1, L'x'), "{}" }, { L"bad/name", "{}" },
		{ std::wstring(L"a\0b", 3), "{}" }, { L"\u00e9", "{}" }, { L"default", "" },
		{ L"default", std::string(maxText + 1, 'x') }, { L"default", std::string("a\0b", 3) },
		{ L"default", "\xc0\x80" }, { L"default", "\xed\xa0\x80" }, { L"default", "\xf4\x90\x80\x80" },
	};
	for (const auto& bad : invalid) {
		EXPECT_FALSE(EncodeProjectLaunchRequest({ LaunchOp::Publish, 1, 2, bad }, 41, 9));
		EXPECT_FALSE(EncodeProjectLaunchResponse({ LaunchStatus::Succeeded, bad }, 41, 9));
	}

	const ControlIpcHeader publish{ 1, 0, EControlIpcKind::ProjectLaunchRequest, EControlIpcFlags::Request, 41, 9 };
	const ControlIpcHeader taken{ 1, 0, EControlIpcKind::ProjectLaunchResponse, kLaunchReplyFlags, 41, 9 };
	const auto badTarget = [&](const LaunchBytes& tail) {
		LaunchBytes request{ 1, 1, 1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0 };
		LaunchBytes reply{ 1, 0, 0, 1 };
		request.insert(request.end(), tail.begin(), tail.end());
		reply.insert(reply.end(), tail.begin(), tail.end());
		EXPECT_FALSE(DecodeProjectLaunchRequest(WithLaunchRecord(publish, std::move(request))));
		EXPECT_FALSE(DecodeProjectLaunchResponse(WithLaunchRecord(taken, std::move(reply))));
	};
	badTarget({ 0, 0, 0, 0, 1, 0, 0, 0, 'x' });
	badTarget({ 1, 0, 0, 0, 'A', 0, 0, 0, 0 });
	badTarget({ 1, 0, 0, 0, 0, 1, 0, 0, 0, 'x' });
	badTarget({ 1, 0, 0, 0, '/', 1, 0, 0, 0, 'x' });
	badTarget({ 1, 0, 0, 0, 0x80, 1, 0, 0, 0, 'x' });
	badTarget({ 1, 0, 0, 0, 'A', 1, 0, 0, 0, 0 });
	badTarget({ 1, 0, 0, 0, 'A', 2, 0, 0, 0, 0xc0, 0x80 });
	badTarget({ 1, 0, 0, 0, 'A', 3, 0, 0, 0, 0xed, 0xa0, 0x80 });
	badTarget({ 1, 0, 0, 0, 'A', 1, 0, 0, 0, 'x', 'y' });
	badTarget({ 0xff, 0xff, 0xff, 0xff });
	badTarget({ 1, 0, 0, 0, 'A', 0xff, 0xff, 0xff, 0xff });
	LaunchBytes longId{ 129, 0, 0, 0 };
	longId.insert(longId.end(), maxId + 1, 'x');
	longId.insert(longId.end(), { 1, 0, 0, 0, 'x' });
	badTarget(longId);
	LaunchBytes longText{ 1, 0, 0, 0, 'A', 1, 0, 1, 0 };
	longText.insert(longText.end(), maxText + 1, 'x');
	badTarget(longText);
}

} // namespace
} // namespace platform::controlipc
