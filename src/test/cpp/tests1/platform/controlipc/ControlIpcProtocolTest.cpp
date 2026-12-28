/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <sakura/controlipc/ControlIpcProtocol.h>

#include <array>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace platform::controlipc {
namespace {

ControlIpcFrame MakeFrame(EControlIpcKind kind = EControlIpcKind::StorageSnapshotRequest,
	EControlIpcFlags flags = EControlIpcFlags::Request, std::uint64_t requestId = 41,
	std::uint64_t generation = 7, std::vector<std::uint8_t> payload = {})
{
	return { { kControlIpcMajorVersion, kControlIpcMinorVersion, kind, flags, requestId, generation },
		std::move(payload) };
}

std::vector<std::uint8_t> Encode(const ControlIpcFrame& frame)
{
	auto encoded = EncodeControlIpcFrame(frame);
	EXPECT_EQ(EControlIpcEncodeOutcome::Encoded, encoded.Outcome());
	return std::move(encoded).TakeBytes();
}

void SetLe16(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t value)
{
	bytes[offset] = static_cast<std::uint8_t>(value);
	bytes[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}

void SetLe32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value)
{
	for (std::size_t index = 0; index < 4; ++index) bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8));
}

TEST(ControlIpcProtocol, ProjectLaunchPreservesV1FramingAndRequiresOneTerminalReply)
{
	constexpr auto requestKind = EControlIpcKind::ProjectLaunchRequest;
	constexpr auto responseKind = EControlIpcKind::ProjectLaunchResponse;
	constexpr auto requestFlags = EControlIpcFlags::Request;
	constexpr auto replyFlags = EControlIpcFlags::Response | EControlIpcFlags::Terminal;
	const auto request = MakeFrame(requestKind, requestFlags, 41, 9, { 21, 0, 2, 0, 0, 0, 1, 2 });
	const auto response = MakeFrame(responseKind, replyFlags, 41, 9, { 21, 0, 4, 0, 0, 0, 1, 8, 0, 0 });
	const std::vector<std::uint8_t> take{
		36, 0, 0, 0, 'S', 'C', 'I', 'P', 1, 0, 0, 0, 22, 0, 1, 0,
		41, 0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, 0, 0, 0, 0,
		21, 0, 2, 0, 0, 0, 1, 2,
	};
	const std::vector<std::uint8_t> denied{
		38, 0, 0, 0, 'S', 'C', 'I', 'P', 1, 0, 0, 0, 23, 0, 6, 0,
		41, 0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, 0, 0, 0, 0,
		21, 0, 4, 0, 0, 0, 1, 8, 0, 0,
	};
	EXPECT_EQ(take, Encode(request));
	EXPECT_EQ(denied, Encode(response));
	CControlIpcFrameDecoder decoder;
	const std::span<const std::uint8_t> fragment{ take };
	EXPECT_EQ(EControlIpcDecodeOutcome::NeedMoreData, decoder.Feed(fragment.first(3)).Outcome());
	std::vector<std::uint8_t> joined(take.begin() + 3, take.end());
	joined.insert(joined.end(), denied.begin(), denied.end());
	const auto result = decoder.Feed(joined);
	ASSERT_EQ(EControlIpcDecodeOutcome::Decoded, result.Outcome());
	ASSERT_EQ(2U, result.Frames().size());
	EXPECT_EQ(requestKind, result.Frames()[0].Header().Kind());
	EXPECT_EQ(responseKind, result.Frames()[1].Header().Kind());
	EXPECT_EQ(request.Payload(), result.Frames()[0].Payload());
	EXPECT_EQ(response.Payload(), result.Frames()[1].Payload());

	const auto reject = [&](const ControlIpcFrame& frame, EControlIpcFlags flags) {
		EXPECT_EQ(EControlIpcEncodeOutcome::InvalidFlags,
			EncodeControlIpcFrame(MakeFrame(frame.Header().Kind(), flags, 41, 9, frame.Payload())).Outcome());
		auto bytes = Encode(frame);
		SetLe16(bytes, 14, static_cast<std::uint16_t>(flags));
		CControlIpcFrameDecoder refused;
		EXPECT_EQ(EControlIpcDecodeOutcome::InvalidFlags, refused.Feed(bytes).Outcome());
		EXPECT_TRUE(refused.IsFailed());
		EXPECT_EQ(EControlIpcDecodeOutcome::InvalidFlags, refused.Feed(take).Outcome());
		refused.Reset();
		EXPECT_EQ(EControlIpcDecodeOutcome::Decoded, refused.Feed(take).Outcome());
	};
	reject(request, replyFlags);
	reject(request, requestFlags | EControlIpcFlags::Terminal);
	reject(response, requestFlags);
	reject(response, EControlIpcFlags::Response);
}

