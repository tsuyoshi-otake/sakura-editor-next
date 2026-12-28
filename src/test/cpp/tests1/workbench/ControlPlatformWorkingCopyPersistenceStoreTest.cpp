/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "_main/ControlPlatformWorkingCopyPersistenceStore.h"

#include "workbench/editor/persistence/WorkingCopyPersistenceCodec.h"

#include <algorithm>
#include <deque>
#include <map>
#include <utility>
#include <vector>

namespace {

using platform::controlipc::EEditorControlStorageApplyCode;
using platform::controlipc::EEditorControlStorageCacheCoordinateCode;
using platform::controlipc::EditorControlStorageApplyResult;
using platform::controlipc::EditorControlStorageCacheCoordinateResult;
using platform::controlipc::EditorControlStorageCacheCoordinates;
using platform::storage::EStorageTarget;
using platform::storage::StorageAddress;
using platform::storage::StorageEntry;
using platform::storage::StorageMutationRequest;
using workbench::editor::persistence::CWorkingCopyPersistenceCodec;
using workbench::editor::persistence::ControlPlatformWorkingCopyPersistenceStoreDependencies;
using workbench::editor::persistence::EditorSessionInputDescriptor;
using workbench::editor::persistence::EditorSessionManifest;
using workbench::editor::persistence::EWorkingCopyEol;
using workbench::editor::persistence::EWorkingCopyPersistenceLoadStatus;
using workbench::editor::persistence::EWorkingCopyPersistenceWriteStatus;
using workbench::editor::persistence::EWorkingCopyTextEncoding;
using workbench::editor::persistence::WorkingCopyBackup;
using workbench::editor::persistence::WorkingCopyPersistenceIdentity;
using workbench::editor::persistence::WorkingCopyPersistenceScope;

constexpr char kProfile[] = "0123456789abcdef0123456789abcdef";

EditorControlStorageCacheCoordinateResult Coordinates(std::uint64_t revision)
{
	return { EEditorControlStorageCacheCoordinateCode::Ready,
		platform::controlipc::EEditorControlPlatformRuntimeState::Ready,
		EditorControlStorageCacheCoordinates{ kProfile, 7, revision }, {} };
}

WorkingCopyPersistenceScope ProfileScope()
{
	return { kProfile, std::nullopt };
}

WorkingCopyPersistenceScope WorkspaceScope()
{
	return { kProfile, std::string("workspace.logical.alpha") };
}

WorkingCopyPersistenceIdentity Identity(std::string opaque = "untitled.logical.alpha")
{
	return { "workbench.editor.text", std::nullopt, std::move(opaque) };
}

WorkingCopyBackup Backup(WorkingCopyPersistenceScope scope = ProfileScope(), std::uint64_t generation = 1,
	std::string content = "dirty text", WorkingCopyPersistenceIdentity identity = Identity())
{
	return { std::move(scope), std::move(identity), generation, generation,
		CWorkingCopyPersistenceCodec::ComputeContentChecksum(content), EWorkingCopyTextEncoding::Utf8,
		EWorkingCopyEol::Lf, true, std::move(content) };
}

EditorSessionManifest Session(WorkingCopyPersistenceScope scope = ProfileScope(), std::uint64_t generation = 1)
{
	return { std::move(scope), generation, "workbench.editor.group.main", "input-a",
		{ { "input-a", "workbench.editor.text", Identity(), 1, "{}", generation } } };
}

class Script final {
public:
	[[nodiscard]] std::uint64_t Revision() const { return revision; }
	std::uint64_t AdvanceRevision() { return ++revision; }
	[[nodiscard]] const auto& Requests() const noexcept { return requests; }
	void QueueOutcomes(std::deque<EEditorControlStorageApplyCode> responses) { outcomes = std::move(responses); }

	bool CorruptManifest(const char* owner, int mode)
	{
		auto manifest = std::find_if(entries.begin(), entries.end(), [owner](const auto& pair) {
			return pair.first.Owner() == owner && pair.first.Key().ends_with(".manifest");
		});
		if (manifest == entries.end()) return false;
		auto& current = manifest->second;
		if (mode == 0) {
			current = { current.Address(), current.Target(), "not an envelope", current.Revision() };
		} else if (mode == 3) {
			current = { current.Address(), EStorageTarget::User, current.Value(), current.Revision() };
		} else {
			const auto chunk = std::next(manifest);
			if (chunk == entries.end()) return false;
			if (mode == 1) {
				entries.erase(chunk);
			} else {
				auto& part = chunk->second;
				part = { part.Address(), part.Target(), part.Value() + "!", part.Revision() };
			}
		}
		return true;
	}

