/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include "_main/ControlPlatformRecentlyOpenedWorkspaceStore.h"
#include "workbench/commands/WorkbenchCommandRegistry.h"
#include "workbench/editor/EditorCommandIds.h"
#include "workbench/layout/WorkbenchLayoutStateTypes.h"
#include "workbench/recent/RecentlyOpenedWorkspaceMenuProjection.h"
#include "workbench/recent/RecentlyOpenedWorkspaceService.h"

#include <gtest/gtest.h>

#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using platform::controlipc::EEditorControlPlatformRuntimeState;
using platform::controlipc::EEditorControlStorageApplyCode;
using platform::controlipc::EEditorControlStorageCacheCoordinateCode;
using platform::controlipc::EEditorControlStorageCacheWaitCode;
using platform::controlipc::EditorControlStorageApplyResult;
using platform::controlipc::EditorControlStorageCacheCoordinateResult;
using platform::controlipc::EditorControlStorageCacheCoordinates;
using platform::controlipc::EditorControlStorageCacheWaitResult;
using platform::storage::EStorageScope;
using platform::storage::EStorageTarget;
using platform::storage::StorageAddress;
using platform::storage::StorageMutationRequest;
using platform::uri::Uri;
using workbench::recent::CRecentlyOpenedWorkspaceMenuProjection;
using workbench::recent::CRecentlyOpenedWorkspaceService;
using workbench::recent::ControlPlatformRecentlyOpenedWorkspaceStoreDependencies;
using workbench::recent::ERecentlyOpenedWorkspaceKind;
using workbench::recent::ERecentlyOpenedWorkspaceMenuRowKind;
using workbench::recent::ERecentlyOpenedWorkspaceOutcome;
using workbench::recent::ERecentlyOpenedWorkspaceStoreLoadStatus;
using workbench::recent::ERecentlyOpenedWorkspaceStoreSaveStatus;
using workbench::recent::IRecentlyOpenedWorkspaceStore;
using workbench::recent::RecentlyOpenedWorkspaceEntry;
using workbench::recent::RecentlyOpenedWorkspaceStoreLoadResult;
using workbench::recent::RecentlyOpenedWorkspaceStoreSaveResult;

constexpr char kProfileId[] = "0123456789abcdef0123456789abcdef";

Uri FolderUri(std::wstring path)
{
	auto parsed = Uri::FromWindowsPath(path);
	EXPECT_TRUE(parsed.Value().has_value());
	return *parsed.Value();
}

RecentlyOpenedWorkspaceEntry RecentFolderEntry(std::wstring path, std::optional<std::wstring> label = std::nullopt)
{
	return { ERecentlyOpenedWorkspaceKind::Folder, FolderUri(std::move(path)), std::move(label) };
}

RecentlyOpenedWorkspaceEntry Workspace(std::wstring path, std::optional<std::wstring> label = std::nullopt)
{
	return { ERecentlyOpenedWorkspaceKind::Workspace, FolderUri(std::move(path)), std::move(label) };
}

RecentlyOpenedWorkspaceEntry RemoteFolder(std::wstring user, std::wstring path = L"/home/dev/App")
{
	const remote::RemoteConnectionOptions options{ remote::RemoteKind::Ssh, L"DevBox", std::move(path) };
	const auto uri = remote::RemoteFileUri(options).value();
	return { ERecentlyOpenedWorkspaceKind::Folder, uri, std::nullopt,
		remote::RemoteProjectIdentity{ options, uri.ToString(), std::move(user), 1000,
			std::wstring(64, L'a'), 7, 11 } };
}

class ScriptedRecentStore final : public IRecentlyOpenedWorkspaceStore {
public:
	RecentlyOpenedWorkspaceStoreLoadResult Load() override
	{
		++m_loads;
		if (!m_payload) return { ERecentlyOpenedWorkspaceStoreLoadStatus::NotFound, std::nullopt, {} };
		return { ERecentlyOpenedWorkspaceStoreLoadStatus::Succeeded, m_payload, {} };
	}

