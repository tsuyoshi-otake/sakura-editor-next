/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "update/UpdateInstallerCommandLine.h"

namespace {

using update::BuildInstallerArguments;
using update::BuildInstallerCommandLine;
using update::InstallerInvocation;
using update::QuoteInstallerArgument;
using update::kUpdateRelaunchSwitch;

constexpr wchar_t kInstaller[] = LR"(C:\Users\dev\AppData\Local\sakura-editor-next\update\7300\sakura_install3-1-0-7300-x64.exe)";
constexpr wchar_t kDirectory[] = LR"(C:\Program Files\sakura)";
constexpr wchar_t kLog[] = LR"(C:\Users\dev\AppData\Local\sakura-editor-next\update\7300\install.log)";

InstallerInvocation Invocation()
{
	return { kInstaller, kDirectory, kLog, true };
}

bool Contains(const std::vector<std::wstring>& arguments, std::wstring_view value)
{
	return std::find(arguments.begin(), arguments.end(), value) != arguments.end();
}

} // namespace

TEST(UpdateInstallerCommandLine, BuildsTheSilentReinstallSwitchesInTheOrderSetupReceivesThem)
{
	const auto arguments = BuildInstallerArguments(Invocation());
	ASSERT_TRUE(arguments.has_value());
	const std::vector<std::wstring> expected{
		L"/VERYSILENT",
		L"/SUPPRESSMSGBOXES",
		L"/NORESTART",
		LR"(/DIR=C:\Program Files\sakura)",
		L"/UPDATERELAUNCH=1",
		LR"(/LOG=C:\Users\dev\AppData\Local\sakura-editor-next\update\7300\install.log)",
	};
	EXPECT_EQ(expected, *arguments);
	EXPECT_EQ(kUpdateRelaunchSwitch, (*arguments)[4]);
}

TEST(UpdateInstallerCommandLine, OmitsTheTwoSwitchesThePackageWouldRejectOrRegret)
{
	const auto arguments = BuildInstallerArguments(Invocation());
	ASSERT_TRUE(arguments.has_value());
	// `PrivilegesRequired=lowest` without an override makes Setup reject
	// `/CURRENTUSER` outright, and `/NOICONS` would delete the Start Menu
	// shortcuts the user already has instead of leaving them alone.
	EXPECT_FALSE(Contains(*arguments, L"/CURRENTUSER"));
	EXPECT_FALSE(Contains(*arguments, L"/NOICONS"));
}

TEST(UpdateInstallerCommandLine, DropsTheRelaunchSwitchAndTheLogWhenTheyAreNotWanted)
{
	const InstallerInvocation invocation{ kInstaller, kDirectory, {}, false };
	const auto arguments = BuildInstallerArguments(invocation);
	ASSERT_TRUE(arguments.has_value());
	const std::vector<std::wstring> expected{
		L"/VERYSILENT",
		L"/SUPPRESSMSGBOXES",
		L"/NORESTART",
		LR"(/DIR=C:\Program Files\sakura)",
	};
	EXPECT_EQ(expected, *arguments);
}

TEST(UpdateInstallerCommandLine, NormalizesATrailingSeparatorWithoutEatingADriveRoot)
{
	const InstallerInvocation invocation{ kInstaller, LR"(C:\Program Files\sakura\)", kLog, true };
	const auto trimmed = BuildInstallerArguments(invocation);
	ASSERT_TRUE(trimmed.has_value());
	EXPECT_TRUE(Contains(*trimmed, LR"(/DIR=C:\Program Files\sakura)"));

	const auto root = BuildInstallerArguments({ kInstaller, LR"(C:\)", kLog, true });
	ASSERT_TRUE(root.has_value());
	EXPECT_TRUE(Contains(*root, LR"(/DIR=C:\)"));
}

TEST(UpdateInstallerCommandLine, RefusesAnInvocationThatCouldReinstallSomewhereUnintended)
{
	// An empty or relative install directory means "let Setup choose", which
	// during a silent reinstall can only choose wrongly.
	const InstallerInvocation noDirectory{ kInstaller, {}, kLog, true };
	EXPECT_FALSE(BuildInstallerArguments(noDirectory).has_value());

	const InstallerInvocation relativeDirectory{ kInstaller, L"sakura", kLog, true };
	EXPECT_FALSE(BuildInstallerArguments(relativeDirectory).has_value());

	const InstallerInvocation noInstaller{ {}, kDirectory, kLog, true };
	EXPECT_FALSE(BuildInstallerArguments(noInstaller).has_value());

	const InstallerInvocation relativeInstaller{ L"sakura_install3-1-0-7300-x64.exe", kDirectory, kLog, true };
	EXPECT_FALSE(BuildInstallerArguments(relativeInstaller).has_value());

	const InstallerInvocation notAnExecutable{ LR"(C:\staging\sakura_install3-1-0-7300-x64.zip)", kDirectory, kLog, true };
	EXPECT_FALSE(BuildInstallerArguments(notAnExecutable).has_value());

	const InstallerInvocation quotedInstaller{ LR"(C:\staging\evil".exe)", kDirectory, kLog, true };
	EXPECT_FALSE(BuildInstallerArguments(quotedInstaller).has_value());

	const InstallerInvocation relativeLog{ kInstaller, kDirectory, L"install.log", true };
	EXPECT_FALSE(BuildInstallerArguments(relativeLog).has_value());
}