	void CopyRecord(const StorageAddress& from, const StorageAddress& to)
	{
		const auto& original = entries.at(from);
		entries.insert_or_assign(to, StorageEntry{ to, original.Target(), original.Value(), original.Revision() });
	}

private:
	friend ControlPlatformWorkingCopyPersistenceStoreDependencies Dependencies(Script&);
	std::map<StorageAddress, StorageEntry> entries;
	std::deque<EEditorControlStorageApplyCode> outcomes;
	std::vector<StorageMutationRequest> requests;
	std::uint64_t revision = 3;
};

ControlPlatformWorkingCopyPersistenceStoreDependencies Dependencies(Script& script)
{
	return {
		.storageCacheCoordinates = [&script] { return Coordinates(script.Revision()); },
		.find = [&script](const StorageAddress& address) -> std::optional<StorageEntry> {
			const auto found = script.entries.find(address);
			return found == script.entries.end() ? std::nullopt : std::optional<StorageEntry>(found->second);
		},
		.apply = [&script](const StorageMutationRequest& request) {
			script.requests.push_back(request);
			if (request.ExpectedRevision() != script.Revision()) {
				return EditorControlStorageApplyResult{ EEditorControlStorageApplyCode::ConflictResnapshotScheduled };
			}
			const auto code = script.outcomes.empty() ? EEditorControlStorageApplyCode::Succeeded : script.outcomes.front();
			if (!script.outcomes.empty()) script.outcomes.pop_front();
			if (code == EEditorControlStorageApplyCode::Succeeded || code == EEditorControlStorageApplyCode::NotApplicable) {
				script.AdvanceRevision();
				for (const auto& mutation : request.Mutations()) {
					if (mutation.Value()) script.entries[mutation.Address()] = { mutation.Address(), mutation.Target(), *mutation.Value(), script.Revision() };
					else script.entries.erase(mutation.Address());
				}
				return EditorControlStorageApplyResult{ code, platform::storage::StorageMutationResult{
					platform::storage::EStorageMutationStatus::Succeeded, script.Revision(), false, {}, std::nullopt } };
			}
			return EditorControlStorageApplyResult{ code };
		},
	};
}

TEST(ControlPlatformWorkingCopyPersistenceStore, ProfileAndWorkspaceAddressesAreSeparatedAndRoundTrip)
{
	Script script;
	CControlPlatformWorkingCopyPersistenceStore store(kProfile, Dependencies(script));
	auto profile = Backup(ProfileScope());
	auto workspace = Backup(WorkspaceScope());
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, store.Load(profile.scope, profile.identity).status);
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, store.Save(profile, std::nullopt, "backup-profile-1").status);
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, store.Load(workspace.scope, workspace.identity).status);
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, store.Save(workspace, std::nullopt, "backup-workspace-1").status);
	EXPECT_NE(script.Requests()[0].Mutations()[0].Address(), script.Requests()[1].Mutations()[0].Address());

	CControlPlatformWorkingCopyPersistenceStore reader(kProfile, Dependencies(script));
	EXPECT_EQ(EWorkingCopyPersistenceLoadStatus::Loaded, reader.Load(profile.scope, profile.identity).status);
	EXPECT_EQ(EWorkingCopyPersistenceLoadStatus::Loaded, reader.Load(workspace.scope, workspace.identity).status);
	EXPECT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, reader.Load(ProfileScope()).status);
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, reader.Save(Session(), std::nullopt, "session-profile-1").status);
	CControlPlatformWorkingCopyPersistenceStore sessionReader(kProfile, Dependencies(script));
	EXPECT_EQ(EWorkingCopyPersistenceLoadStatus::Loaded, sessionReader.Load(ProfileScope()).status);
}

TEST(ControlPlatformWorkingCopyPersistenceStore, OwnWritesAdvancePairedRecordsButNeverAnOlderRead)
{
	Script script;
	CControlPlatformWorkingCopyPersistenceStore store(kProfile, Dependencies(script));
	const auto backup = Backup();
	const auto other = Backup(WorkspaceScope());
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, store.Load(other.scope, other.identity).status);
	const auto oldRevision = script.Revision();
	script.AdvanceRevision();
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, store.Load(backup.scope, backup.identity).status);
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, store.Load(backup.scope).status);
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, store.Save(backup, std::nullopt, "backup").status);
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, store.Save(Session(), std::nullopt, "publish").status);
	EXPECT_EQ(oldRevision + 2, script.Requests().back().ExpectedRevision());
	const EditorSessionManifest empty{ ProfileScope(), 2, "workbench.editor.group.main" };
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, store.Save(empty, 1, "unpublish").status);
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Deleted, store.Delete(backup.scope, backup.identity, 1, "delete").status);
	EXPECT_EQ(oldRevision + 4, script.Requests().back().ExpectedRevision());
	EXPECT_EQ(EWorkingCopyPersistenceWriteStatus::Conflict, store.Save(other, std::nullopt, "stale").status);
	EXPECT_EQ(oldRevision, script.Requests().back().ExpectedRevision());
}

