/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "cxx/WindowMessage.hpp"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "cxx/FileHandle.hpp"
#include "cxx/ResourceHolder.hpp"

#include <gtest/gtest.h>

#include <CommCtrl.h>
#include <winioctl.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "workbench/explorer/CExplorerTool.h"
#include "workbench/explorer/ExplorerContextMenuModel.h"
#include "../remote/RemoteFileFixture.h"

namespace {

using workbench::explorer::CExplorerTool;
using workbench::explorer::ExplorerEditorActivationAction;
using workbench::explorer::ExplorerEntry;
using workbench::explorer::ExplorerFileActivationKind;
using workbench::explorer::ExplorerPalette;
using workbench::explorer::ExplorerWelcomeAction;
using workbench::explorer::ExplorerWelcomeBlockKind;
using workbench::explorer::ExplorerWelcomeState;
using workbench::explorer::BuildExplorerWelcomeBlocks;
using workbench::explorer::PlanExplorerEditorActivation;

class JunctionReparseData final {
public:
	[[nodiscard]] static bool Set(HANDLE directory, const std::wstring& target)
	{
		static_assert(offsetof(JunctionReparseData, m_pathBuffer) == 16);
		const std::wstring substituteName = L"\\??\\" + target;
		const auto substituteBytes = substituteName.size() * sizeof(wchar_t);
		const auto printBytes = target.size() * sizeof(wchar_t);
		const auto payloadBytes = substituteBytes + printBytes + 2 * sizeof(wchar_t);
		if (payloadBytes > sizeof(m_pathBuffer)) return false;

		static_assert(offsetof(JunctionReparseData, m_reserved) == sizeof(DWORD) + sizeof(USHORT));
		JunctionReparseData data;
		data.m_substituteNameLength = static_cast<USHORT>(substituteBytes);
		data.m_printNameOffset = static_cast<USHORT>(substituteBytes + sizeof(wchar_t));
		data.m_printNameLength = static_cast<USHORT>(printBytes);
		const DWORD size = static_cast<DWORD>(offsetof(JunctionReparseData, m_pathBuffer) + payloadBytes);
		data.m_reparseDataLength = static_cast<USHORT>(size - offsetof(JunctionReparseData, m_substituteNameOffset));
		std::memcpy(data.m_pathBuffer, substituteName.c_str(), data.m_printNameOffset);
		std::memcpy(data.m_pathBuffer + data.m_printNameOffset, target.c_str(), printBytes + sizeof(wchar_t));

		DWORD ignored{};
		return ::DeviceIoControl(directory, FSCTL_SET_REPARSE_POINT, &data, size,
			nullptr, 0, &ignored, nullptr) != FALSE;
	}

private:
	DWORD m_reparseTag = IO_REPARSE_TAG_MOUNT_POINT;
	USHORT m_reparseDataLength{};
	USHORT m_reserved{};
	USHORT m_substituteNameOffset{};
	USHORT m_substituteNameLength{};
	USHORT m_printNameOffset{};
	USHORT m_printNameLength{};
	std::byte m_pathBuffer[MAXIMUM_REPARSE_DATA_BUFFER_SIZE - 16]{};
};

class TemporaryDirectory final {
public:
	TemporaryDirectory()
	{
		wchar_t tempPath[MAX_PATH]{};
		wchar_t candidate[MAX_PATH]{};
		EXPECT_NE(0u, ::GetTempPathW(static_cast<DWORD>(std::size(tempPath)), tempPath));
		EXPECT_NE(0u, ::GetTempFileNameW(tempPath, L"sce", 0, candidate));
		(void)::DeleteFileW(candidate);
		EXPECT_TRUE(::CreateDirectoryW(candidate, nullptr));
		m_path = candidate;
	}

	~TemporaryDirectory()
	{
		std::error_code ignored;
		std::filesystem::remove_all(m_path, ignored);
	}