	RecentlyOpenedWorkspaceStoreSaveResult Save(std::string payload) override
	{
		m_savedPayloads.push_back(std::move(payload));
		if (m_saves.empty()) return { ERecentlyOpenedWorkspaceStoreSaveStatus::Succeeded, {} };
		auto result = std::move(m_saves.front());
		m_saves.pop_front();
		return result;
	}

	void Supply(std::string payload) { m_payload = std::move(payload); }
	void QueueSave(RecentlyOpenedWorkspaceStoreSaveResult result) { m_saves.push_back(std::move(result)); }

	[[nodiscard]] const auto& SavedPayloads() const noexcept { return m_savedPayloads; }
	[[nodiscard]] int Loads() const noexcept { return m_loads; }

private:
	std::optional<std::string> m_payload;
	std::deque<RecentlyOpenedWorkspaceStoreSaveResult> m_saves;
	std::vector<std::string> m_savedPayloads;
	int m_loads = 0;
};

EditorControlStorageCacheCoordinateResult Coordinates(std::uint64_t revision)
{
	return { EEditorControlStorageCacheCoordinateCode::Ready, EEditorControlPlatformRuntimeState::Ready,
		EditorControlStorageCacheCoordinates{ kProfileId, 7, revision }, {} };
}

} // namespace

TEST(RecentlyOpenedWorkspaceService, LoadsVersionOneSkipsOnlyMalformedRecordsAndPreservesValidEntries)
{
	auto store = std::make_unique<ScriptedRecentStore>();
	store->Supply(R"({"version":1,"entries":[{"kind":"folder","uri":"file:///c%3A/Repo"},{"kind":"bad","uri":"file:///c%3A/Ignored"},{"kind":"workspace","uri":"file:///d%3A/Team.code-workspace","label":"Team \"alpha\""}]})");
	CRecentlyOpenedWorkspaceService service(std::move(store));

	const auto loaded = service.Load();
	const auto snapshot = service.Snapshot();

	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded, loaded.outcome);
	EXPECT_FALSE(loaded.diagnostic.empty());
	ASSERT_EQ(2U, snapshot.size());
	EXPECT_EQ(ERecentlyOpenedWorkspaceKind::Folder, snapshot[0].Kind());
	EXPECT_EQ(L"file:///C:/Repo", snapshot[0].Uri().ToString());
	ASSERT_TRUE(snapshot[1].Label().has_value());
	EXPECT_EQ(L"Team \"alpha\"", *snapshot[1].Label());
}

TEST(RecentlyOpenedWorkspaceService, PersistsSuccessOnlyMruDedupeAndSharedCapacity)
{
	auto store = std::make_unique<ScriptedRecentStore>();
	auto* script = store.get();
	CRecentlyOpenedWorkspaceService service(std::move(store));
	ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded, service.Load().outcome);
	for (int index = 0; index < 65; ++index) {
		EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded,
			service.RecordSuccessfulOpen(RecentFolderEntry(L"c:\\repo" + std::to_wstring(index))).outcome);
	}
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded,
		service.RecordSuccessfulOpen(RecentFolderEntry(L"C:\\REPO64")).outcome);
	const auto snapshot = service.Snapshot();
	ASSERT_EQ(workbench::recent::kMaximumRecentlyOpenedWorkspaces, snapshot.size());
	EXPECT_EQ(L"file:///C:/REPO64", snapshot.front().Uri().ToString());
	EXPECT_NE(std::string::npos, script->SavedPayloads().back().find("\"version\":1"));
	EXPECT_NE(std::string::npos, script->SavedPayloads().back().find("file:///C:/REPO64"));
}

