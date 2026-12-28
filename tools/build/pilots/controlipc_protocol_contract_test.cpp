/*! @file */
/*
    Copyright (C) 2026, Sakura Editor Organization

    SPDX-License-Identifier: Zlib
*/

#include <sakura/controlipc/ControlIpcProtocol.h>

#include "controlipc_protocol_fixture_vectors.h"

#if __has_include("platform/controlipc/ControlIpcProtocol.h") || __has_include("ControlIpcProtocol.h")
#error "sakura_controlipc_protocol_tests consumer can reach the provider private protocol header"
#endif

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace platform::controlipc;

ControlIpcFrame HelloFrame()
{
	return { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::Hello,
		EControlIpcFlags::Request, 1, 0 }, {} };
}

ControlIpcFrame CancelAckFrame()
{
	return { { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::CancelAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 2, 7 }, {} };
}

std::vector<std::uint8_t> ExpectedHelloBytes()
{
	return { controlipc_protocol_fixture::kHelloRequestV1Frame.begin(),
		controlipc_protocol_fixture::kHelloRequestV1Frame.end() };
}

std::vector<std::uint8_t> ExpectedCancelAckBytes()
{
	return { controlipc_protocol_fixture::kCancelTerminalResponseV1Frame.begin(),
		controlipc_protocol_fixture::kCancelTerminalResponseV1Frame.end() };
}

std::vector<std::uint8_t> Encode(const ControlIpcFrame& frame)
{
	auto result = EncodeControlIpcFrame(frame);
	if (result.Outcome() != EControlIpcEncodeOutcome::Encoded) return {};
	return std::move(result).TakeBytes();
}

bool CanonicalFixtureFramesMatch()
{
	return Encode(HelloFrame()) == ExpectedHelloBytes()
		&& Encode(CancelAckFrame()) == ExpectedCancelAckBytes();
}

bool FragmentedAndCoalescedDecodePreservesFrames()
{
	const auto first = Encode(HelloFrame());
	const auto second = Encode(CancelAckFrame());
	std::vector<std::uint8_t> combined = first;
	combined.insert(combined.end(), second.begin(), second.end());

	CControlIpcFrameDecoder decoder;
	if (decoder.Feed(std::span<const std::uint8_t>(combined).first(2)).Outcome() != EControlIpcDecodeOutcome::NeedMoreData) return false;
	const auto decoded = decoder.Feed(std::span<const std::uint8_t>(combined).subspan(2));
	return decoded.Outcome() == EControlIpcDecodeOutcome::Decoded
		&& decoded.Frames().size() == 2
		&& decoded.Frames()[0].Header().Kind() == EControlIpcKind::Hello
		&& decoded.Frames()[1].Header().Kind() == EControlIpcKind::CancelAck
		&& decoded.Frames()[1].Header().Generation() == 7;
}

bool MinorVersionAndUtf8FieldsRemainCompatible()
{
	const ControlIpcFrame frame{ { kControlIpcMajorVersion, kControlIpcMinorVersion + 3, EControlIpcKind::CancelAck,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, 2, 7 }, {} };
	const auto encoded = Encode(frame);
	CControlIpcFrameDecoder decoder;
	const auto decoded = decoder.Feed(encoded);
	if (decoded.Outcome() != EControlIpcDecodeOutcome::Decoded || decoded.Frames().size() != 1
		|| decoded.Frames()[0].Header().MinorVersion() != kControlIpcMinorVersion + 3) return false;

	ControlIpcFields fields;
	if (!AddUtf8Field(fields, EControlIpcFieldTag::Diagnostic, "protocol fixture")) return false;
	const auto fieldBytes = EncodeControlIpcFields(fields);
	if (!fieldBytes) return false;
	const auto restored = DecodeControlIpcFields(*fieldBytes);
	const auto diagnostic = GetUtf8Field(restored.Fields(), EControlIpcFieldTag::Diagnostic);
	return restored.Outcome() == EControlIpcFieldDecodeOutcome::Decoded && diagnostic && *diagnostic == "protocol fixture";
}

bool InvalidDirectionIsRejectedBeforeTransport()
{
	const ControlIpcFrame invalid{ { kControlIpcMajorVersion, kControlIpcMinorVersion, EControlIpcKind::CancelAck,
		EControlIpcFlags::Request, 2, 7 }, {} };
	return EncodeControlIpcFrame(invalid).Outcome() == EControlIpcEncodeOutcome::InvalidFlags;
}

bool StickyFailureHasExplicitResetTerminal()
{
	CControlIpcFrameDecoder decoder(64);
	const std::array<std::uint8_t, 4> oversize{ 65, 0, 0, 0 };
	if (decoder.Feed(oversize).Outcome() != EControlIpcDecodeOutcome::OversizeFrame || !decoder.IsFailed()) return false;
	if (decoder.Feed(Encode(HelloFrame())).Outcome() != EControlIpcDecodeOutcome::OversizeFrame) return false;
	decoder.Reset();
	const auto decoded = decoder.Feed(Encode(HelloFrame()));
	return decoded.Outcome() == EControlIpcDecodeOutcome::Decoded && decoded.Frames().size() == 1 && !decoder.IsFailed();
}

constexpr std::array kTestNames{
	std::string_view{ "CanonicalFixtureFramesMatch" },
	std::string_view{ "FragmentedAndCoalescedDecodePreservesFrames" },
	std::string_view{ "MinorVersionAndUtf8FieldsRemainCompatible" },
	std::string_view{ "InvalidDirectionIsRejectedBeforeTransport" },
	std::string_view{ "StickyFailureHasExplicitResetTerminal" },
};

constexpr std::array<bool (*)(), 5> kTestRunners{
	CanonicalFixtureFramesMatch,
	FragmentedAndCoalescedDecodePreservesFrames,
	MinorVersionAndUtf8FieldsRemainCompatible,
	InvalidDirectionIsRejectedBeforeTransport,
	StickyFailureHasExplicitResetTerminal,
};

bool Matches(std::string_view fullName, std::string_view filter)
{
	if (filter.empty() || filter == "*") return true;
	const auto star = filter.find('*');
	if (star == std::string_view::npos) return fullName == filter;
	const auto prefix = filter.substr(0, star);
	const auto suffix = filter.substr(star + 1);
	return fullName.starts_with(prefix) && fullName.ends_with(suffix)
		&& fullName.size() >= prefix.size() + suffix.size();
}

} // namespace

int main(int argc, char** argv)
{
	std::string_view filter = "ControlIpcProtocol.*";
	for (int index = 1; index < argc; ++index) {
		const std::string_view argument = argv[index];
		if (argument == "--gtest_list_tests") {
			std::cout << "ControlIpcProtocol.\n";
			for (const auto name : kTestNames) std::cout << "  " << name << '\n';
			return 0;
		}
		constexpr std::string_view prefix = "--gtest_filter=";
		if (argument.starts_with(prefix)) filter = argument.substr(prefix.size());
	}

	int selected = 0;
	int failed = 0;
	for (std::size_t index = 0; index < kTestNames.size(); ++index) {
		const std::string fullName = "ControlIpcProtocol." + std::string(kTestNames[index]);
		if (!Matches(fullName, filter)) continue;
		++selected;
		const bool passed = kTestRunners[index]();
		std::cout << (passed ? "[       OK ] " : "[  FAILED  ] ") << fullName << '\n';
		if (!passed) ++failed;
	}
	std::cout << "[==========] " << selected << " tests ran; " << failed << " failed.\n";
	return failed == 0 && selected > 0 ? 0 : 1;
}
