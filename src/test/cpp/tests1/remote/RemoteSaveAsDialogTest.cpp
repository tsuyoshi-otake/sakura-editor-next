/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "cxx/WindowMessage.hpp"
#include "util/WindowTimer.h"

#include "RemoteFileFixture.h"
#include "RemoteLiveFixture.h"
#include "remote/presentation/RemoteSaveAsDialog.h"

#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <string>
#include <utility>

namespace remote::test {
namespace {
using window::RemoteFileDialog;
using window::RemoteSaveAsTarget;

constexpr int kFolder = 102;
constexpr int kUp = 103;
constexpr int kNext = 105;
constexpr int kEntries = 106;
constexpr int kName = 108;

std::string LastPage(const std::string& entries = {})
{
	return R"({"entries":[)" + entries + R"(],"nextCursor":null,"unsupportedNames":0})";
}

std::wstring Text(cxx::WindowMessage::Handle window)
{
	std::wstring value(static_cast<std::size_t>(::GetWindowTextLengthW(window)) + 1, L'\0');
	value.resize(::GetWindowTextW(window, value.data(), static_cast<int>(value.size())));
	return value;
}

// Only dialogs owned by this test's private window on this thread. No
// global key events, clipboard or application-wide modal hooks.
cxx::WindowMessage::Handle OwnedDialog(cxx::WindowMessage::Handle owner)
{
	struct Search { cxx::WindowMessage::Handle owner, found; } search{ owner, nullptr };
	::EnumThreadWindows(::GetCurrentThreadId(), [](cxx::WindowMessage::Handle candidate, cxx::WindowMessage::Long parameter) -> BOOL {
		auto& state = *reinterpret_cast<Search*>(parameter);
		if (::GetWindow(candidate, GW_OWNER) != state.owner || !::IsWindowVisible(candidate)) return TRUE;
		if (!::GetDlgItem(candidate, IDOK) && !::GetDlgItem(candidate, IDYES)) return TRUE;
		state.found = candidate;
		return FALSE;
	}, cxx::WindowMessage::ToLong(&search));
	return search.found;
}

class RemoteSaveAsDialogTest : public RemoteFileFixture {
protected:
	void SetUp() override
	{
		ASSERT_TRUE(Connect());
		owner = ::CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 0, 0, 300, 250,
			nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		ASSERT_NE(nullptr, owner);
		::SetWindowLongPtrW(owner, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
	}

	void TearDown() override
	{
		if (owner) ::DestroyWindow(owner);
		RemoteFileFixture::TearDown();
	}

	static void CALLBACK Tick(cxx::WindowMessage::Handle window, UINT, UINT_PTR, DWORD)
	{
		auto* self = reinterpret_cast<RemoteSaveAsDialogTest*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
		if (self) self->Drive();
	}

	void Drive()
	{
		const auto dialog = OwnedDialog(owner);
		if (!dialog) return;
		const auto prompt = OwnedDialog(dialog);
		if (HasFatalFailure() || std::chrono::steady_clock::now() >= deadline) {
			if (!timedOut && !HasFatalFailure()) ADD_FAILURE() << "remote file picker did not reach its terminal state";
			timedOut = true;
			::PostMessageW(prompt ? prompt : dialog, WM_COMMAND, prompt ? IDNO : IDCANCEL, 0);
			return;
		}
		if (prompt) {
			++confirmations;
			const int answer = confirm ? confirm() : IDNO;
			::PostMessageW(prompt, WM_COMMAND, answer, 0);
			return;
		}
		if (cancelBeforePoll) {
			::PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
			return;
		}
		// The real editor's timer owns Poll while the dialog is open too.
		dispatch->Poll();
		if (step && ::IsWindowEnabled(::GetDlgItem(dialog, IDOK))) step(dialog);
	}

	template<class Target>
	std::optional<Target> RunPicker(RemoteSession& connection, RemoteFiles& storage, std::wstring_view current,
		std::optional<Target> (RemoteFileDialog::*pick)(std::wstring_view) const)
	{
		deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		sakura::win32::WindowTimer poll;
		if (!poll.Arm(owner, 1, 20, Tick)) {
			ADD_FAILURE() << "owner timer";
			return std::nullopt;
		}
		dispatch = &connection;
		const RemoteFileDialog dialog{ owner, connection, storage };
		auto target = (dialog.*pick)(current);
		poll.Stop();
		dispatch = &session;
		EXPECT_FALSE(timedOut);
		EXPECT_TRUE(::IsWindowEnabled(owner));
		return target;
	}

	std::optional<RemoteSaveAsTarget> Pick(std::wstring_view current = {})
	{
		return RunPicker(session, files, current, &RemoteFileDialog::SaveAs);
	}

	static void Type(cxx::WindowMessage::Handle dialog, const wchar_t* value)
	{
		const auto edit = ::GetDlgItem(dialog, kName);
		::SetFocus(edit);
		ASSERT_TRUE(::SetWindowTextW(edit, value));
		::PostMessageW(dialog, WM_COMMAND, IDOK, 0);
	}

	static void Select(cxx::WindowMessage::Handle dialog, cxx::WindowMessage::Word index, WORD action)
	{
		const auto list = ::GetDlgItem(dialog, kEntries);
		ASSERT_NE(LB_ERR, ::SendMessageW(list, LB_SETCURSEL, index, 0));
		::SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(kEntries, action), cxx::WindowMessage::ToLong(list));
	}