TEST(RecentlyOpenedWorkspaceService, RemoteMruPreservesBindingsCaseAndLabelsOnReopen)
{
	auto store = std::make_unique<ScriptedRecentStore>();
	auto* script = store.get();
	script->Supply(R"({"version":1,"entries":[{"kind":"folder","uri":"file:///C:/Local","label":"Local item"}]})");
	CRecentlyOpenedWorkspaceService service(std::move(store));
	ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded, service.Load().outcome);
	const auto unlabelled = RemoteFolder(L"alice");
	const RecentlyOpenedWorkspaceEntry alice{ unlabelled.Kind(), unlabelled.Uri(), L"My app", unlabelled.RemoteIdentity() };
	const auto bob = RemoteFolder(L"bob");
	const auto lower = RemoteFolder(L"alice", L"/home/dev/app");
	for (const auto& entry : { alice, bob, lower, RemoteFolder(L"alice") }) {
		ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded, service.RecordSuccessfulOpen(entry).outcome);
	}
	ASSERT_FALSE(script->SavedPayloads().empty());
	const auto& payload = script->SavedPayloads().back();
	EXPECT_NE(std::string::npos, payload.find("\"version\":2"));
	script->Supply(payload);
	ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded, service.Load().outcome);
	const auto snapshot = service.Snapshot();
	ASSERT_EQ(4U, snapshot.size());
	EXPECT_EQ(alice.RemoteIdentity(), snapshot[0].RemoteIdentity());
	EXPECT_EQ(lower.RemoteIdentity(), snapshot[1].RemoteIdentity());
	EXPECT_EQ(bob.RemoteIdentity(), snapshot[2].RemoteIdentity());
	EXPECT_EQ(L"Local item", snapshot[3].Label());
	const auto menu = CRecentlyOpenedWorkspaceMenuProjection::Build(snapshot, false, L"{0} (Workspace)");
	ASSERT_EQ(4U, menu.size());
	EXPECT_EQ(L"My app \u2014 SSH: DevBox (alice)", menu[0].label);
	EXPECT_EQ(L"/home/dev/app \u2014 SSH: DevBox (alice)", menu[1].label);
	EXPECT_EQ(L"/home/dev/App \u2014 SSH: DevBox (bob)", menu[2].label);
	const auto bobIndex = CRecentlyOpenedWorkspaceMenuProjection::Resolve(menu[2].commandId, snapshot);
	ASSERT_TRUE(bobIndex);
	EXPECT_EQ(bob.RemoteIdentity(), snapshot[*bobIndex].RemoteIdentity());
}

TEST(RecentlyOpenedWorkspaceService, NoRemoteDeletionOrSilentFallbackWithMissingOrChangedBinding)
{
	auto store = std::make_unique<ScriptedRecentStore>();
	auto* script = store.get();
	CRecentlyOpenedWorkspaceService service(std::move(store));
	ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded, service.Load().outcome);
	const auto original = RemoteFolder(L"alice");
	ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded, service.RecordSuccessfulOpen(original).outcome);
	ASSERT_TRUE(original.RemoteIdentity());
	auto changed = *original.RemoteIdentity();
	++changed.inode;
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Failed, service.RecordSuccessfulOpen(
		{ original.Kind(), original.Uri(), original.Label(), changed }).outcome);
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Failed, service.RecordSuccessfulOpen(
		{ original.Kind(), original.Uri(), original.Label() }).outcome);
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Failed, service.RemoveConfirmedNotFound(original.Uri()).outcome);
	ASSERT_EQ(1U, script->SavedPayloads().size());
	auto broken = script->SavedPayloads().front();
	const auto proof = broken.find("\"inode\":11");
	ASSERT_NE(std::string::npos, proof);
	broken.replace(proof, std::string_view("\"inode\":11").size(), "\"inode\":0");
	script->Supply(broken);
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Failed, service.Load().outcome);
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Failed,
		service.RecordSuccessfulOpen(RecentFolderEntry(L"C:\\other")).outcome);
	EXPECT_EQ(1U, script->SavedPayloads().size());
	ASSERT_EQ(1U, service.Snapshot().size());
	EXPECT_EQ(original.RemoteIdentity(), service.Snapshot().front().RemoteIdentity());
}

