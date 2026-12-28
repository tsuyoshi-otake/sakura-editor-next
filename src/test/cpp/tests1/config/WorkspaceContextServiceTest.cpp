/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"
#include "TestSubscription.h"

#include "config/CWorkspaceContextService.h"

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using config::CWorkspaceContextService;
using config::EWorkspaceContextOutcome;
using config::EWorkspaceKind;
using config::SetFolderRequest;
using config::SetWorkspaceRequest;
using config::WorkspaceContextOperation;
using config::WorkspaceContextSnapshot;
using config::WorkspaceContextSubscription;
using config::WorkspaceFolderDescriptor;
using platform::uri::Uri;

Uri ParseUri(const wchar_t* text)
{
	auto parsed = Uri::Parse(text);
	EXPECT_TRUE(parsed);
	return std::move(parsed).TakeValue();
}

WorkspaceContextOperation Operation(const char* operationId, std::optional<std::uint64_t> expectedRevision = std::nullopt)
{
	return { operationId, expectedRevision };
}

SetFolderRequest Folder(const char* operationId, const wchar_t* uri, const wchar_t* name, std::optional<std::uint64_t> expectedRevision = std::nullopt)
{
	return { Operation(operationId, expectedRevision), ParseUri(uri), name };
}

WorkspaceFolderDescriptor WorkspaceFolder(const wchar_t* uri, const wchar_t* name)
{
	return { ParseUri(uri), name };
}

void ExpectStable(const WorkspaceContextSnapshot& expected, const WorkspaceContextSnapshot& actual)
{
	EXPECT_EQ(expected.Generation(), actual.Generation());
	EXPECT_EQ(expected.Revision(), actual.Revision());
	EXPECT_EQ(expected.Kind(), actual.Kind());
	EXPECT_EQ(expected.IdentityKey(), actual.IdentityKey());
	EXPECT_EQ(expected.WorkspaceConfigUri().has_value(), actual.WorkspaceConfigUri().has_value());
	EXPECT_EQ(expected.Folders().size(), actual.Folders().size());
}

TEST(WorkspaceContextService, InitialEmptySnapshotUsesOnlyTheSuppliedEmptyWindowIdentity)
{
	CWorkspaceContextService service(L"window-alpha", 7);
	const auto snapshot = service.Snapshot();

	EXPECT_EQ(7U, snapshot.Generation());
	EXPECT_EQ(0U, snapshot.Revision());
	EXPECT_EQ(EWorkspaceKind::Empty, snapshot.Kind());
	EXPECT_FALSE(snapshot.WorkspaceConfigUri());
	EXPECT_TRUE(snapshot.Folders().empty());
	EXPECT_EQ(L"empty:12:window-alpha", snapshot.IdentityKey());
}

TEST(WorkspaceContextService, FolderAliasesHaveOneIdentityAndContextChangesResetIdentity)
{
	CWorkspaceContextService service(L"window-alpha");
	auto first = service.SetFolder(Folder("folder", L"file:///C:/Repo", L"Repo"));
	ASSERT_EQ(EWorkspaceContextOutcome::Succeeded, first.outcome);
	const auto identity = first.snapshot.IdentityKey();
	ASSERT_EQ(1U, first.snapshot.Folders().size());
	EXPECT_EQ(L"/C:/Repo", first.snapshot.Folders().front().uri.Path());
	auto alias = service.SetFolder(Folder("folder-alias", L"file://localhost/c:/repo", L"Repo", 1));
	EXPECT_EQ(EWorkspaceContextOutcome::NotApplicable, alias.outcome);
	EXPECT_EQ(1U, alias.revision);
	EXPECT_EQ(identity, alias.snapshot.IdentityKey());
	ASSERT_EQ(1U, alias.snapshot.Folders().size());
	EXPECT_EQ(L"/C:/Repo", alias.snapshot.Folders().front().uri.Path());

	auto changed = service.SetFolder(Folder("changed", L"file:///C:/Other", L"Other", 1));
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, changed.outcome);
	EXPECT_EQ(2U, changed.revision);
	EXPECT_NE(identity, changed.snapshot.IdentityKey());
}