	const std::filesystem::path& Path() const noexcept { return m_path; }

private:
	std::filesystem::path m_path;
};

void CreateEmptyFile(const std::filesystem::path& path)
{
	const auto file = cxx::AdoptFileHandle(::CreateFileW(path.c_str(), GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
	ASSERT_TRUE(file) << ::GetLastError();
}

bool CreateDirectoryJunction(const std::filesystem::path& junction, const std::filesystem::path& target)
{
	if (!::CreateDirectoryW(junction.c_str(), nullptr)) return false;
	const auto directory = cxx::AdoptFileHandle(::CreateFileW(junction.c_str(), GENERIC_WRITE, 0, nullptr,
		OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
	if (!directory) return false;

	return JunctionReparseData::Set(directory.get(), target.wstring());
}

bool PumpMessagesUntil(const std::function<bool()>& predicate, std::chrono::milliseconds timeout)
{
	const auto deadline = std::chrono::steady_clock::now() + timeout;
	do {
		MSG message{};
		while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
			::TranslateMessage(&message);
			::DispatchMessageW(&message);
		}
		if (predicate()) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	} while (std::chrono::steady_clock::now() < deadline);
	return predicate();
}

std::wstring ItemText(cxx::WindowMessage::Handle tree, HTREEITEM item)
{
	wchar_t text[1024]{};
	TVITEMW value{};
	value.mask = TVIF_TEXT;
	value.hItem = item;
	value.pszText = text;
	value.cchTextMax = static_cast<int>(std::size(text));
	return TreeView_GetItem(tree, &value) ? std::wstring(text) : std::wstring{};
}

// A single folder contributes its children at this level. Multiple roots
// contribute one named row per configured folder here.
constexpr HTREEITEM kWorkspaceLevel = nullptr;

HTREEITEM FindDirectChild(cxx::WindowMessage::Handle tree, HTREEITEM parent, std::wstring_view text)
{
	for (auto item = TreeView_GetChild(tree, parent); item != nullptr; item = TreeView_GetNextSibling(tree, item)) {
		if (ItemText(tree, item) == text) return item;
	}
	return nullptr;
}

bool IsExpanded(cxx::WindowMessage::Handle tree, HTREEITEM item)
{
	return item != nullptr &&
		(TreeView_GetItemState(tree, item, TVIS_EXPANDED) & TVIS_EXPANDED) != 0;
}

void SendTreeMouseClickAt(cxx::WindowMessage::Handle tree, int x, int y)
{
	(void)::SendMessageW(tree, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
	NMHDR notification{};
	notification.hwndFrom = tree;
	notification.idFrom = static_cast<UINT_PTR>(::GetDlgCtrlID(tree));
	notification.code = NM_CLICK;
	cxx::WindowMessage::Send<void>(::GetParent(tree), WM_NOTIFY, notification.idFrom, &notification);
}

void SendTreeMouseClick(cxx::WindowMessage::Handle tree, HTREEITEM item)
{
	RECT label{};
	ASSERT_TRUE(TreeView_GetItemRect(tree, item, &label, TRUE));
	const int x = label.left + std::max(1L, (label.right - label.left) / 2);
	const int y = label.top + std::max(1L, (label.bottom - label.top) / 2);
	SendTreeMouseClickAt(tree, x, y);
}

void SendTreeMouseDoubleClick(cxx::WindowMessage::Handle tree, HTREEITEM item)
{
	RECT label{};
	ASSERT_TRUE(TreeView_GetItemRect(tree, item, &label, TRUE));
	const int x = label.left + std::max(1L, (label.right - label.left) / 2);
	const int y = label.top + std::max(1L, (label.bottom - label.top) / 2);
	(void)::SendMessageW(tree, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
	(void)::SendMessageW(tree, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(x, y));
	(void)::SendMessageW(tree, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
}

cxx::WindowMessage::Handle CreateHiddenParentWindow()
{
	return ::CreateWindowExW(0, L"STATIC", L"Explorer test parent", WS_OVERLAPPED,
		CW_USEDEFAULT, CW_USEDEFAULT, 800, 600, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
}

TEST(ExplorerTool, SortsDirectoriesFirstThenNamesCaseInsensitively)
{
	std::vector<ExplorerEntry> entries{
		{ L"zebra.txt", L"C:\\root\\zebra.txt", false, false },
		{ L"beta", L"C:\\root\\beta", true, false },
		{ L"Alpha", L"C:\\root\\Alpha", true, false },
		{ L"apple.txt", L"C:\\root\\apple.txt", false, false },
	};

	const auto sorted = CExplorerTool::SortEntries(std::move(entries));
	ASSERT_EQ(4u, sorted.size());
	EXPECT_EQ(L"Alpha", sorted[0].Name());
	EXPECT_EQ(L"beta", sorted[1].Name());
	EXPECT_EQ(L"apple.txt", sorted[2].Name());
	EXPECT_EQ(L"zebra.txt", sorted[3].Name());
}

TEST(ExplorerTool, PreservesWorkspaceFolderDisplayCasingInsteadOfCanonicalPath)
{
	EXPECT_EQ(L"sakuracode", CExplorerTool::WorkspaceDisplayName(L"C:\\Codes\\tsuyoshi-otake\\sakuracode"));
	EXPECT_EQ(L"sakuraCode", CExplorerTool::WorkspaceDisplayName(L"C:/Codes/tsuyoshi-otake/sakuraCode/"));
	EXPECT_EQ(L"share", CExplorerTool::WorkspaceDisplayName(L"\\\\server\\share\\"));
}

TEST(ExplorerTool, TreatsReparseDirectoriesAsLeaves)
{
	const ExplorerEntry normalDirectory{ L"source", L"C:\\root\\source", true, false };
	const ExplorerEntry junction{ L"linked", L"C:\\root\\linked", true, true };

	EXPECT_TRUE(CExplorerTool::CanExpand(normalDirectory));
	EXPECT_FALSE(CExplorerTool::CanExpand(junction));
	EXPECT_TRUE(CExplorerTool::IsReparsePoint(FILE_ATTRIBUTE_REPARSE_POINT));
	EXPECT_FALSE(CExplorerTool::IsReparsePoint(FILE_ATTRIBUTE_DIRECTORY));
}

TEST(ExplorerTool, DiscardsResultsFromStaleOrCancelledGenerations)
{
	EXPECT_TRUE(CExplorerTool::IsCurrentGeneration(7, 7));
	EXPECT_FALSE(CExplorerTool::IsCurrentGeneration(7, 6));
	EXPECT_FALSE(CExplorerTool::IsCurrentGeneration(7, 0));
	EXPECT_FALSE(CExplorerTool::IsCurrentGeneration(0, 0));
}

TEST(ExplorerTool, ExposesThePlannedPaletteAndKeepsRootWindowLocal)
{
	CExplorerTool first;
	CExplorerTool second;
	first.SetRoot(L"C:\\first");
	second.SetRoot(L"C:\\second");

	EXPECT_EQ(L"C:\\first", first.GetRoot());
	EXPECT_EQ(L"C:\\second", second.GetRoot());
	const ExplorerPalette palette = first.GetPalette();
	EXPECT_EQ(RGB(0x20, 0x23, 0x2A), palette.background);
	EXPECT_EQ(RGB(0xE8, 0xEB, 0xF0), palette.text);
	EXPECT_EQ(RGB(0x38, 0x3E, 0x49), palette.border);
	EXPECT_EQ(RGB(0xEB, 0x6A, 0x9A), palette.focus);
}

TEST(ExplorerTool, ProjectRevealSurvivesTheProjectsActivationMouseUp)
{
	TemporaryDirectory root;
	CreateEmptyFile(root.Path() / L"visible.txt");
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	CExplorerTool tool;
	tool.SetRoot(root.Path().wstring());
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout(RECT{ 0, 0, 300, 240 }, 96);
	const cxx::WindowMessage::Handle tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	EXPECT_TRUE(tool.IsFilesPaneExpanded());
	EXPECT_NE(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_VISIBLE);

	(void)::SendMessageW(tool.GetHwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
	(void)::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(5, 5));
	EXPECT_FALSE(tool.IsFilesPaneExpanded());
	EXPECT_EQ(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_VISIBLE);

	tool.SetFilesPaneExpanded(true);
	EXPECT_TRUE(tool.IsFilesPaneExpanded());
	EXPECT_NE(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_VISIBLE);
	// Activating a Project runs on the list's double-click notification.  Its
	// trailing button-up can land over the newly revealed Explorer header, but
	// it did not start a click on this surface and must not collapse the pane.
	(void)::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(5, 5));
	EXPECT_TRUE(tool.IsFilesPaneExpanded());
	EXPECT_NE(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_VISIBLE);
	// A cancelled header press must disarm before a later release arrives.
	(void)::SendMessageW(tool.GetHwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
	(void)::SendMessageW(tool.GetHwnd(), WM_CANCELMODE, 0, 0);
	(void)::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(5, 5));
	EXPECT_TRUE(tool.IsFilesPaneExpanded());
	EXPECT_NE(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_VISIBLE);
	// Reapplying the successful Project projection is an idempotent no-op.
	tool.SetFilesPaneExpanded(true);
	EXPECT_NE(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_VISIBLE);

	tool.Close();
}

TEST(ExplorerTool, TracksEachUpstreamEmptyExplorerWelcomeVariant)
{
	CExplorerTool explorer;

	EXPECT_EQ(ExplorerWelcomeState::NoFolder, explorer.GetWelcomeState());
	explorer.SetWelcomeState(ExplorerWelcomeState::NoFolderWithEditors);
	EXPECT_EQ(ExplorerWelcomeState::NoFolderWithEditors, explorer.GetWelcomeState());
	explorer.SetWelcomeState(ExplorerWelcomeState::EmptyWorkspace);
	EXPECT_EQ(ExplorerWelcomeState::EmptyWorkspace, explorer.GetWelcomeState());
	explorer.SetWelcomeState(ExplorerWelcomeState::WorkspaceWithFoldersUnsupported);
	EXPECT_EQ(ExplorerWelcomeState::WorkspaceWithFoldersUnsupported, explorer.GetWelcomeState());
}

TEST(ExplorerTool, NoFolderWelcomeUsesOrderedParagraphsAndRealActions)
{
	const auto blocks = BuildExplorerWelcomeBlocks(ExplorerWelcomeState::NoFolder);
	ASSERT_EQ(4u, blocks.size());
	EXPECT_EQ(ExplorerWelcomeBlockKind::Paragraph, blocks[0].kind);
	EXPECT_EQ(ExplorerWelcomeBlockKind::Action, blocks[1].kind);
	EXPECT_EQ(ExplorerWelcomeAction::OpenFolder, blocks[1].action);
	EXPECT_EQ(ExplorerWelcomeBlockKind::Paragraph, blocks[2].kind);
	EXPECT_EQ(ExplorerWelcomeBlockKind::Action, blocks[3].kind);
	EXPECT_EQ(ExplorerWelcomeAction::CloneRepository, blocks[3].action);
}

TEST(ExplorerTool, ExistingWelcomeVariantsKeepTheirActionSets)
{
	const auto withEditors = BuildExplorerWelcomeBlocks(ExplorerWelcomeState::NoFolderWithEditors);
	ASSERT_EQ(3u, withEditors.size());
	EXPECT_EQ(ExplorerWelcomeAction::OpenFolder, withEditors[1].action);
	EXPECT_EQ(ExplorerWelcomeAction::AddFolder, withEditors[2].action);

	const auto emptyWorkspace = BuildExplorerWelcomeBlocks(ExplorerWelcomeState::EmptyWorkspace);
	ASSERT_EQ(2u, emptyWorkspace.size());
	EXPECT_EQ(ExplorerWelcomeAction::AddFolder, emptyWorkspace[1].action);
}

class RemoteListings final {
public:
	struct Request {
		std::wstring path{};
		bool continued{};
		remote::RemoteFiles::PageCallback reply{};
	};
	std::vector<Request> requests{};
	std::vector<std::uint64_t> cancelled{};
	struct Creation {
		std::wstring path{};
		bool directory{};
		remote::RemoteFiles::MetadataCallback reply{};
	};
	std::vector<Creation> creations{};

	workbench::explorer::ExplorerRemoteOperations Operations()
	{
		return {
			.list = [this](std::wstring path, std::optional<remote::RemoteCursor> cursor,
				remote::RemoteFiles::PageCallback reply) -> std::uint64_t {
				requests.push_back({ std::move(path), cursor.has_value(), std::move(reply) });
				return requests.size();
			},
			.cancel = [this](std::uint64_t id) { cancelled.push_back(id); },
		};
	}

	void Complete(std::size_t index, remote::RemotePage page)
	{
		ASSERT_LT(index, requests.size());
		auto reply = std::move(requests[index].reply);
		ASSERT_TRUE(reply);
		reply(std::move(page));
	}

	workbench::explorer::ExplorerRemoteOperations WritableOperations()
	{
		auto operations = Operations();
		operations.create = [this](std::wstring path, bool directory,
			remote::RemoteFiles::MetadataCallback reply) -> std::uint64_t {
			creations.push_back({ std::move(path), directory, std::move(reply) });
			return 100 + creations.size();
		};
		return operations;
	}

	void CompleteCreate(std::size_t index, std::wstring error = {})
	{
		ASSERT_LT(index, creations.size());
		auto& creation = creations[index];
		auto reply = std::move(creation.reply);
		ASSERT_TRUE(reply);
		remote::RemoteMetadata result;
		result.epoch = 42;
		result.errorCode = std::move(error);
		result.entry.path = creation.path;
		result.entry.type = creation.directory ? L"directory" : L"file";
		result.entry.links = 1;
		reply(std::move(result));
	}
};

TEST(ExplorerTool, RemoteMenuOffersOnlyAvailableLinuxOperationsWithoutTrash)
{
	using namespace workbench::explorer;
	using Row = ExplorerContextMenuRow;
	using Kind = EExplorerResourceKind;
	const auto create = Row::Command("explorer.newFile");
	const auto folder = Row::Command("explorer.newFolder");
	const auto rename = Row::Command("renameFile");
	const auto remove = Row::Command("deleteFile");
	EXPECT_EQ((std::vector{ create, folder }), BuildRemoteExplorerContextMenuRows(Kind::WorkspaceRoot, true, true, true));
	EXPECT_EQ((std::vector{ rename, remove }), BuildRemoteExplorerContextMenuRows(Kind::File, true, true, true));
	EXPECT_EQ((std::vector{ create, folder, Row::Separator(), rename, remove }),
		BuildRemoteExplorerContextMenuRows(Kind::Folder, true, true, true));
	EXPECT_EQ((std::vector{ remove }), BuildRemoteExplorerContextMenuRows(Kind::Folder, false, false, true));
	EXPECT_TRUE(BuildRemoteExplorerContextMenuRows(Kind::File, true, false, false).empty());
}

// Use real, opaque RemoteFiles versions from a scripted session. Directory
// replies stay under test control so they can arrive inside a modal prompt.
class ExplorerToolRemoteMutation : public remote::test::RemoteFileFixture {
protected:
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	RemoteListings listings;
	remote::RemotePage page;
	remote::RemoteFiles::WatchCallback listener;
	std::function<void()> onConfirm;
	bool approved{ true };
	int confirmations{};
	int submissions{};
	std::wstring source, destination;
	cxx::WindowMessage::Handle tree{};
	CExplorerTool tool;

	void SetUp() override
	{
		using remote::test::Entry;
		ASSERT_NE(nullptr, parent.get());
		ASSERT_TRUE(Connect());
		script->Expect("list", R"({"entries":[)" + Entry("Data", "directory") + "," +
			Entry("a.txt") + "," + Entry("A.txt") + "," + Entry("link", "symlink") +
			R"(],"nextCursor":null,"unsupportedNames":0})");
		remote::test::Capture<remote::RemotePage> captured;
		ASSERT_NE(0u, files.List(L"", {}, captured));
		ASSERT_TRUE(Complete(captured));
		page = captured.Get();
		ASSERT_TRUE(page.Succeeded());
		page.entries.push_back({ .path = L"unversioned", .name = L"unversioned", .type = L"file", .links = 1 });
		auto operations = listings.WritableOperations();
		operations.watch = [this](auto, auto receive) { listener = std::move(receive); };
		operations.confirmRename = [this](std::wstring_view from, std::wstring_view to) {
			++confirmations;
			source = from;
			destination = to;
			if (onConfirm) onConfirm();
			return approved;
		};
		operations.confirmRemove = [confirm = operations.confirmRename](auto from) { return confirm(from, {}); };
		operations.rename = [this](auto from, auto to, auto version, auto receive) {
			++submissions;
			EXPECT_EQ(source, from);
			EXPECT_EQ(destination, to);
			EXPECT_TRUE(version.Matches(session.Snapshot(), from));
			return files.Rename(std::move(from), std::move(to), std::move(version), std::move(receive));
		};
		operations.remove = [this](auto from, auto version, auto receive) {
			++submissions;
			EXPECT_EQ(source, from);
			EXPECT_TRUE(destination.empty());
			EXPECT_TRUE(version.Matches(session.Snapshot(), from));
			return files.Delete(std::move(from), std::move(version), std::move(receive));
		};
		tool.SetCommandCallback([](auto, auto) { ADD_FAILURE() << "local command"; return false; });
		tool.SetRenameCommitCallback([](auto, auto) { ADD_FAILURE() << "local rename"; });
		tool.SetRemoteRoot(L"Linux", page.epoch, std::move(operations),
			[](auto, auto) { ADD_FAILURE() << "unexpected file activation"; });
		ASSERT_TRUE(tool.Create(parent.get()));
		tool.Layout({ 0, 0, 400, 300 }, 96);
		::ShowWindow(parent.get(), SW_SHOWNOACTIVATE);
		tool.Activate();
		tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
		ASSERT_NE(nullptr, tree);
		listings.Complete(0, page);
		ASSERT_TRUE(listener);
	}

	void TearDown() override
	{
		tool.Close();
		RemoteFileFixture::TearDown();
	}

	void Key(UINT key, bool shift = false, cxx::WindowMessage::Long flags = 0)
	{
		// SetKeyboardState changes only this thread's message-queue state.
		BYTE original[256]{};
		ASSERT_TRUE(::GetKeyboardState(original));
		BYTE state[256]{};
		state[VK_SHIFT] = shift ? 0x80 : 0;
		ASSERT_TRUE(::SetKeyboardState(state));
		(void)::SendMessageW(tree, WM_KEYDOWN, key, flags);
		ASSERT_TRUE(::SetKeyboardState(original));
	}

	void Rename(const wchar_t* input, bool cancel = false)
	{
		Key(VK_F2);
		const auto edit = TreeView_GetEditControl(tree);
		ASSERT_NE(nullptr, edit);
		ASSERT_TRUE(::SetWindowTextW(edit, input));
		(void)TreeView_EndEditLabelNow(tree, cancel ? TRUE : FALSE);
	}

	void InvalidateRoot()
	{
		remote::RemoteChanges hint;
		hint.epoch = page.epoch;
		hint.paths = { L"" };
		auto callback = listener;
		callback(std::move(hint));
	}
};

TEST_F(ExplorerToolRemoteMutation, RenameRequiresApprovalAndReconcilesTheExactCase)
{
	const auto lower = FindDirectChild(tree, nullptr, L"a.txt");
	const auto upper = FindDirectChild(tree, nullptr, L"A.txt");
	ASSERT_NE(nullptr, lower);
	ASSERT_NE(nullptr, upper);
	ASSERT_TRUE(TreeView_SelectItem(tree, lower));
	Rename(L"x", true);
	Rename(L"a.txt");
	Rename(L"../escape");
	EXPECT_EQ(0, confirmations);
	approved = false;
	Rename(L"refused");
	EXPECT_EQ(1, confirmations);
	EXPECT_EQ(0, submissions);
	approved = true;
	onConfirm = [&] {
		EXPECT_FALSE(tool.CreateEntryFromSelection(false));
		EXPECT_FALSE(tool.BeginRenameEntry(L"a.txt"));
		Key(VK_DELETE, true);
	};
	script->Expect("rename", remote::test::Entry("a.TXT"), R"("newPath":"a.TXT")");
	Rename(L"a.TXT");
	EXPECT_EQ(L"a.txt", source);
	EXPECT_EQ(L"a.TXT", destination);
	EXPECT_EQ(2, confirmations);
	EXPECT_EQ(1, submissions);
	tool.Refresh();
	Key(VK_DELETE, true);
	EXPECT_EQ(2, confirmations);
	ASSERT_TRUE(Until([&] { return listings.requests.size() == 2; }));
	EXPECT_TRUE(listings.requests[1].path.empty());
	EXPECT_FALSE(tool.CreateEntryFromSelection(false));
	page.entries[1].path = page.entries[1].name = L"a.TXT";
	page.entries[1].version = {};
	listings.Complete(1, page);
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"a.txt"));
	EXPECT_EQ(upper, FindDirectChild(tree, nullptr, L"A.txt"));
	const auto renamed = FindDirectChild(tree, nullptr, L"a.TXT");
	ASSERT_NE(nullptr, renamed);
	EXPECT_EQ(renamed, TreeView_GetSelection(tree));
	EXPECT_TRUE(listings.cancelled.empty());
}

TEST_F(ExplorerToolRemoteMutation, PermanentRemovalRejectsNonemptyFoldersAndNeverFallsBackFromPlainDelete)
{
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"link"));
	ASSERT_TRUE(TreeView_SelectItem(tree, FindDirectChild(tree, nullptr, L"unversioned")));
	Key(VK_F2);
	EXPECT_EQ(nullptr, TreeView_GetEditControl(tree));
	Key(VK_DELETE, true);
	const auto folder = FindDirectChild(tree, nullptr, L"Data");
	ASSERT_NE(nullptr, folder);
	ASSERT_TRUE(TreeView_SelectItem(tree, folder));
	Key(VK_DELETE);
	Key(VK_DELETE, true, (1L << 30));
	EXPECT_EQ(0, confirmations);
	approved = false;
	Key(VK_DELETE, true);
	EXPECT_EQ(1, confirmations);
	EXPECT_EQ(0, submissions);
	approved = true;
	script->Expect("delete", {}, R"("path":"Data")", "not_empty");
	Key(VK_DELETE, true);
	ASSERT_TRUE(Until([&] { return FindDirectChild(tree, nullptr, LS(STR_WORKBENCH_EXPLORER_REMOTE_NOT_EMPTY)) != nullptr; }));
	EXPECT_EQ(folder, TreeView_GetSelection(tree));
	EXPECT_EQ(1u, listings.requests.size());
	ASSERT_TRUE(TreeView_SelectItem(tree, FindDirectChild(tree, nullptr, L"A.txt")));
	script->Expect("delete", "{}", R"("path":"A.txt")");
	Key(VK_DELETE, true);
	ASSERT_TRUE(Until([&] { return listings.requests.size() == 2; }));
	page.entries.erase(page.entries.begin() + 2);
	listings.Complete(1, page);
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"A.txt"));
	EXPECT_NE(nullptr, FindDirectChild(tree, nullptr, L"a.txt"));
	EXPECT_EQ(2, submissions);
}

TEST_F(ExplorerToolRemoteMutation, StaleVersionsDuringEditOrPromptNeverAuthorizeAReplacement)
{
	const auto lower = FindDirectChild(tree, nullptr, L"a.txt");
	ASSERT_NE(nullptr, lower);
	ASSERT_TRUE(TreeView_SelectItem(tree, lower));
	auto entry = remote::test::Entry("a.txt");
	entry.replace(entry.find(remote::test::kVersion), 64, 64, 'd');
	script->Expect("stat", entry);
	remote::test::Capture<remote::RemoteMetadata> replacement;
	ASSERT_NE(0u, files.Stat(L"a.txt", replacement));
	ASSERT_TRUE(Complete(replacement));
	ASSERT_TRUE(replacement.Get().Succeeded());
	auto changed = page;
	changed.entries[1] = replacement.Get().entry;
	InvalidateRoot();
	Key(VK_F2);
	ASSERT_TRUE(::SetWindowTextW(TreeView_GetEditControl(tree), L"new.txt"));
	listings.Complete(1, changed);
	(void)TreeView_EndEditLabelNow(tree, FALSE);
	EXPECT_EQ(0, confirmations);
	EXPECT_NE(nullptr, FindDirectChild(tree, nullptr, LS(STR_WORKBENCH_EXPLORER_REMOTE_CHANGE_STALE)));
	onConfirm = [&] {
		InvalidateRoot();
		listings.Complete(2, page);
	};
	Key(VK_DELETE, true);
	EXPECT_EQ(1, confirmations);
	EXPECT_EQ(0, submissions);
	EXPECT_EQ(lower, TreeView_GetSelection(tree));
	onConfirm = [&] { tool.SetRemoteRoot(L"Other", page.epoch, listings.Operations(), {}); };
	Key(VK_DELETE, true);
	EXPECT_EQ(2, confirmations);
	EXPECT_EQ(0, submissions);
}

TEST_F(ExplorerToolRemoteMutation, LostAcknowledgementForbidsReplayUntilExplicitRefresh)
{
	const auto lower = FindDirectChild(tree, nullptr, L"a.txt");
	ASSERT_NE(nullptr, lower);
	ASSERT_TRUE(TreeView_SelectItem(tree, lower));
	script->Expect("delete", {}, R"("path":"a.txt")", "lost_ack");
	Key(VK_DELETE, true);
	ASSERT_TRUE(Until([&] { return FindDirectChild(tree, nullptr, LS(STR_WORKBENCH_EXPLORER_REMOTE_CHANGE_UNKNOWN)) != nullptr; }));
	Key(VK_DELETE, true);
	EXPECT_FALSE(tool.BeginRenameEntry(L"a.txt"));
	EXPECT_EQ(1, confirmations);
	EXPECT_EQ(1, submissions);
	EXPECT_EQ(1u, listings.requests.size());
	EXPECT_EQ(lower, TreeView_GetSelection(tree));
	tool.Refresh();
	EXPECT_EQ(2u, listings.requests.size());
}

TEST(ExplorerTool, RemoteCreatesUseSelectedLinuxParentAndReconcileWithoutAWatcher)
{
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	RemoteListings listings;
	std::vector<std::wstring> opened;
	CExplorerTool tool;
	tool.SetRemoteRoot(L"Linux", 42, listings.WritableOperations(),
		[&](std::wstring_view path, ExplorerFileActivationKind kind) {
			EXPECT_EQ(ExplorerFileActivationKind::Pinned, kind);
			opened.emplace_back(path);
		});
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout({ 0, 0, 400, 300 }, 96);
	::ShowWindow(parent.get(), SW_SHOWNOACTIVATE);
	tool.Activate();
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	remote::RemotePage root;
	root.epoch = 42;
	root.entries = {
		{ .path = L"Src", .name = L"Src", .type = L"directory" },
		{ .path = L"src", .name = L"src", .type = L"directory" },
	};
	listings.Complete(0, root);
	const auto src = FindDirectChild(tree, nullptr, L"src");
	ASSERT_NE(nullptr, src);
	ASSERT_TRUE(TreeView_SelectItem(tree, src));
	ASSERT_TRUE(tool.CreateEntryFromSelection(false));
	const auto edit = TreeView_GetEditControl(tree);
	ASSERT_NE(nullptr, edit);
	ASSERT_EQ(2u, listings.requests.size());
	EXPECT_EQ(L"src", listings.requests[1].path);
	remote::RemotePage folder;
	folder.epoch = 42;
	listings.Complete(1, folder); // the expansion reply cannot displace the input
	EXPECT_EQ(edit, TreeView_GetEditControl(tree));
	ASSERT_TRUE(::SetWindowTextW(edit, L"\u540d:?."));
	(void)TreeView_EndEditLabelNow(tree, FALSE);
	ASSERT_EQ(1u, listings.creations.size());
	EXPECT_EQ(L"src/\u540d:?.", listings.creations[0].path);
	EXPECT_FALSE(listings.creations[0].directory);
	EXPECT_FALSE(tool.CreateEntryFromSelection(true)); // a publication is pending
	tool.Refresh();
	EXPECT_TRUE(listings.cancelled.empty());
	EXPECT_TRUE(opened.empty());
	listings.CompleteCreate(0);
	EXPECT_EQ((std::vector<std::wstring>{ L"src/\u540d:?." }), opened);
	ASSERT_EQ(3u, listings.requests.size());
	EXPECT_EQ(L"src", listings.requests.back().path);
	folder.entries = { { .path = L"src/\u540d:?.", .name = L"\u540d:?.", .type = L"file", .links = 1 } };
	listings.Complete(2, folder);
	const auto file = FindDirectChild(tree, src, L"\u540d:?.");
	ASSERT_NE(nullptr, file);
	EXPECT_EQ(file, TreeView_GetSelection(tree));
	ASSERT_TRUE(tool.CreateEntryFromSelection(true));
	ASSERT_TRUE(::SetWindowTextW(TreeView_GetEditControl(tree), L"Sub"));
	(void)TreeView_EndEditLabelNow(tree, FALSE);
	ASSERT_EQ(2u, listings.creations.size());
	EXPECT_EQ(L"src/Sub", listings.creations[1].path);
	EXPECT_TRUE(listings.creations[1].directory);
	listings.CompleteCreate(1);
	ASSERT_EQ(4u, listings.requests.size());
	folder.entries.push_back({ .path = L"src/Sub", .name = L"Sub", .type = L"directory" });
	listings.Complete(3, folder);
	const auto sub = FindDirectChild(tree, src, L"Sub");
	ASSERT_NE(nullptr, sub);
	EXPECT_EQ(sub, TreeView_GetSelection(tree));
	EXPECT_EQ(1u, opened.size());
}

TEST(ExplorerTool, RemoteCreateFailuresAndDisconnectNeverCommitToLocalStorageOrRetry)
{
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	RemoteListings listings;
	CExplorerTool tool;
	tool.SetCreateCommitCallback([](auto, auto, bool) { ADD_FAILURE() << "local mutation"; });
	tool.SetRemoteRoot(L"Linux", 42, listings.WritableOperations(),
		[](auto, auto) { ADD_FAILURE() << "unexpected activation"; });
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout({ 0, 0, 400, 300 }, 96);
	::ShowWindow(parent.get(), SW_SHOWNOACTIVATE);
	tool.Activate();
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	remote::RemotePage root;
	root.epoch = 42;
	root.entries = { { .path = L"kept", .name = L"kept", .type = L"file", .links = 1 } };
	listings.Complete(0, root);
	const auto kept = TreeView_GetRoot(tree);
	ASSERT_NE(nullptr, kept);
	ASSERT_TRUE(TreeView_SelectItem(tree, kept));
	const auto edit = [&](const wchar_t* name, bool cancel = false) {
		ASSERT_TRUE(tool.CreateEntryFromSelection(false));
		ASSERT_TRUE(::SetWindowTextW(TreeView_GetEditControl(tree), name));
		(void)TreeView_EndEditLabelNow(tree, cancel ? TRUE : FALSE);
	};
	edit(L"cancelled", true);
	edit(L"../outside");
	EXPECT_TRUE(listings.creations.empty());
	EXPECT_NE(nullptr, FindDirectChild(tree, nullptr, LS(STR_WORKBENCH_EXPLORER_REMOTE_CREATE_INVALID)));
	edit(L"kept");
	listings.CompleteCreate(0, L"exists");
	EXPECT_NE(nullptr, FindDirectChild(tree, nullptr, LS(STR_WORKBENCH_EXPLORER_REMOTE_CREATE_EXISTS)));
	edit(L"restricted");
	listings.CompleteCreate(1, L"permission_denied");
	EXPECT_NE(nullptr, FindDirectChild(tree, nullptr, LS(STR_WORKBENCH_EXPLORER_REMOTE_PERMISSION)));
	edit(L"uncertain");
	listings.CompleteCreate(2, L"outcome_unknown");
	EXPECT_NE(nullptr, FindDirectChild(tree, nullptr, LS(STR_WORKBENCH_EXPLORER_REMOTE_CREATE_UNKNOWN)));
	EXPECT_EQ(kept, TreeView_GetSelection(tree));
	EXPECT_EQ(kept, FindDirectChild(tree, nullptr, L"kept"));
	EXPECT_EQ(1u, listings.requests.size());
	ASSERT_EQ(3u, listings.creations.size());
	EXPECT_EQ(L"kept", listings.creations[0].path);
	edit(L"pending");
	tool.SetRemoteRoot(L"Disconnected", 0, {}, {});
	EXPECT_EQ((std::vector<std::uint64_t>{104}), listings.cancelled);
	listings.CompleteCreate(3);
	EXPECT_EQ(4u, listings.creations.size());
	EXPECT_FALSE(tool.CreateEntryFromSelection(false));
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"pending"));
}