TEST(RecentlyOpenedWorkspaceService, StoreAndTransientFailuresNeverPromoteOrRemoveAcceptedHistory)
{
	auto store = std::make_unique<ScriptedRecentStore>();
	auto* script = store.get();
	CRecentlyOpenedWorkspaceService service(std::move(store));
	ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded,
		service.RecordSuccessfulOpen(RecentFolderEntry(L"c:\\stable")).outcome);
	const auto stable = service.Snapshot();
	ASSERT_EQ(1U, stable.size());

	script->QueueSave({ ERecentlyOpenedWorkspaceStoreSaveStatus::Unavailable, "temporary transport loss" });
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Failed,
		service.RecordSuccessfulOpen(RecentFolderEntry(L"c:\\new")).outcome);
	EXPECT_EQ(stable[0].Uri().ToString(), service.Snapshot()[0].Uri().ToString());

	script->Supply("{not JSON");
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Failed, service.Load().outcome);
	EXPECT_EQ(stable[0].Uri().ToString(), service.Snapshot()[0].Uri().ToString());

	script->QueueSave({ ERecentlyOpenedWorkspaceStoreSaveStatus::Conflict, "resnapshot required" });
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Failed,
		service.RemoveConfirmedNotFound(stable[0].Uri()).outcome);
	EXPECT_EQ(stable[0].Uri().ToString(), service.Snapshot()[0].Uri().ToString());
}

TEST(RecentlyOpenedWorkspaceService, ConflictReloadsAndMergesConcurrentHistoryBeforeOneBoundedRetry)
{
	auto store = std::make_unique<ScriptedRecentStore>();
	auto* script = store.get();
	CRecentlyOpenedWorkspaceService service(std::move(store));
	ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded, service.Load().outcome);

	script->Supply(R"({"version":1,"entries":[{"kind":"folder","uri":"file:///D:/concurrent"}]})");
	script->QueueSave({ ERecentlyOpenedWorkspaceStoreSaveStatus::Conflict, "resnapshot required" });
	script->QueueSave({ ERecentlyOpenedWorkspaceStoreSaveStatus::Succeeded, {} });

	const auto result = service.RecordSuccessfulOpen(RecentFolderEntry(L"c:\\opened"));
	ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded, result.outcome);
	ASSERT_EQ(2, script->Loads());
	ASSERT_EQ(2U, script->SavedPayloads().size());
	const auto snapshot = service.Snapshot();
	ASSERT_EQ(2U, snapshot.size());
	EXPECT_EQ(L"file:///C:/opened", snapshot[0].Uri().ToString());
	EXPECT_EQ(L"file:///D:/concurrent", snapshot[1].Uri().ToString());
	EXPECT_NE(std::string::npos, script->SavedPayloads().back().find("file:///D:/concurrent"));
}

TEST(RecentlyOpenedWorkspaceService, RemovesOnlyOnExplicitConfirmedNotFoundAndNormalizesUriIdentity)
{
	auto store = std::make_unique<ScriptedRecentStore>();
	CRecentlyOpenedWorkspaceService service(std::move(store));
	ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded,
		service.RecordSuccessfulOpen(RecentFolderEntry(L"c:\\Repo\\Folder", L"Folder & label")).outcome);
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded,
		service.RecordSuccessfulOpen(RecentFolderEntry(L"C:\\REPO\\FOLDER")).outcome);
	ASSERT_EQ(1U, service.Snapshot().size());
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded,
		service.RemoveConfirmedNotFound(FolderUri(L"c:\\repo\\folder")).outcome);
	EXPECT_TRUE(service.Snapshot().empty());

	auto unc = CRecentlyOpenedWorkspaceService::Normalize(RecentFolderEntry(L"\\\\server\\share\\folder"));
	ASSERT_TRUE(unc.has_value());
	EXPECT_EQ(L"file://server/share/folder", unc->Uri().ToString());
	auto nonFile = Uri::Parse(L"vscode-remote://ssh-remote/home/me");
	ASSERT_TRUE(nonFile.Value().has_value());
	EXPECT_TRUE(CRecentlyOpenedWorkspaceService::Normalize(
		{ ERecentlyOpenedWorkspaceKind::Folder, *nonFile.Value(), std::nullopt }).has_value());
}