TEST(WorkspaceContextService, ValidatesWorkspaceShapeAndKeepsTheLastStableSnapshot)
{
	CWorkspaceContextService service(L"window-alpha");
	const auto stable = service.Snapshot();

	SetWorkspaceRequest noConfig { Operation("no-config"), std::nullopt, { WorkspaceFolder(L"file:///C:/one", L"one") } };
	EXPECT_EQ(EWorkspaceContextOutcome::Failed, service.SetWorkspace(noConfig).outcome);
	ExpectStable(stable, service.Snapshot());

	SetWorkspaceRequest settingsOnly { Operation("settings-only"), ParseUri(L"file:///C:/work/test.code-workspace"), {} };
	auto settingsOnlyResult = service.SetWorkspace(settingsOnly);
	ASSERT_EQ(EWorkspaceContextOutcome::Succeeded, settingsOnlyResult.outcome);
	EXPECT_TRUE(settingsOnlyResult.snapshot.Folders().empty());
	EXPECT_EQ(EWorkspaceKind::Workspace, settingsOnlyResult.snapshot.Kind());
	const auto stableWorkspace = service.Snapshot();

	SetWorkspaceRequest duplicate { Operation("duplicate"), ParseUri(L"file:///C:/work/test.code-workspace"),
		{ WorkspaceFolder(L"file:///C:/one", L"one"), WorkspaceFolder(L"file://localhost/c:/one", L"alias") } };
	EXPECT_EQ(EWorkspaceContextOutcome::Failed, service.SetWorkspace(duplicate).outcome);
	ExpectStable(stableWorkspace, service.Snapshot());

	std::vector<WorkspaceFolderDescriptor> tooManyFolders;
	tooManyFolders.reserve(257);
	for (int index = 0; index < 257; ++index) {
		tooManyFolders.push_back(WorkspaceFolder(L"file:///C:/one", L"one"));
	}
	SetWorkspaceRequest tooMany { Operation("too-many"), ParseUri(L"file:///C:/work/test.code-workspace"), std::move(tooManyFolders) };
	EXPECT_EQ(EWorkspaceContextOutcome::Failed, service.SetWorkspace(tooMany).outcome);
	ExpectStable(stableWorkspace, service.Snapshot());

	const std::wstring tooLongName(257, L'x');
	EXPECT_EQ(EWorkspaceContextOutcome::Failed,
		service.SetFolder({ Operation("too-long-name"), ParseUri(L"file:///C:/one"), tooLongName }).outcome);
	ExpectStable(stableWorkspace, service.Snapshot());

	const std::string tooLongOperationId(129, 'o');
	EXPECT_EQ(EWorkspaceContextOutcome::Failed,
		service.SetFolder({ Operation(tooLongOperationId.c_str()), ParseUri(L"file:///C:/one"), L"one" }).outcome);
	ExpectStable(stableWorkspace, service.Snapshot());
}

TEST(WorkspaceContextService, WorkspaceIdentityFollowsConfigUriRatherThanFolderMembershipOrOrder)
{
	CWorkspaceContextService service(L"window-alpha");
	const auto config = ParseUri(L"file:///C:/work/project.code-workspace");
	SetWorkspaceRequest initial { Operation("initial"), config, { WorkspaceFolder(L"file:///C:/work/one", L"one") } };
	auto first = service.SetWorkspace(initial);
	ASSERT_EQ(EWorkspaceContextOutcome::Succeeded, first.outcome);
	const auto identity = first.snapshot.IdentityKey();
	SetWorkspaceRequest reordered { Operation("reordered", 1), ParseUri(L"file://localhost/c:/work/project.code-workspace"),
		{ WorkspaceFolder(L"file:///C:/work/two", L"two"), WorkspaceFolder(L"file:///C:/work/one", L"one") } };
	auto changedFolders = service.SetWorkspace(reordered);
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, changedFolders.outcome);
	EXPECT_EQ(2U, changedFolders.revision);
	EXPECT_EQ(identity, changedFolders.snapshot.IdentityKey());

	SetWorkspaceRequest noFolders { Operation("no-folders", 2), ParseUri(L"file:///C:/work/project.code-workspace"), {} };
	auto settingsOnly = service.SetWorkspace(noFolders);
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, settingsOnly.outcome);
	EXPECT_EQ(3U, settingsOnly.revision);
	EXPECT_EQ(identity, settingsOnly.snapshot.IdentityKey());

	SetWorkspaceRequest differentConfig { Operation("different-config", 3), ParseUri(L"file:///C:/other/project.code-workspace"), {} };
	auto changedConfig = service.SetWorkspace(differentConfig);
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, changedConfig.outcome);
	EXPECT_NE(identity, changedConfig.snapshot.IdentityKey());
}