TEST(ExplorerTool, RemotePagesPreserveCaseAndSelectOnlyRemoteRegularFiles)
{
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	RemoteListings listings;
	std::vector<std::wstring> opened;
	CExplorerTool tool;
	tool.SetFileActivationCallback([](std::wstring_view, ExplorerFileActivationKind) {
		ADD_FAILURE() << "remote file reached local activation";
	});
	tool.SetRemoteRoot(L"Linux", 42, listings.Operations(), [&](std::wstring_view path, ExplorerFileActivationKind kind) {
		EXPECT_EQ(ExplorerFileActivationKind::Pinned, kind);
		opened.emplace_back(path);
	});
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout({ 0, 0, 400, 300 }, 96);
	tool.Activate();
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	ASSERT_TRUE(tool.IsRemote());
	ASSERT_EQ(1u, listings.requests.size());
	EXPECT_TRUE(listings.requests[0].path.empty());
	EXPECT_FALSE(listings.requests[0].continued);
	ASSERT_NE(nullptr, TreeView_GetRoot(tree)); // Loading
	remote::RemotePage first;
	first.epoch = 42;
	first.entries = {
		{ .path = L"A", .name = L"A", .type = L"file", .links = 1 },
		{ .path = L"a", .name = L"a", .type = L"file", .links = 1 },
	};
	first.nextCursor.emplace();
	listings.Complete(0, std::move(first));
	const auto upper = FindDirectChild(tree, nullptr, L"A");
	const auto lower = FindDirectChild(tree, nullptr, L"a");
	ASSERT_NE(nullptr, upper);
	ASSERT_NE(nullptr, lower);
	const auto more = TreeView_GetNextSibling(tree, lower);
	ASSERT_NE(nullptr, more);
	MSG enter{ tree, WM_KEYDOWN, VK_RETURN };
	ASSERT_TRUE(TreeView_SelectItem(tree, more));
	ASSERT_TRUE(tool.PreTranslateMessage(enter));
	ASSERT_TRUE(tool.PreTranslateMessage(enter));
	ASSERT_TRUE(PumpMessagesUntil([&] { return listings.requests.size() == 2; }, std::chrono::seconds(1)));
	EXPECT_TRUE(listings.requests[1].continued);
	EXPECT_TRUE(opened.empty());
	remote::RemotePage second;
	second.epoch = 42;
	second.entries = {
		{ .path = L"src", .name = L"src", .type = L"directory" },
		{ .path = L"link", .name = L"link", .type = L"symlink", .links = 1 },
		{ .path = L"hard", .name = L"hard", .type = L"file", .links = 2 },
		{ .path = L"../bad", .name = L"bad", .type = L"file", .links = 1 },
	};
	second.unsupportedNames = 1;
	listings.Complete(1, std::move(second));
	const auto src = TreeView_GetRoot(tree);
	ASSERT_NE(nullptr, src);
	EXPECT_EQ(L"src", ItemText(tree, src));
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"link"));
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"hard"));
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"bad"));
	EXPECT_NE(nullptr, TreeView_GetNextSibling(tree, lower)); // Unsupported entries
	ASSERT_TRUE(TreeView_Expand(tree, src, TVE_EXPAND));
	ASSERT_EQ(3u, listings.requests.size());
	EXPECT_EQ(L"src", listings.requests[2].path);
	EXPECT_FALSE(listings.requests[2].continued);
	remote::RemotePage content;
	content.epoch = 42;
	content.entries = {
		{ .path = L"src/\u540d:?. ", .name = L"\u540d:?. ", .type = L"file", .links = 1 },
	};
	listings.Complete(2, std::move(content));
	const auto child = FindDirectChild(tree, src, L"\u540d:?. ");
	ASSERT_NE(nullptr, child);
	for (auto item : { upper, lower, child }) {
		const auto count = opened.size();
		ASSERT_TRUE(TreeView_SelectItem(tree, item));
		ASSERT_TRUE(tool.PreTranslateMessage(enter));
		ASSERT_TRUE(PumpMessagesUntil([&] { return opened.size() == count + 1; }, std::chrono::seconds(1)));
	}
	EXPECT_EQ((std::vector<std::wstring>{ L"A", L"a", L"src/\u540d:?. " }), opened);
	EXPECT_FALSE(tool.BeginRenameEntry(L"src"));
	EXPECT_FALSE(tool.BeginCreateEntry(L"src", false));
	EXPECT_FALSE(tool.CreateEntryFromSelection(true));
	EXPECT_EQ(L"src/\u540d:?. ", tool.RelativePathLabel(L"src/\u540d:?. "));
}