TEST(RecentlyOpenedWorkspaceService, ClearEmptiesTheWholeHistoryAndRetriesOneConflictWithoutMerging)
{
	auto store = std::make_unique<ScriptedRecentStore>();
	auto* script = store.get();
	CRecentlyOpenedWorkspaceService service(std::move(store));
	ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded,
		service.RecordSuccessfulOpen(RecentFolderEntry(L"c:\\one")).outcome);
	ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded,
		service.RecordSuccessfulOpen(Workspace(L"c:\\two.code-workspace")).outcome);
	ASSERT_EQ(2U, service.Snapshot().size());

	// A conflict only moves the store revision forward.  Clearing stays the
	// requested outcome, so the reloaded concurrent history is discarded rather
	// than merged back in the way RecordSuccessfulOpen merges it.
	script->Supply(R"({"version":1,"entries":[{"kind":"folder","uri":"file:///D:/concurrent"}]})");
	script->QueueSave({ ERecentlyOpenedWorkspaceStoreSaveStatus::Conflict, "resnapshot required" });
	script->QueueSave({ ERecentlyOpenedWorkspaceStoreSaveStatus::Succeeded, {} });

	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded, service.Clear().outcome);
	EXPECT_TRUE(service.Snapshot().empty());
	EXPECT_NE(std::string::npos, script->SavedPayloads().back().find("\"entries\":[]"));
	EXPECT_EQ(std::string::npos, script->SavedPayloads().back().find("concurrent"));

	// Clearing an already-empty history is a diagnosed success that writes
	// nothing, and the user has already confirmed by the time Clear is reached.
	const auto writes = script->SavedPayloads().size();
	const auto again = service.Clear();
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded, again.outcome);
	EXPECT_FALSE(again.diagnostic.empty());
	EXPECT_EQ(writes, script->SavedPayloads().size());
}

TEST(RecentlyOpenedWorkspaceService, ClearFailsWithoutEmptyingTheInMemoryHistoryWhenTheStoreRejectsIt)
{
	auto store = std::make_unique<ScriptedRecentStore>();
	auto* script = store.get();
	CRecentlyOpenedWorkspaceService service(std::move(store));
	ASSERT_EQ(ERecentlyOpenedWorkspaceOutcome::Succeeded,
		service.RecordSuccessfulOpen(RecentFolderEntry(L"c:\\kept")).outcome);

	script->QueueSave({ ERecentlyOpenedWorkspaceStoreSaveStatus::Unavailable, "temporary transport loss" });
	const auto failed = service.Clear();
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Failed, failed.outcome);
	EXPECT_FALSE(failed.diagnostic.empty());
	ASSERT_EQ(1U, service.Snapshot().size());
	EXPECT_EQ(L"file:///C:/kept", service.Snapshot()[0].Uri().ToString());

	// A second conflict after the one bounded retry is terminal, not an
	// unbounded replay loop.
	script->QueueSave({ ERecentlyOpenedWorkspaceStoreSaveStatus::Conflict, "resnapshot required" });
	script->QueueSave({ ERecentlyOpenedWorkspaceStoreSaveStatus::Conflict, "resnapshot required" });
	script->Supply(R"({"version":1,"entries":[{"kind":"folder","uri":"file:///D:/concurrent"}]})");
	EXPECT_EQ(ERecentlyOpenedWorkspaceOutcome::Failed, service.Clear().outcome);
	EXPECT_FALSE(service.Snapshot().empty());
}

