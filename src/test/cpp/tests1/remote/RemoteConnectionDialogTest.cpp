/*! @file
 * @brief Linux directory selection and the remote picker connection boundary.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include <gtest/gtest.h>

#include "remote/presentation/RemoteConnectionDialog.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {
using remote::RemoteObject;
using remote::window::RemoteConnectionDialog;
using remote::window::RemoteDirectoryPage;
using Value = platform::serialization::JsoncValue;

Value Entry(std::wstring name, std::wstring type = L"directory")
{
	return Value(RemoteObject{ { L"name", Value(std::move(name)) }, { L"type", Value(std::move(type)) } });
}

RemoteObject Reply(Value::Array rows, Value next = nullptr, std::int64_t skipped = 0)
{
	return { { L"entries", Value(std::move(rows)) }, { L"nextCursor", std::move(next) },
		{ L"unsupportedNames", Value(skipped) } };
}

TEST(RemoteConnectionDialog, SelectsOnlyDirectoriesWithoutWindowsPathConversion)
{
	const auto page = RemoteDirectoryPage::Decode(L"/home/User", Reply({
		Entry(L"lib"), Entry(L"Lib"), Entry(L"\u685C folder"), Entry(L"a:b\\c"),
		Entry(L"file", L"file"), Entry(L"alias", L"symlink"), Entry(L"pipe", L"other"),
	}, Value(std::wstring(L"cursor1"))));
	ASSERT_TRUE(page);
	EXPECT_EQ(page->Folder(), L"/home/User");
	EXPECT_EQ(page->NextCursor(), L"cursor1");
	EXPECT_FALSE(page->HasUnsupportedNames());
	EXPECT_EQ(page->Names(), (std::vector<std::wstring>{ L"Lib", L"a:b\\c", L"lib", L"\u685C folder" }));
	EXPECT_EQ(page->Child(0), L"/home/User/Lib");
	EXPECT_EQ(page->Child(1), L"/home/User/a:b\\c");
	EXPECT_EQ(page->Child(2), L"/home/User/lib");
	EXPECT_EQ(page->Child(3), L"/home/User/\u685C folder");
	EXPECT_FALSE(page->Child(4));
}

TEST(RemoteConnectionDialog, HomeParentAndRootKeepOneLeadingSlash)
{
	EXPECT_EQ(RemoteDirectoryPage::Parent(L"/home/user"), L"/home");
	EXPECT_EQ(RemoteDirectoryPage::Parent(L"/home"), L"/");
	EXPECT_FALSE(RemoteDirectoryPage::Parent(L"/"));
	const auto page = RemoteDirectoryPage::Decode(L"/", Reply({ Entry(L"home") }));
	ASSERT_TRUE(page);
	EXPECT_EQ(page->Child(0), L"/home");
	EXPECT_TRUE(page->NextCursor().empty());
	for (const auto* folder : { L"", L"~", L"home", L"C:\\local", L"//host", L"/a/", L"/a/../b", L"/./b" }) {
		EXPECT_FALSE(RemoteDirectoryPage::Parent(folder));
		EXPECT_FALSE(RemoteDirectoryPage::Decode(folder, Reply({})));
	}
}

TEST(RemoteConnectionDialog, EmptyDirectoryPagesRetainTheirContinuationAndSkippedNameWarning)
{
	const auto page = RemoteDirectoryPage::Decode(L"/src", Reply({
		Entry(L"readme", L"file"), Entry(L"bad\nname"),
	}, Value(std::wstring(L"more")), 1));
	ASSERT_TRUE(page);
	EXPECT_TRUE(page->Names().empty());
	EXPECT_EQ(page->NextCursor(), L"more");
	EXPECT_TRUE(page->HasUnsupportedNames());
	EXPECT_FALSE(page->Child(0));
	const auto last = RemoteDirectoryPage::Decode(L"/src", Reply({}, nullptr, 1));
	ASSERT_TRUE(last);
	EXPECT_TRUE(last->HasUnsupportedNames());
	EXPECT_TRUE(last->NextCursor().empty());
}

TEST(RemoteConnectionDialog, RejectsTraversalOrAmbiguousRowsBeforeSelectingAChild)
{
	for (const auto& name : std::vector<std::wstring>{
		L"", L".", L"..", L"/abs", L"a/b", std::wstring(L"a\0b", 3), std::wstring(256, L'x'),
	}) {
		EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", Reply({ Entry(L"ok"), Entry(name) })));
	}
	EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", Reply({ nullptr })));
	EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", Reply({ Value(RemoteObject{}) })));
	EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", Reply({ Entry(L"src", L"unknown") })));
	EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", Reply({ Entry(L"src"), Entry(L"src") })));
}

TEST(RemoteConnectionDialog, RejectsMalformedOrOversizeReplies)
{
	const auto over = static_cast<std::int64_t>(RemoteDirectoryPage::Limit) + 1;
	EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", {}));
	EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", Reply({}, Value(true))));
	EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", Reply({}, Value(std::wstring()))));
	EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", Reply({}, Value(std::wstring(257, L'a')))));
	EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", Reply({}, nullptr, -1)));
	EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", Reply({}, nullptr, over)));
	EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", Reply({ Entry(L"x") }, nullptr, over - 1)));
	EXPECT_FALSE(RemoteDirectoryPage::Decode(L"/", Reply(Value::Array(RemoteDirectoryPage::Limit + 1, Entry(L"x")))));
}

TEST(RemoteConnectionDialog, InvalidLockedAuthorityIsRejectedBeforeOpeningTheDialogOrConnecting)
{
	remote::RemoteSession session;
	EXPECT_FALSE(RemoteConnectionDialog::DoModal(nullptr, session, { remote::RemoteKind::Ssh, L"-bad", L"/" }, true));
	EXPECT_FALSE(RemoteConnectionDialog::DoModal(nullptr, session, { remote::RemoteKind::Wsl, L"", L"/" }, true));
	EXPECT_FALSE(RemoteConnectionDialog::DoModal(nullptr, session,
		{ remote::RemoteKind::Wsl, L"Distro", std::wstring(L"/a\0b", 4) }, true));
	EXPECT_EQ(session.Snapshot().state, remote::RemoteSessionState::Disconnected);
	EXPECT_EQ(session.Snapshot().epoch, 0u);
}

} // namespace
