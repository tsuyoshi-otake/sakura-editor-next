/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include "../FixtureTree.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include <gtest/gtest.h>
#include "workbench/editor/SenpReadonlyEditorController.h"
#include "workbench/editor/CDiffSurface.h"
#include "workbench/editor/EditorCommandIds.h"
#include "theme/CThemeService.h"
#include "workbench/scm/GitCommandRunner.h"
#include "workbench/scm/GitDiffModel.h"
#include "workbench/scm/GitRefModel.h"

#include <CommCtrl.h>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace workbench::editor::tests {
namespace {

class SenpReadonlyEditorControllerTest : public testing::Test {
protected:
	EditorCoreService core;
	cxx::ResourceHolder<&::DestroyWindow> parent;
	cxx::WindowMessage::Handle legacy{}, detail{};
	std::unique_ptr<SenpReadonlyEditorController> controller;
	std::string detailId;
	int copied{}, selected{}, findShown{}, next{}, previous{}, closed{};
	bool closeDuringShow{};
	SenpReadonlyStatus reentrantCloseStatus{ SenpReadonlyStatus::Failed };
	int refreshCalls{};
	bool reenterDuringRefresh{}, throwDuringRefresh{};
	SenpReadonlyStatus refreshCloseStatus{ SenpReadonlyStatus::Failed };
	bool nestedRefreshResult{ true };

	static LRESULT CALLBACK Hook(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam,
		UINT_PTR, DWORD_PTR context)
	{
		auto& fixture = *reinterpret_cast<SenpReadonlyEditorControllerTest*>(context);
		if (message == WM_SHOWWINDOW && wParam && fixture.closeDuringShow) {
			fixture.closeDuringShow = false;
			fixture.reentrantCloseStatus = fixture.controller->Close(fixture.detailId);
		}
		return ::DefSubclassProc(window, message, wParam, lParam);
	}

	void SetUp() override
	{
		const auto identity = EditorDocumentIdentity::FromOpaque("controller-legacy");
		ASSERT_EQ(EEditorOperationStatus::Succeeded, core.OpenResolvedInput({
			.operation = { "controller.fixture.open" }, .input = { "legacy", identity },
			.resolvedDocument = ResolvedEditorDocument{ identity, 7, true },
		}).status);
		parent = ::CreateWindowExW(0, L"STATIC", L"SENP editor controller", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
			80, 80, 560, 380, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		ASSERT_NE(nullptr, parent.get());
		legacy = Child(L"EDIT", L"legacy", ES_MULTILINE);
		ASSERT_NE(nullptr, legacy);
		::ShowWindow(parent, SW_SHOWNOACTIVATE);
		controller = std::make_unique<SenpReadonlyEditorController>(core, parent, legacy, legacy, "legacy");
		ASSERT_EQ(SenpSurfaceProjection::Applied, controller->Layout({ 4, 8, 500, 320 }));
	}

	void TearDown() override
	{
		if (controller) { (void)controller->Shutdown(); controller.reset(); }
		const auto owner = parent.get();
		parent.reset(nullptr);
		EXPECT_FALSE(::IsWindow(owner));
		EXPECT_FALSE(::IsWindow(detail));
	}

	cxx::WindowMessage::Handle Child(const wchar_t* kind, const wchar_t* text, DWORD style)
	{
		return ::CreateWindowExW(0, kind, text, WS_CHILD | WS_TABSTOP | style,
			0, 0, 0, 0, parent, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	}

	SenpReadonlyOpenResult OpenDetail()
	{
		detail = Child(L"EDIT", L"readonly", ES_MULTILINE | ES_READONLY);
		EXPECT_NE(nullptr, detail);
		auto result = controller->Open({ "sample.details", 3, 4, 5 }, L"issue/296", L"Issue 296", detail, detail, {
			.copy = [this] { ++copied; return true; },
			.selectAll = [this] { ++selected; },
			.showFind = [this] { ++findShown; },
			.find = [this](bool backward) { backward ? ++previous : ++next; return true; },
			.refreshStrings = [this] {
				++refreshCalls;
				if (reenterDuringRefresh) {
					reenterDuringRefresh = false;
					refreshCloseStatus = controller->Close(detailId);
					nestedRefreshResult = controller->RefreshStrings();
				}
				if (throwDuringRefresh) { throwDuringRefresh = false; throw std::runtime_error("refresh failure"); }
			},
			.closed = [this] {
				EXPECT_EQ(nullptr, ::GetPropW(detail, L"Sakura.Senp.EditorSurfaceOwner"));
				++closed;
			},
		});
		detailId = result.InputId();
		return result;
	}
};

TEST_F(SenpReadonlyEditorControllerTest, ProjectsTheCoreSelectionAndRoutesReadonlyCommands)
{
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, OpenDetail().status);
	EXPECT_TRUE(::IsWindowVisible(legacy));
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->Show(detailId));
	EXPECT_FALSE(::IsWindowVisible(legacy));
	EXPECT_TRUE(::IsWindowVisible(detail));
	EXPECT_TRUE(controller->IsReadonlyActive());
	EXPECT_EQ(SenpReadonlyStatus::Succeeded, controller->Show("legacy"));
	EXPECT_TRUE(::IsWindowVisible(legacy));
	EXPECT_FALSE(controller->IsReadonlyActive());
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->Show(detailId));
	EXPECT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("editor.action.clipboardCopyAction"));
	EXPECT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("editor.action.selectAll"));
	EXPECT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("actions.find"));
	EXPECT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("editor.action.nextMatchFindAction"));
	EXPECT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("editor.action.previousMatchFindAction"));
	EXPECT_EQ(SenpReadonlyCommandStatus::NotApplicable, controller->Execute(command_ids::Save));
	EXPECT_EQ(1, copied); EXPECT_EQ(1, selected); EXPECT_EQ(1, findShown); EXPECT_EQ(1, next); EXPECT_EQ(1, previous);
	EXPECT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute(command_ids::CloseActiveEditor));
	EXPECT_EQ(1, closed);
	EXPECT_TRUE(::IsWindowVisible(legacy));
	EXPECT_FALSE(controller->IsReadonlyActive());
}