TEST(RecentlyOpenedWorkspaceMenuProjection, BuildTrailingAlwaysContributesClearRecentlyOpened)
{
	// Upstream contributes `Clear Recently Opened...` statically, so it exists
	// even when no history row precedes it -- and then without a separator,
	// because a menu never opens with a rule.
	const auto empty = CRecentlyOpenedWorkspaceMenuProjection::BuildTrailing(false, 31008, L"Clear Recently Opened...");
	ASSERT_EQ(1U, empty.size());
	EXPECT_EQ(ERecentlyOpenedWorkspaceMenuRowKind::ClearRecentlyOpened, empty[0].kind);
	EXPECT_EQ(31008, empty[0].commandId);
	EXPECT_EQ(L"Clear Recently Opened...", empty[0].label);

	const auto trailing = CRecentlyOpenedWorkspaceMenuProjection::BuildTrailing(true, 31008, L"Clear Recently Opened...");
	ASSERT_EQ(2U, trailing.size());
	EXPECT_EQ(ERecentlyOpenedWorkspaceMenuRowKind::Separator, trailing[0].kind);
	EXPECT_EQ(ERecentlyOpenedWorkspaceMenuRowKind::ClearRecentlyOpened, trailing[1].kind);

	// The trailing row is a static contribution owned by the menu, so its
	// command id must stay outside the dynamic history range that Resolve owns.
	const std::vector<RecentlyOpenedWorkspaceEntry> entries{ RecentFolderEntry(L"c:\\repo") };
	EXPECT_FALSE(CRecentlyOpenedWorkspaceMenuProjection::Resolve(trailing[1].commandId, entries).has_value());
}

TEST(RecentlyOpenedWorkspaceMenuProjection, GroupsTypedRowsBeforeFilesWithOneBoundedSnapshotRange)
{
	std::vector<RecentlyOpenedWorkspaceEntry> entries {
		Workspace(L"c:\\repo\\team.code-workspace", L"Team"), RecentFolderEntry(L"d:\\folder") };
	const auto withFiles = CRecentlyOpenedWorkspaceMenuProjection::Build(entries, true, L"{0} (Workspace)");
	ASSERT_EQ(3U, withFiles.size());
	EXPECT_EQ(ERecentlyOpenedWorkspaceMenuRowKind::Entry, withFiles[0].kind);
	EXPECT_EQ(13000, withFiles[0].commandId);
	EXPECT_EQ(L"Team", withFiles[0].label);
	EXPECT_EQ(ERecentlyOpenedWorkspaceMenuRowKind::Separator, withFiles[2].kind);
	EXPECT_EQ(13001, withFiles[1].commandId);
	EXPECT_EQ(L"D:\\folder", withFiles[1].label);
	EXPECT_EQ(1U, *CRecentlyOpenedWorkspaceMenuProjection::Resolve(13001, entries));
	EXPECT_FALSE(CRecentlyOpenedWorkspaceMenuProjection::Resolve(13002, entries).has_value());
	EXPECT_FALSE(CRecentlyOpenedWorkspaceMenuProjection::Resolve(12999, entries).has_value());
	EXPECT_FALSE(CRecentlyOpenedWorkspaceMenuProjection::Resolve(13064, entries).has_value());
	EXPECT_EQ(13063, workbench::recent::kRecentlyOpenedWorkspaceDynamicLast);

	const auto typedOnly = CRecentlyOpenedWorkspaceMenuProjection::Build(entries, false, L"{0} (Workspace)");
	ASSERT_EQ(2U, typedOnly.size());
	EXPECT_EQ(ERecentlyOpenedWorkspaceMenuRowKind::Entry, typedOnly.back().kind);

	// The native menu owner appends legacy recent files after this typed
	// projection.  It must remain usable when it has only those file rows, but
	// neither group may create an empty Open Recent menu.
	const std::vector<RecentlyOpenedWorkspaceEntry> noTypedEntries;
	EXPECT_TRUE(CRecentlyOpenedWorkspaceMenuProjection::HasItems(entries, false));
	EXPECT_TRUE(CRecentlyOpenedWorkspaceMenuProjection::HasItems(noTypedEntries, true));
	EXPECT_FALSE(CRecentlyOpenedWorkspaceMenuProjection::HasItems(noTypedEntries, false));
	EXPECT_TRUE(CRecentlyOpenedWorkspaceMenuProjection::Build(noTypedEntries, true, L"{0} (Workspace)").empty());
	EXPECT_TRUE(CRecentlyOpenedWorkspaceMenuProjection::Build(noTypedEntries, false, L"{0} (Workspace)").empty());
}