TEST(ControlIpcProtocol, SenpEnvelopeAddsFixedKindsWithoutChangingVersionOneHeader)
{
	const auto request = MakeFrame(EControlIpcKind::SenpRequest, EControlIpcFlags::Request, 41, 9, { 1, 0 });
	const std::vector<std::uint8_t> golden{
		30, 0, 0, 0, 'S', 'C', 'I', 'P', 1, 0, 0, 0, 20, 0, 1, 0,
		41, 0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, 0, 0, 0, 0, 1, 0,
	};
	EXPECT_EQ(golden, Encode(request));
	CControlIpcFrameDecoder decoder;
	const auto decoded = decoder.Feed(golden);
	ASSERT_EQ(EControlIpcDecodeOutcome::Decoded, decoded.Outcome());
	ASSERT_EQ(1U, decoded.Frames().size());
	EXPECT_EQ(EControlIpcKind::SenpRequest, decoded.Frames().front().Header().Kind());
	EXPECT_EQ(request.Payload(), decoded.Frames().front().Payload());
	auto response = MakeFrame(EControlIpcKind::SenpResponse,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 41, 9, request.Payload());
	auto responseGolden = golden;
	responseGolden[12] = 21;
	responseGolden[14] = 6;
	EXPECT_EQ(responseGolden, Encode(response));
	response = MakeFrame(EControlIpcKind::SenpResponse, EControlIpcFlags::Request, 41, 9, request.Payload());
	EXPECT_EQ(EControlIpcEncodeOutcome::InvalidFlags, EncodeControlIpcFrame(response).Outcome());
	auto wrongDirection = golden;
	wrongDirection[14] = 6;
	CControlIpcFrameDecoder rejected;
	EXPECT_EQ(EControlIpcDecodeOutcome::InvalidFlags, rejected.Feed(wrongDirection).Outcome());
}

TEST(ControlIpcProtocol, EncodesVersionedLittleEndianHeaderAndDecodesFragmentedInput)
{
	const auto input = MakeFrame(EControlIpcKind::StorageApplyRequest, EControlIpcFlags::Request, 0x0102030405060708ULL,
		9, { 0xaa, 0xbb });
	const auto encoded = Encode(input);

	ASSERT_EQ(kControlIpcLengthPrefixBytes + kControlIpcHeaderBytes + 2, encoded.size());
	EXPECT_EQ(kControlIpcHeaderBytes + 2, encoded[0]);
	EXPECT_EQ(0, encoded[1]);
	EXPECT_EQ('S', encoded[4]);
	EXPECT_EQ('C', encoded[5]);
	EXPECT_EQ('I', encoded[6]);
	EXPECT_EQ('P', encoded[7]);

	CControlIpcFrameDecoder decoder;
	EXPECT_EQ(EControlIpcDecodeOutcome::NeedMoreData, decoder.Feed(std::span(encoded).first(3)).Outcome());
	EXPECT_EQ(EControlIpcDecodeOutcome::NeedMoreData, decoder.Feed(std::span(encoded).subspan(3, 11)).Outcome());
	const auto decoded = decoder.Feed(std::span(encoded).subspan(14));
	ASSERT_EQ(EControlIpcDecodeOutcome::Decoded, decoded.Outcome());
	ASSERT_EQ(1u, decoded.Frames().size());
	EXPECT_EQ(input.Header().RequestId(), decoded.Frames()[0].Header().RequestId());
	EXPECT_EQ(input.Header().Generation(), decoded.Frames()[0].Header().Generation());
	EXPECT_EQ(input.Payload(), decoded.Frames()[0].Payload());
}