TEST_F(SenpReadonlyEditorControllerTest, GitTabEscapeClearsSelectionAndStandaloneKeepsItsCloseHandler)
{
	for (const auto mode : { CDiffSurface::Host::EditorTab, CDiffSurface::Host::Standalone }) {
		CDiffSurface view(mode);
		const auto hwnd = view.Open(::GetModuleHandleW(nullptr), parent);
		ASSERT_NE(nullptr, hwnd);
		bool requested = false;
		view.SetOnCloseRequested([&] { requested = true; });
		view.ShowDiff({ L"example", L"HEAD", L"Index", { L"a" }, { L"b" }, { { true, 1, 1 } } });
		view.Layout({ 0, 0, 460, 200 }, 96);
		::SendMessageW(hwnd, WM_KEYDOWN, VK_HOME, 0);
		int first = -1, last = -1;
		ASSERT_TRUE(view.SelectedRowRange(first, last));
		EXPECT_EQ(0, first);
		::SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
		EXPECT_EQ(mode == CDiffSurface::Host::Standalone, requested);
		if (mode == CDiffSurface::Host::EditorTab) EXPECT_FALSE(view.SelectedRowRange(first, last));
		view.ShowDiff({ L"empty", L"Index", L"Worktree", {}, {}, {} });
		EXPECT_TRUE(view.HasDiff());
		EXPECT_EQ(L"empty", view.Title());
		EXPECT_TRUE(view.Content().Rows().empty());
		EXPECT_FALSE(view.SelectedRowRange(first, last));
		view.ClearDiff();
		EXPECT_FALSE(view.HasDiff());
		EXPECT_TRUE(view.Title().empty());
		EXPECT_TRUE(view.Content().OriginalLines().empty());
	}
}