TEST(ExplorerTool, SwitchingRemoteFoldersKeepsTheTreeAndRejectsLateRepliesAtTheSameEpoch)
{
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	RemoteListings first, second;
	CExplorerTool tool;
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout({ 0, 0, 400, 300 }, 96);
	tool.Activate();
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	EXPECT_EQ(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_VISIBLE);

	tool.SetRemoteRoot(L"/first", 1, first.Operations(), {});
	ASSERT_EQ(1u, first.requests.size());
	EXPECT_NE(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_VISIBLE);

	// During a folder change the old provider is revoked before the next
	// one is published. No local root should appear in that interval.
	tool.SetRemoteRoot(L"Linux", 0, {}, {});
	EXPECT_TRUE(tool.IsRemote());
	EXPECT_EQ((std::vector<std::uint64_t>{ 1 }), first.cancelled);
	EXPECT_NE(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_VISIBLE);
	EXPECT_FALSE(tool.BeginCreateEntry(L"", false));

	// A different connection can have the same epoch and operation number.
	tool.SetRemoteRoot(L"/second", 1, second.Operations(), {});
	ASSERT_EQ(1u, second.requests.size());
	remote::RemotePage current;
	current.epoch = 1;
	current.entries = { { .path = L"second.txt", .name = L"second.txt", .type = L"file", .links = 1 } };
	second.Complete(0, std::move(current));
	remote::RemotePage late;
	late.epoch = 1;
	late.entries = { { .path = L"first.txt", .name = L"first.txt", .type = L"file", .links = 1 } };
	first.Complete(0, std::move(late));
	EXPECT_EQ(tree, ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr));
	EXPECT_NE(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_VISIBLE);
	EXPECT_EQ(1u, TreeView_GetCount(tree));
	EXPECT_NE(nullptr, FindDirectChild(tree, nullptr, L"second.txt"));
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"first.txt"));

	tool.ClearRemoteRoot();
	EXPECT_FALSE(tool.IsRemote());
	EXPECT_EQ(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_VISIBLE);
}

TEST(ExplorerTool, RemoteRefreshDisconnectAndCloseFencePendingReadsAndActivations)
{
	TemporaryDirectory local;
	CreateEmptyFile(local.Path() / L"local.txt");
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	RemoteListings listings;
	CExplorerTool tool;
	tool.SetRoot(local.Path().wstring());
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout({ 0, 0, 400, 300 }, 96);
	tool.Activate();
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	tool.SetRemoteRoot(L"Linux", 1, listings.Operations(), [](std::wstring_view, ExplorerFileActivationKind) {
		ADD_FAILURE() << "stale activation";
	});
	tool.SetRoot(L"C:\\unrelated");
	EXPECT_TRUE(tool.GetRoot().empty());
	tool.Refresh();
	ASSERT_EQ(2u, listings.requests.size());
	EXPECT_EQ((std::vector<std::uint64_t>{ 1 }), listings.cancelled);
	remote::RemotePage stale;
	stale.epoch = 1;
	stale.entries = { { .path = L"stale", .name = L"stale", .type = L"file", .links = 1 } };
	listings.Complete(0, stale);
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"stale"));
	remote::RemotePage denied;
	denied.epoch = 1;
	denied.errorCode = L"permission_denied";
	listings.Complete(1, std::move(denied));
	EXPECT_EQ(1u, TreeView_GetCount(tree));
	tool.Refresh();
	remote::RemotePage empty;
	empty.epoch = 1;
	listings.Complete(2, std::move(empty));
	EXPECT_EQ(1u, TreeView_GetCount(tree));
	tool.Refresh();
	listings.Complete(3, stale);
	const auto item = FindDirectChild(tree, nullptr, L"stale");
	ASSERT_NE(nullptr, item);
	ASSERT_TRUE(TreeView_SelectItem(tree, item));
	MSG enter{ tree, WM_KEYDOWN, VK_RETURN };
	ASSERT_TRUE(tool.PreTranslateMessage(enter));
	tool.SetRemoteRoot(L"Other", 2, listings.Operations(), {});
	listings.Complete(4, stale); // wrong epoch
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"stale"));
	tool.SetRemoteRoot(L"Offline", 0, {}, {});
	EXPECT_TRUE(tool.IsRemote());
	EXPECT_EQ(1u, TreeView_GetCount(tree)); // Explicit unavailable state
	tool.ClearRemoteRoot();
	EXPECT_FALSE(tool.IsRemote());
	EXPECT_EQ(local.Path().wstring(), tool.GetRoot());
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, nullptr, L"local.txt") != nullptr;
	}, std::chrono::seconds(10)));
	tool.SetRemoteRoot(L"Linux", 1, listings.Operations(), {});
	tool.Close();
	EXPECT_EQ((std::vector<std::uint64_t>{ 1, 6 }), listings.cancelled);
	listings.Complete(5, std::move(stale)); // A late completion owns no cxx::WindowMessage::Handle.
}

TEST(ExplorerTool, RemoteRevealFollowsOnlyExactAncestorsWithoutReopeningOrTakingFocus)
{
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	RemoteListings listings;
	CExplorerTool tool;
	tool.SetRemoteRoot(L"Linux", 41, listings.Operations(), [](auto, auto) { ADD_FAILURE() << "reopened"; });
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout({ 0, 0, 400, 300 }, 96);
	tool.Activate();
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	const auto focus = ::GetFocus();
	tool.RevealRemoteFile(41, L"dir/a");
	tool.RevealRemoteFile(40, L"Dir/a");
	EXPECT_EQ(1u, listings.requests.size());

	remote::RemotePage page;
	page.epoch = 41;
	page.entries = { { .path = L"Dir", .name = L"Dir", .type = L"directory" } };
	page.nextCursor.emplace();
	listings.Complete(0, page);
	ASSERT_TRUE(PumpMessagesUntil([&] { return listings.requests.size() == 2; }, std::chrono::seconds(1)));
	EXPECT_TRUE(listings.requests[1].continued);
	page.nextCursor.reset();
	page.entries = { { .path = L"dir", .name = L"dir", .type = L"directory" } };
	listings.Complete(1, page);
	ASSERT_TRUE(PumpMessagesUntil([&] { return listings.requests.size() == 3; }, std::chrono::seconds(1)));
	EXPECT_EQ(L"dir", listings.requests[2].path);
	tool.RevealRemoteFile(41, L"dir/a");
	EXPECT_EQ(3u, listings.requests.size());
	page.entries = {
		{ .path = L"dir/a", .name = L"a", .type = L"file", .links = 1 },
		{ .path = L"dir/A", .name = L"A", .type = L"file", .links = 1 }
	};
	listings.Complete(2, page);
	const auto dir = FindDirectChild(tree, nullptr, L"dir");
	ASSERT_NE(nullptr, dir);
	const auto lower = FindDirectChild(tree, dir, L"a");
	ASSERT_NE(nullptr, lower);
	ASSERT_TRUE(PumpMessagesUntil([&] { return TreeView_GetSelection(tree) == lower; }, std::chrono::seconds(1)));
	EXPECT_NE(0u, TreeView_GetItemState(tree, dir, TVIS_EXPANDED));
	tool.RevealRemoteFile(41, L"dir/A");
	EXPECT_EQ(FindDirectChild(tree, dir, L"A"), TreeView_GetSelection(tree));
	EXPECT_EQ(3u, listings.requests.size());
	EXPECT_EQ(focus, ::GetFocus());
}

TEST(ExplorerTool, RemoteRevealYieldsToNavigationStopsAtPageLimitAndDropsOldSessions)
{
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	RemoteListings listings;
	CExplorerTool tool;
	tool.SetRemoteRoot(L"Linux", 1, listings.Operations(), {});
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout({ 0, 0, 400, 300 }, 96);
	tool.Activate();
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	remote::RemotePage page;
	page.epoch = 1;
	page.entries = {
		{ .path = L"dir", .name = L"dir", .type = L"directory" },
		{ .path = L"file", .name = L"file", .type = L"file", .links = 1 }
	};
	page.nextCursor.emplace();
	listings.Complete(0, page);
	tool.RevealRemoteFile(1, L"dir/child");
	const auto file = FindDirectChild(tree, nullptr, L"file");
	ASSERT_NE(nullptr, file);
	ASSERT_EQ(2u, listings.requests.size());
	ASSERT_TRUE(TreeView_SelectItem(tree, file));
	::SendMessageW(tree, WM_KEYDOWN, VK_END, 0);
	const auto chosen = TreeView_GetSelection(tree);
	page.entries = { { .path = L"dir/child", .name = L"child", .type = L"file", .links = 1 } };
	listings.Complete(1, page);
	const auto drain = [] { (void)PumpMessagesUntil([] { return true; }, std::chrono::milliseconds(1)); };
	drain();
	EXPECT_EQ(chosen, TreeView_GetSelection(tree));

	tool.RevealRemoteFile(1, L"unlisted");
	page.entries.clear();
	for (std::size_t i = 2; i < 9; ++i) {
		ASSERT_EQ(i + 1, listings.requests.size());
		ASSERT_TRUE(listings.requests[i].continued);
		listings.Complete(i, page);
		drain();
	}
	EXPECT_EQ(9u, listings.requests.size());
	tool.SetRemoteRoot(L"Other", 2, listings.Operations(), {});
	tool.RevealRemoteFile(2, L"dir/child");
	tool.SetRemoteRoot(L"Third", 3, listings.Operations(), {});
	listings.Complete(9, page);
	page.epoch = 3;
	page.entries = { { .path = L"dir", .name = L"dir", .type = L"directory" } };
	listings.Complete(10, page);
	drain();
	EXPECT_EQ(11u, listings.requests.size());
	EXPECT_EQ(0u, TreeView_GetItemState(tree, FindDirectChild(tree, nullptr, L"dir"), TVIS_EXPANDED));
}