TEST(ControlIpcProtocol, DecodesCoalescedFramesWithoutLosingBoundary)
{
	const auto first = Encode(MakeFrame(EControlIpcKind::Hello, EControlIpcFlags::Request, 1));
	const auto second = Encode(MakeFrame(EControlIpcKind::CancelAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 2));
	std::vector<std::uint8_t> coalesced = first;
	coalesced.insert(coalesced.end(), second.begin(), second.end());

	CControlIpcFrameDecoder decoder;
	const auto decoded = decoder.Feed(coalesced);
	ASSERT_EQ(EControlIpcDecodeOutcome::Decoded, decoded.Outcome());
	ASSERT_EQ(2u, decoded.Frames().size());
	EXPECT_EQ(EControlIpcKind::Hello, decoded.Frames()[0].Header().Kind());
	EXPECT_EQ(EControlIpcKind::CancelAck, decoded.Frames()[1].Header().Kind());
	EXPECT_EQ(2u, decoded.Frames()[1].Header().RequestId());
}

TEST(ControlIpcProtocol, InitialHelloUsesUnknownGenerationButLaterRequestsDoNot)
{
	const auto hello = Encode(MakeFrame(EControlIpcKind::Hello, EControlIpcFlags::Request, 1, 0));
	CControlIpcFrameDecoder decoder;
	const auto decoded = decoder.Feed(hello);
	ASSERT_EQ(EControlIpcDecodeOutcome::Decoded, decoded.Outcome());
	ASSERT_EQ(1u, decoded.Frames().size());
	EXPECT_EQ(0u, decoded.Frames()[0].Header().Generation());

	auto later = Encode(MakeFrame());
	for (std::size_t index = 24; index < 32; ++index) later[index] = 0;
	CControlIpcFrameDecoder staleDecoder;
	EXPECT_EQ(EControlIpcDecodeOutcome::InvalidGeneration, staleDecoder.Feed(later).Outcome());
}

TEST(ControlIpcProtocol, SameMajorHigherMinorRemainsForwardCompatible)
{
	const ControlIpcFrame frame{ { kControlIpcMajorVersion, kControlIpcMinorVersion + 7,
		EControlIpcKind::StorageSnapshotRequest, EControlIpcFlags::Request, 41, 7 }, {} };
	const auto encoded = Encode(frame);
	CControlIpcFrameDecoder decoder;
	const auto decoded = decoder.Feed(encoded);
	ASSERT_EQ(EControlIpcDecodeOutcome::Decoded, decoded.Outcome());
	ASSERT_EQ(1u, decoded.Frames().size());
	EXPECT_EQ(kControlIpcMinorVersion + 7, decoded.Frames()[0].Header().MinorVersion());
}

TEST(ControlIpcProtocol, RejectsZeroAndOversizedLengthBeforeFrameAllocation)
{
	CControlIpcFrameDecoder zero;
	const std::array<std::uint8_t, 4> zeroPrefix{};
	EXPECT_EQ(EControlIpcDecodeOutcome::ZeroLengthFrame, zero.Feed(zeroPrefix).Outcome());
	EXPECT_TRUE(zero.IsFailed());
	EXPECT_EQ(EControlIpcDecodeOutcome::ZeroLengthFrame, zero.Feed(std::span<const std::uint8_t>{}).Outcome());

	CControlIpcFrameDecoder oversize(64);
	std::array<std::uint8_t, 4> prefix{};
	prefix[0] = 65;
	EXPECT_EQ(EControlIpcDecodeOutcome::OversizeFrame, oversize.Feed(prefix).Outcome());
	EXPECT_TRUE(oversize.IsFailed());
}