TEST_F(SenpReadonlyEditorControllerTest, GitComparisonsRefreshAndCloseWithoutLosingDirtyEditor)
{
	using Status = SenpReadonlyStatus;
	const auto palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	const auto open = [&](std::wstring uri, std::wstring text) {
		SDiffSurfaceContent content{ L"a.txt (Index)", L"HEAD", L"Index", { L"base" },
			{ std::move(text) }, { { true, 1, 1 } } };
		auto view = std::make_shared<CDiffSurface>(CDiffSurface::Host::EditorTab);
		if (!view->Open(::GetModuleHandleW(nullptr), parent)) return Status::Failed;
		view->SetPalette(palette);
		view->ShowDiff(std::move(content));
		return controller->OpenGitDiff(std::move(uri), std::move(view));
	};
	const auto first = L"git://wsl+host/work/a.txt?comparison=first";
	const auto second = L"git://wsl+host/work/a.txt?comparison=second";
	const auto active = [&] { return core.Snapshot().group.activeInputId.value_or(""); };
	const auto child = [&] { return ::FindWindowExW(parent, nullptr, L"SakuraWorkbenchDiffSurface", nullptr); };
	ASSERT_EQ(Status::Succeeded, open(first, L"original"));
	const auto id = active();
	ASSERT_TRUE(controller->IsGitDiff(id));
	ASSERT_TRUE(controller->IsGitActive());
	const auto old = child();
	ASSERT_NE(nullptr, old);
	ASSERT_EQ(Status::Succeeded, open(first, L"changed"));
	EXPECT_EQ(id, active());
	EXPECT_FALSE(::IsWindow(old));
	const auto live = child();
	ASSERT_NE(nullptr, live);
	EXPECT_TRUE(::IsWindowVisible(live));
	EXPECT_EQ(2u, core.Snapshot().group.inputs.size());
	ASSERT_EQ(Status::Succeeded, open(second, L"working"));
	const auto other = active();
	EXPECT_NE(id, other);
	EXPECT_FALSE(::IsWindowVisible(live));
	EXPECT_EQ(3u, core.Snapshot().group.inputs.size());
	ASSERT_EQ(Status::Succeeded, controller->Show(id));
	EXPECT_TRUE(::IsWindowVisible(live));
	controller->SetGitStyle(theme::CThemeService::PaletteFor(theme::ThemeMode::Light), 144);
	for (const auto command : { command_ids::Save, command_ids::SaveAs, command_ids::SaveAll, command_ids::Revert })
		EXPECT_EQ(SenpReadonlyCommandStatus::NotApplicable, controller->Execute(command));
	EXPECT_EQ(nullptr, ::FindWindowExW(live, nullptr, L"BUTTON", nullptr));
	::SetFocus(live);
	ASSERT_EQ(live, ::GetFocus());
	EXPECT_FALSE(controller->HandleGitDiffKey(other, VK_DOWN, false, false));
	EXPECT_FALSE(controller->HandleGitDiffKey(id, VK_F4, false, true));
	EXPECT_TRUE(controller->HandleGitDiffKey(id, VK_DOWN, false, false));
	EXPECT_TRUE(controller->HandleGitDiffKey(id, VK_ESCAPE, false, false));
	EXPECT_TRUE(::IsWindowVisible(live));
	EXPECT_EQ(id, active());
	ASSERT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute(command_ids::CloseActiveEditor));
	EXPECT_FALSE(::IsWindow(live));
	EXPECT_FALSE(controller->IsGitDiff(id));
	ASSERT_EQ(Status::Succeeded, controller->Close(other));
	const auto final = core.Snapshot();
	ASSERT_EQ(1u, final.documents.size());
	EXPECT_TRUE(final.documents.front().dirty);
	EXPECT_EQ(7u, final.documents.front().documentRevision);
	EXPECT_FALSE(controller->IsGitActive());
	EXPECT_EQ(nullptr, child());
}