TEST(ExplorerTool, RemoteWatchReconcilesOnlyExpandedListingsAndRetainsRowsOnFailure)
{
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	RemoteListings listings;
	std::vector<std::wstring> watched;
	remote::RemoteFiles::WatchCallback listener;
	auto operations = listings.Operations();
	operations.watch = [&](auto paths, auto receive) {
		watched = std::move(paths);
		listener = std::move(receive);
	};
	CExplorerTool tool;
	tool.SetRemoteRoot(L"Linux", 41, std::move(operations), [](auto, auto) { ADD_FAILURE() << "unexpected activation"; });
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout({ 0, 0, 400, 300 }, 96);
	tool.Activate();
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	remote::RemotePage root;
	root.epoch = 41;
	root.entries = {
		{ .path = L"dir", .name = L"dir", .type = L"directory" },
		{ .path = L"file", .name = L"file", .type = L"file", .links = 1 },
	};
	listings.Complete(0, root);
	EXPECT_EQ((std::vector<std::wstring>{ L"" }), watched);
	const auto dir = FindDirectChild(tree, nullptr, L"dir");
	const auto file = FindDirectChild(tree, nullptr, L"file");
	ASSERT_NE(nullptr, file);
	ASSERT_NE(nullptr, dir);
	ASSERT_TRUE(TreeView_Expand(tree, dir, TVE_EXPAND));
	remote::RemotePage nested;
	nested.epoch = 41;
	nested.entries = { { .path = L"dir/a", .name = L"a", .type = L"file", .links = 1 } };
	listings.Complete(1, nested);
	ASSERT_EQ((std::vector<std::wstring>{ L"", L"dir" }), watched);
	ASSERT_TRUE(listener);
	auto notify = [&](std::uint64_t epoch, std::vector<std::wstring> paths) {
		remote::RemoteChanges hint;
		hint.epoch = epoch;
		hint.paths = std::move(paths);
		auto callback = listener;
		callback(std::move(hint));
	};
	notify(40, { L"dir" });
	notify(41, { L"DIR", L"outside" });
	EXPECT_EQ(2u, listings.requests.size());
	notify(41, { L"dir", L"dir" });
	ASSERT_EQ(3u, listings.requests.size());
	EXPECT_EQ(L"dir", listings.requests.back().path);
	remote::RemotePage denied;
	denied.epoch = 41;
	denied.errorCode = L"permission_denied";
	listings.Complete(2, denied);
	EXPECT_NE(nullptr, FindDirectChild(tree, dir, L"a"));
	notify(41, { L"dir" });
	nested.entries = { { .path = L"dir/A", .name = L"A", .type = L"file", .links = 1 } };
	listings.Complete(3, nested);
	EXPECT_EQ(nullptr, FindDirectChild(tree, dir, L"a"));
	const auto upper = FindDirectChild(tree, dir, L"A");
	ASSERT_NE(nullptr, upper);
	ASSERT_TRUE(TreeView_SelectItem(tree, upper));
	notify(41, { L"" });
	root.entries.erase(root.entries.begin() + 1);
	listings.Complete(4, root);
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"file"));
	EXPECT_EQ(dir, FindDirectChild(tree, nullptr, L"dir"));
	EXPECT_EQ(upper, TreeView_GetSelection(tree));
	ASSERT_TRUE(TreeView_Expand(tree, dir, TVE_COLLAPSE));
	EXPECT_EQ((std::vector<std::wstring>{ L"" }), watched);
	notify(41, { L"dir" });
	EXPECT_EQ(5u, listings.requests.size());
	tool.SetFilesPaneExpanded(false);
	EXPECT_TRUE(watched.empty());
	tool.SetFilesPaneExpanded(true);
	EXPECT_EQ((std::vector<std::wstring>{ L"" }), watched);
	tool.Deactivate();
	EXPECT_TRUE(watched.empty());
	tool.Activate();
	auto stale = listener;
	tool.Close();
	EXPECT_TRUE(watched.empty());
	ASSERT_TRUE(stale);
	stale({ { 41, {}, {} }, { L"" } });
	EXPECT_EQ(5u, listings.requests.size());
}

TEST(ExplorerTool, RemoteWatchStagesTheDisclosedPagesBeforeReplacingTheSnapshot)
{
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	RemoteListings listings;
	remote::RemoteFiles::WatchCallback listener;
	auto operations = listings.Operations();
	operations.watch = [&](auto, auto receive) { listener = std::move(receive); };
	CExplorerTool tool;
	tool.SetRemoteRoot(L"Linux", 7, std::move(operations), {});
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout({ 0, 0, 400, 300 }, 96);
	tool.Activate();
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	remote::RemotePage first;
	first.epoch = 7;
	first.entries = { { .path = L"a", .name = L"a", .type = L"file", .links = 1 } };
	first.nextCursor.emplace();
	listings.Complete(0, first);
	const auto more = TreeView_GetNextSibling(tree, TreeView_GetRoot(tree));
	ASSERT_NE(nullptr, more);
	ASSERT_TRUE(TreeView_SelectItem(tree, more));
	MSG enter{ tree, WM_KEYDOWN, VK_RETURN };
	ASSERT_TRUE(tool.PreTranslateMessage(enter));
	ASSERT_TRUE(PumpMessagesUntil([&] { return listings.requests.size() == 2; }, std::chrono::seconds(1)));
	remote::RemotePage second;
	second.epoch = 7;
	second.entries = { { .path = L"b", .name = L"b", .type = L"file", .links = 1 } };
	listings.Complete(1, second);
	ASSERT_TRUE(listener);
	listener({ { 7, {}, {} }, { L"" } });
	first.entries = { { .path = L"c", .name = L"c", .type = L"file", .links = 1 } };
	listings.Complete(2, first);
	ASSERT_EQ(4u, listings.requests.size());
	EXPECT_TRUE(listings.requests[3].continued);
	EXPECT_NE(nullptr, FindDirectChild(tree, nullptr, L"a"));
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"c"));
	listings.Complete(3, second);
	EXPECT_EQ(nullptr, FindDirectChild(tree, nullptr, L"a"));
	EXPECT_NE(nullptr, FindDirectChild(tree, nullptr, L"b"));
	EXPECT_NE(nullptr, FindDirectChild(tree, nullptr, L"c"));
}

TEST(ExplorerTool, WorkspaceLabelsUseTheMostSpecificFolderWithoutAnImplicitCommandTarget)
{
	CExplorerTool tool;
	tool.SetWorkspaceFolders({ { L"C:\\src", L"Main" }, { L"C:\\src\\nested", L"Tests" } }, L"Example");
	EXPECT_TRUE(tool.GetRoot().empty());
	EXPECT_TRUE(tool.IsWorkspaceFolder(L"c:\\SRC\\nested"));
	EXPECT_FALSE(tool.IsWorkspaceFolder(L"C:\\src\\nested\\lib"));
	EXPECT_EQ(L"Tests", tool.RelativePathLabel(L"C:\\src\\nested"));
	EXPECT_EQ(L"Tests \u2022 file.txt", tool.RelativePathLabel(L"C:\\src\\nested\\file.txt"));
	EXPECT_EQ(L"Main \u2022 nested2\\file.txt", tool.RelativePathLabel(L"C:\\src\\nested2\\file.txt"));
	EXPECT_EQ(L"C:\\src2\\file.txt", tool.RelativePathLabel(L"C:\\src2\\file.txt"));
	tool.SetRoot(L"C:\\src");
	EXPECT_EQ(L"nested\\file.txt", tool.RelativePathLabel(L"C:\\src\\nested\\file.txt"));
	EXPECT_FALSE(tool.IsWorkspaceFolder(L"C:\\src\\nested"));
	tool.SetWorkspaceFolders({ { L"C:\\src", L"Main" }, { L"", L"Other" } });
	EXPECT_TRUE(tool.GetRoot().empty());
	EXPECT_FALSE(tool.IsWorkspaceFolder(L"C:\\src"));
}

TEST(ExplorerTool, WorkspaceFoldersKeepOrderAndSelectionByPathAndDiscardRemovedRootActivations)
{
	TemporaryDirectory first, second, third;
	const auto a = first.Path().wstring(), b = second.Path().wstring(), c = third.Path().wstring();
	CreateEmptyFile(first.Path() / L"same.txt");
	CreateEmptyFile(second.Path() / L"same.txt");
	CreateEmptyFile(third.Path() / L"other.txt");
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	std::vector<std::wstring> opened;
	CExplorerTool tool;
	tool.SetWorkspaceFolders({ { b, L"Zulu" }, { a, L"Alpha" } }, L"Project");
	tool.SetFileActivationCallback([&](std::wstring_view path, ExplorerFileActivationKind kind) {
		EXPECT_EQ(ExplorerFileActivationKind::Pinned, kind);
		opened.emplace_back(path);
	});
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout(RECT{ 0, 0, 400, 300 }, 96);
	tool.Activate();
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	const auto zulu = TreeView_GetRoot(tree);
	ASSERT_NE(nullptr, zulu);
	const auto alpha = TreeView_GetNextSibling(tree, zulu);
	ASSERT_NE(nullptr, alpha);
	EXPECT_EQ(L"Zulu", ItemText(tree, zulu));
	EXPECT_EQ(L"Alpha", ItemText(tree, alpha));
	EXPECT_FALSE(tool.BeginRenameEntry(b));
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, zulu, L"same.txt") && FindDirectChild(tree, alpha, L"same.txt");
	}, std::chrono::seconds(10)));
	MSG enter{ tree, WM_KEYDOWN, VK_RETURN };
	const auto firstFile = FindDirectChild(tree, alpha, L"same.txt");
	const auto secondFile = FindDirectChild(tree, zulu, L"same.txt");
	ASSERT_TRUE(TreeView_SelectItem(tree, firstFile));
	ASSERT_TRUE(tool.PreTranslateMessage(enter));
	ASSERT_TRUE(PumpMessagesUntil([&] { return opened.size() == 1; }, std::chrono::seconds(1)));
	EXPECT_EQ((first.Path() / L"same.txt").wstring(), opened.front());
	ASSERT_TRUE(TreeView_SelectItem(tree, secondFile));
	ASSERT_TRUE(tool.PreTranslateMessage(enter));
	ASSERT_TRUE(PumpMessagesUntil([&] { return opened.size() == 2; }, std::chrono::seconds(1)));
	EXPECT_EQ((second.Path() / L"same.txt").wstring(), opened.back());

	tool.SetWorkspaceFolders({ { a, L"Alpha" }, { c, L"Additional" }, { b, L"Renamed" } }, L"Project");
	EXPECT_EQ(alpha, TreeView_GetRoot(tree));
	const auto additional = TreeView_GetNextSibling(tree, alpha);
	ASSERT_NE(nullptr, additional);
	EXPECT_EQ(zulu, TreeView_GetNextSibling(tree, additional));
	EXPECT_EQ(L"Renamed", ItemText(tree, zulu));
	EXPECT_EQ(secondFile, TreeView_GetSelection(tree));
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, additional, L"other.txt") != nullptr;
	}, std::chrono::seconds(10)));
	ASSERT_TRUE(tool.PreTranslateMessage(enter));
	tool.SetWorkspaceFolders({ { c, L"Additional" }, { a, L"Alpha" } }, L"Project");
	EXPECT_EQ(additional, TreeView_GetRoot(tree));
	EXPECT_EQ(nullptr, TreeView_GetSelection(tree));
	EXPECT_FALSE(tool.CreateEntryFromSelection(false));
	EXPECT_FALSE(tool.BeginCreateEntry(b, false));
	tool.SetRoot(a);
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, kWorkspaceLevel, L"same.txt") != nullptr;
	}, std::chrono::seconds(10)));
	EXPECT_EQ(2u, opened.size());
	EXPECT_EQ(a, tool.GetRoot());
	tool.SetRoot({});
	EXPECT_EQ(nullptr, TreeView_GetRoot(tree));
	EXPECT_FALSE(tool.CreateEntryFromSelection(true));
	tool.Close();
	EXPECT_TRUE(PumpMessagesUntil([&] {
		return tool.GetWorkerState() == workbench::explorer::ExplorerWorkerState::Stopped;
	}, std::chrono::seconds(2)));
}

