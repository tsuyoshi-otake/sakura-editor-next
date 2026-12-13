/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "RemoteFileFixture.h"

namespace {

using namespace remote;
using namespace remote::test;
using namespace std::chrono_literals;

class RemoteFilesTest : public RemoteFileFixture {};

TEST_F(RemoteFilesTest, PathsUsePosixComponentsAndUtf8ByteLimits)
{
	EXPECT_TRUE(RemoteFiles::ValidPath(L"", true));
	EXPECT_FALSE(RemoteFiles::ValidPath(L""));
	EXPECT_TRUE(RemoteFiles::ValidPath(L"a\\b/C:/..\\path\n"));
	EXPECT_TRUE(RemoteFiles::ValidPath(std::wstring(85, L'\u3042')));
	EXPECT_FALSE(RemoteFiles::ValidPath(std::wstring(86, L'\u3042')));
	EXPECT_FALSE(RemoteFiles::ValidPath(std::wstring(1, static_cast<wchar_t>(0xd800))));
	EXPECT_FALSE(RemoteFiles::ValidPath(std::wstring(L"a\0b", 3)));
	for (const auto* path : { L"/etc", L"a/../b", L"./b", L"a/", L"a//b", L"..",
		L"sub/.sakura-write-0123456789abcdef0123456789abcdef.tmp" }) {
		EXPECT_FALSE(RemoteFiles::ValidPath(path)) << path;
	}
	ASSERT_TRUE(Connect());
	Capture<RemoteMetadata> result;
	EXPECT_EQ(0u, files.Mkdir(L"../bad", result));
	EXPECT_EQ(L"invalid_path", result.Get().errorCode);
	EXPECT_EQ(0u, files.Write(L"untouched", {}, {}, {}));
}

TEST_F(RemoteFilesTest, PageKeepsCaseSymlinksAndSkippedNameCountAndConsumesCursorOnce)
{
	ASSERT_TRUE(Connect());
	script->Expect("list", Page(Entry("A") + "," + Entry("a", "symlink")), R"("limit":128)");
	Capture<RemotePage> page;
	ASSERT_NE(0u, files.List(L"dir", {}, page));
	ASSERT_TRUE(Complete(page));
	ASSERT_TRUE(page.Get().Succeeded());
	ASSERT_EQ(2u, page.Get().entries.size());
	EXPECT_EQ(L"dir/A", page.Get().entries.front().path);
	EXPECT_EQ(1780000000123456789LL, page.Get().entries.front().mtimeNs);
	EXPECT_EQ(L"symlink", page.Get().entries.back().type);
	EXPECT_EQ(1u, page.Get().unsupportedNames);
	auto cursor = page.Get().nextCursor;
	ASSERT_TRUE(cursor);
	Capture<RemotePage> invalid;
	EXPECT_EQ(0u, files.List(L"other", cursor, invalid));
	EXPECT_EQ(L"invalid_cursor", invalid.Get().errorCode);
	script->Expect("list", R"({"entries":[],"nextCursor":null,"unsupportedNames":0})", kCursor);
	Capture<RemotePage> last, replay;
	ASSERT_NE(0u, files.List(L"dir", cursor, last));
	EXPECT_EQ(0u, files.List(L"dir", page.Get().nextCursor, replay));
	EXPECT_EQ(L"invalid_cursor", replay.Get().errorCode);
	ASSERT_TRUE(Complete(last));
	EXPECT_TRUE(last.Get().Succeeded());
	EXPECT_FALSE(last.Get().nextCursor);
}

TEST_F(RemoteFilesTest, MalformedDirectoryEntryRejectsWholePage)
{
	ASSERT_TRUE(Connect());
	for (const auto& entry : { Entry(".."), Entry("a/b"), Entry("same") }) {
		script->Expect("list", Page(Entry("same") + "," + entry));
		Capture<RemotePage> result;
		ASSERT_NE(0u, files.List(L"", {}, result));
		ASSERT_TRUE(Complete(result));
		EXPECT_EQ(L"invalid_response", result.Get().errorCode);
		EXPECT_TRUE(result.Get().entries.empty());
		EXPECT_FALSE(result.Get().nextCursor);
	}
}

TEST_F(RemoteFilesTest, FolderSelectionInvalidatesBrowseHandlesWithinSameEpoch)
{
	ASSERT_TRUE(Connect(true));
	script->Expect("list", Page(Entry("work", "directory")));
	Capture<RemotePage> root;
	ASSERT_NE(0u, files.List(L"", {}, root));
	ASSERT_TRUE(Complete(root));
	ASSERT_EQ(1u, root.Get().entries.size());
	const auto version = root.Get().entries[0].version;
	EXPECT_FALSE(version.Matches(session.Snapshot(), L"work"));
	Capture<RemoteMetadata> denied;
	EXPECT_EQ(0u, files.Mkdir(L"new", denied));
	EXPECT_EQ(L"disconnected", denied.Get().errorCode);
	script->Expect("openFolder", kWorkspace);
	ASSERT_TRUE(session.OpenBrowsedFolder(L"/work"));
	ASSERT_TRUE(Until([&] { return session.IsConnected(); }));
	Capture<RemotePage> stale;
	EXPECT_EQ(0u, files.List(L"", root.Get().nextCursor, stale));
	EXPECT_EQ(L"invalid_cursor", stale.Get().errorCode);
	Capture<RemoteFileResult> old;
	EXPECT_EQ(0u, files.Delete(L"work", version, old));
	EXPECT_EQ(L"stale_version", old.Get().errorCode);
}

TEST_F(RemoteFilesTest, ReadsBoundedChunksAndPinsVersionUntilEof)
{
	ASSERT_TRUE(Connect());
	script->Expect("read", Content(std::string(524288, 'A'), 393217), R"("length":393216)");
	script->Expect("read", Content("/w==", 393217, 393216), R"("version":")" + kVersion + '"');
	Capture<RemoteContent> read;
	ASSERT_NE(0u, files.Read(L"bin", {}, 393217, read));
	ASSERT_TRUE(Complete(read));
	ASSERT_TRUE(read.Get().Succeeded());
	ASSERT_EQ(393217u, read.Get().bytes.size());
	EXPECT_EQ(0, read.Get().bytes.front());
	EXPECT_EQ(255, read.Get().bytes.back());
	EXPECT_TRUE(read.Get().version.Matches(session.Snapshot(), L"bin"));
	EXPECT_FALSE(read.Get().version.Matches(session.Snapshot(), L"BIN"));
	script->Expect("read", Content("eA==", 1, 0, std::string(64, 'd')), kVersion);
	Capture<RemoteContent> changed;
	ASSERT_NE(0u, files.Read(L"bin", read.Get().version, 10, changed));
	ASSERT_TRUE(Complete(changed));
	EXPECT_EQ(L"conflict", changed.Get().errorCode);
	EXPECT_TRUE(changed.Get().bytes.empty());
}

TEST_F(RemoteFilesTest, RejectsOversizeInvalidBase64AndWrongOffsetsWithoutPartialResults)
{
	ASSERT_TRUE(Connect());
	for (const auto& content : { Content("Zh==", 1), Content("Zg=!", 1), Content("Zg==", 2, 1) }) {
		script->Expect("read", content);
		Capture<RemoteContent> read;
		ASSERT_NE(0u, files.Read(L"bin", {}, 2, read));
		ASSERT_TRUE(Complete(read));
		EXPECT_EQ(L"invalid_response", read.Get().errorCode);
		EXPECT_TRUE(read.Get().bytes.empty());
		EXPECT_TRUE(read.Get().version.Empty());
	}
	script->Expect("read", Content("YQ==", 99), R"("length":1)");
	Capture<RemoteContent> large;
	ASSERT_NE(0u, files.Read(L"bin", {}, 1, large));
	ASSERT_TRUE(Complete(large));
	EXPECT_EQ(L"too_large", large.Get().errorCode);
	EXPECT_TRUE(large.Get().bytes.empty());
}

TEST_F(RemoteFilesTest, CreateOnlyUploadPublishesOnceAndReturnsBoundVersion)
{
	ASSERT_TRUE(Connect());
	script->Expect("writeBegin", kUpload, R"("version":null)");
	script->Expect("writeChunk", R"({"offset":3})", R"("data":"YWJj")");
	script->Expect("writeCommit", Entry("n"), std::string(64, 'c'));
	Capture<RemoteMetadata> create, busy;
	ASSERT_NE(0u, files.Write(L"n", {}, { 'a', 'b', 'c' }, create));
	EXPECT_EQ(0u, files.Write(L"n", {}, {}, busy));
	EXPECT_EQ(L"busy", busy.Get().errorCode);
	ASSERT_TRUE(Complete(create));
	ASSERT_TRUE(create.Get().Succeeded());
	const auto version = create.Get().entry.version;
	EXPECT_TRUE(version.Matches(session.Snapshot(), L"n"));
	Capture<RemoteMetadata> wrong;
	EXPECT_EQ(0u, files.Write(L"N", version, {}, wrong));
	EXPECT_EQ(L"stale_version", wrong.Get().errorCode);
	script->Expect("writeBegin", kUpload, kVersion);
	script->Expect("writeCommit", {}, {}, "conflict");
	Capture<RemoteMetadata> conflict;
	ASSERT_NE(0u, files.Write(L"n", version, {}, conflict));
	ASSERT_TRUE(Complete(conflict));
	EXPECT_EQ(L"conflict", conflict.Get().errorCode);
	EXPECT_TRUE(conflict.Get().entry.version.Empty());
}

TEST_F(RemoteFilesTest, DoesNotStartUploadsWithoutAbortCapability)
{
	script->Expect("hello", R"({"os":"Linux","agentVersion":1,"sessionId":"test","maxChunkBytes":393216,)"
		R"("capabilities":["openFolder","writeBegin","writeChunk","writeCommit"]})");
	script->Expect("openFolder", kWorkspace);
	ASSERT_TRUE(session.Connect({ RemoteKind::Wsl, L"Test-Distro", L"/work" }));
	ASSERT_TRUE(Until([&] { return session.IsConnected(); }));
	Capture<RemoteMetadata> unsupported;
	EXPECT_EQ(0u, files.Write(L"n", {}, { 'x' }, unsupported));
	EXPECT_EQ(L"unsupported", unsupported.Get().errorCode);
}

TEST_F(RemoteFilesTest, WatchRegistersOncePollsHintsOnlyAndStopsWithNoVisibleDirectories)
{
	ASSERT_TRUE(Connect());
	const auto now = std::chrono::steady_clock::now();
	Capture<RemoteChanges> changes;
	script->Expect("watchDirectories", R"({"count":2})", R"("paths":["","src"])");
	files.WatchDirectories({ L"src", L"" }, changes);
	files.PollChanges(now);
	files.PollChanges(now + 5s); // The first RPC has not completed on this thread.
	ASSERT_TRUE(Complete(changes));
	EXPECT_EQ((std::vector<std::wstring>{ L"", L"src" }), changes.Get().paths);
	files.PollChanges(now + 999ms);
	script->Expect("pollChanges", R"({"paths":[],"overflow":false})");
	script->Expect("stat", Entry("x"));
	Capture<RemoteMetadata> first;
	files.PollChanges(now + 1s);
	ASSERT_NE(0u, files.Stat(L"x", first));
	ASSERT_TRUE(Complete(first));
	EXPECT_EQ(1u, changes.calls->size());

	script->Expect("pollChanges", R"({"paths":["src"],"overflow":false})");
	files.PollChanges(now + 2s);
	ASSERT_TRUE(Until([&] { return changes.calls->size() == 2; }));
	EXPECT_EQ((std::vector<std::wstring>{ L"src" }), changes.calls->back().paths);
	script->Expect("watchDirectories", R"({"count":2})", R"("paths":["","Src"])");
	files.WatchDirectories({ L"", L"Src" }, changes);
	files.PollChanges(now + 3s);
	ASSERT_TRUE(Until([&] { return changes.calls->size() == 3; }));
	EXPECT_EQ((std::vector<std::wstring>{ L"Src" }), changes.calls->back().paths);

	script->Expect("watchDirectories", R"({"count":0})", R"("paths":[])");
	script->Expect("stat", Entry("x"));
	Capture<RemoteMetadata> stopped;
	files.WatchDirectories({}, {});
	files.PollChanges(now + 4s);
	ASSERT_NE(0u, files.Stat(L"x", stopped));
	ASSERT_TRUE(Complete(stopped));
	files.PollChanges(now + 30s);
	EXPECT_EQ(3u, changes.calls->size());
}

TEST_F(RemoteFilesTest, WatchRejectsTraversalDuplicateOversizedAndUnexpectedHints)
{
	ASSERT_TRUE(Connect());
	Capture<RemoteChanges> invalid;
	files.WatchDirectories({ L"../escape" }, invalid);
	files.WatchDirectories({ L"s", L"s" }, invalid);
	files.WatchDirectories(std::vector<std::wstring>(129), invalid);
	EXPECT_EQ(3u, invalid.calls->size());
	EXPECT_EQ(L"invalid_watch", invalid.Get().errorCode);
	Capture<RemoteChanges> changes;
	const auto now = std::chrono::steady_clock::now();
	script->Expect("watchDirectories", R"({"count":1})");
	files.WatchDirectories({ L"src" }, changes);
	files.PollChanges(now);
	ASSERT_TRUE(Complete(changes));
	script->Expect("pollChanges", R"({"paths":["Src"],"overflow":false})");
	files.PollChanges(now + 1s);
	ASSERT_TRUE(Until([&] { return changes.calls->size() == 2; }));
	EXPECT_EQ(L"invalid_response", changes.calls->back().errorCode);
	EXPECT_TRUE(changes.calls->back().paths.empty());
	files.PollChanges(now + 60s);
}

TEST_F(RemoteFilesTest, OverflowReconcilesBeforeRearmingAndRepeatedOverflowSuspends)
{
	ASSERT_TRUE(Connect());
	const auto now = std::chrono::steady_clock::now();
	Capture<RemoteChanges> changes;
	script->Expect("watchDirectories", R"({"count":1})");
	files.WatchDirectories({ L"" }, changes);
	files.PollChanges(now);
	ASSERT_TRUE(Complete(changes));
	script->Expect("pollChanges", R"({"paths":[],"overflow":true})");
	files.PollChanges(now + 1s);
	ASSERT_TRUE(Until([&] { return changes.calls->size() == 2; }));
	EXPECT_EQ((std::vector<std::wstring>{ L"" }), changes.calls->back().paths);
	script->Expect("list", R"({"entries":[],"nextCursor":null,"unsupportedNames":0})");
	Capture<RemotePage> reload;
	ASSERT_NE(0u, files.List(L"", {}, reload));
	files.PollChanges(now + 2s);
	ASSERT_TRUE(Complete(reload));
	script->Expect("watchDirectories", R"({"count":1})");
	files.PollChanges(now + 3s);
	ASSERT_TRUE(Until([&] { return changes.calls->size() == 3; }));
	script->Expect("pollChanges", R"({"paths":[],"overflow":true})");
	files.PollChanges(now + 4s);
	ASSERT_TRUE(Until([&] { return changes.calls->size() == 4; }));
	EXPECT_EQ(L"overflow", changes.calls->back().errorCode);
	files.PollChanges(now + 50s);
}

TEST_F(RemoteFilesTest, LateWatchRegistrationDoesNotNotifyAReplacedTree)
{
	ASSERT_TRUE(Connect());
	const auto now = std::chrono::steady_clock::now();
	Capture<RemoteChanges> prior, replacement;
	script->Expect("watchDirectories", R"({"count":1})");
	files.WatchDirectories({ L"old" }, prior);
	files.PollChanges(now);
	files.WatchDirectories({ L"new" }, replacement);
	script->Expect("stat", Entry("x"));
	Capture<RemoteMetadata> barrier;
	ASSERT_NE(0u, files.Stat(L"x", barrier));
	ASSERT_TRUE(Complete(barrier));
	EXPECT_TRUE(prior.calls->empty());
	EXPECT_TRUE(replacement.calls->empty());
	script->Expect("watchDirectories", R"({"count":1})", R"("paths":["new"])");
	files.PollChanges(now + 1s);
	ASSERT_TRUE(Complete(replacement));
	EXPECT_EQ((std::vector<std::wstring>{ L"new" }), replacement.Get().paths);
}

TEST_F(RemoteFilesTest, CancellingAnAcceptedBeginWaitsForAbortAndNeverStagesBytes)
{
	ASSERT_TRUE(Connect());
	script->Expect("writeBegin", kUpload);
	script->Expect("writeAbort", "{}", std::string(64, 'c'));
	Capture<RemoteMetadata> upload;
	const auto id = files.Write(L"file", {}, { 1, 2 }, upload);
	ASSERT_NE(0u, id);
	EXPECT_TRUE(files.Cancel(id));
	EXPECT_TRUE(upload.calls->empty());
	ASSERT_TRUE(Complete(upload));
	EXPECT_EQ(L"cancelled", upload.Get().errorCode);
	EXPECT_FALSE(files.Cancel(id));
}

TEST_F(RemoteFilesTest, InvalidChunkAcknowledgementAbortsAndReportsCleanupFailures)
{
	ASSERT_TRUE(Connect());
	for (const bool fail : { false, true }) {
		script->Expect("writeBegin", kUpload);
		script->Expect("writeChunk", R"({"offset":2})", R"("data":"AQ==")");
		script->Expect("writeAbort", "{}", {}, fail ? "io_error" : "");
		Capture<RemoteMetadata> upload;
		ASSERT_NE(0u, files.Write(L"file", {}, { 1 }, upload));
		ASSERT_TRUE(Complete(upload));
		EXPECT_EQ(fail ? L"cleanup_failed" : L"invalid_response", upload.Get().errorCode);
	}
}

TEST_F(RemoteFilesTest, MalformedPublicationCannotBeBlindlyRepeatedOrReconciledByAnEarlierStat)
{
	ASSERT_TRUE(Connect());
	script->Expect("mkdir", "{}");
	script->Expect("stat", Entry("sub", "directory"));
	Capture<RemoteMetadata> made, early;
	auto id = files.Mkdir(L"sub", made);
	ASSERT_NE(0u, id);
	EXPECT_FALSE(files.Cancel(id));
	ASSERT_NE(0u, files.Stat(L"sub", early));
	ASSERT_TRUE(Complete(made));
	ASSERT_TRUE(Complete(early));
	EXPECT_TRUE(made.Get().OutcomeUnknown());
	ASSERT_TRUE(early.Get().Succeeded());
	Capture<RemoteFileResult> blocked;
	EXPECT_EQ(0u, files.Delete(L"sub", early.Get().entry.version, blocked));
	EXPECT_TRUE(blocked.Get().OutcomeUnknown());
	script->Expect("stat", Entry("sub", "directory"));
	script->Expect("rename", Entry("new", "directory"), R"("newPath":"new")");
	script->Expect("delete", "{}", kVersion);
	Capture<RemoteMetadata> inspected, renamed;
	ASSERT_NE(0u, files.Stat(L"sub", inspected));
	ASSERT_TRUE(Complete(inspected));
	ASSERT_NE(0u, files.Rename(L"sub", L"new", inspected.Get().entry.version, renamed));
	ASSERT_TRUE(Complete(renamed));
	ASSERT_TRUE(renamed.Get().entry.version.Matches(session.Snapshot(), L"new"));
	Capture<RemoteFileResult> removed;
	ASSERT_NE(0u, files.Delete(L"new", renamed.Get().entry.version, removed));
	ASSERT_TRUE(Complete(removed));
	EXPECT_TRUE(removed.Get().Succeeded());
}

TEST_F(RemoteFilesTest, ExplicitRefreshInspectsBothLostRenameEndpointsAndNeverReplays)
{
	ASSERT_TRUE(Connect());
	script->Expect("stat", Entry("before"));
	Capture<RemoteMetadata> before;
	ASSERT_NE(0u, files.Stat(L"before", before));
	ASSERT_TRUE(Complete(before));
	script->Expect("rename", {}, {}, "lost_ack");
	Capture<RemoteMetadata> renamed;
	ASSERT_NE(0u, files.Rename(L"before", L"after", before.Get().entry.version, renamed));
	ASSERT_TRUE(Complete(renamed));
	ASSERT_TRUE(renamed.Get().OutcomeUnknown());
	ASSERT_TRUE(Connect());
	script->Expect("stat", "{}", R"("path":"before")", "not_found");
	script->Expect("stat", "{}", R"("path":"after")", "permission_denied");
	Capture<RemoteFileResult> inspection, duplicate;
	files.InspectUnconfirmed(inspection);
	files.InspectUnconfirmed(duplicate);
	EXPECT_EQ(L"busy", duplicate.Get().errorCode);
	ASSERT_TRUE(Complete(inspection));
	EXPECT_EQ(L"permission_denied", inspection.Get().errorCode);
	Capture<RemoteMetadata> blocked;
	EXPECT_EQ(0u, files.Write(L"after", {}, {}, blocked));
	EXPECT_TRUE(blocked.Get().OutcomeUnknown());
	script->Expect("stat", Entry("after"), R"("path":"after")");
	Capture<RemoteFileResult> refreshed;
	files.InspectUnconfirmed(refreshed);
	ASSERT_TRUE(Complete(refreshed));
	EXPECT_TRUE(refreshed.Get().Succeeded());
	Capture<RemoteFileResult> empty;
	files.InspectUnconfirmed(empty);
	EXPECT_TRUE(empty.Get().Succeeded());
}

TEST_F(RemoteFilesTest, LostCommitAckFencesMutationAfterReconnectUntilFreshInspection)
{
	ASSERT_TRUE(Connect());
	script->Expect("stat", Entry("file"));
	Capture<RemoteMetadata> original;
	ASSERT_NE(0u, files.Stat(L"file", original));
	ASSERT_TRUE(Complete(original));
	const auto version = original.Get().entry.version;
	script->Expect("writeBegin", kUpload, kVersion);
	script->Expect("writeCommit", {}, {}, "lost_ack");
	Capture<RemoteMetadata> uncertain;
	ASSERT_NE(0u, files.Write(L"file", version, {}, uncertain));
	ASSERT_TRUE(Complete(uncertain));
	ASSERT_TRUE(uncertain.Get().OutcomeUnknown());
	ASSERT_TRUE(Connect());
	EXPECT_FALSE(version.Matches(session.Snapshot(), L"file"));
	Capture<RemoteMetadata> stale, retry;
	EXPECT_EQ(0u, files.Write(L"file", version, {}, stale));
	EXPECT_EQ(L"stale_version", stale.Get().errorCode);
	EXPECT_EQ(0u, files.Write(L"file", {}, {}, retry));
	EXPECT_TRUE(retry.Get().OutcomeUnknown());
	script->Expect("stat", "{}", {}, "not_found");
	Capture<RemoteMetadata> observed;
	ASSERT_NE(0u, files.Stat(L"file", observed));
	ASSERT_TRUE(Complete(observed));
	EXPECT_EQ(L"not_found", observed.Get().errorCode);
	script->Expect("writeBegin", kUpload);
	script->Expect("writeCommit", Entry("file", "file", 0));
	Capture<RemoteMetadata> explicitCreate;
	ASSERT_NE(0u, files.Write(L"file", {}, {}, explicitCreate));
	ASSERT_TRUE(Complete(explicitCreate));
	EXPECT_TRUE(explicitCreate.Get().Succeeded());
}

TEST_F(RemoteFilesTest, CancellationAndShutdownFinalizeEachListenerOnce)
{
	ASSERT_TRUE(Connect());
	script->Expect("read", Content("AA==", 1));
	script->Expect("writeBegin", kUpload);
	script->Expect("writeAbort", "{}");
	Capture<RemoteContent> cancelled;
	Capture<RemoteMetadata> stopped;
	const auto id = files.Read(L"file", {}, 1, cancelled);
	ASSERT_NE(0u, id);
	EXPECT_TRUE(files.Cancel(id));
	EXPECT_EQ(L"cancelled", cancelled.Get().errorCode);
	ASSERT_NE(0u, files.Write(L"other", {}, {}, stopped));
	files.Shutdown();
	files.Shutdown();
	EXPECT_EQ(L"cleanup_failed", stopped.Get().errorCode);
	ASSERT_TRUE(Until([&] {
		std::lock_guard lock(script->mutex);
		return script->steps.empty();
	}));
	Capture<RemoteMetadata> denied;
	EXPECT_EQ(0u, files.Stat(L"file", denied));
	EXPECT_EQ(L"disconnected", denied.Get().errorCode);
	session.Disconnect();
	EXPECT_EQ(1u, stopped.calls->size());
	EXPECT_EQ(1u, cancelled.calls->size());
}

} // namespace