TEST_F(SenpReadonlyEditorControllerTest, GitSnapshotsAreSeparateReadonlyInputsWithFindCopyAndNoSave)
{
	const auto palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	const auto head = scm::BuildGitDiffEndpointUri({ scm::EGitDiffSource::Repository, L"HEAD", L"a.txt" }, LR"(C:\repo)");
	const auto index = scm::BuildGitDiffEndpointUri({ scm::EGitDiffSource::Repository, L"", L"a.txt" }, LR"(C:\repo)");
	std::wstring copiedText;
	const auto copy = [&](std::wstring_view text) { copiedText = text; return true; };
	ASSERT_EQ(SenpReadonlyStatus::Succeeded,
		controller->OpenGit(parent, head, L"a.txt (HEAD)", L"first\r\ncommitted\n", palette, 96, copy));
	const auto opened = core.Snapshot();
	ASSERT_TRUE(opened.group.activeInputId);
	const auto headId = *opened.group.activeInputId;
	ASSERT_EQ(2u, opened.group.inputs.size());
	ASSERT_NE(nullptr, controller->Workbench().Find(headId));
	EXPECT_EQ(head, controller->Workbench().Find(headId)->resourceId);
	for (const auto& input : opened.group.inputs) {
		if (input.descriptor.inputId != headId) continue;
		ASSERT_TRUE(input.descriptor.documentIdentity.Resource());
		EXPECT_EQ(head, input.descriptor.documentIdentity.Resource()->ToString());
	}
	ASSERT_TRUE(controller->IsGitActive());
	ASSERT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("actions.find"));
	const auto page = ::FindWindowExW(parent, nullptr, L"STATIC", L"a.txt (HEAD)");
	ASSERT_NE(nullptr, page);
	const auto query = ::FindWindowExW(page, nullptr, L"EDIT", nullptr);
	ASSERT_NE(nullptr, query);
	ASSERT_TRUE(::SetWindowTextW(query, L"committed"));
	ASSERT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("editor.action.nextMatchFindAction"));
	ASSERT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("editor.action.clipboardCopyAction"));
	EXPECT_EQ(L"committed", copiedText);
	for (const auto command : { command_ids::Save, command_ids::SaveAs, command_ids::SaveAll, command_ids::Revert })
		EXPECT_EQ(SenpReadonlyCommandStatus::NotApplicable, controller->Execute(command));
	EXPECT_EQ(SenpReadonlyCommandStatus::NotApplicable, controller->Execute("undo"));
	const auto body = ::FindWindowExW(page, nullptr, L"RICHEDIT50W", nullptr);
	ASSERT_NE(nullptr, body);
	EXPECT_NE(0, ::GetWindowLongPtrW(body, GWL_STYLE) & ES_READONLY);
	::SendMessageW(body, WM_CHAR, L'X', 1);
	::SendMessageW(body, WM_CLEAR, 0, 0);
	ASSERT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("editor.action.selectAll"));
	ASSERT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("editor.action.clipboardCopyAction"));
	EXPECT_EQ(L"first\ncommitted\n", copiedText);
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->OpenGit(parent, index, L"a.txt (Index)", L"staged", palette, 96, copy));
	const auto indexId = core.Snapshot().group.activeInputId;
	EXPECT_NE(headId, indexId);
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->Revoke({}));
	EXPECT_EQ(3u, core.Snapshot().group.inputs.size());
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->Show(headId));
	EXPECT_TRUE(::IsWindowVisible(page));
	ASSERT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute(command_ids::CloseActiveEditor));
	EXPECT_FALSE(::IsWindow(page));
	ASSERT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute(command_ids::CloseActiveEditor));
	const auto final = core.Snapshot();
	ASSERT_EQ(1u, final.documents.size());
	EXPECT_TRUE(final.documents.front().dirty);
	EXPECT_EQ(7u, final.documents.front().documentRevision);
	EXPECT_EQ("legacy", final.group.activeInputId);
	EXPECT_TRUE(::IsWindowVisible(legacy));
}

