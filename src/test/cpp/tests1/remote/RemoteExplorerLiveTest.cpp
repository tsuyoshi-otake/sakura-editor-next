/*! @file
 * @brief Opt-in F04 Explorer operations against a disposable Linux workspace.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "RemoteLiveFixture.h"

#include "remote/files/RemoteFiles.h"
#include "remote/identity/RemoteIdentity.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <utility>

namespace {

using namespace remote;
using namespace remote::test;
using namespace std::chrono_literals;
using Bytes = std::vector<std::uint8_t>;

class ExplorerConnection {
public:
	explicit ExplorerConnection(const std::wstring& config)
		: session([config] { return config.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(config); })
		, files(session) {}

	~ExplorerConnection()
	{
		files.Shutdown();
		session.Disconnect();
		EXPECT_TRUE(Until(session, [&] { return session.Snapshot().state != RemoteSessionState::Closing; }, 35s));
		EXPECT_TRUE(session.Snapshot().localCleanupConfirmed);
	}

	bool Connect(const RemoteConnectionOptions& options)
	{
		return session.Connect(options) && Until(session, [&] {
			return session.IsConnected() || session.Snapshot().state == RemoteSessionState::Failed;
		}, 35s) && session.IsConnected();
	}

	template<class Result, class Begin>
	Result Await(Begin begin)
	{
		auto reply = std::make_shared<std::optional<Result>>();
		begin([reply](Result value) { *reply = std::move(value); });
		if (!Until(session, [&] { return reply->has_value(); }, 35s)) {
			ADD_FAILURE() << "Remote Explorer operation timed out";
			session.Disconnect();
			files.Shutdown();
		}
		return reply->has_value() ? std::move(reply->value()) : Result{};
	}

	RemoteMetadata Stat(const std::wstring& path)
	{
		return Await<RemoteMetadata>([&](auto done) { files.Stat(path, std::move(done)); });
	}

	RemotePage List(const std::wstring& path)
	{
		return Await<RemotePage>([&](auto done) { files.List(path, {}, std::move(done)); });
	}

	RemoteContent Read(const std::wstring& path, const RemoteVersion& version)
	{
		return Await<RemoteContent>([&](auto done) { files.Read(path, version, 4096, std::move(done)); });
	}

	RemoteFileResult Delete(const std::wstring& path, const RemoteVersion& version)
	{
		return Await<RemoteFileResult>([&](auto done) { files.Delete(path, version, std::move(done)); });
	}

	void Watch(const std::wstring& directory)
	{
		files.WatchDirectories({ directory }, [this](RemoteChanges changes) { hint = std::move(changes); });
	}

	bool NextHint(const std::wstring& directory)
	{
		if (!Until(session, [&] {
			files.PollChanges();
			return hint.has_value() || !session.IsConnected();
		}, 35s) || !hint) return false;
		const auto notification = std::exchange(hint, {});
		return notification->Succeeded() && notification->epoch == session.Snapshot().epoch &&
			notification->paths == std::vector<std::wstring>{ directory };
	}

	RemoteSession session;
	RemoteFiles files;
	std::optional<RemoteChanges> hint;
};

// Never adopt an existing tree. Remember only successful create/update ACKs
// and keep each file paired with the connection that owns its version token.
class ExplorerTree {
public:
	explicit ExplorerTree(ExplorerConnection& primary) : owner(primary)
	{
		std::random_device random;
		directory = L"senext-explorer-" + std::to_wstring(::GetCurrentProcessId()) +
			L"-" + std::to_wstring(random()) + L"-" + std::to_wstring(random());
	}

	~ExplorerTree()
	{
		if (!owned) return;
		owner.files.WatchDirectories({}, {});
		owner.files.PollChanges();
		bool removedAll = true;
		for (const auto& [path, pin] : entries) {
			const auto result = pin.connection->Delete(path, pin.version);
			EXPECT_TRUE(result.Succeeded()) << path << L" " << result.errorCode;
			if (!result.Succeeded()) removedAll = false;
		}
		if (!removedAll) return;
		// Child creation and removal change directory ctime. Pin again only
		// after deleting our acknowledged files. Never delete an unknown entry.
		const auto current = owner.Stat(directory);
		const auto empty = owner.List(directory);
		if (!current.Succeeded() || current.entry.type != L"directory" || !empty.Succeeded() ||
			!empty.entries.empty() || empty.nextCursor || empty.unsupportedNames) {
			ADD_FAILURE() << "Unconfirmed or nonempty test directory left untouched: " << directory;
			return;
		}
		const auto removed = owner.Delete(directory, current.entry.version);
		EXPECT_TRUE(removed.Succeeded()) << directory << L" " << removed.errorCode;
	}

	RemoteMetadata Create()
	{
		auto created = owner.Await<RemoteMetadata>([&](auto done) {
			owner.files.Mkdir(directory, std::move(done));
		});
		owned = created.Succeeded();
		return created;
	}

	RemoteMetadata Write(ExplorerConnection& connection, const std::wstring& path,
		std::optional<RemoteVersion> expected, const Bytes& data)
	{
		auto result = connection.Await<RemoteMetadata>([&](auto done) {
			connection.files.Write(path, std::move(expected), data, std::move(done));
		});
		if (result.Succeeded()) entries.insert_or_assign(path, Pin{ &connection, result.entry.version });
		return result;
	}

	RemoteMetadata Rename(const std::wstring& path, const std::wstring& destination, const RemoteVersion& version)
	{
		auto result = owner.Await<RemoteMetadata>([&](auto done) {
			owner.files.Rename(path, destination, version, std::move(done));
		});
		if (result.Succeeded()) {
			entries.erase(path);
			entries.insert_or_assign(destination, Pin{ &owner, result.entry.version });
		}
		return result;
	}

	std::wstring directory;

private:
	struct Pin {
		ExplorerConnection* connection;
		RemoteVersion version;
	};
	ExplorerConnection& owner;
	std::map<std::wstring, Pin> entries;
	bool owned{};
};

void LiveExplorer(RemoteKind kind)
{
	const bool ssh = kind == RemoteKind::Ssh;
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_EDIT_FOLDER");
	const auto config = ssh ? FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG") : std::wstring();
	const auto target = FixtureVariable(ssh ? L"SAKURA_REMOTE_TEST_SSH_HOST" : L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	if (target.empty() || !folder.ends_with(L"/senext-edit-fixture") || (ssh && config.empty()))
		GTEST_SKIP() << "Explicit disposable remote editing fixture required";

	const RemoteConnectionOptions options{ kind, target, folder };
	ExplorerConnection primary(config);
	ExplorerConnection writer(config);
	ASSERT_TRUE(primary.Connect(options)) << primary.session.Snapshot().errorCode;
	const auto binding = BuildRemoteProjectIdentity(primary.session.Snapshot());
	ASSERT_TRUE(binding);
	ASSERT_TRUE(writer.Connect(options)) << writer.session.Snapshot().errorCode;
	ASSERT_TRUE(MatchesRemoteReconnect(*binding, writer.session.Snapshot()));
	ASSERT_NE(primary.session.Snapshot().sessionId, writer.session.Snapshot().sessionId);

	ExplorerTree tree(primary);
	SCOPED_TRACE(::testing::Message() << tree.directory);
	const auto created = tree.Create();
	ASSERT_TRUE(created.Succeeded()) << created.errorCode;
	const auto path = tree.directory + L"/Case:\u685c?.txt ";
	const auto renamed = tree.directory + L"/case:\u685c?.txt ";
	const auto collision = tree.directory + L"/occupied.txt";
	const auto external = tree.directory + L"/external*.txt";
	const Bytes original{ 0, 1, 13, 10, 255 };
	const Bytes changed{ 0, 2, 10, 128, 13 };
	const Bytes protectedBytes{ 3, 4, 5 };
	const auto first = tree.Write(primary, path, {}, original);
	ASSERT_TRUE(first.Succeeded()) << first.errorCode;
	const auto occupied = tree.Write(primary, collision, {}, protectedBytes);
	ASSERT_TRUE(occupied.Succeeded()) << occupied.errorCode;
	ASSERT_EQ(L"exists", tree.Write(primary, collision, {}, changed).errorCode);
	ASSERT_EQ(L"exists", tree.Rename(path, collision, first.entry.version).errorCode);
	ASSERT_EQ(protectedBytes, primary.Read(collision, occupied.entry.version).bytes);
	ASSERT_EQ(original, primary.Read(path, first.entry.version).bytes);

	const auto moved = tree.Rename(path, renamed, first.entry.version);
	ASSERT_TRUE(moved.Succeeded()) << moved.errorCode;
	EXPECT_EQ(L"not_found", primary.Stat(path).errorCode);
	ASSERT_EQ(original, primary.Read(renamed, moved.entry.version).bytes);
	const auto updated = tree.Write(primary, renamed, moved.entry.version, changed);
	ASSERT_TRUE(updated.Succeeded()) << updated.errorCode;
	EXPECT_EQ(L"conflict", primary.Read(renamed, moved.entry.version).errorCode);
	ASSERT_EQ(L"conflict", tree.Write(primary, renamed, moved.entry.version, original).errorCode);
	ASSERT_EQ(L"conflict", primary.Delete(renamed, moved.entry.version).errorCode);
	ASSERT_EQ(changed, primary.Read(renamed, updated.entry.version).bytes);

	const auto directory = primary.Stat(tree.directory);
	ASSERT_TRUE(directory.Succeeded()) << directory.errorCode;
	ASSERT_EQ(L"not_empty", primary.Delete(tree.directory, directory.entry.version).errorCode);
	const auto before = primary.List(tree.directory);
	ASSERT_TRUE(before.Succeeded()) << before.errorCode;
	ASSERT_EQ(2u, before.entries.size());
	ASSERT_FALSE(before.nextCursor);
	ASSERT_EQ(0u, before.unsupportedNames);
	EXPECT_TRUE(std::ranges::any_of(before.entries, [&](const auto& entry) {
		return entry.path == renamed && entry.name == L"case:\u685c?.txt " && entry.version == updated.entry.version;
	}));

	primary.Watch(tree.directory);
	ASSERT_TRUE(primary.NextHint(tree.directory)) << "Initial under-watch verification missing";
	const auto verified = primary.List(tree.directory);
	ASSERT_TRUE(verified.Succeeded()) << verified.errorCode;
	ASSERT_EQ(2u, verified.entries.size());
	// Only the second independent agent creates this file. The initial
	// registration hint was already consumed before the external write.
	const auto added = tree.Write(writer, external, {}, original);
	ASSERT_TRUE(added.Succeeded()) << added.errorCode;
	ASSERT_TRUE(primary.NextHint(tree.directory)) << "External change did not invalidate the listing";
	const auto after = primary.List(tree.directory);
	ASSERT_TRUE(after.Succeeded()) << after.errorCode;
	ASSERT_EQ(3u, after.entries.size());
	ASSERT_FALSE(after.nextCursor);
	ASSERT_EQ(0u, after.unsupportedNames);
	const auto observed = std::ranges::find(after.entries, external, &RemoteEntry::path);
	ASSERT_NE(after.entries.end(), observed);
	EXPECT_EQ(L"stale_version", primary.Read(external, added.entry.version).errorCode);
	EXPECT_EQ(original, primary.Read(external, observed->version).bytes);
}

TEST(RemoteExplorerLiveTest, Wsl) { LiveExplorer(RemoteKind::Wsl); }
TEST(RemoteExplorerLiveTest, Ssh) { LiveExplorer(RemoteKind::Ssh); }

} // namespace