	RemoteSession* dispatch = &session;
	cxx::WindowMessage::Handle owner{};
	std::chrono::steady_clock::time_point deadline;
	std::function<void(cxx::WindowMessage::Handle)> step;
	std::function<int()> confirm;
	int confirmations{};
	bool cancelBeforePoll{};
	bool timedOut{};
};

class RemoteOpenFileDialogTest : public RemoteSaveAsDialogTest {
protected:
	auto Open(std::wstring_view current = {})
	{
		return RunPicker(session, files, current, &RemoteFileDialog::Open);
	}
};

TEST_F(RemoteOpenFileDialogTest, SelectsAnExistingCaseSensitiveVersionWithoutOverwriteOrRefresh)
{
	script->Expect("list", LastPage(Entry("Sub", "directory")), R"("path":"")");
	script->Expect("list", Page(Entry("a") + "," + Entry("A")), R"("path":"Sub")");
	script->Expect("list", LastPage(), kCursor);
	int phase = 0;
	step = [&](auto dialog) {
		EXPECT_NE(std::wstring::npos, Text(dialog).find(L"WSL: Test-Distro"));
		switch (phase++) {
		case 0:
			EXPECT_EQ(L"/work", Text(::GetDlgItem(dialog, kFolder)));
			::SetFocus(::GetDlgItem(dialog, kEntries));
			Select(dialog, 0, LBN_SELCHANGE);
			::PostMessageW(dialog, WM_COMMAND, IDOK, 0);
			break;
		case 1:
			EXPECT_EQ(::GetDlgItem(dialog, kEntries), ::GetFocus());
			EXPECT_EQ(L"/work/Sub", Text(::GetDlgItem(dialog, kFolder)));
			Select(dialog, 1, LBN_SELCHANGE);
			EXPECT_EQ(L"a", Text(::GetDlgItem(dialog, kName)));
			::PostMessageW(dialog, WM_COMMAND, kNext, 0);
			break;
		default:
			::PostMessageW(dialog, WM_COMMAND, IDOK, 0);
			break;
		}
	};
	const auto target = Open();
	ASSERT_TRUE(target);
	EXPECT_EQ(L"Sub/a", target->path);
	EXPECT_TRUE(target->version.Matches(session.Snapshot(), target->path));
	EXPECT_FALSE(target->version.Matches(session.Snapshot(), L"Sub/A"));
	EXPECT_EQ(0, confirmations);
	script->Expect("read", {}, kVersion, "conflict");
	Capture<RemoteContent> stale;
	ASSERT_NE(0u, files.Read(target->path, target->version, 4096, stale));
	ASSERT_TRUE(Complete(stale));
	EXPECT_EQ(L"conflict", stale.Get().errorCode);
	EXPECT_TRUE(stale.Get().bytes.empty());
}

TEST_F(RemoteOpenFileDialogTest, MissingDeniedAndInvalidPathsCannotCreateOrEscape)
{
	auto hardlink = Entry("hard");
	hardlink.replace(hardlink.find(R"("links":1)"), 9, R"("links":2)");
	script->Expect("list", LastPage(Entry("link", "symlink") + "," + hardlink + "," + Entry("pipe", "other")));
	script->Expect("stat", {}, R"("path":"denied")", "permission_denied");
	script->Expect("stat", {}, R"("path":"missing")", "not_found");
	script->Expect("stat", Entry("file"), R"("path":"file")");
	script->Expect("stat", Entry("A.txt"), R"("path":"Other/A.txt")");
	const std::vector<const wchar_t*> names{ L"", L".", L"..", L"../x", L"/work2/file", L"//work/file",
		L"bad//file", L"bad/../file", L"C:\\work\\a", L"\\\\host\\share", L"file:///C:/a", L"link", L"hard",
		L"pipe", L"denied", L"missing", L"file/", L"/work/Other/A.txt" };
	std::size_t index = 0;
	step = [&](auto dialog) {
		ASSERT_LT(index, names.size());
		EXPECT_EQ(::GetDlgItem(dialog, kName), ::GetFocus());
		Type(dialog, names[index++]);
	};
	const auto chosen = Open();
	ASSERT_TRUE(chosen);
	EXPECT_EQ(names.size(), index);
	EXPECT_TRUE(chosen->version.Matches(session.Snapshot(), L"Other/A.txt"));
	EXPECT_EQ(0, confirmations);
}

TEST_F(RemoteOpenFileDialogTest, StartsBesideCurrentFileAndResolvesRelativeDirectories)
{
	script->Expect("list", LastPage(), R"("path":"src")");
	script->Expect("stat", Entry("nested", "directory"), R"("path":"src/sub/nested")");
	script->Expect("list", LastPage(Entry("A")), R"("path":"src/sub/nested")");
	int phase = 0;
	step = [&](auto dialog) {
		EXPECT_TRUE(Text(::GetDlgItem(dialog, kName)).empty());
		if (!phase++) {
			EXPECT_EQ(L"/work/src", Text(::GetDlgItem(dialog, kFolder)));
			Type(dialog, L"sub/nested/");
		} else {
			EXPECT_EQ(L"/work/src/sub/nested", Text(::GetDlgItem(dialog, kFolder)));
			Select(dialog, 0, LBN_DBLCLK);
		}
	};
	const auto chosen = Open(L"src/Current");
	ASSERT_TRUE(chosen);
	EXPECT_TRUE(chosen->version.Matches(session.Snapshot(), L"src/sub/nested/A"));
	EXPECT_EQ(0, confirmations);
}

TEST_F(RemoteOpenFileDialogTest, CancellationAndLostConnectionNeverReturnASelection)
{
	EXPECT_FALSE(Open(L"../outside"));
	script->Expect("list", LastPage(Entry("late")));
	cancelBeforePoll = true;
	EXPECT_FALSE(Open());
	EXPECT_TRUE(session.IsConnected());
	cancelBeforePoll = false;
	script->Expect("list", LastPage(Entry("stale")));
	step = [&](auto dialog) {
		session.Disconnect();
		::PostMessageW(dialog, WM_COMMAND, IDOK, 0);
	};
	EXPECT_FALSE(Open());
	EXPECT_FALSE(Open());
	EXPECT_EQ(0, confirmations);
}

class RemoteOpenFileLiveTest : public RemoteOpenFileDialogTest {
protected:
	void CheckOpen(RemoteKind kind)
	{
		const bool ssh = kind == RemoteKind::Ssh;
		const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_EDIT_FOLDER");
		const auto config = ssh ? FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG") : std::wstring{};
		const auto host = FixtureVariable(ssh ? L"SAKURA_REMOTE_TEST_SSH_HOST" : L"SAKURA_REMOTE_TEST_WSL_DISTRO");
		if (host.empty() || !folder.ends_with(L"/senext-edit-fixture") || (ssh && config.empty()))
			GTEST_SKIP() << "Disposable remote editing fixture required";
		RemoteSession connection([config] {
			return config.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(config);
		});
		ASSERT_TRUE(connection.Connect({ kind, host, folder }));
		ASSERT_TRUE(remote::test::Until(connection, [&] {
			return connection.IsConnected() || connection.Snapshot().state == RemoteSessionState::Failed;
		}, 35s));
		ASSERT_TRUE(connection.IsConnected()) << connection.Snapshot().errorCode;
		RemoteFiles storage(connection);
		for (const auto& [name, expected] : { std::pair{ L"Badge.svg", "#e31455" },
			std::pair{ L"badge.svg", "#007ec6" }, std::pair{ L"Next \u540d.md", "# Linked document\n" } }) {
			int phase = 0;
			step = [&](auto dialog) {
				EXPECT_EQ(folder + L"/markdown", Text(::GetDlgItem(dialog, kFolder)));
				EXPECT_EQ(4, ::SendDlgItemMessageW(dialog, kEntries, LB_GETCOUNT, 0, 0)); // no symlink
				if (phase++ == 0) Type(dialog, L"escape.svg");
				else if (phase == 2) Type(dialog, name);
				else FAIL() << "file picker ignored permitted file";
			};
			const auto selected = RunPicker(connection, storage, L"markdown/Readme.md", &RemoteFileDialog::Open);
			step = {};
			ASSERT_TRUE(selected);
			ASSERT_EQ(2, phase);
			ASSERT_EQ(std::wstring(L"markdown/") + name, selected->path);
			ASSERT_TRUE(selected->version.Matches(connection.Snapshot(), selected->path));
			EXPECT_FALSE(selected->version.Matches(session.Snapshot(), selected->path));
			Capture<RemoteContent> contents;
			ASSERT_NE(0u, storage.Read(selected->path, selected->version, 4096, contents));
			ASSERT_TRUE(remote::test::Until(connection, [&] { return !contents.calls->empty(); }, 20s));
			ASSERT_TRUE(contents.Get().Succeeded()) << contents.Get().errorCode;
			const auto& bytes = contents.Get().bytes;
			EXPECT_NE(std::string::npos, std::string(bytes.begin(), bytes.end()).find(expected));
		}
		EXPECT_EQ(0, confirmations);
		storage.Shutdown();
		connection.Disconnect();
		EXPECT_TRUE(remote::test::Until(connection, [&] {
			return connection.Snapshot().state != RemoteSessionState::Closing;
		}, 10s));
	}
};

TEST_F(RemoteOpenFileLiveTest, Wsl) { CheckOpen(RemoteKind::Wsl); }
TEST_F(RemoteOpenFileLiveTest, Ssh) { CheckOpen(RemoteKind::Ssh); }

TEST_F(RemoteSaveAsDialogTest, NavigatesOnlyWithinWorkspaceAndCreatesExclusivelyAfterNotFound)
{
	script->Expect("list", LastPage(Entry("Child", "directory") + "," + Entry("link", "symlink")),
		R"("path":"Sub")");
	script->Expect("list", LastPage(), R"("path":"Sub/Child")");
	script->Expect("list", LastPage(), R"("path":"Sub")");
	script->Expect("list", LastPage(), R"("path":"")");
	script->Expect("stat", {}, {}, "not_found");
	int phase = 0;
	step = [&](auto dialog) {
		const auto path = Text(::GetDlgItem(dialog, kFolder));
		switch (phase++) {
		case 0:
			EXPECT_NE(std::wstring::npos, Text(dialog).find(L"WSL: Test-Distro"));
			EXPECT_EQ(L"/work/Sub", path);
			EXPECT_EQ(L"initial.txt", Text(::GetDlgItem(dialog, kName)));
			EXPECT_EQ(1, ::SendDlgItemMessageW(dialog, kEntries, LB_GETCOUNT, 0, 0));
			Select(dialog, 0, LBN_DBLCLK);
			break;
		case 1:
			EXPECT_EQ(L"/work/Sub/Child", path);
			::PostMessageW(dialog, WM_COMMAND, kUp, 0);
			break;
		case 2:
			EXPECT_EQ(L"/work/Sub", path);
			::PostMessageW(dialog, WM_COMMAND, kUp, 0);
			break;
		case 3:
			EXPECT_EQ(L"/work", path);
			EXPECT_FALSE(::IsWindowEnabled(::GetDlgItem(dialog, kUp)));
			Type(dialog, L"\u65e5 #?%2F\\new.txt");
			break;
		default: FAIL() << "unexpected extra page";
		}
	};
	const auto target = Pick(L"Sub/initial.txt");
	ASSERT_TRUE(target);
	EXPECT_EQ(L"\u65e5 #?%2F\\new.txt", target->path);
	EXPECT_FALSE(target->expected);
	EXPECT_EQ(0, confirmations);
	EXPECT_EQ(4, phase);
	EXPECT_TRUE(session.IsConnected());
}

TEST_F(RemoteSaveAsDialogTest, KeepsExactSelectionAndVersionAcrossPagesAndOverwriteVeto)
{
	script->Expect("list", Page(Entry("a") + "," + Entry("A")));
	script->Expect("list", LastPage(), kCursor);
	int phase = 0;
	step = [&](auto dialog) {
		if (phase++ == 0) {
			EXPECT_TRUE(Text(::GetDlgItem(dialog, kName)).empty());
			Select(dialog, 1, LBN_SELCHANGE);
			EXPECT_EQ(L"a", Text(::GetDlgItem(dialog, kName)));
			::PostMessageW(dialog, WM_COMMAND, kNext, 0);
			return;
		}
		EXPECT_FALSE(::IsWindowEnabled(::GetDlgItem(dialog, kNext)));
		EXPECT_EQ(L"a", Text(::GetDlgItem(dialog, kName)));
		::SetFocus(::GetDlgItem(dialog, kName));
		::PostMessageW(dialog, WM_COMMAND, IDOK, 0);
	};
	confirm = [&] { return confirmations == 1 ? IDNO : IDYES; };
	const auto target = Pick();
	ASSERT_TRUE(target && target->expected);
	EXPECT_EQ(L"a", target->path);
	EXPECT_TRUE(target->expected->Matches(session.Snapshot(), target->path));
	EXPECT_EQ(2, confirmations);
}

TEST_F(RemoteSaveAsDialogTest, InvalidLinksAndDeniedLookupsNeverBecomeNewFiles)
{
	auto hardlink = Entry("hard");
	hardlink.replace(hardlink.find(R"("links":1)"), 9, R"("links":2)");
	script->Expect("list", LastPage(Entry("link", "symlink") + "," + hardlink + "," + Entry("pipe", "other")));
	script->Expect("stat", {}, R"("path":"denied")", "permission_denied");
	script->Expect("stat", Entry("existing"), R"("path":"existing")");
	const std::vector<const wchar_t*> names{
		L"", L".", L"..", L"../x", L"/tmp/file", L"C:\\x", L"\\\\host\\share",
		L"link", L"hard", L"pipe", L"denied", L"existing"
	};
	std::size_t index = 0;
	step = [&](auto dialog) {
		ASSERT_LT(index, names.size());
		EXPECT_EQ(::GetDlgItem(dialog, kName), ::GetFocus());
		Type(dialog, names[index++]);
	};
	confirm = [] { return IDYES; };
	const auto target = Pick();
	ASSERT_TRUE(target && target->expected);
	EXPECT_EQ(L"existing", target->path);
	EXPECT_TRUE(target->expected->Matches(session.Snapshot(), target->path));
	EXPECT_EQ(names.size(), index);
	EXPECT_EQ(1, confirmations);
}

TEST_F(RemoteSaveAsDialogTest, LostSessionDuringConfirmationCannotReturnATarget)
{
	script->Expect("list", LastPage(Entry("saved")));
	step = [&](auto dialog) { Type(dialog, L"saved"); };
	confirm = [&] {
		session.Disconnect();
		return IDYES;
	};
	EXPECT_FALSE(Pick(L"saved"));
	EXPECT_EQ(1, confirmations);
}

TEST_F(RemoteSaveAsDialogTest, CancelDetachesPendingListingWithoutDisconnectingOwner)
{
	script->Expect("list", LastPage(Entry("late")));
	cancelBeforePoll = true;
	EXPECT_FALSE(Pick());
	EXPECT_TRUE(session.IsConnected());
	script->Expect("stat", Entry("barrier"));
	Capture<RemoteMetadata> barrier;
	ASSERT_NE(0u, files.Stat(L"barrier", barrier));
	ASSERT_TRUE(Complete(barrier));
	EXPECT_TRUE(barrier.Get().Succeeded());
	EXPECT_EQ(0, confirmations);
}

TEST_F(RemoteSaveAsDialogTest, RejectsInvalidInitialPathsBeforeListing)
{
	EXPECT_FALSE(Pick(L"../outside"));
	EXPECT_FALSE(Pick(L"/home/elsewhere"));
	EXPECT_FALSE(Pick(L"a//b"));
	EXPECT_FALSE(Pick(L"C:\\work\\file"));
	EXPECT_FALSE(Pick(L"C:/work/file"));
	EXPECT_FALSE(Pick(L"\\\\server\\folder\\file"));
	EXPECT_TRUE(session.IsConnected());
}

} // namespace
} // namespace remote::test