TEST_F(SenpReadonlyEditorControllerTest, GitReopenRefreshesTheIndexOnlyAfterTheReplacementIsReady)
{
	const auto palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	const auto uri = scm::BuildGitDiffEndpointUri({ scm::EGitDiffSource::Repository, L"", L"a.txt" }, LR"(C:\repo)");
	std::wstring copiedText;
	const auto copy = [&](std::wstring_view text) { copiedText = text; return true; };
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->OpenGit(parent, uri, L"index", L"old", palette, 96, copy));
	const auto before = core.Snapshot().group.activeInputId;
	ASSERT_TRUE(before);
	const auto read = [&] {
		EXPECT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("editor.action.selectAll"));
		EXPECT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("editor.action.clipboardCopyAction"));
		return copiedText;
	};
	EXPECT_EQ(L"old", read());
	EXPECT_EQ(SenpReadonlyStatus::Failed,
		controller->OpenGit(parent, uri, L"index", std::wstring_view(L"a\0b", 3), palette, 96, copy));
	EXPECT_EQ(SenpReadonlyStatus::Invalid,
		controller->OpenGit(parent, L"file:///C:/repo/a.txt", L"file", L"wrong", palette, 96, copy));
	EXPECT_EQ(L"old", read());
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->OpenGit(parent, uri, L"index", L"new", palette, 96, copy));
	controller->SetGitStyle(theme::CThemeService::PaletteFor(theme::ThemeMode::Light), 120);
	EXPECT_TRUE(controller->RefreshStrings());
	EXPECT_EQ(L"new", read());
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->OpenGit(parent, uri, L"index", L"", palette, 96, copy));
	EXPECT_EQ(L"\n", read()); // Copy on an empty selection copies the current line.
	EXPECT_EQ(2u, core.Snapshot().group.inputs.size());
	EXPECT_EQ(before, core.Snapshot().group.activeInputId);
}

TEST_F(SenpReadonlyEditorControllerTest, GitBlobReadsUseCommittedAndStagedBytesEvenWhenWorkingFileIsGone)
{
	if (scm::ResolveGitExecutable().empty()) GTEST_SKIP() << "git.exe is not installed";
	for (const auto* name : { L"GIT_DIR", L"GIT_WORK_TREE", L"GIT_INDEX_FILE", L"GIT_COMMON_DIR", L"GIT_OBJECT_DIRECTORY" })
		if (::GetEnvironmentVariableW(name, nullptr, 0)) GTEST_SKIP() << "Inherited Git repository override";
	const auto root = std::filesystem::temp_directory_path() /
		(L"sakura-readonly-" + std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(::GetTickCount64()));
	ASSERT_TRUE(std::filesystem::create_directory(root));
	struct Cleanup final {
		const std::filesystem::path& directory;
		~Cleanup() {
			const auto error = fixture_tree::Remove(directory);
			EXPECT_FALSE(error) << error.message();
		}
	} cleanup{ root };
	const auto git = [&](const std::vector<std::wstring>& args) {
		std::vector<std::wstring> arguments{ L"-c", L"user.name=SakuraTest", L"-c", L"user.email=test.invalid",
			L"-c", L"core.autocrlf=false", L"-c", L"commit.gpgSign=false",
			L"-c", L"core.hooksPath=" + (root / L"no-hooks").wstring() };
		arguments.insert(arguments.end(), args.begin(), args.end());
		return scm::RunGit({ .workingDirectory = root.wstring(), .arguments = std::move(arguments) }, nullptr);
	};
	ASSERT_TRUE(git({ L"init" }).Succeeded());
	const auto file = root / L"a.txt";
	std::ofstream(file) << "committed";
	ASSERT_TRUE(git({ L"add", L"-f", L"a.txt" }).Succeeded());
	ASSERT_TRUE(git({ L"commit", L"-m", L"base" }).Succeeded());
	std::ofstream(file) << "staged";
	ASSERT_TRUE(git({ L"add", L"-f", L"a.txt" }).Succeeded());
	std::ofstream(file) << "working";
	const auto open = [&](const wchar_t* ref, const wchar_t* expected) {
		const auto uri = scm::BuildGitDiffEndpointUri({ scm::EGitDiffSource::Repository, ref, L"a.txt" }, root.wstring());
		const auto endpoint = scm::ResolveGitDiffEndpointUri(uri, root.wstring());
		ASSERT_TRUE(endpoint);
		const auto bytes = git(scm::BuildGitShowArguments(*endpoint));
		if (!expected) { EXPECT_FALSE(bytes.Succeeded()); return; }
		ASSERT_TRUE(bytes.Succeeded()) << bytes.StandardError();
		const auto text = scm::DecodeGitOutput(bytes.OutputBytes());
		ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->OpenGit(parent, uri, L"a.txt", text,
			theme::CThemeService::PaletteFor(theme::ThemeMode::Dark), 96,
			[expected](std::wstring_view value) { return value == expected; }));
		EXPECT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("editor.action.selectAll"));
		EXPECT_EQ(SenpReadonlyCommandStatus::Succeeded, controller->Execute("editor.action.clipboardCopyAction"));
		EXPECT_EQ(SenpReadonlyCommandStatus::NotApplicable, controller->Execute(command_ids::SaveAll));
	};
	ASSERT_NO_FATAL_FAILURE(open(L"HEAD", L"committed"));
	ASSERT_NO_FATAL_FAILURE(open(L"", L"staged"));
	std::string contents;
	std::ifstream(file) >> contents;
	ASSERT_EQ("working", contents);
	ASSERT_TRUE(std::filesystem::remove(file));
	ASSERT_NO_FATAL_FAILURE(open(L"HEAD", L"committed"));
	ASSERT_NO_FATAL_FAILURE(open(L"missing-revision", nullptr));
	ASSERT_NO_FATAL_FAILURE(open(L"", L"staged"));
	EXPECT_FALSE(std::filesystem::exists(file));
}