TEST(ExplorerTool, WorkspaceWatchesEachRootAndCreatesUnderTheSelectedFolderOnly)
{
	TemporaryDirectory first, second;
	const auto a = first.Path().wstring(), b = second.Path().wstring();
	CreateEmptyFile(second.Path() / L"second.txt");
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	std::vector<std::wstring> targets;
	CExplorerTool tool;
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout(RECT{ 0, 0, 400, 300 }, 96);
	::ShowWindow(parent.get(), SW_SHOWNOACTIVATE);
	tool.SetCreateCommitCallback([&](std::wstring_view path, std::wstring_view name, bool directory) {
		EXPECT_EQ(L"created.txt", name);
		EXPECT_FALSE(directory);
		targets.emplace_back(path);
	});
	tool.SetWorkspaceFolders({ { a, L"First" }, { b, L"Second" } });
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	const auto firstRow = FindDirectChild(tree, kWorkspaceLevel, L"First");
	const auto secondRow = FindDirectChild(tree, kWorkspaceLevel, L"Second");
	ASSERT_NE(nullptr, firstRow);
	ASSERT_NE(nullptr, secondRow);
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return TreeView_GetChild(tree, firstRow) == nullptr && FindDirectChild(tree, secondRow, L"second.txt")
			&& tool.GetWorkerState() == workbench::explorer::ExplorerWorkerState::Idle;
	}, std::chrono::seconds(10)));
	tool.SetFilesPaneExpanded(false);
	CreateEmptyFile(first.Path() / L"a-new.txt");
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, firstRow, L"a-new.txt") != nullptr;
	}, std::chrono::seconds(10)));
	EXPECT_EQ(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_VISIBLE);
	tool.SetFilesPaneExpanded(true);
	CreateEmptyFile(second.Path() / L"b-new.txt");
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, secondRow, L"b-new.txt") != nullptr;
	}, std::chrono::seconds(10)));
	EXPECT_EQ(nullptr, FindDirectChild(tree, firstRow, L"b-new.txt"));
	ASSERT_TRUE(TreeView_SelectItem(tree, FindDirectChild(tree, secondRow, L"second.txt")));
	ASSERT_TRUE(tool.CreateEntryFromSelection(false));
	const auto edit = TreeView_GetEditControl(tree);
	ASSERT_NE(nullptr, edit);
	ASSERT_TRUE(::SetWindowTextW(edit, L"created.txt"));
	(void)TreeView_EndEditLabelNow(tree, FALSE);
	ASSERT_EQ(1u, targets.size());
	EXPECT_EQ(b, targets.front());
	ASSERT_TRUE(TreeView_SelectItem(tree, firstRow));
	ASSERT_TRUE(tool.CreateEntryFromSelection(false));
	tool.SetWorkspaceFolders({ { b, L"Second" }, { (second.Path() / L"sub").wstring(), L"New" } });
	EXPECT_EQ(nullptr, TreeView_GetEditControl(tree));
	EXPECT_EQ(1u, targets.size());
	tool.Close();
	EXPECT_TRUE(PumpMessagesUntil([&] {
		return tool.GetWorkerState() == workbench::explorer::ExplorerWorkerState::Stopped;
	}, std::chrono::seconds(2)));
}

TEST(ExplorerTool, ProductionWorkerEnumeratesOnlyExpandedDirectoriesAndStopsOnClose)
{
	TemporaryDirectory root;
	const auto childDirectory = root.Path() / L"child";
	ASSERT_TRUE(std::filesystem::create_directory(childDirectory));
	CreateEmptyFile(childDirectory / L"nested.txt");
	CreateEmptyFile(root.Path() / L"root.txt");

	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	CExplorerTool tool;
	tool.SetRoot(root.Path().wstring());
	ASSERT_TRUE(tool.Create(parent.get()));
	const cxx::WindowMessage::Handle tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	EXPECT_EQ(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_BORDER);
	EXPECT_EQ(0, ::GetWindowLongPtrW(tree, GWL_EXSTYLE) &
		(WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE));
	EXPECT_NE(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & TVS_NOHSCROLL);
	EXPECT_EQ(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_HSCROLL);
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, kWorkspaceLevel, L"child") != nullptr &&
			FindDirectChild(tree, kWorkspaceLevel, L"root.txt") != nullptr;
	}, std::chrono::seconds(2)));

	const auto childItem = FindDirectChild(tree, kWorkspaceLevel, L"child");
	ASSERT_NE(nullptr, childItem);
	EXPECT_EQ(nullptr, FindDirectChild(tree, childItem, L"nested.txt"));
	ASSERT_TRUE(TreeView_Expand(tree, childItem, TVE_EXPAND));
	EXPECT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, childItem, L"nested.txt") != nullptr;
	}, std::chrono::seconds(2)));
	EXPECT_TRUE(IsExpanded(tree, childItem));

	tool.CollapseAllFolders();
	EXPECT_FALSE(IsExpanded(tree, childItem));

	tool.Close();
	// Close hands the worker to bounded asynchronous retirement.
	EXPECT_TRUE(PumpMessagesUntil([&] {
		return tool.GetWorkerState() == workbench::explorer::ExplorerWorkerState::Stopped;
	}, std::chrono::seconds(2)));
	EXPECT_EQ(workbench::explorer::ExplorerWorkerState::Stopped, tool.GetWorkerState());
}

TEST(ExplorerTool, PreviewReusesOneEditorUntilDoubleClickOrEditPinsIt)
{
	auto first = PlanExplorerEditorActivation(
		false, false, ExplorerFileActivationKind::Preview);
	EXPECT_EQ(ExplorerEditorActivationAction::OpenNewEditor, first.action);
	ASSERT_TRUE(first.nextEditorIsPreview);

	auto second = PlanExplorerEditorActivation(
		first.nextEditorIsPreview, false, ExplorerFileActivationKind::Preview);
	EXPECT_EQ(ExplorerEditorActivationAction::ReplaceCurrentPreview, second.action);
	ASSERT_TRUE(second.nextEditorIsPreview);

	auto pinned = PlanExplorerEditorActivation(
		second.nextEditorIsPreview, true, ExplorerFileActivationKind::Pinned);
	EXPECT_EQ(ExplorerEditorActivationAction::ActivateCurrent, pinned.action);
	ASSERT_FALSE(pinned.nextEditorIsPreview);

	const auto afterEdit = PlanExplorerEditorActivation(
		false, false, ExplorerFileActivationKind::Preview);
	EXPECT_EQ(ExplorerEditorActivationAction::OpenNewEditor, afterEdit.action);
	EXPECT_TRUE(afterEdit.nextEditorIsPreview);
}

TEST(ExplorerTool, UsesOverlayVerticalScrollbarWithoutHorizontalScrollbar)
{
	TemporaryDirectory root;
	for (int index = 0; index < 40; ++index) {
		CreateEmptyFile(root.Path() / (L"file-with-a-long-name-" + std::to_wstring(index) + L".txt"));
	}

	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	CExplorerTool tool;
	tool.SetRoot(root.Path().wstring());
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout(RECT{ 0, 0, 180, 100 }, 96);
	const cxx::WindowMessage::Handle tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	ASSERT_TRUE(PumpMessagesUntil([&] { return TreeView_GetCount(tree) >= 40; }, std::chrono::seconds(2)));
	const cxx::WindowMessage::Handle overlay = ::FindWindowExW(
		tool.GetHwnd(), nullptr, L"SakuraWorkbenchOverlayScrollbar", nullptr);
	ASSERT_NE(nullptr, overlay);
	EXPECT_NE(0, ::GetWindowLongPtrW(overlay, GWL_STYLE) & WS_VISIBLE);
	EXPECT_EQ(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & (WS_HSCROLL | WS_VSCROLL));
	EXPECT_NE(0, ::GetWindowLongPtrW(tree, GWL_STYLE) & WS_CLIPSIBLINGS);
	const HTREEITEM first = TreeView_GetFirstVisible(tree);
	ASSERT_NE(nullptr, first);
	RECT track{};
	ASSERT_TRUE(::GetClientRect(overlay, &track));
	ASSERT_GT(track.bottom, 20);
	const int pointerX = (track.left + track.right) / 2;
	const int trackBottom = track.bottom - 2;
	(void)::SendMessageW(overlay, WM_LBUTTONDOWN, MK_LBUTTON,
		MAKELPARAM(pointerX, trackBottom));
	(void)::SendMessageW(overlay, WM_LBUTTONUP, 0,
		MAKELPARAM(pointerX, trackBottom));
	const HTREEITEM afterTrackClick = TreeView_GetFirstVisible(tree);
	EXPECT_NE(first, afterTrackClick);
	SCROLLINFO afterTrackScroll{ sizeof(afterTrackScroll), SIF_RANGE | SIF_PAGE | SIF_POS };
	ASSERT_TRUE(::GetScrollInfo(tree, SB_VERT, &afterTrackScroll));
	EXPECT_GE(afterTrackScroll.nPos,
		afterTrackScroll.nMax - static_cast<int>(afterTrackScroll.nPage));
	(void)::SendMessageW(overlay, WM_MOUSEWHEEL,
		MAKEWPARAM(0, static_cast<WORD>(WHEEL_DELTA)), 0);
	EXPECT_NE(afterTrackClick, TreeView_GetFirstVisible(tree));
	ASSERT_TRUE(TreeView_SelectSetFirstVisible(tree, TreeView_GetRoot(tree)));
	tool.Layout(RECT{ 0, 0, 180, 100 }, 96);
	(void)::SendMessageW(overlay, WM_LBUTTONDOWN, MK_LBUTTON,
		MAKELPARAM(pointerX, 2));
	EXPECT_EQ(overlay, ::GetCapture());
	(void)::SendMessageW(overlay, WM_MOUSEMOVE, MK_LBUTTON,
		MAKELPARAM(pointerX, trackBottom));
	(void)::SendMessageW(overlay, WM_LBUTTONUP, 0,
		MAKELPARAM(pointerX, trackBottom));
	EXPECT_NE(first, TreeView_GetFirstVisible(tree));
	EXPECT_NE(overlay, ::GetCapture());

	tool.Close();
}

TEST(ExplorerTool, SingleClickActivatesHitFileFromNativeClickNotification)
{
	TemporaryDirectory root;
	ASSERT_TRUE(std::filesystem::create_directory(root.Path() / L"child"));
	const auto firstFilePath = root.Path() / L"first.txt";
	const auto secondFilePath = root.Path() / L"second.txt";
	CreateEmptyFile(firstFilePath);
	CreateEmptyFile(secondFilePath);

	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	CExplorerTool tool;
	std::wstring activatedPath;
	ExplorerFileActivationKind activatedKind = ExplorerFileActivationKind::Pinned;
	int activationCount = 0;
	tool.SetFileActivationCallback([&](std::wstring_view path, ExplorerFileActivationKind kind) {
		activatedPath = path;
		activatedKind = kind;
		++activationCount;
	});
	tool.SetRoot(root.Path().wstring());
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout(RECT{ 0, 0, 400, 300 }, 96);
	::ShowWindow(parent.get(), SW_SHOWNOACTIVATE);
	::UpdateWindow(parent.get());
	const cxx::WindowMessage::Handle tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, kWorkspaceLevel, L"child") != nullptr &&
			FindDirectChild(tree, kWorkspaceLevel, L"first.txt") != nullptr &&
			FindDirectChild(tree, kWorkspaceLevel, L"second.txt") != nullptr;
	}, std::chrono::seconds(2)));

	// Activating a file must not rebuild the tree, so the first top-level row
	// has to stay the same item afterwards.
	const auto firstTopLevelItem = TreeView_GetRoot(tree);
	ASSERT_NE(nullptr, firstTopLevelItem);
	const auto firstFileItem = FindDirectChild(tree, kWorkspaceLevel, L"first.txt");
	ASSERT_NE(nullptr, firstFileItem);
	const auto secondFileItem = FindDirectChild(tree, kWorkspaceLevel, L"second.txt");
	ASSERT_NE(nullptr, secondFileItem);
	const auto childItem = FindDirectChild(tree, kWorkspaceLevel, L"child");
	ASSERT_NE(nullptr, childItem);
	ASSERT_TRUE(TreeView_SelectItem(tree, childItem));
	SendTreeMouseClick(tree, firstFileItem);
	ASSERT_TRUE(PumpMessagesUntil([&] { return activationCount == 1; }, std::chrono::seconds(1)));
	EXPECT_EQ(firstFilePath.wstring(), activatedPath);
	EXPECT_EQ(ExplorerFileActivationKind::Preview, activatedKind);
	EXPECT_EQ(root.Path().wstring(), tool.GetRoot());
	EXPECT_EQ(firstTopLevelItem, TreeView_GetRoot(tree));

	SendTreeMouseClick(tree, secondFileItem);
	ASSERT_TRUE(PumpMessagesUntil([&] { return activationCount == 2; }, std::chrono::seconds(1)));
	EXPECT_EQ(secondFilePath.wstring(), activatedPath);
	EXPECT_EQ(ExplorerFileActivationKind::Preview, activatedKind);
	EXPECT_EQ(root.Path().wstring(), tool.GetRoot());
	EXPECT_EQ(firstTopLevelItem, TreeView_GetRoot(tree));
	EXPECT_NE(nullptr, FindDirectChild(tree, kWorkspaceLevel, L"first.txt"));
	EXPECT_NE(nullptr, FindDirectChild(tree, kWorkspaceLevel, L"second.txt"));

	SendTreeMouseDoubleClick(tree, secondFileItem);
	ASSERT_TRUE(PumpMessagesUntil([&] { return activationCount == 3; }, std::chrono::seconds(1)));
	EXPECT_EQ(secondFilePath.wstring(), activatedPath);
	EXPECT_EQ(ExplorerFileActivationKind::Pinned, activatedKind);

	SendTreeMouseClick(tree, childItem);
	ASSERT_TRUE(PumpMessagesUntil([] { return true; }, std::chrono::milliseconds(0)));
	EXPECT_EQ(3, activationCount);

	RECT client{};
	ASSERT_TRUE(::GetClientRect(tree, &client));
	SendTreeMouseClickAt(tree, client.right - 20, client.bottom - 20);
	ASSERT_TRUE(PumpMessagesUntil([] { return true; }, std::chrono::milliseconds(0)));
	EXPECT_EQ(3, activationCount);

	tool.Close();
}