TEST(ControlPlatformWorkingCopyPersistenceStore, LargePayloadIsOneAtomicMultiChunkRequest)
{
	Script script;
	CControlPlatformWorkingCopyPersistenceStore store(kProfile, Dependencies(script));
	auto backup = Backup(ProfileScope(), 1, std::string(60 * 1024, 'x'));
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, store.Load(backup.scope, backup.identity).status);
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, store.Save(backup, std::nullopt, "backup-chunks-1").status);
	ASSERT_EQ(1U, script.Requests().size());
	EXPECT_GT(script.Requests()[0].Mutations().size(), 2U);
	EXPECT_LT(script.Requests()[0].Mutations()[1].Value()->size(), platform::storage::kMaximumStorageStringBytes);
}

TEST(ControlPlatformWorkingCopyPersistenceStore, ReplacingLargeBackupDeletesObsoleteChunksInTheSameApply)
{
	Script script;
	CControlPlatformWorkingCopyPersistenceStore store(kProfile, Dependencies(script));
	auto first = Backup(ProfileScope(), 1, std::string(60 * 1024, 'x'));
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, store.Load(first.scope, first.identity).status);
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, store.Save(first, std::nullopt, "backup-large-1").status);
	auto second = Backup(ProfileScope(), 2, "small replacement");
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, store.Save(second, 1, "backup-small-2").status);
	ASSERT_EQ(2U, script.Requests().size());
	EXPECT_TRUE(std::any_of(script.Requests()[1].Mutations().begin(), script.Requests()[1].Mutations().end(), [](const auto& mutation) {
		return !mutation.Value().has_value();
	}));
}

TEST(ControlPlatformWorkingCopyPersistenceStore, AmbiguousApplyRetriesExactlyOnceWithTheSameImmutableRequest)
{
	Script script;
	script.QueueOutcomes({ EEditorControlStorageApplyCode::RetryWithSameOperationId, EEditorControlStorageApplyCode::Succeeded });
	CControlPlatformWorkingCopyPersistenceStore store(kProfile, Dependencies(script));
	auto backup = Backup();
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, store.Load(backup.scope, backup.identity).status);
	EXPECT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, store.Save(backup, std::nullopt, "backup-retry-1").status);
	ASSERT_EQ(2U, script.Requests().size());
	EXPECT_EQ(script.Requests()[0], script.Requests()[1]);
}

TEST(ControlPlatformWorkingCopyPersistenceStore, RetriedUtf8ChunksRemainCompleteAndRoundTrip)
{
	Script script;
	script.QueueOutcomes({ EEditorControlStorageApplyCode::RetryWithSameOperationId, EEditorControlStorageApplyCode::Succeeded });
	CControlPlatformWorkingCopyPersistenceStore writer(kProfile, Dependencies(script));
	std::string content;
	for (int index = 0; index < 12000; ++index) content += "\xe6\xa1\x9c\xf0\x9f\x8c\xb8";
	const auto backup = Backup(ProfileScope(), 1, std::move(content));
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, writer.Load(backup.scope, backup.identity).status);
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, writer.Save(backup, std::nullopt, "utf8-retry").status);
	ASSERT_EQ(2U, script.Requests().size());
	EXPECT_EQ(script.Requests().front(), script.Requests().back());
	ASSERT_GT(script.Requests().front().Mutations().size(), 2U);
	for (const auto& mutation : script.Requests().back().Mutations()) {
		ASSERT_TRUE(mutation.Value());
		EXPECT_TRUE(platform::storage::IsValidStorageUtf8(*mutation.Value()));
	}

	CControlPlatformWorkingCopyPersistenceStore reader(kProfile, Dependencies(script));
	const auto read = reader.Load(backup.scope, backup.identity);
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::Loaded, read.status);
	ASSERT_TRUE(read.backup);
	EXPECT_EQ(backup.content, read.backup->content);
}

TEST(ControlPlatformWorkingCopyPersistenceStore, StorageConflictAndGenerationMismatchAreTerminal)
{
	Script script;
	CControlPlatformWorkingCopyPersistenceStore store(kProfile, Dependencies(script));
	auto backup = Backup();
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, store.Load(backup.scope, backup.identity).status);
	script.QueueOutcomes({ EEditorControlStorageApplyCode::ConflictResnapshotScheduled });
	EXPECT_EQ(EWorkingCopyPersistenceWriteStatus::Conflict, store.Save(backup, std::nullopt, "backup-conflict-1").status);
	script.QueueOutcomes({});
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, store.Save(backup, std::nullopt, "backup-save-1").status);
	auto newer = Backup(ProfileScope(), 2);
	EXPECT_EQ(EWorkingCopyPersistenceWriteStatus::Conflict, store.Save(newer, 99, "backup-generation-1").status);
	EXPECT_EQ(EWorkingCopyPersistenceWriteStatus::Conflict, store.Delete(backup.scope, backup.identity, 0, "backup-old-delete-1").status);
}