TEST(RecentlyOpenedWorkspaceMenuProjection, FormatsEntryLabelsLikeVSCodeOpenRecent)
{
	constexpr std::wstring_view kFormat = L"{0} (Workspace)";

	// A folder file URI renders as the native Windows path with an uppercase
	// drive letter, not as its file:/// URI form.
	EXPECT_EQ(L"C:\\Codes\\sakura-editor-next",
		CRecentlyOpenedWorkspaceMenuProjection::FormatEntryLabel(
			RecentFolderEntry(L"c:\\Codes\\sakura-editor-next"), kFormat));

	// Percent-encoded URI characters come back as their real path characters.
	EXPECT_EQ(L"C:\\Users\\dev\\Sakura Editor NEXT",
		CRecentlyOpenedWorkspaceMenuProjection::FormatEntryLabel(
			RecentFolderEntry(L"C:\\Users\\dev\\Sakura Editor NEXT"), kFormat));

	// A UNC folder renders in \\server\share form.
	EXPECT_EQ(L"\\\\server\\share\\project",
		CRecentlyOpenedWorkspaceMenuProjection::FormatEntryLabel(
			RecentFolderEntry(L"\\\\server\\share\\project"), kFormat));

	// A saved workspace drops ".code-workspace" and gains the localized
	// verbose workspace suffix.
	EXPECT_EQ(L"C:\\repo\\team (Workspace)",
		CRecentlyOpenedWorkspaceMenuProjection::FormatEntryLabel(
			Workspace(L"C:\\repo\\team.code-workspace"), kFormat));

	// VS Code's extension strip is case-sensitive; an uppercase extension
	// stays visible inside the formatted label.
	EXPECT_EQ(L"C:\\repo\\team.CODE-WORKSPACE (Workspace)",
		CRecentlyOpenedWorkspaceMenuProjection::FormatEntryLabel(
			Workspace(L"C:\\repo\\team.CODE-WORKSPACE"), kFormat));

	// An explicit label always wins over path formatting.
	EXPECT_EQ(L"Team", CRecentlyOpenedWorkspaceMenuProjection::FormatEntryLabel(
		Workspace(L"C:\\repo\\team.code-workspace", L"Team"), kFormat));

	// A URI with no Windows path form keeps its canonical URI string.
	auto remote = Uri::Parse(L"vscode-remote://ssh-remote/home/me");
	ASSERT_TRUE(remote.Value().has_value());
	EXPECT_EQ(L"vscode-remote://ssh-remote/home/me",
		CRecentlyOpenedWorkspaceMenuProjection::FormatEntryLabel(
			{ ERecentlyOpenedWorkspaceKind::Folder, *remote.Value(), std::nullopt }, kFormat));

	// A localized format missing its "{0}" placeholder degrades to the bare
	// path instead of hiding the entry's identity.
	EXPECT_EQ(L"C:\\repo\\team", CRecentlyOpenedWorkspaceMenuProjection::FormatEntryLabel(
		Workspace(L"C:\\repo\\team.code-workspace"), L"broken format"));
}