TEST(WorkspaceContextService, InvalidPreparationDoesNotReserveAnOperationId)
{
	CWorkspaceContextService service(L"window-alpha");
	const std::wstring tooLongName(257, L'x');
	EXPECT_EQ(EWorkspaceContextOutcome::Failed,
		service.SetFolder({ Operation("retry"), ParseUri(L"file:///C:/one"), tooLongName }).outcome);
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded,
		service.SetFolder(Folder("retry", L"file:///C:/one", L"one")).outcome);
	EXPECT_EQ(1U, service.Snapshot().Revision());
}

TEST(WorkspaceContextService, BuildsMultiRootIdentityAndSetEmptyNeverFabricatesAPathIdentity)
{
	CWorkspaceContextService service(L"explicit-window-id");
	SetWorkspaceRequest workspace { Operation("workspace"), ParseUri(L"file:///C:/work/project.code-workspace"),
		{ WorkspaceFolder(L"file:///C:/work/one", L"one"), WorkspaceFolder(L"file:///C:/work/two", L"two") } };
	auto selected = service.SetWorkspace(workspace);
	ASSERT_EQ(EWorkspaceContextOutcome::Succeeded, selected.outcome);
	EXPECT_EQ(EWorkspaceKind::Workspace, selected.snapshot.Kind());
	EXPECT_EQ(2U, selected.snapshot.Folders().size());
	EXPECT_TRUE(selected.snapshot.WorkspaceConfigUri().has_value());
	auto empty = service.SetEmpty(Operation("empty", 1));
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, empty.outcome);
	EXPECT_EQ(2U, empty.revision);
	EXPECT_EQ(EWorkspaceKind::Empty, empty.snapshot.Kind());
	EXPECT_FALSE(empty.snapshot.WorkspaceConfigUri());
	EXPECT_TRUE(empty.snapshot.Folders().empty());
	EXPECT_EQ(L"empty:18:explicit-window-id", empty.snapshot.IdentityKey());
}

TEST(WorkspaceContextService, EnforcesRevisionAndOperationReplayWithoutExtraNotifications)
{
	CWorkspaceContextService service(L"window-alpha");
	int notifications = 0;
	auto subscription = test_support::Observe(service, [&notifications](const auto&) { ++notifications; });

	auto first = service.SetFolder(Folder("operation", L"file:///C:/Repo", L"Repo", 0));
	ASSERT_EQ(EWorkspaceContextOutcome::Succeeded, first.outcome);
	EXPECT_EQ(1U, first.revision);
	EXPECT_EQ(1, notifications);

	auto replay = service.SetFolder(Folder("operation", L"file:///C:/Repo", L"Repo", 0));
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, replay.outcome);
	EXPECT_TRUE(replay.replayed);
	EXPECT_EQ(1U, replay.revision);
	EXPECT_FALSE(replay.change);
	EXPECT_EQ(1, notifications);

	auto collision = service.SetFolder(Folder("operation", L"file:///C:/Other", L"Other", 1));
	EXPECT_EQ(EWorkspaceContextOutcome::Conflict, collision.outcome);
	EXPECT_FALSE(collision.replayed);
	EXPECT_EQ(1U, collision.revision);
	EXPECT_EQ(1, notifications);

	ASSERT_EQ(EWorkspaceContextOutcome::Succeeded, service.SetEmpty(Operation("clear", 1)).outcome);
	const auto historical = service.SetFolder(Folder("operation", L"file:///C:/Repo", L"Repo", 0));
	ASSERT_TRUE(historical.replayed);
	EXPECT_FALSE(historical.change);
	ASSERT_EQ(1U, historical.snapshot.Folders().size());
	EXPECT_EQ(L"Repo", historical.snapshot.Folders().front().displayName);
	EXPECT_EQ(&first.snapshot.Folders(), &historical.snapshot.Folders());
	EXPECT_EQ(EWorkspaceKind::Empty, service.Snapshot().Kind());
	EXPECT_EQ(2U, service.Snapshot().Revision());
	EXPECT_EQ(2, notifications);
}