TEST(UpdateInstallerCommandLine, AcceptsAUncInstallationAndACaseInsensitiveExecutableSuffix)
{
	const InstallerInvocation unc{ LR"(\\build\share\sakura_install3-1-0-7300-x64.EXE)", LR"(\\build\share\sakura)", LR"(\\build\share\install.log)", true };
	const auto arguments = BuildInstallerArguments(unc);
	ASSERT_TRUE(arguments.has_value());
	EXPECT_TRUE(Contains(*arguments, LR"(/DIR=\\build\share\sakura)"));

	const InstallerInvocation forwardSlashes{ L"C:/staging/sakura_install3-1-0-7300-x64.exe", L"C:/Program Files/sakura", kLog, true };
	EXPECT_TRUE(BuildInstallerArguments(forwardSlashes).has_value());
}

/*
	MSVC's traditional preprocessor (the default without /Zc:preprocessor) does not understand
	raw string literals: it re-lexes them as ordinary strings while collecting macro arguments,
	so a raw string containing a double quote splits into garbage tokens inside EXPECT_EQ. Every
	expectation below therefore names its literal outside the macro. Keep them out of the macro
	arguments; moving one back inline breaks the build rather than just the assertion.
*/
TEST(UpdateInstallerCommandLine, QuotesEachArgumentSoCommandLineToArgvReproducesItExactly)
{
	constexpr const wchar_t* kEmptyQuoted = LR"("")";
	constexpr const wchar_t* kSpaceQuoted = LR"("has space")";
	constexpr const wchar_t* kTrailingBackslashQuoted = LR"("C:\Program Files\sakura\\")";
	constexpr const wchar_t* kTrailingBackslash = LR"(C:\Program Files\sakura\)";
	constexpr const wchar_t* kEmbeddedQuoteQuoted = LR"("a \\\"b")";
	constexpr const wchar_t* kEmbeddedQuote = LR"(a \"b)";

	EXPECT_EQ(L"plain", QuoteInstallerArgument(L"plain"));
	EXPECT_EQ(kEmptyQuoted, QuoteInstallerArgument(L""));
	EXPECT_EQ(kSpaceQuoted, QuoteInstallerArgument(L"has space"));
	EXPECT_EQ(L"\"has\ttab\"", QuoteInstallerArgument(L"has\ttab"));
	// The backslash run before the closing quote must be doubled, or the quote
	// that ends a directory argument would be escaped by the path's own separator.
	EXPECT_EQ(kTrailingBackslashQuoted, QuoteInstallerArgument(kTrailingBackslash));
	EXPECT_EQ(kEmbeddedQuoteQuoted, QuoteInstallerArgument(kEmbeddedQuote));
}

TEST(UpdateInstallerCommandLine, PutsTheInstallerPathFirstOnTheCreateProcessCommandLine)
{
	constexpr const wchar_t* kExpectedCommandLine =
		LR"(C:\Users\dev\AppData\Local\sakura-editor-next\update\7300\sakura_install3-1-0-7300-x64.exe)"
		LR"( /VERYSILENT /SUPPRESSMSGBOXES /NORESTART "/DIR=C:\Program Files\sakura" /UPDATERELAUNCH=1)"
		LR"( /LOG=C:\Users\dev\AppData\Local\sakura-editor-next\update\7300\install.log)";
	constexpr const wchar_t* kExpectedSpacedCommandLine =
		LR"("C:\Users\Dev User\update\sakura_install3-1-0-7300-x64.exe")"
		LR"( /VERYSILENT /SUPPRESSMSGBOXES /NORESTART "/DIR=C:\Program Files\sakura" /UPDATERELAUNCH=1)";

	const auto commandLine = BuildInstallerCommandLine(Invocation());
	ASSERT_TRUE(commandLine.has_value());
	EXPECT_EQ(kExpectedCommandLine, *commandLine);

	// A profile path containing a space becomes one quoted argv[0], not two arguments.
	const InstallerInvocation spaced{ LR"(C:\Users\Dev User\update\sakura_install3-1-0-7300-x64.exe)", kDirectory, {}, true };
	const auto spacedCommandLine = BuildInstallerCommandLine(spaced);
	ASSERT_TRUE(spacedCommandLine.has_value());
	EXPECT_EQ(kExpectedSpacedCommandLine, *spacedCommandLine);

	const InstallerInvocation refused{ kInstaller, {}, kLog, true };
	EXPECT_FALSE(BuildInstallerCommandLine(refused).has_value());
}