TEST(ExplorerTool, MouseWheelScrollsTheTreeWithHiddenNativeScrollbars)
{
	TemporaryDirectory root;
	for (int index = 0; index < 40; ++index) {
		CreateEmptyFile(root.Path() / (L"file-" + std::to_wstring(index) + L".txt"));
	}

	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	CExplorerTool tool;
	tool.SetRoot(root.Path().wstring());
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout(RECT{ 0, 0, 240, 100 }, 96);
	::ShowWindow(parent.get(), SW_SHOWNOACTIVATE);
	::UpdateWindow(parent.get());
	const cxx::WindowMessage::Handle tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	ASSERT_TRUE(PumpMessagesUntil([&] { return TreeView_GetCount(tree) >= 40; }, std::chrono::seconds(2)));
	const auto firstBefore = TreeView_GetFirstVisible(tree);
	ASSERT_NE(nullptr, firstBefore);

	(void)::SendMessageW(tree, WM_MOUSEWHEEL,
		MAKEWPARAM(0, static_cast<WORD>(-WHEEL_DELTA / 2)), 0);
	EXPECT_EQ(firstBefore, TreeView_GetFirstVisible(tree));
	(void)::SendMessageW(tree, WM_MOUSEWHEEL,
		MAKEWPARAM(0, static_cast<WORD>(-WHEEL_DELTA / 2)), 0);
	EXPECT_NE(firstBefore, TreeView_GetFirstVisible(tree));

	tool.Close();
}

TEST(ExplorerTool, RefreshRestoresExpandedDescendantsByFilesystemPath)
{
	TemporaryDirectory root;
	const auto childDirectory = root.Path() / L"child";
	const auto grandchildDirectory = childDirectory / L"grandchild";
	ASSERT_TRUE(std::filesystem::create_directories(grandchildDirectory));
	CreateEmptyFile(grandchildDirectory / L"nested.txt");

	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	CExplorerTool tool;
	tool.SetRoot(root.Path().wstring());
	ASSERT_TRUE(tool.Create(parent.get()));
	const cxx::WindowMessage::Handle tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, kWorkspaceLevel, L"child") != nullptr;
	}, std::chrono::seconds(2)));

	auto childItem = FindDirectChild(tree, kWorkspaceLevel, L"child");
	ASSERT_NE(nullptr, childItem);
	ASSERT_TRUE(TreeView_Expand(tree, childItem, TVE_EXPAND));
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, childItem, L"grandchild") != nullptr;
	}, std::chrono::seconds(2)));
	auto grandchildItem = FindDirectChild(tree, childItem, L"grandchild");
	ASSERT_NE(nullptr, grandchildItem);
	const auto originalChildItem = childItem;
	const auto originalGrandchildItem = grandchildItem;
	ASSERT_TRUE(TreeView_Expand(tree, grandchildItem, TVE_EXPAND));
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, grandchildItem, L"nested.txt") != nullptr;
	}, std::chrono::seconds(2)));

	ASSERT_TRUE(PumpMessagesUntil([&] {
		return tool.GetWorkerState() == workbench::explorer::ExplorerWorkerState::Idle;
	}, std::chrono::seconds(15)));
	std::this_thread::sleep_for(std::chrono::milliseconds(30));
	CreateEmptyFile(root.Path() / L"later.txt");
	ASSERT_TRUE(PumpMessagesUntil([&] {
		childItem = FindDirectChild(tree, kWorkspaceLevel, L"child");
		if (!IsExpanded(tree, childItem)) return false;
		grandchildItem = FindDirectChild(tree, childItem, L"grandchild");
		return IsExpanded(tree, grandchildItem) &&
			FindDirectChild(tree, grandchildItem, L"nested.txt") != nullptr &&
			FindDirectChild(tree, kWorkspaceLevel, L"later.txt") != nullptr;
	}, std::chrono::seconds(3)));
	EXPECT_EQ(originalChildItem, childItem);
	EXPECT_EQ(originalGrandchildItem, grandchildItem);

	// Reapplying the same workspace root must not rebuild the TreeView or lose
	// path-owned expansion state during ordinary workbench synchronization.
	tool.SetRoot(root.Path().wstring());
	EXPECT_TRUE(IsExpanded(tree, childItem));
	EXPECT_TRUE(IsExpanded(tree, grandchildItem));

	tool.Close();
}

TEST(ExplorerTool, CreatesVisibleContainerAndTreeForVisibleParent)
{
	const cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(0, L"STATIC", L"Visible Explorer test parent",
		WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, 800, 600,
		nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_NE(nullptr, parent.get());

	CExplorerTool tool;
	tool.SetRoot(L"C:\\");
	ASSERT_TRUE(tool.Create(parent.get()));
	const cxx::WindowMessage::Handle tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	EXPECT_TRUE(::IsWindowVisible(tool.GetHwnd()));
	EXPECT_TRUE(::IsWindowVisible(tree));

	tool.Close();
}

TEST(ExplorerTool, ProductionWorkerDisplaysJunctionsAsLeaves)
{
	TemporaryDirectory root;
	const auto targetDirectory = root.Path() / L"target";
	ASSERT_TRUE(std::filesystem::create_directory(targetDirectory));
	CreateEmptyFile(targetDirectory / L"nested.txt");
	const auto junction = root.Path() / L"junction";
	ASSERT_TRUE(CreateDirectoryJunction(junction, targetDirectory)) << ::GetLastError();

	const cxx::ResourceHolder<&::DestroyWindow> parent{CreateHiddenParentWindow()};
	ASSERT_NE(nullptr, parent.get());
	CExplorerTool tool;
	tool.SetRoot(root.Path().wstring());
	ASSERT_TRUE(tool.Create(parent.get()));
	const cxx::WindowMessage::Handle tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, kWorkspaceLevel, L"junction") != nullptr;
	}, std::chrono::seconds(2)));

	const auto junctionItem = FindDirectChild(tree, kWorkspaceLevel, L"junction");
	ASSERT_NE(nullptr, junctionItem);
	EXPECT_EQ(nullptr, TreeView_GetChild(tree, junctionItem));

	tool.Close();
	// Close hands the worker to bounded asynchronous retirement.
	EXPECT_TRUE(PumpMessagesUntil([&] {
		return tool.GetWorkerState() == workbench::explorer::ExplorerWorkerState::Stopped;
	}, std::chrono::seconds(2)));
	EXPECT_EQ(workbench::explorer::ExplorerWorkerState::Stopped, tool.GetWorkerState());
}

TEST(ExplorerTool, ProductionWorkerRejectsOldRootsAndDebouncesDirectoryChanges)
{
	TemporaryDirectory firstRoot;
	TemporaryDirectory secondRoot;
	CreateEmptyFile(firstRoot.Path() / L"old.txt");
	CreateEmptyFile(secondRoot.Path() / L"current.txt");

	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	CExplorerTool tool;
	ASSERT_TRUE(tool.Create(parent.get()));
	const cxx::WindowMessage::Handle tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	tool.SetRoot(firstRoot.Path().wstring());
	tool.SetRoot(secondRoot.Path().wstring());

	// The deadlines below only bound how long a correct result may take to
	// arrive; the debounce assertion is the negative wait further down, which
	// keeps its narrow window.  A hosted runner opening a cold directory can be
	// far slower than the ~250 ms this takes on a developer machine.
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, kWorkspaceLevel, L"current.txt") != nullptr;
	}, std::chrono::seconds(15)));
	EXPECT_EQ(nullptr, FindDirectChild(tree, kWorkspaceLevel, L"old.txt"));

	// Let the production ReadDirectoryChangesW watcher arm, then verify its
	// 150-ms timer coalesces the refresh instead of applying it immediately.
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return tool.GetWorkerState() == workbench::explorer::ExplorerWorkerState::Idle;
	}, std::chrono::seconds(1)));
	std::this_thread::sleep_for(std::chrono::milliseconds(30));
	CreateEmptyFile(secondRoot.Path() / L"later.txt");
	EXPECT_FALSE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, kWorkspaceLevel, L"later.txt") != nullptr;
	}, std::chrono::milliseconds(75)));
	EXPECT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, kWorkspaceLevel, L"later.txt") != nullptr;
	}, std::chrono::seconds(15)));

	tool.Close();
	// Close hands the worker to bounded asynchronous retirement.
	EXPECT_TRUE(PumpMessagesUntil([&] {
		return tool.GetWorkerState() == workbench::explorer::ExplorerWorkerState::Stopped;
	}, std::chrono::seconds(2)));
	EXPECT_EQ(workbench::explorer::ExplorerWorkerState::Stopped, tool.GetWorkerState());
}

//! Request a fresh client paint for row tests. The tree must paint its child rename box.
std::vector<std::uint32_t> CaptureClient(cxx::WindowMessage::Handle window, int& width, int& height, bool includeChildren = true)
{
	RECT client{};
	if (!::GetClientRect(window, &client)) return {};
	width = client.right;
	height = client.bottom;
	BITMAPINFO info{};
	info.bmiHeader.biSize = sizeof(info.bmiHeader);
	info.bmiHeader.biWidth = width;
	info.bmiHeader.biHeight = -height;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	void* bits = nullptr;
	const HDC screen = ::GetDC(nullptr);
	const HDC memory = ::CreateCompatibleDC(screen);
	const HBITMAP bitmap = ::CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
	std::vector<std::uint32_t> pixels;
	if (bitmap != nullptr && bits != nullptr) {
		const auto previous = ::SelectObject(memory, bitmap);
		if (includeChildren) {
			// Direct the same synchronous paint to the parent including all
			// real child windows, or to the edit alone. PrintWindow can
			// return a blank or a previous row even for an unobscured edit.
			::SendMessageW(window, WM_PRINT, cxx::WindowMessage::ToWord(memory),
				PRF_CLIENT | PRF_ERASEBKGND | PRF_CHILDREN);
		} else {
			::SendMessageW(window, WM_PRINTCLIENT, cxx::WindowMessage::ToWord(memory), PRF_CLIENT);
		}
		::GdiFlush();
		const auto* first = static_cast<const std::uint32_t*>(bits);
		pixels.assign(first, first + static_cast<std::size_t>(width) * height);
		::SelectObject(memory, previous);
		::DeleteObject(bitmap);
	}
	::DeleteDC(memory);
	::ReleaseDC(nullptr, screen);
	return pixels;
}