TEST(ControlPlatformWorkingCopyPersistenceStore, CorruptEnvelopeMissingChunkChecksumAndWrongTargetAreSticky)
{
	for (const auto mode : { 0, 1, 2, 3 }) {
		Script script;
		CControlPlatformWorkingCopyPersistenceStore writer(kProfile, Dependencies(script));
		auto backup = Backup();
		ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, writer.Load(backup.scope, backup.identity).status);
		ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, writer.Save(backup, std::nullopt, "backup-corrupt-seed-" + std::to_string(mode)).status);
		ASSERT_TRUE(script.CorruptManifest("workbench.editor.backup", mode));
		CControlPlatformWorkingCopyPersistenceStore reader(kProfile, Dependencies(script));
		EXPECT_EQ(EWorkingCopyPersistenceLoadStatus::InvalidStoredRecord, reader.Load(backup.scope, backup.identity).status);
		const auto requestCount = script.Requests().size();
		EXPECT_EQ(EWorkingCopyPersistenceWriteStatus::Failed, reader.Save(backup, std::nullopt, "backup-invalid-save-" + std::to_string(mode)).status);
		EXPECT_EQ(EWorkingCopyPersistenceWriteStatus::Failed, reader.Delete(backup.scope, backup.identity, 1, "backup-invalid-delete-" + std::to_string(mode)).status);
		EXPECT_EQ(requestCount, script.Requests().size());
	}
}

TEST(ControlPlatformWorkingCopyPersistenceStore, Sha256AddressIsBoundToDecodedIdentityAndScope)
{
	Script script;
	CControlPlatformWorkingCopyPersistenceStore writer(kProfile, Dependencies(script));
	auto first = Backup();
	const auto second = Backup(WorkspaceScope(), 1, "dirty text", Identity("untitled.logical.beta"));
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, writer.Load(first.scope, first.identity).status);
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, writer.Save(first, std::nullopt, "backup-first-1").status);
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, writer.Load(second.scope, second.identity).status);
	ASSERT_EQ(EWorkingCopyPersistenceWriteStatus::Persisted, writer.Save(second, std::nullopt, "backup-second-1").status);
	ASSERT_EQ(2U, script.Requests().size());
	ASSERT_EQ(script.Requests()[0].Mutations().size(), script.Requests()[1].Mutations().size());
	const auto& firstManifestKey = script.Requests()[0].Mutations()[0].Address().Key();
	ASSERT_EQ(std::string("backup.").size() + 64U + std::string(".manifest").size(), firstManifestKey.size());
	EXPECT_TRUE(std::all_of(firstManifestKey.begin() + std::string("backup.").size(),
		firstManifestKey.begin() + std::string("backup.").size() + 64, [](char character) {
			return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
		}));
	// Inject the first decoded record under the second record's deterministic
	// address. This models storage/address aliasing without weakening SHA-256.
	for (std::size_t index = 0; index < script.Requests()[0].Mutations().size(); ++index) {
		script.CopyRecord(script.Requests()[0].Mutations()[index].Address(), script.Requests()[1].Mutations()[index].Address());
	}
	CControlPlatformWorkingCopyPersistenceStore reader(kProfile, Dependencies(script));
	EXPECT_EQ(EWorkingCopyPersistenceLoadStatus::InvalidStoredRecord, reader.Load(second.scope, second.identity).status);
	EXPECT_EQ(EWorkingCopyPersistenceLoadStatus::Loaded, reader.Load(first.scope, first.identity).status);
	const auto requestCount = script.Requests().size();
	EXPECT_EQ(EWorkingCopyPersistenceWriteStatus::Failed, reader.Save(second, std::nullopt, "backup-collision-save-1").status);
	EXPECT_EQ(EWorkingCopyPersistenceWriteStatus::Failed, reader.Delete(second.scope, second.identity, 1, "backup-collision-delete-1").status);
	EXPECT_EQ(requestCount, script.Requests().size());
}

TEST(ControlPlatformWorkingCopyPersistenceStore, OversizeCodecPayloadIsRejectedBeforeApply)
{
	Script script;
	CControlPlatformWorkingCopyPersistenceStore store(kProfile, Dependencies(script));
	auto backup = Backup(ProfileScope(), 1, std::string(400 * 1024, 'z'));
	ASSERT_EQ(EWorkingCopyPersistenceLoadStatus::NotFound, store.Load(backup.scope, backup.identity).status);
	EXPECT_EQ(EWorkingCopyPersistenceWriteStatus::Failed, store.Save(backup, std::nullopt, "backup-oversize-1").status);
	EXPECT_TRUE(script.Requests().empty());
}

} // namespace