TEST_F(SenpReadonlyEditorControllerTest, FailedSurfaceBindingRollsBackTheNewCoreInput)
{
	auto foreign = ::CreateWindowExW(0, L"STATIC", L"foreign", WS_OVERLAPPEDWINDOW,
		0, 0, 100, 100, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	ASSERT_NE(nullptr, foreign);
	const auto before = core.Snapshot().group.inputs.size();
	const auto result = controller->Open({ "sample.details", 3, 4, 5 }, L"failed", L"Failed", foreign, foreign, {});
	EXPECT_EQ(SenpReadonlyStatus::Failed, result.status);
	EXPECT_EQ(before, core.Snapshot().group.inputs.size());
	::DestroyWindow(foreign);
}

TEST_F(SenpReadonlyEditorControllerTest, ExternalCoreCloseReleasesTheBorrowedSurfaceExactlyOnce)
{
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, OpenDetail().status);
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->Show(detailId));
	const auto snapshot = core.Snapshot();
	ASSERT_EQ(EEditorOperationStatus::Succeeded,
		core.CloseInput({ { "controller.external.close", snapshot.revision }, detailId }).status);
	EXPECT_EQ(SenpSurfaceProjection::Applied, controller->Apply(true));
	EXPECT_EQ(1, closed);
	EXPECT_TRUE(::IsWindowVisible(legacy));
	EXPECT_EQ(SenpSurfaceProjection::Applied, controller->Apply());
	EXPECT_EQ(1, closed);
}

TEST_F(SenpReadonlyEditorControllerTest, FailedFinalizerIsReportedAfterUnbindingAndNeverRepeated)
{
	detail = Child(L"EDIT", L"readonly", ES_READONLY);
	ASSERT_NE(nullptr, detail);
	const auto opened = controller->Open({ "sample.details", 3, 4, 5 }, L"issue/297", L"Issue 297", detail, detail, {
		.closed = [this] {
			++closed;
			EXPECT_EQ(nullptr, ::GetPropW(detail, L"Sakura.Senp.EditorSurfaceOwner"));
			throw std::runtime_error("finalizer failed");
		},
	});
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, opened.status);
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->Show(opened.InputId()));
	EXPECT_EQ(SenpReadonlyStatus::Failed, controller->Close(opened.InputId()));
	EXPECT_EQ(1, closed);
	EXPECT_TRUE(::IsWindowVisible(legacy));
	EXPECT_EQ(nullptr, controller->Workbench().Find(opened.InputId()));
	EXPECT_EQ(SenpReadonlyStatus::NotFound, controller->Close(opened.InputId()));
	EXPECT_EQ(SenpReadonlyStatus::Succeeded, controller->Shutdown());
	EXPECT_EQ(1, closed);
}