TEST(ExplorerTool, ResourceRowsPaintFullWidthSelectionAndHover)
{
	TemporaryDirectory root;
	const auto folderPath = root.Path() / L"child";
	ASSERT_TRUE(std::filesystem::create_directory(folderPath));
	CreateEmptyFile(folderPath / L"nested.txt");
	CreateEmptyFile(root.Path() / L"first.txt");
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	CExplorerTool tool;
	tool.SetRoot(root.Path().wstring());
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout(RECT{ 0, 0, 400, 300 }, 96);
	::ShowWindow(parent.get(), SW_SHOWNOACTIVATE);
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, kWorkspaceLevel, L"child")
			&& FindDirectChild(tree, kWorkspaceLevel, L"first.txt");
	}, std::chrono::seconds(2)));
	const auto folder = FindDirectChild(tree, kWorkspaceLevel, L"child");
	const auto file = FindDirectChild(tree, kWorkspaceLevel, L"first.txt");
	ASSERT_TRUE(TreeView_Expand(tree, folder, TVE_EXPAND));
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, folder, L"nested.txt") != nullptr;
	}, std::chrono::seconds(2)));
	RECT folderText{};
	RECT fileText{};
	RECT nestedText{};
	ASSERT_TRUE(TreeView_GetItemRect(tree, folder, &folderText, TRUE));
	ASSERT_TRUE(TreeView_GetItemRect(tree, file, &fileText, TRUE));
	ASSERT_TRUE(TreeView_GetItemRect(tree, FindDirectChild(tree, folder, L"nested.txt"), &nestedText, TRUE));
	EXPECT_GE(nestedText.left - fileText.left, 12);
	EXPECT_LE(nestedText.left - fileText.left, 16);

	const ExplorerPalette palette{
		.background = RGB(248, 248, 248),
		.text = RGB(59, 59, 59),
		.focus = RGB(232, 232, 232),
		.inactiveSelection = RGB(228, 230, 241),
		.hover = RGB(242, 242, 242),
		.selectionText = RGB(200, 0, 0),
	};
	tool.SetPalette(palette);

	// A 32-bit DIB stores B, G, R in increasing byte order.
	const auto dibColor = [](COLORREF color) {
		return static_cast<std::uint32_t>(GetBValue(color) | (GetGValue(color) << 8) | (GetRValue(color) << 16));
	};
	auto expectRow = [&](const RECT& text, COLORREF fill, bool checkTwistie = false) {
		int width = 0;
		int height = 0;
		const auto pixels = CaptureClient(tree, width, height, false);
		ASSERT_FALSE(pixels.empty());
		ASSERT_GT(width, 32);
		ASSERT_GE(height, text.bottom);
		const auto at = [&](int x, int y) {
			return pixels[static_cast<std::size_t>(y) * width + x] & 0x00FFFFFFu;
		};
		const auto center = (text.top + text.bottom) / 2;
		EXPECT_EQ(dibColor(fill), at(2, center));
		EXPECT_EQ(dibColor(fill), at(width - 24, center));
		if (checkTwistie) {
			bool hasIcon = false;
			const int folderLabelLeft = text.left - 16;
			for (int y = text.top + 2; y < text.bottom - 2; ++y) {
				for (int x = std::max(0, folderLabelLeft - 16); x < folderLabelLeft; ++x) {
					const auto pixel = at(x, y);
					if (((pixel >> 16) & 0xFF) > ((pixel >> 8) & 0xFF) + 20) hasIcon = true;
				}
			}
			EXPECT_TRUE(hasIcon);
		}
	};

	ASSERT_TRUE(TreeView_SelectItem(tree, folder));
	::SetFocus(tree);
	ASSERT_EQ(tree, ::GetFocus());
	expectRow(folderText, palette.focus, true);
	ASSERT_TRUE(TreeView_SelectItem(tree, file));
	expectRow(fileText, palette.focus);
	::SetFocus(parent.get());
	ASSERT_NE(tree, ::GetFocus());
	expectRow(fileText, palette.inactiveSelection);

	// The row's trailing whitespace participates in hover.
	::SendMessageW(tree, WM_MOUSEMOVE, 0, MAKELPARAM(300, (folderText.top + folderText.bottom) / 2));
	expectRow(folderText, palette.hover);
	::SendMessageW(tree, WM_MOUSELEAVE, 0, 0);
	expectRow(folderText, palette.background);
	EXPECT_EQ(file, TreeView_GetSelection(tree));
}

// #205: a folder row paints its own label one icon width left of where the
// control puts a row's text, so the control's rename box must move with it.
// Otherwise the painted name shows beside the box as a doubled name.
TEST(ExplorerTool, FolderRenameBoxCoversThePaintedLabelLikeAFileRow)
{
	TemporaryDirectory root;
	ASSERT_TRUE(std::filesystem::create_directory(root.Path() / L"child"));
	CreateEmptyFile(root.Path() / L"first.txt");
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	CExplorerTool tool;
	tool.SetRoot(root.Path().wstring());
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout(RECT{ 0, 0, 400, 300 }, 96);
	::ShowWindow(parent.get(), SW_SHOWNOACTIVATE);
	::UpdateWindow(parent.get());
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, kWorkspaceLevel, L"child") != nullptr
			&& FindDirectChild(tree, kWorkspaceLevel, L"first.txt") != nullptr;
	}, std::chrono::seconds(2)));

	struct Placement { long textLeft = 0; long editLeft = 0; };
	auto beginRename = [&](const wchar_t* name, Placement& placement) -> cxx::WindowMessage::Handle {
		const auto item = FindDirectChild(tree, kWorkspaceLevel, name);
		RECT text{};
		EXPECT_TRUE(TreeView_GetItemRect(tree, item, &text, TRUE));
		EXPECT_TRUE(tool.BeginRenameEntry((root.Path() / name).wstring()));
		(void)PumpMessagesUntil([] { return false; }, std::chrono::milliseconds(200));
		const auto edit = TreeView_GetEditControl(tree);
		if (edit == nullptr) return nullptr;
		RECT bounds{};
		::GetWindowRect(edit, &bounds);
		::MapWindowPoints(nullptr, tree, reinterpret_cast<POINT*>(&bounds), 2);
		placement = { text.left, bounds.left };
		return edit;
	};
	auto endRename = [&] {
		(void)TreeView_EndEditLabelNow(tree, TRUE);
		(void)PumpMessagesUntil([] { return false; }, std::chrono::milliseconds(100));
	};

	Placement file;
	ASSERT_NE(nullptr, beginRename(L"first.txt", file));
	endRename();

	Placement folder;
	const auto edit = beginRename(L"child", folder);
	ASSERT_NE(nullptr, edit);
	// A file's box starts at its label; a folder's label is drawn one 16 DIP
	// icon slot further left (96 DPI here), and its box starts the same way.
	constexpr long kIconSlot = 16;
	EXPECT_EQ(file.editLeft - file.textLeft, folder.editLeft - (folder.textLeft - kIconSlot));

	// The box is drawn on top: the tree's capture over the box equals the
	// box's own rendering, so the row paint did not cover it. Both surfaces
	// must be nonblank and agree, including after the text has grown.
	auto matchingPercent = [&]() -> std::size_t {
		int treeWidth = 0;
		int treeHeight = 0;
		const auto treePixels = CaptureClient(tree, treeWidth, treeHeight);
		int editWidth = 0;
		int editHeight = 0;
		const auto editPixels = CaptureClient(edit, editWidth, editHeight);
		if (treePixels.empty() || editPixels.empty()) return 0;
		// A blank frame would match a blank tree; the box shows its text.
		const auto firstColor = editPixels.front() & 0x00FFFFFFu;
		if (std::all_of(editPixels.begin(), editPixels.end(),
				[firstColor](std::uint32_t pixel) { return (pixel & 0x00FFFFFFu) == firstColor; })) {
			return 0;
		}
		POINT origin{ 0, 0 };
		::MapWindowPoints(edit, tree, &origin, 1);
		if (origin.x < 0 || origin.y < 0
			|| origin.x + editWidth > treeWidth || origin.y + editHeight > treeHeight) return 0;
		const auto firstTreeColor = treePixels[static_cast<std::size_t>(origin.y) * treeWidth + origin.x] & 0x00FFFFFFu;
		bool treeHasContent = false;
		std::size_t matching = 0;
		std::size_t total = 0;
		for (int y = 0; y < editHeight; ++y) {
			for (int x = 0; x < editWidth; ++x) {
				const int tx = origin.x + x;
				const int ty = origin.y + y;
				++total;
				const auto treePixel = treePixels[static_cast<std::size_t>(ty) * treeWidth + tx] & 0x00FFFFFFu;
				const auto editPixel = editPixels[static_cast<std::size_t>(y) * editWidth + x] & 0x00FFFFFFu;
				if (treePixel != firstTreeColor) treeHasContent = true;
				if (treePixel == editPixel) ++matching;
			}
		}
		return !treeHasContent || total == 0 ? 0 : matching * 100 / total;
	};
	auto expectBoxVisible = [&](const char* when) {
		std::size_t percent = 0;
		for (int attempt = 0; attempt < 5 && percent < 95; ++attempt) {
			if (attempt > 0) (void)PumpMessagesUntil([] { return false; }, std::chrono::milliseconds(100));
			percent = matchingPercent();
		}
		EXPECT_GE(percent, 95u) << "percent of the box's pixels visible in the tree " << when;
	};
	expectBoxVisible("when the rename starts");

	// Hover, focus and selection changes repaint the row while the box is up;
	// the box must still be on top afterwards.
	{
		RECT row{};
		ASSERT_TRUE(TreeView_GetItemRect(tree, FindDirectChild(tree, kWorkspaceLevel, L"child"), &row, FALSE));
		::InvalidateRect(tree, &row, TRUE);
		::UpdateWindow(tree);
	}
	expectBoxVisible("after the row repainted");

	// The control moves the box again as the text grows; it must not drift.
	::SetWindowTextW(edit, L"child-renamed-to-a-longer-name");
	(void)PumpMessagesUntil([] { return false; }, std::chrono::milliseconds(200));
	RECT grown{};
	::GetWindowRect(edit, &grown);
	::MapWindowPoints(nullptr, tree, reinterpret_cast<POINT*>(&grown), 2);
	EXPECT_EQ(folder.editLeft, grown.left);

	expectBoxVisible("after the text grew");
	endRename();

	tool.Close();
}

// #205: scrolling moves the box vertically only. The shift that aligns it
// with the painted label must not be applied again on every scroll step.
TEST(ExplorerTool, FolderRenameBoxKeepsItsColumnWhileTheTreeScrolls)
{
	TemporaryDirectory root;
	for (int index = 0; index < 5; ++index) {
		ASSERT_TRUE(std::filesystem::create_directory(root.Path() / (L"a" + std::to_wstring(index))));
	}
	ASSERT_TRUE(std::filesystem::create_directory(root.Path() / L"child"));
	for (int index = 0; index < 40; ++index) {
		CreateEmptyFile(root.Path() / (L"f" + std::to_wstring(100 + index) + L".txt"));
	}
	const cxx::ResourceHolder<&::DestroyWindow> parent{ CreateHiddenParentWindow() };
	ASSERT_NE(nullptr, parent.get());
	CExplorerTool tool;
	tool.SetRoot(root.Path().wstring());
	ASSERT_TRUE(tool.Create(parent.get()));
	tool.Layout(RECT{ 0, 0, 400, 300 }, 96);
	::ShowWindow(parent.get(), SW_SHOWNOACTIVATE);
	::UpdateWindow(parent.get());
	const auto tree = ::FindWindowExW(tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	ASSERT_TRUE(PumpMessagesUntil([&] {
		return FindDirectChild(tree, kWorkspaceLevel, L"child") != nullptr
			&& FindDirectChild(tree, kWorkspaceLevel, L"f139.txt") != nullptr;
	}, std::chrono::seconds(2)));

	// Each gesture the view can scroll by: a scrollbar line (and the wheel,
	// which sends the same WM_VSCROLL), and the overlay scrollbar, which sets
	// the first visible row directly. The control dismisses the box on
	// WM_VSCROLL and keeps it on TVGN_FIRSTVISIBLE; when it keeps it, the box
	// keeps its column. (It does not follow its row vertically on that path,
	// for files as well; that is #424, not this shift.)
	enum class Gesture { Line, Wheel, FirstVisible };
	for (const auto gesture : { Gesture::Line, Gesture::Wheel, Gesture::FirstVisible }) {
		const char* name = gesture == Gesture::Line ? "line" : gesture == Gesture::Wheel ? "wheel" : "first-visible";
		(void)TreeView_SelectSetFirstVisible(tree, TreeView_GetRoot(tree));
		ASSERT_TRUE(tool.BeginRenameEntry((root.Path() / L"child").wstring())) << name;
		(void)PumpMessagesUntil([] { return false; }, std::chrono::milliseconds(200));
		const auto edit = TreeView_GetEditControl(tree);
		ASSERT_NE(nullptr, edit) << name;
		auto editLeft = [&] {
			RECT bounds{};
			::GetWindowRect(edit, &bounds);
			::MapWindowPoints(nullptr, tree, reinterpret_cast<POINT*>(&bounds), 2);
			return bounds.left;
		};
		const long before = editLeft();
		const auto firstVisible = TreeView_GetFirstVisible(tree);
		for (int step = 0; step < 3; ++step) {
			if (gesture == Gesture::Line) {
				(void)::SendMessageW(tree, WM_VSCROLL, MAKEWPARAM(SB_LINEDOWN, 0), 0);
			} else if (gesture == Gesture::Wheel) {
				(void)::SendMessageW(tree, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-WHEEL_DELTA)), 0);
			} else {
				(void)TreeView_SelectSetFirstVisible(tree, TreeView_GetNextVisible(tree, TreeView_GetFirstVisible(tree)));
			}
			(void)PumpMessagesUntil([] { return false; }, std::chrono::milliseconds(50));
		}
		ASSERT_NE(firstVisible, TreeView_GetFirstVisible(tree)) << "the tree did not scroll by " << name;
		if (::IsWindow(edit) && TreeView_GetEditControl(tree) == edit) {
			EXPECT_EQ(before, editLeft()) << "after three scroll steps by " << name;
			::SetWindowTextW(edit, L"child-renamed-to-a-longer-name");
			(void)PumpMessagesUntil([] { return false; }, std::chrono::milliseconds(200));
			EXPECT_EQ(before, editLeft()) << "after the text grew, scrolled by " << name;
			(void)TreeView_EndEditLabelNow(tree, TRUE);
			(void)PumpMessagesUntil([] { return false; }, std::chrono::milliseconds(100));
		}
	}

	tool.Close();
}

} // namespace