TEST(WorkspaceContextService, DeliversInOrderAfterCommitAndIsolatesThrowingReentrantAndRaiiListeners)
{
	CWorkspaceContextService service(L"window-alpha");
	std::vector<int> ordered;
	std::vector<std::uint64_t> firstRevisions;
	std::vector<std::uint64_t> lastRevisions;
	int reentrantCalls = 0;
	WorkspaceContextSubscription removed;
	auto first = test_support::Observe(service, [&](const auto& change) {
		ordered.push_back(1);
		firstRevisions.push_back(change.revision);
		++reentrantCalls;
		removed.Reset();
	});
	removed = test_support::Observe(service, [&](const auto&) { ordered.push_back(2); });
	auto throwing = test_support::Observe(service, [&](const auto&) {
		ordered.push_back(3);
		throw std::runtime_error("expected listener boundary failure");
	});
	auto last = test_support::Observe(service, [&](const auto& change) {
		ordered.push_back(4);
		lastRevisions.push_back(change.revision);
	});

	auto result = service.SetFolder(Folder("outer", L"file:///C:/Repo", L"Repo"));
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, result.outcome);
	EXPECT_EQ(1, reentrantCalls);
	EXPECT_EQ((std::vector<int> { 1, 3, 4 }), ordered);
	EXPECT_EQ((std::vector<std::uint64_t> { 1 }), firstRevisions);
	EXPECT_EQ((std::vector<std::uint64_t> { 1 }), lastRevisions);
	EXPECT_FALSE(removed.IsActive());
}

TEST(WorkspaceContextService, QueuedRevisionsUseTheListenersAdmittedAtCommit)
{
	CWorkspaceContextService service(L"window-alpha");
	EXPECT_FALSE(service.ObserveChanges({}).IsActive());
	std::vector<std::uint64_t> delivered;
	std::vector<std::uint64_t> lateRevisions;
	WorkspaceContextSubscription late;
	auto first = test_support::Observe(service, [&](const auto& change) {
		if (change.revision != 1) return;
		EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, service.SetEmpty(Operation("queued", 1)).outcome);
		late = test_support::Observe(service, [&](const auto& later) { lateRevisions.push_back(later.revision); });
	});
	auto last = test_support::Observe(service, [&](const auto& change) { delivered.push_back(change.revision); });
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, service.SetFolder(Folder("outer", L"file:///C:/Repo", L"Repo")).outcome);
	EXPECT_EQ((std::vector<std::uint64_t>{ 1, 2 }), delivered);
	EXPECT_TRUE(lateRevisions.empty());
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, service.SetFolder(Folder("later", L"file:///C:/Other", L"Other")).outcome);
	EXPECT_EQ((std::vector<std::uint64_t>{ 3 }), lateRevisions);
}

TEST(WorkspaceContextService, DispatchDoesNotCopyAnAdmittedListenerOrStallTheNextRevision)
{
	class Listener final {
	public:
		explicit Listener(int& calls) noexcept : m_calls(calls) {}
		Listener(Listener&&) noexcept = default;
		Listener(const Listener& other) : m_calls(other.m_calls)
		{
			throw std::runtime_error("listener copy failed");
		}
		void operator()(const config::WorkspaceContextChange&) const { ++m_calls; }
	private:
		int& m_calls;
	};

	CWorkspaceContextService service(L"window-alpha");
	int calls = 0;
	Listener listener(calls);
	EXPECT_THROW((void)service.ObserveChanges(listener), std::runtime_error);
	auto subscription = test_support::Observe(service, std::move(listener));
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, service.SetFolder(Folder("outer", L"file:///C:/Repo", L"Repo")).outcome);
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, service.SetEmpty(Operation("next", 1)).outcome);
	EXPECT_EQ(2, calls);
}

TEST(WorkspaceContextService, DestroyingProviderDuringDeliveryRetiresPendingListeners)
{
	auto service = std::make_unique<CWorkspaceContextService>(L"window-alpha");
	int calls = 0;
	auto first = test_support::Observe(*service, [&](const auto&) {
		++calls;
		service.reset();
	});
	auto last = test_support::Observe(*service, [&](const auto&) { ++calls; });
	const auto result = service->SetFolder(Folder("outer", L"file:///C:/Repo", L"Repo"));
	EXPECT_EQ(EWorkspaceContextOutcome::Succeeded, result.outcome);
	EXPECT_FALSE(service);
	EXPECT_EQ(1, calls);
	first.Reset();
	last.Reset();
	EXPECT_FALSE(first.IsActive());
	EXPECT_FALSE(last.IsActive());
}

} // namespace