TEST(ControlIpcProtocol, RejectsHostileHeaderMetadataWithExplicitTerminalOutcome)
{
	const auto valid = Encode(MakeFrame());
	// Kept private: only the constructor and the accessors below ever need to
	// touch the recorded bytes/outcome, so there is no reason for the fixture
	// to expose them as mutable public state.
	class Case {
	public:
		Case(std::vector<std::uint8_t> bytes, EControlIpcDecodeOutcome expected)
			: m_bytes(std::move(bytes)), m_expected(expected) {}
		[[nodiscard]] const std::vector<std::uint8_t>& Bytes() const noexcept { return m_bytes; }
		[[nodiscard]] EControlIpcDecodeOutcome Expected() const noexcept { return m_expected; }
	private:
		std::vector<std::uint8_t> m_bytes;
		EControlIpcDecodeOutcome m_expected;
	};
	std::vector<Case> cases;
	auto malformedMagic = valid;
	malformedMagic[4] ^= 0xff;
	cases.push_back({ std::move(malformedMagic), EControlIpcDecodeOutcome::MalformedFrame });
	auto unsupportedMajor = valid;
	SetLe16(unsupportedMajor, 8, kControlIpcMajorVersion + 1);
	cases.push_back({ std::move(unsupportedMajor), EControlIpcDecodeOutcome::UnsupportedMajorVersion });
	auto unknownKind = valid;
	SetLe16(unknownKind, 12, 0xfffe);
	cases.push_back({ std::move(unknownKind), EControlIpcDecodeOutcome::UnknownKind });
	auto unknownRequiredFlags = valid;
	SetLe16(unknownRequiredFlags, 14, 0x8001);
	cases.push_back({ std::move(unknownRequiredFlags), EControlIpcDecodeOutcome::UnknownRequiredFlags });
	auto zeroRequestId = valid;
	for (std::size_t index = 16; index < 24; ++index) zeroRequestId[index] = 0;
	cases.push_back({ std::move(zeroRequestId), EControlIpcDecodeOutcome::InvalidRequestId });
	auto zeroGeneration = valid;
	for (std::size_t index = 24; index < 32; ++index) zeroGeneration[index] = 0;
	cases.push_back({ std::move(zeroGeneration), EControlIpcDecodeOutcome::InvalidGeneration });

	for (const auto& test : cases) {
		CControlIpcFrameDecoder decoder;
		EXPECT_EQ(test.Expected(), decoder.Feed(test.Bytes()).Outcome());
		EXPECT_TRUE(decoder.IsFailed());
	}
}

TEST(ControlIpcProtocol, EncodeAllowsNonTerminalResponseButRejectsInvalidDirectionAndOversizePayload)
{
	EXPECT_EQ(EControlIpcEncodeOutcome::Encoded,
		EncodeControlIpcFrame(MakeFrame(EControlIpcKind::ProfileRequest, EControlIpcFlags::Request)).Outcome());
	EXPECT_EQ(EControlIpcEncodeOutcome::Encoded,
		EncodeControlIpcFrame(MakeFrame(EControlIpcKind::ProfileResponse,
			EControlIpcFlags::Response | EControlIpcFlags::Terminal)).Outcome());
	auto nonTerminalResponse = MakeFrame(EControlIpcKind::StorageSnapshotResponse, EControlIpcFlags::Response);
	EXPECT_EQ(EControlIpcEncodeOutcome::Encoded, EncodeControlIpcFrame(nonTerminalResponse).Outcome());
	auto invalidFlags = MakeFrame(EControlIpcKind::StorageSnapshotResponse, EControlIpcFlags::Request);
	EXPECT_EQ(EControlIpcEncodeOutcome::InvalidFlags, EncodeControlIpcFrame(invalidFlags).Outcome());
	auto nonTerminalError = MakeFrame(EControlIpcKind::Error, EControlIpcFlags::Response);
	EXPECT_EQ(EControlIpcEncodeOutcome::InvalidFlags, EncodeControlIpcFrame(nonTerminalError).Outcome());
	const ControlIpcFrame oversize{ MakeFrame().Header(),
		std::vector<std::uint8_t>(kControlIpcMaximumFrameBytes - kControlIpcHeaderBytes + 1) };
	EXPECT_EQ(EControlIpcEncodeOutcome::PayloadTooLarge, EncodeControlIpcFrame(oversize).Outcome());
}

