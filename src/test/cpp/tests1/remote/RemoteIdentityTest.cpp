/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "remote/identity/RemoteIdentity.h"

#include <cstdint>
#include <limits>
#include <string>

namespace remote {
namespace {

using Json = RemoteObject::mapped_type;

RemoteSessionSnapshot ReadyProject()
{
	RemoteSessionSnapshot snapshot;
	snapshot.state = RemoteSessionState::Ready;
	snapshot.epoch = 7;
	snapshot.options = { RemoteKind::Wsl, L"Ubuntu-24.04", L"/home/dev/My App" };
	snapshot.canonicalPath = snapshot.options.workspace;
	snapshot.sessionId = std::wstring(64, L'c');
	snapshot.hello = {
		{ L"user", Json(std::wstring(L"dev")) },
		{ L"uid", Json(std::int64_t{ 1000 }) },
		{ L"machineId", Json(std::wstring(64, L'a')) },
		{ L"sessionId", Json(snapshot.sessionId) },
	};
	snapshot.folder = {
		{ L"path", Json(snapshot.canonicalPath) },
		{ L"device", Json(std::int64_t{ 32 }) },
		{ L"inode", Json(std::int64_t{ 12345 }) },
		{ L"version", Json(std::wstring(64, L'b')) },
	};
	return snapshot;
}

TEST(RemoteIdentity, AuthorityAcceptsOnlyTheSameSingleTargetAsBootstrap)
{
	for (const auto kind : { RemoteKind::Wsl, RemoteKind::Ssh }) {
		EXPECT_TRUE(IsValidRemoteTarget(kind, L"Dev_1.test-2"));
		EXPECT_TRUE(IsValidRemoteTarget(kind, std::wstring(255, L'x')));
		EXPECT_FALSE(IsValidRemoteTarget(kind, std::wstring(256, L'x')));
		EXPECT_FALSE(IsValidRemoteTarget(kind, std::wstring(L"host\0alias", 10)));
		for (const auto* invalid : { L"", L".", L"..", L"-oProxyCommand", L".alias", L"user@host",
			L"host:22", L"host/path", L"host\\path", L"host+other", L"name%2F", L"name?x", L"name#x",
			L"host\n", L"host suffix", L"\u00e9" }) {
			EXPECT_FALSE(IsValidRemoteTarget(kind, invalid)) << invalid;
			EXPECT_FALSE(RemoteFileUri({ kind, invalid, L"/" })) << invalid;
		}
	}
	EXPECT_FALSE(IsValidRemoteTarget(static_cast<RemoteKind>(77), L"host"));
}

TEST(RemoteIdentity, UriPreservesLinuxSpellingAndEscapesDecodedNamesExactlyOnce)
{
	auto options = ReadyProject().options;
	const auto uri = RemoteFileUri(options, L"src/\u65e5 #?%2f\\.txt.");
	ASSERT_TRUE(uri);
	EXPECT_EQ(uri->ToString(),
		L"vscode-remote://wsl+Ubuntu-24.04/home/dev/My%20App/src/%E6%97%A5%20%23%3F%252f%5C.txt.");
	EXPECT_FALSE(uri->Query());
	EXPECT_FALSE(uri->Fragment());
	EXPECT_FALSE(uri->ToWindowsPath());
	const auto roundtrip = platform::uri::Uri::Parse(uri->ToString());
	ASSERT_TRUE(roundtrip);
	EXPECT_EQ(roundtrip.Value()->Path(), L"/home/dev/My App/src/\u65e5 #?%2f\\.txt.");

	options.kind = RemoteKind::Ssh;
	options.target = L"Prod";
	options.workspace = L"/";
	const auto root = RemoteFileUri(options);
	const auto upper = RemoteFileUri(options, L"C:/File");
	const auto lower = RemoteFileUri(options, L"c:/File");
	ASSERT_TRUE(root && upper && lower);
	EXPECT_EQ(root->ToString(), L"vscode-remote://ssh-remote+Prod/");
	EXPECT_EQ(upper->ToString(), L"vscode-remote://ssh-remote+Prod/C:/File");
	EXPECT_NE(upper->ToString(), lower->ToString());
}

TEST(RemoteIdentity, WorkspaceRelativePathDecodesCanonicalLinuxFileNamesExactlyOnce)
{
	auto options = ReadyProject().options;
	for (const auto kind : { RemoteKind::Wsl, RemoteKind::Ssh }) {
		options.kind = kind;
		for (const auto* workspace : { L"/", L"/home/dev/My App", L"/work/%2F #\u65e5\\" }) {
			options.workspace = workspace;
			const auto root = RemoteFileUri(options);
			ASSERT_TRUE(root);
			EXPECT_FALSE(RemoteWorkspaceRelativePath(options, root->ToString()));
			for (const auto* file : { L"a", L"A", L"C:/File", L"C:\\File", L"dir/..\\name",
				L"src/\u65e5 \U0001f338#?%2f\\.txt.", L"percent/%2e%2e/%23/%2F/%00" }) {
				const auto uri = RemoteFileUri(options, file);
				ASSERT_TRUE(uri);
				const auto relative = RemoteWorkspaceRelativePath(options, uri->ToString());
				ASSERT_TRUE(relative);
				EXPECT_EQ(file, *relative);
			}
		}
	}
}

TEST(RemoteIdentity, WorkspaceRelativePathRejectsWrongOwnerAndAllNoncanonicalSpelling)
{
	const auto options = ReadyProject().options;
	const std::wstring prefix = L"vscode-remote://wsl+Ubuntu-24.04/home/dev/My%20App/";
	for (const auto* invalid : { L"", L"C:\\main.cpp", L"file:///home/dev/My%20App/a",
		L"vscode-remote://ssh-remote+Ubuntu-24.04/home/dev/My%20App/a",
		L"vscode-remote://wsl+ubuntu-24.04/home/dev/My%20App/a",
		L"vscode-remote://wsl+Ubuntu-24.04/home/dev/my%20app/a",
		L"vscode-remote://wsl+Ubuntu-24.04/home/dev/My%20App2/a",
		L"vscode-remote://wsl+Ubuntu-24.04/home/dev/My%20App%2Fa",
		L"vscode-remote://wsl+Ubuntu-24.04/home/dev/My App/a",
		L"VSCODE-REMOTE://wsl+Ubuntu-24.04/home/dev/My%20App/a" }) {
		EXPECT_FALSE(RemoteWorkspaceRelativePath(options, invalid)) << invalid;
	}
	for (const auto* suffix : { L"", L"/a", L".", L"..", L"../b", L"a/../b", L"a/./b", L"a//b", L"a/",
		L"a?", L"a#", L"a?x", L"a#x", L"%2e%2e/b", L"a%2Fb", L"a%2fb", L"%61", L"raw\\path",
		L"%5c", L"%00", L"%0A", L"%ff", L"%", L".sakura-write-0123456789abcdef0123456789abcdef.tmp" }) {
		EXPECT_FALSE(RemoteWorkspaceRelativePath(options, prefix + suffix)) << suffix;
	}
	EXPECT_FALSE(RemoteWorkspaceRelativePath(options, prefix + std::wstring(256, L'a')));
	EXPECT_FALSE(RemoteWorkspaceRelativePath(options, prefix + std::wstring(13000, L'a')));
	EXPECT_FALSE(RemoteWorkspaceRelativePath({ RemoteKind::Wsl, L"Ubuntu-24.04", L"/home/../dev" }, prefix + L"a"));
}

TEST(RemoteIdentity, InvalidNamesCannotEscapeOrAliasTheWorkspace)
{
	auto options = ReadyProject().options;
	EXPECT_TRUE(IsRemoteWorkspaceValid(L"/"));
	EXPECT_FALSE(IsRemoteWorkspaceValid(std::wstring(L"/a\0b", 4)));
	EXPECT_FALSE(IsRemoteWorkspaceValid(L"/app\n"));
	for (const auto* invalid : { L"/etc/passwd", L".", L"..", L"a/.", L"../b", L"a/../b",
		L"a//b", L"a/", L"a\nb", L".sakura-write-0123456789abcdef0123456789abcdef.tmp" }) {
		EXPECT_FALSE(RemoteFileUri(options, invalid)) << invalid;
	}
	EXPECT_FALSE(RemoteFileUri(options, std::wstring(L"a\0b", 3)));
	EXPECT_FALSE(RemoteFileUri(options, std::wstring(1, static_cast<wchar_t>(0xd800))));
	EXPECT_TRUE(RemoteFileUri(options, std::wstring(85, L'\u65e5')));
	EXPECT_FALSE(RemoteFileUri(options, std::wstring(86, L'\u65e5')));
	std::wstring longest(255, L'x');
	for (int i = 1; i < 16; ++i) longest += L"/" + std::wstring(255, L'x');
	EXPECT_TRUE(RemoteFileUri(options, longest));
	EXPECT_FALSE(RemoteFileUri(options, longest + L"/x"));
	for (const auto* invalid : { L"", L"relative", L"C:\\src", L"//host/home", L"/src/",
		L"/src/../other", L"/src//app", L"/./src" }) {
		options.workspace = invalid;
		EXPECT_FALSE(IsRemoteWorkspaceValid(options.workspace)) << invalid;
		EXPECT_FALSE(RemoteFileUri(options)) << invalid;
	}
}

TEST(RemoteIdentity, OnlyReadyWithVerifiedRootAndStableMachineCanBeSaved)
{
	auto snapshot = ReadyProject();
	for (const auto state : { RemoteSessionState::Disconnected, RemoteSessionState::Connecting,
		RemoteSessionState::Bootstrapping, RemoteSessionState::Failed, RemoteSessionState::Closing }) {
		snapshot.state = state;
		EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
	}
	snapshot = ReadyProject();
	snapshot.browsing = true;
	EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
	snapshot.browsing = false;
	snapshot.canonicalPath = L"/home/dev/another";
	EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
	snapshot.options.workspace = snapshot.canonicalPath;
	EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
	snapshot = ReadyProject();
	for (const auto& invalid : { std::wstring(), std::wstring(64, L'0'), std::wstring(63, L'a'),
		std::wstring(64, L'g'), std::wstring(64, L'A') }) {
		snapshot.hello[L"machineId"] = Json(invalid);
		EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
	}
	snapshot.hello.erase(L"machineId");
	snapshot.hello[L"hostname"] = Json(std::wstring(L"Ubuntu-24.04"));
	EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
}

TEST(RemoteIdentity, MissingAndWronglyTypedBindingDataFailClosed)
{
	for (const auto* key : { L"uid", L"user", L"machineId" }) {
		auto snapshot = ReadyProject();
		snapshot.hello.erase(key);
		EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
		snapshot.hello[key] = Json(true);
		EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
	}
	for (const auto* key : { L"path", L"device", L"inode" }) {
		auto snapshot = ReadyProject();
		snapshot.folder.erase(key);
		EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
		snapshot.folder[key] = Json(100.0);
		EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
	}
	auto snapshot = ReadyProject();
	for (const auto* invalid : { L"", L"  ", L"dev\n", L"a:b", L"user/other" }) {
		snapshot.hello[L"user"] = Json(std::wstring(invalid));
		EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
	}
	snapshot = ReadyProject();
	snapshot.hello[L"uid"] = Json(std::int64_t{ 0 });
	EXPECT_TRUE(BuildRemoteProjectIdentity(snapshot));
	snapshot.hello[L"uid"] = Json(std::int64_t{ -1 });
	EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
	snapshot.hello[L"uid"] = Json(std::int64_t{ 4294967295LL });
	EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
}

TEST(RemoteIdentity, RootEvidencePreservesUnsignedInodesWithoutRoundingOrOverflow)
{
	auto snapshot = ReadyProject();
	snapshot.folder[L"inode"] = Json(std::wstring(L"18446744073709551615"));
	snapshot.folder[L"device"] = Json(std::wstring(L"9223372036854775808"));
	const auto binding = BuildRemoteProjectIdentity(snapshot);
	ASSERT_TRUE(binding);
	EXPECT_EQ(binding->inode, (std::numeric_limits<std::uint64_t>::max)());
	EXPECT_EQ(binding->device, std::uint64_t{ 1 } << 63);
	for (const auto* bad : { L"", L"0", L"-1", L"+1", L"001", L"1e10", L"18446744073709551616",
		L"1844674407370955161a", L"123456789012345678901" }) {
		snapshot.folder[L"inode"] = Json(std::wstring(bad));
		EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot)) << bad;
	}
	snapshot.folder[L"inode"] = Json(std::int64_t{ 0 });
	EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
	snapshot.folder[L"inode"] = Json(std::int64_t{ -1 });
	EXPECT_FALSE(BuildRemoteProjectIdentity(snapshot));
}