TEST_F(SenpReadonlyEditorControllerTest, ReentrantProjectionCannotRetireAnExecutingCommand)
{
	detail = Child(L"EDIT", L"readonly", ES_READONLY);
	ASSERT_NE(nullptr, detail);
	const auto opened = controller->Open({ "sample.details", 3, 4, 5 }, L"issue/297", L"Issue 297", detail, detail, {
		.copy = [this]() -> bool {
			const auto snapshot = core.Snapshot();
			EXPECT_EQ(EEditorOperationStatus::Succeeded,
				core.CloseInput({ { "controller.external.copy.close", snapshot.revision }, detailId }).status);
			EXPECT_EQ(SenpSurfaceProjection::Unavailable, controller->Apply());
			EXPECT_NE(nullptr, ::GetPropW(detail, L"Sakura.Senp.EditorSurfaceOwner"));
			EXPECT_EQ(0, closed);
			throw std::runtime_error("copy failed");
		},
		.closed = [this] { ++closed; },
	});
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, opened.status);
	detailId = opened.InputId();
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->Show(detailId));
	EXPECT_EQ(SenpReadonlyCommandStatus::Failed, controller->Execute("editor.action.clipboardCopyAction"));
	EXPECT_EQ(0, closed);
	EXPECT_EQ(SenpSurfaceProjection::Applied, controller->Apply());
	EXPECT_EQ(nullptr, ::GetPropW(detail, L"Sakura.Senp.EditorSurfaceOwner"));
	EXPECT_EQ(1, closed);
	EXPECT_EQ(SenpSurfaceProjection::Applied, controller->Apply());
	EXPECT_EQ(1, closed);
}

TEST_F(SenpReadonlyEditorControllerTest, HiddenEditorPartRetainsReadonlySelectionAndBounds)
{
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, OpenDetail().status);
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, controller->Show(detailId));
	controller->SetVisible(false);
	EXPECT_FALSE(::IsWindowVisible(detail));
	EXPECT_EQ(detailId, *core.Snapshot().group.activeInputId);
	EXPECT_EQ(SenpSurfaceProjection::Applied, controller->Layout({ 20, 30, 420, 280 }));
	controller->SetVisible(true);
	EXPECT_TRUE(::IsWindowVisible(detail));
	RECT bounds{}, expected{ 20, 30, 420, 280 };
	ASSERT_TRUE(::GetWindowRect(detail, &bounds));
	::MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&bounds), 2);
	EXPECT_TRUE(::EqualRect(&bounds, &expected));
}

TEST_F(SenpReadonlyEditorControllerTest, ReentrantCoreCloseDefersSurfaceFinalizationUntilProjectionUnwinds)
{
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, OpenDetail().status);
	ASSERT_TRUE(::SetWindowSubclass(detail, Hook, 1, reinterpret_cast<DWORD_PTR>(this)));
	closeDuringShow = true;
	EXPECT_EQ(SenpReadonlyStatus::Succeeded, controller->Show(detailId));
	EXPECT_EQ(SenpReadonlyStatus::Succeeded, reentrantCloseStatus);
	EXPECT_EQ(0, closed);
	EXPECT_NE(nullptr, ::GetPropW(detail, L"Sakura.Senp.EditorSurfaceOwner"));
	EXPECT_EQ(SenpSurfaceProjection::Applied, controller->Apply());
	EXPECT_EQ(1, closed);
	EXPECT_EQ(nullptr, ::GetPropW(detail, L"Sakura.Senp.EditorSurfaceOwner"));
}
TEST_F(SenpReadonlyEditorControllerTest, RefreshStringsBlocksReentrantMutationAndReportsCallbackFailure)
{
	const auto opened = OpenDetail();
	ASSERT_EQ(SenpReadonlyStatus::Succeeded, opened.status);
	reenterDuringRefresh = true;
	EXPECT_TRUE(controller->RefreshStrings());
	EXPECT_EQ(SenpReadonlyStatus::Conflict, refreshCloseStatus);
	EXPECT_FALSE(nestedRefreshResult);
	EXPECT_EQ(1, refreshCalls);
	ASSERT_NE(nullptr, controller->Workbench().Find(opened.InputId()));

	throwDuringRefresh = true;
	EXPECT_FALSE(controller->RefreshStrings());
	EXPECT_EQ(2, refreshCalls);
	ASSERT_NE(nullptr, controller->Workbench().Find(opened.InputId()));

	EXPECT_TRUE(controller->RefreshStrings());
	EXPECT_EQ(3, refreshCalls);
	EXPECT_EQ(0, closed);
}

} // namespace
} // namespace workbench::editor::tests
