/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <sakura/controlipc/ControlIpcSecurity.h>
#include <sakura/controlipc/ControlPlatformEndpoint.h>

#include <filesystem>
#include <limits>
#include <string>

namespace platform::controlipc {
namespace {

constexpr char kProfileAuthorityId[] = "0123456789abcdef0123456789abcdef";

std::filesystem::path UniqueProfilePath()
{
	return std::filesystem::temp_directory_path() /
		("sakura-controlipc-endpoint-" + std::to_string(::GetCurrentProcessId()) + "-" +
			std::to_string(::GetTickCount64()));
}

ControlPlatformEndpointSnapshot Snapshot(const CControlPlatformEndpoint& endpoint, std::uint64_t generation,
	ControlPlatformEndpointLifecycle lifecycle = ControlPlatformEndpointLifecycle::Accepting,
	std::uint32_t processId = ::GetCurrentProcessId())
{
	return { processId, generation, lifecycle, endpoint.ProfileHash(), BuildControlPipeName(endpoint.ProfileHash()),
		kProfileAuthorityId };
}

ControlPlatformEndpointSnapshot MismatchedPipe(const CControlPlatformEndpoint& endpoint, std::uint64_t generation)
{
	return { ::GetCurrentProcessId(), generation, ControlPlatformEndpointLifecycle::Accepting,
		endpoint.ProfileHash(), BuildControlPipeName(endpoint.ProfileHash()) + L"-unexpected", kProfileAuthorityId };
}

} // namespace

TEST(ControlPlatformEndpoint, ReaderObtainsAConsistentLiveSnapshotAndHonorsMinimumGeneration)
{
	const auto profile = UniqueProfilePath();
	CControlPlatformEndpoint control;
	CControlPlatformEndpoint editor;
	std::wstring diagnostic;
	ASSERT_TRUE(control.CreateForControl(profile, diagnostic)) << diagnostic.c_str();
	ASSERT_TRUE(editor.OpenForEditor(profile, diagnostic)) << diagnostic.c_str();
	const auto starting = Snapshot(control, 8, ControlPlatformEndpointLifecycle::Starting);
	ASSERT_TRUE(control.Publish(starting, diagnostic)) << diagnostic.c_str();
	EXPECT_FALSE(editor.Read({ .minimumGeneration = 0, .requireLiveControlProcess = true }).has_value());
	ASSERT_TRUE(control.Publish(Snapshot(control, 9), diagnostic)) << diagnostic.c_str();

	const auto snapshot = editor.Read({ .minimumGeneration = 9, .requireLiveControlProcess = true });
	ASSERT_TRUE(snapshot.has_value());
	EXPECT_EQ(::GetCurrentProcessId(), snapshot->ControlProcessId());
	EXPECT_EQ(9u, snapshot->Generation());
	EXPECT_EQ(ControlPlatformEndpointLifecycle::Accepting, snapshot->Lifecycle());
	EXPECT_EQ(kProfileAuthorityId, snapshot->ProfileId());
	EXPECT_EQ(control.ProfileHash(), snapshot->ProfileHash());
	EXPECT_EQ(BuildControlPipeName(control.ProfileHash()), snapshot->PipeName());
	EXPECT_FALSE(editor.Read({ .minimumGeneration = 10, .requireLiveControlProcess = true }).has_value());

	// A failed replacement closes the previous view rather than returning
	// a stale live descriptor. Reopening the original identity is still safe.
	const auto absent = profile / L"absent";
	EXPECT_EQ(EControlPlatformEndpointDiscoveryDisposition::NotPublished,
		editor.OpenForEditorDetailed(absent).Disposition());
	EXPECT_EQ(EControlPlatformEndpointDiscoveryDisposition::Closed, editor.ReadDetailed().Disposition());
	EXPECT_TRUE(editor.ProfileHash().empty());
	EXPECT_TRUE(editor.MappingName().empty());
	editor.Close();
	ASSERT_TRUE(editor.OpenForEditor(profile, diagnostic)) << diagnostic.c_str();
	ASSERT_TRUE(editor.Read({ .minimumGeneration = 9 }).has_value());
	EXPECT_FALSE(editor.Publish(Snapshot(control, 10), diagnostic));
	const auto stopping = Snapshot(control, 10, ControlPlatformEndpointLifecycle::Stopping);
	EXPECT_TRUE(control.Publish(stopping, diagnostic)) << diagnostic.c_str();
	EXPECT_FALSE(editor.Read({ .minimumGeneration = 0, .requireLiveControlProcess = true }).has_value());
	const auto stopped = Snapshot(control, 11, ControlPlatformEndpointLifecycle::Stopped);
	EXPECT_TRUE(control.Publish(stopped, diagnostic)) << diagnostic.c_str();
	EXPECT_FALSE(editor.Read({ .minimumGeneration = 0, .requireLiveControlProcess = true }).has_value());
}

TEST(ControlPlatformEndpoint, PublishesOnlyCanonicalAuthorityIdentityAndReaderRejectsMutatedIdentity)
{
	const auto profile = UniqueProfilePath();
	CControlPlatformEndpoint control;
	CControlPlatformEndpoint editor;
	std::wstring diagnostic;
	ASSERT_TRUE(control.CreateForControl(profile, diagnostic)) << diagnostic.c_str();
	ASSERT_TRUE(editor.OpenForEditor(profile, diagnostic)) << diagnostic.c_str();

	const auto valid = Snapshot(control, 1);
	EXPECT_TRUE(control.Publish(valid, diagnostic)) << diagnostic.c_str();
	const auto roundTrip = editor.Read({ .minimumGeneration = 1, .requireLiveControlProcess = true });
	ASSERT_TRUE(roundTrip.has_value());
	EXPECT_EQ(kProfileAuthorityId, roundTrip->ProfileId());

	const auto withAuthority = [&](std::string id) {
		return ControlPlatformEndpointSnapshot{ valid.ControlProcessId(), valid.Generation(), valid.Lifecycle(),
			valid.ProfileHash(), valid.PipeName(), std::move(id) };
	};
	EXPECT_FALSE(control.Publish(withAuthority({}), diagnostic));
	auto malformed = valid.ProfileId();
	malformed[0] = 'A';
	EXPECT_FALSE(control.Publish(withAuthority(std::move(malformed)), diagnostic));
	EXPECT_FALSE(control.Publish(withAuthority(valid.ProfileId() + '0'), diagnostic));

	// Failed publications leave the last complete authority visible.
	const auto retained = editor.Read();
	ASSERT_TRUE(retained);
	EXPECT_TRUE(retained->MatchesAuthority(kProfileAuthorityId));
	auto invalidLastDigit = valid.ProfileId();
	invalidLastDigit.back() = 'g';
	const auto mutated = withAuthority(std::move(invalidLastDigit));
	EXPECT_FALSE(CControlPlatformEndpoint::IsSnapshotUsable(mutated, control.ProfileHash(),
		{ .minimumGeneration = 1, .requireLiveControlProcess = true }));
}

TEST(ControlPlatformEndpoint, RejectsInvalidWriterSnapshotAndUntrustedReaderSnapshot)
{
	const auto profile = UniqueProfilePath();
	CControlPlatformEndpoint control;
	std::wstring diagnostic;
	ASSERT_TRUE(control.CreateForControl(profile, diagnostic)) << diagnostic.c_str();
	const auto invalid = MismatchedPipe(control, 1);
	EXPECT_FALSE(control.Publish(invalid, diagnostic));

	const auto valid = Snapshot(control, 2);
	EXPECT_TRUE(CControlPlatformEndpoint::IsSnapshotUsable(valid, control.ProfileHash(),
		{ .minimumGeneration = 2, .requireLiveControlProcess = true }));
	EXPECT_FALSE(CControlPlatformEndpoint::IsSnapshotUsable(valid, control.ProfileHash(),
		{ .minimumGeneration = 3, .requireLiveControlProcess = false }));

	const auto stale = Snapshot(control, valid.Generation(), valid.Lifecycle(),
		(std::numeric_limits<std::uint32_t>::max)());
	EXPECT_FALSE(CControlPlatformEndpoint::IsSnapshotUsable(stale, control.ProfileHash(),
		{ .minimumGeneration = 0, .requireLiveControlProcess = true }));
	EXPECT_TRUE(CControlPlatformEndpoint::IsSnapshotUsable(stale, control.ProfileHash(),
		{ .minimumGeneration = 0, .requireLiveControlProcess = false }));

	const auto stopping = Snapshot(control, valid.Generation(), ControlPlatformEndpointLifecycle::Stopping);
	EXPECT_FALSE(CControlPlatformEndpoint::IsSnapshotUsable(stopping, control.ProfileHash(),
		{ .minimumGeneration = 0, .requireLiveControlProcess = false }));
}

TEST(ControlPlatformEndpoint, ClassifiesSnapshotReadinessWithoutCollapsingFailureModes)
{
	const auto profile = UniqueProfilePath();
	CControlPlatformEndpoint control;
	std::wstring diagnostic;
	ASSERT_TRUE(control.CreateForControl(profile, diagnostic)) << diagnostic.c_str();
	const auto accepting = Snapshot(control, 8);
	const ControlPlatformEndpointReadRequirements requirements{ .minimumGeneration = 8, .requireLiveControlProcess = true };

	EXPECT_EQ(EControlPlatformEndpointDiscoveryDisposition::Discovered,
		CControlPlatformEndpoint::ClassifySnapshot(accepting, control.ProfileHash(), requirements));
	const auto starting = Snapshot(control, accepting.Generation(), ControlPlatformEndpointLifecycle::Starting);
	EXPECT_EQ(EControlPlatformEndpointDiscoveryDisposition::NotAccepting,
		CControlPlatformEndpoint::ClassifySnapshot(starting, control.ProfileHash(), requirements));
	EXPECT_EQ(EControlPlatformEndpointDiscoveryDisposition::DeadOrStale,
		CControlPlatformEndpoint::ClassifySnapshot(accepting, control.ProfileHash(), { .minimumGeneration = 9, .requireLiveControlProcess = true }));
	const auto dead = Snapshot(control, accepting.Generation(), accepting.Lifecycle(),
		(std::numeric_limits<std::uint32_t>::max)());
	EXPECT_EQ(EControlPlatformEndpointDiscoveryDisposition::DeadOrStale,
		CControlPlatformEndpoint::ClassifySnapshot(dead, control.ProfileHash(), requirements));
	const auto malformed = MismatchedPipe(control, accepting.Generation());
	EXPECT_EQ(EControlPlatformEndpointDiscoveryDisposition::UnsupportedOrMalformedAbi,
		CControlPlatformEndpoint::ClassifySnapshot(malformed, control.ProfileHash(), requirements));
}

} // namespace platform::controlipc