TEST(RemoteIdentity, ExplicitReconnectRequiresEveryBindingFieldButIgnoresSessionTokens)
{
	const auto original = ReadyProject();
	const auto saved = BuildRemoteProjectIdentity(original);
	ASSERT_TRUE(saved);
	EXPECT_EQ(saved->uri, L"vscode-remote://wsl+Ubuntu-24.04/home/dev/My%20App");
	auto current = original;
	++current.epoch;
	current.sessionId = std::wstring(64, L'd');
	current.hello[L"sessionId"] = Json(current.sessionId);
	current.folder[L"version"] = Json(std::wstring(64, L'e'));
	EXPECT_TRUE(MatchesRemoteReconnect(*saved, current));

	const auto reject = [&](auto change) {
		auto candidate = original;
		change(candidate);
		EXPECT_FALSE(MatchesRemoteReconnect(*saved, candidate));
	};
	reject([](auto& s) { s.state = RemoteSessionState::Failed; });
	reject([](auto& s) { s.browsing = true; });
	reject([](auto& s) { s.options.kind = RemoteKind::Ssh; });
	reject([](auto& s) { s.options.target = L"ubuntu-24.04"; });
	reject([](auto& s) {
		s.options.workspace = s.canonicalPath = L"/home/dev/my app";
		s.folder[L"path"] = Json(s.canonicalPath);
	});
	reject([](auto& s) { s.hello[L"user"] = Json(std::wstring(L"Dev")); });
	reject([](auto& s) { s.hello[L"uid"] = Json(std::int64_t{ 1001 }); });
	reject([](auto& s) { s.hello[L"machineId"] = Json(std::wstring(64, L'f')); });
	reject([](auto& s) { s.hello.erase(L"machineId"); });
	reject([](auto& s) { s.folder[L"device"] = Json(std::int64_t{ 33 }); });
	reject([](auto& s) { s.folder[L"inode"] = Json(std::int64_t{ 12346 }); });
	auto tampered = *saved;
	tampered.uri += L"/other";
	EXPECT_FALSE(MatchesRemoteReconnect(tampered, original));
}

} // namespace
} // namespace remote