TEST(ControlPlatformRecentlyOpenedWorkspaceStore, UsesProfileUserAddressAndRevisionedControlApply)
{
	std::optional<StorageMutationRequest> request;
	ControlPlatformRecentlyOpenedWorkspaceStoreDependencies dependencies {
		.storageCacheCoordinates = [] { return Coordinates(12); },
		.find = [](const StorageAddress& address) {
			EXPECT_EQ(StorageAddress(EStorageScope::Profile, kProfileId, "workbench.recentlyOpened", "state"), address);
			return std::optional<platform::storage::StorageEntry>{};
		},
		.apply = [&request](const StorageMutationRequest& candidate) {
			request = candidate;
			return EditorControlStorageApplyResult { EEditorControlStorageApplyCode::Succeeded, std::nullopt, {} };
		},
		.operationIdFactory = [] { return std::string("recent-workspace-test"); },
	};
	CControlPlatformRecentlyOpenedWorkspaceStore store(kProfileId, std::move(dependencies));
	EXPECT_EQ(ERecentlyOpenedWorkspaceStoreLoadStatus::NotFound, store.Load().status);
	EXPECT_EQ(ERecentlyOpenedWorkspaceStoreSaveStatus::Succeeded, store.Save("{\"version\":1,\"entries\":[]}").status);
	ASSERT_TRUE(request.has_value());
	ASSERT_EQ(1U, request->Mutations().size());
	EXPECT_EQ(EStorageTarget::User, request->Mutations()[0].Target());
	EXPECT_EQ(StorageAddress(EStorageScope::Profile, kProfileId, "workbench.recentlyOpened", "state"), request->Mutations()[0].Address());
}

TEST(ControlPlatformRecentlyOpenedWorkspaceStore, WaitsForAnAlreadyScheduledResnapshotBeforeReading)
{
	int coordinateReads = 0;
	int waits = 0;
	ControlPlatformRecentlyOpenedWorkspaceStoreDependencies dependencies {
		.storageCacheCoordinates = [&coordinateReads] {
			if (coordinateReads++ == 0) {
				return EditorControlStorageCacheCoordinateResult{
					EEditorControlStorageCacheCoordinateCode::Resynchronizing,
					EEditorControlPlatformRuntimeState::Ready, std::nullopt, {} };
			}
			return Coordinates(19);
		},
		.waitForStorageCacheReady = [&waits](std::chrono::milliseconds timeout) {
			++waits;
			EXPECT_EQ(std::chrono::seconds(2), timeout);
			return EditorControlStorageCacheWaitResult{
				EEditorControlStorageCacheWaitCode::Ready,
				EEditorControlPlatformRuntimeState::Ready,
				EditorControlStorageCacheCoordinates{ kProfileId, 7, 19 }, {} };
		},
		.find = [](const StorageAddress&) {
			return std::optional<platform::storage::StorageEntry>{};
		},
		.apply = [](const StorageMutationRequest&) {
			return EditorControlStorageApplyResult{ EEditorControlStorageApplyCode::Succeeded, std::nullopt, {} };
		},
		.operationIdFactory = [] { return std::string("recent-workspace-resnapshot-test"); },
	};
	CControlPlatformRecentlyOpenedWorkspaceStore store(kProfileId, std::move(dependencies));

	EXPECT_EQ(ERecentlyOpenedWorkspaceStoreLoadStatus::NotFound, store.Load().status);
	EXPECT_EQ(1, waits);
	EXPECT_EQ(2, coordinateReads);
}

TEST(RecentlyOpenedWorkspaceCommandContext, OpenRecentAlwaysReachesAnExplicitTerminal)
{
	workbench::commands::WorkbenchContextKeyService context;
	workbench::layout::WorkbenchLayoutStateSnapshot layout;
	workbench::commands::WorkbenchCommandRegistry registry;
	int calls = 0;
	ASSERT_TRUE(registry.RegisterBuiltinCommands({
		.openRecent = [&calls] {
			++calls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				workbench::commands::EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
	}).Succeeded());
	ASSERT_TRUE(context.SetCoreProjection(layout, {}, { .recentlyOpenedAvailable = false }).Succeeded());
	EXPECT_EQ(workbench::commands::EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute(workbench::editor::command_ids::OpenRecent, context.Snapshot()).status);
	EXPECT_EQ(1, calls);
	ASSERT_TRUE(context.SetCoreProjection(layout, {}, { .recentlyOpenedAvailable = true }).Succeeded());
	EXPECT_EQ(workbench::commands::EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute(workbench::editor::command_ids::OpenRecent, context.Snapshot()).status);
	EXPECT_EQ(2, calls);
}
