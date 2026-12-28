/*! @file @brief Tests for scoped integrated-terminal child environments. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "StdAfx.h"

#include "terminal/session/TerminalEnvironment.h"

#include <gtest/gtest.h>

#include <cwchar>
#include <span>
#include <string>
#include <vector>

namespace terminal {
namespace {

std::vector<std::wstring> DecodeBlock( const std::vector<wchar_t>& block )
{
	std::vector<std::wstring> entries;
	for( const wchar_t* entry = block.data(); entry < block.data() + block.size() && *entry != L'\0';
		entry += std::wcslen(entry) + 1 ) entries.emplace_back(entry);
	return entries;
}

const std::wstring* FindBlockEntry( const std::vector<std::wstring>& entries, std::wstring_view name )
{
	for( const auto& entry : entries ) {
		const auto separator = entry.find(L'=');
		if( separator == std::wstring::npos ) continue;
		if( entry.substr(0, separator) == name ) return &entry;
	}
	return nullptr;
}

TEST(TerminalEnvironment, PreparingOneChildPreservesTheOriginalProfile)
{
	TerminalLaunchOptions profile{ L"shell.exe", { L"-NoLogo" }, {}, { 0, 40 } };
	profile.OverrideEnvironment({ L"SCOPE", L"profile" });
	auto child = profile;
	child.PrepareContext(L"C:\\project");
	child.SetCommand(L"runner.exe", { L"--file", L"input" });
	child.AppendEnvironment({ { L"UNSET", std::nullopt } });
	child.PrependChildPath(L"C:\\tools");

	EXPECT_EQ(L"shell.exe", profile.ExecutablePath());
	EXPECT_EQ((std::vector<std::wstring>{ L"-NoLogo" }), profile.Arguments());
	EXPECT_TRUE(profile.WorkingDirectory().empty());
	EXPECT_EQ(0, profile.InitialSize().Columns());
	EXPECT_EQ(1u, profile.EnvironmentOverrides().size());
	EXPECT_TRUE(profile.PrependPathDirectories().empty());
	EXPECT_EQ(L"runner.exe", child.ExecutablePath());
	EXPECT_EQ((std::vector<std::wstring>{ L"--file", L"input" }), child.Arguments());
	EXPECT_EQ(L"C:\\project", child.WorkingDirectory());
	EXPECT_EQ(1, child.InitialSize().Columns());
	EXPECT_EQ(40, child.InitialSize().Rows());
	ASSERT_EQ(2u, child.EnvironmentOverrides().size());
	EXPECT_EQ(L"SCOPE", child.EnvironmentOverrides()[0].Name());
	EXPECT_EQ(L"UNSET", child.EnvironmentOverrides()[1].Name());
	EXPECT_FALSE(child.EnvironmentOverrides()[1].Value());
	EXPECT_EQ((std::vector<std::wstring>{ L"C:\\tools" }), child.PrependPathDirectories());
}

TEST(TerminalEnvironment, AppliesOverridesAndScopedPathWithoutMutatingInputs)
{
	const std::vector<std::wstring> inherited{
		L"NO_COLOR=1", L"PATH=C:\\Windows\\System32", L"TERM=dumb", L"UNCHANGED=value"
	};
	TerminalLaunchOptions options;
	options.ReplaceEnvironment({
		{ L"SAKURA_HARNESS_PIPE", L"\\\\.\\pipe\\sakura-harness-test" },
		{ L"UNCHANGED", std::nullopt },
	});
	options.PrependChildPath(L"C:\\Program Files\\Sakura Editor\\terminal-tools");

	const auto result = BuildTerminalEnvironmentBlock(options, inherited);
	ASSERT_TRUE(result.Succeeded());
	ASSERT_GE(result.Block().size(), 2U);
	EXPECT_EQ(L'\0', result.Block()[result.Block().size() - 1]);
	EXPECT_EQ(L'\0', result.Block()[result.Block().size() - 2]);
	const auto entries = DecodeBlock(result.Block());
	EXPECT_EQ(nullptr, FindBlockEntry(entries, L"NO_COLOR"));
	EXPECT_EQ(nullptr, FindBlockEntry(entries, L"UNCHANGED"));
	ASSERT_NE(nullptr, FindBlockEntry(entries, L"PATH"));
	EXPECT_EQ(L"PATH=C:\\Program Files\\Sakura Editor\\terminal-tools;C:\\Windows\\System32",
		*FindBlockEntry(entries, L"PATH"));
	EXPECT_EQ(L"TERM=xterm-256color", *FindBlockEntry(entries, L"TERM"));
	EXPECT_EQ(L"SAKURA_HARNESS_PIPE=\\\\.\\pipe\\sakura-harness-test",
		*FindBlockEntry(entries, L"SAKURA_HARNESS_PIPE"));
	EXPECT_EQ(L"PATH=C:\\Windows\\System32", inherited[1]);
}

TEST(TerminalEnvironment, RejectsDuplicateCaseInsensitiveOverrides)
{
	TerminalLaunchOptions options;
	options.ReplaceEnvironment({ { L"TOKEN", L"one" }, { L"token", L"two" } });
	const auto result = BuildTerminalEnvironmentBlock(options, std::span<const std::wstring>{});
	EXPECT_EQ(TerminalEnvironmentBuildStatus::InvalidOverride, result.status);
	EXPECT_TRUE(result.Block().empty());
	options.ReplaceEnvironment({ { L"\u00c4_VAR", L"one" }, { L"\u00e4_var", L"two" } });
	EXPECT_EQ(TerminalEnvironmentBuildStatus::InvalidOverride,
		BuildTerminalEnvironmentBlock(options, std::span<const std::wstring>{}).status);
}

TEST(TerminalEnvironment, ChildOverlayReplacesInheritedUnicodeNamesAndSortsByKey)
{
	const std::vector<std::wstring> inherited{
		L"\u00c4_VAR=parent", L"\u00e4_var=duplicate", L"BUILD0=keep", L"BUILD=old"
	};
	TerminalLaunchOptions options;
	options.ReplaceEnvironment({ { L"\u00e4_var", L"child=value" }, { L"Build", L"" } });

	const auto result = BuildTerminalEnvironmentBlock(options, inherited);
	ASSERT_TRUE(result.Succeeded());
	const auto entries = DecodeBlock(result.Block());
	ASSERT_GE(entries.size(), 2U);
	EXPECT_EQ(L"Build=", entries[0]);
	EXPECT_EQ(L"BUILD0=keep", entries[1]);
	EXPECT_EQ(nullptr, FindBlockEntry(entries, L"\u00c4_VAR"));
	const auto* child = FindBlockEntry(entries, L"\u00e4_var");
	ASSERT_NE(nullptr, child);
	EXPECT_EQ(L"\u00e4_var=child=value", *child);
	EXPECT_EQ(L"\u00c4_VAR=parent", inherited[0]);
}

TEST(TerminalEnvironment, RejectsRelativeOrDelimitedPathDirectories)
{
	for( const auto* directory : { L"relative\\tools", L"C:\\trusted;C:\\other" } ) {
		TerminalLaunchOptions options;
		options.PrependChildPath(directory);
		EXPECT_EQ(TerminalEnvironmentBuildStatus::InvalidPathDirectory,
			BuildTerminalEnvironmentBlock(options, std::span<const std::wstring>{}).status);
	}
}

TEST(TerminalEnvironment, PrependsTrustedDirectoryExactlyOnce)
{
	const std::vector<std::wstring> inherited{
		L"PATH=C:\\Program Files\\Sakura Editor\\terminal-tools\\;C:\\Windows\\System32"
	};
	TerminalLaunchOptions options;
	options.PrependChildPath(L"c:\\program files\\sakura editor\\terminal-tools");
	options.PrependChildPath(L"C:\\Program Files\\Sakura Editor\\terminal-tools\\");

	const auto result = BuildTerminalEnvironmentBlock(options, inherited);
	ASSERT_TRUE(result.Succeeded());
	const auto entries = DecodeBlock(result.Block());
	ASSERT_NE(nullptr, FindBlockEntry(entries, L"PATH"));
	EXPECT_EQ(inherited.front(), *FindBlockEntry(entries, L"PATH"));
}

TEST(TerminalEnvironment, RejectsOversizedEnvironmentBeforeCreateProcess)
{
	std::vector<std::wstring> inherited;
	for( int index = 0; index < 4; ++index ) {
		inherited.emplace_back(L"LARGE" + std::to_wstring(index) + L"=" + std::wstring(9000, L'x'));
	}
	const auto result = BuildTerminalEnvironmentBlock(TerminalLaunchOptions{}, inherited);
	EXPECT_EQ(TerminalEnvironmentBuildStatus::TooLarge, result.status);
	EXPECT_TRUE(result.Block().empty());
}

} // namespace
} // namespace terminal