TEST(ControlIpcProtocol, BoundedTlvAndUtf8ErrorPayloadRoundTrip)
{
	ControlIpcFields fields;
	ASSERT_TRUE(AddUtf8Field(fields, EControlIpcFieldTag::ProfileId, "default"));
	ASSERT_TRUE(AddUtf8Field(fields, EControlIpcFieldTag::Diagnostic, "configuration invalid"));
	const auto encoded = EncodeControlIpcFields(fields);
	ASSERT_TRUE(encoded);
	const auto decoded = DecodeControlIpcFields(*encoded);
	ASSERT_EQ(EControlIpcFieldDecodeOutcome::Decoded, decoded.Outcome());
	const auto profileId = GetUtf8Field(decoded.Fields(), EControlIpcFieldTag::ProfileId);
	const auto diagnostic = GetUtf8Field(decoded.Fields(), EControlIpcFieldTag::Diagnostic);
	ASSERT_TRUE(profileId);
	ASSERT_TRUE(diagnostic);
	EXPECT_EQ("default", *profileId);
	EXPECT_EQ("configuration invalid", *diagnostic);

	const ControlIpcError original{ EControlIpcTerminalStatus::GenerationMismatch, "generation is stale" };
	const auto errorPayload = EncodeControlIpcError(original);
	ASSERT_TRUE(errorPayload);
	const auto restored = DecodeControlIpcError(*errorPayload);
	ASSERT_TRUE(restored);
	EXPECT_EQ(original.Status(), restored->Status());
	EXPECT_EQ(original.Diagnostic(), restored->Diagnostic());
}

TEST(ControlIpcProtocol, RejectsMalformedTlvAndInvalidUtf8WithoutAmbiguousFallback)
{
	std::vector<std::uint8_t> truncated{ 1, 0, 2, 0, 0, 0, 'x' };
	EXPECT_EQ(EControlIpcFieldDecodeOutcome::MalformedField, DecodeControlIpcFields(truncated).Outcome());

	ControlIpcFields malformedUtf8{ { static_cast<std::uint16_t>(EControlIpcFieldTag::Diagnostic), { 0xc0, 0xaf } } };
	EControlIpcFieldDecodeOutcome failure = EControlIpcFieldDecodeOutcome::Decoded;
	EXPECT_FALSE(GetUtf8Field(malformedUtf8, EControlIpcFieldTag::Diagnostic, &failure));
	EXPECT_EQ(EControlIpcFieldDecodeOutcome::InvalidUtf8, failure);

	std::vector<std::uint8_t> malformedFrame = Encode(MakeFrame());
	SetLe32(malformedFrame, 0, kControlIpcHeaderBytes - 1);
	CControlIpcFrameDecoder decoder;
	EXPECT_EQ(EControlIpcDecodeOutcome::MalformedFrame, decoder.Feed(malformedFrame).Outcome());
}

TEST(ControlIpcProtocol, RejectsReservedAndDuplicateTlvTags)
{
	ControlIpcFields reserved{ { 0, { 'x' } } };
	EXPECT_FALSE(EncodeControlIpcFields(reserved));
	std::vector<std::uint8_t> reservedWire{ 0, 0, 0, 0, 0, 0 };
	EXPECT_EQ(EControlIpcFieldDecodeOutcome::InvalidTag, DecodeControlIpcFields(reservedWire).Outcome());

	const auto tag = static_cast<std::uint16_t>(EControlIpcFieldTag::ProfileId);
	ControlIpcFields duplicate{ { tag, { 'a' } }, { tag, { 'b' } } };
	EXPECT_FALSE(EncodeControlIpcFields(duplicate));
}

TEST(ControlIpcProtocol, ResetMakesAStickyTerminalDecoderUsableForANewConnection)
{
	CControlIpcFrameDecoder decoder(64);
	const std::array<std::uint8_t, 4> oversizePrefix{ 65, 0, 0, 0 };
	EXPECT_EQ(EControlIpcDecodeOutcome::OversizeFrame, decoder.Feed(oversizePrefix).Outcome());
	decoder.Reset();
	EXPECT_FALSE(decoder.IsFailed());
	const auto decoded = decoder.Feed(Encode(MakeFrame()));
	EXPECT_EQ(EControlIpcDecodeOutcome::Decoded, decoded.Outcome());
	ASSERT_EQ(1u, decoded.Frames().size());
}

TEST(ControlIpcProtocol, RejectsMoreThanMaximumTlvFieldCount)
{
	std::vector<std::uint8_t> bytes;
	bytes.reserve((kControlIpcMaximumFieldCount + 1) * 6);
	for (std::size_t index = 0; index <= kControlIpcMaximumFieldCount; ++index) {
		bytes.push_back(1);
		bytes.push_back(0);
		bytes.insert(bytes.end(), { 0, 0, 0, 0 });
	}
	EXPECT_EQ(EControlIpcFieldDecodeOutcome::TooManyFields, DecodeControlIpcFields(bytes).Outcome());
}

} // namespace
} // namespace platform::controlipc
