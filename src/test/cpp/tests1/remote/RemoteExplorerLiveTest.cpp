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
#include "../workbench/MessageDeadline.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include "workbench/explorer/CExplorerTool.h"
#include "workbench/projects/CProjectsPage.h"
#include "workbench/viewcontainer/IViewContainerPageProjection.h"

#include "remote/files/RemoteFiles.h"
#include "remote/identity/RemoteIdentity.h"
#include "remote/terminal/RemoteTerminalBackend.h"
#include <sakura/serialization/JsoncDocument.h>

#include <gtest/gtest.h>

#include <CommCtrl.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <stop_token>
#include <variant>
#include <string_view>
#include <utility>

namespace {

using namespace remote;
using namespace remote::test;
using namespace std::chrono_literals;
using Bytes = std::vector<std::uint8_t>;

enum class WatchPolling { Enabled, Paused };

// The production callback deliberately turns an overflow into normal directory
// hints. Observe the agent's actual receipt before that conversion. All I/O,
// including framing, deadlines, cancellation and cleanup, stays on its transport.
class WatchTrace final {
public:
	enum class Phase {
		Opening, Armed, Baseline, Overflow, Relisted, Rearmed, Verified, Changed, Recovered, Invalid
	};

	[[nodiscard]] Phase Current() const noexcept { return m_phase.load(); }

	void Observe(std::string_view request, std::string_view reply)
	{
		using namespace platform::serialization;
		if (request.ends_with('\n')) request.remove_suffix(1);
		if (reply.ends_with('\n')) reply.remove_suffix(1);
		const auto sent = CJsoncDocument::ParseStrict(request);
		const auto received = CJsoncDocument::ParseStrict(reply);
		if (!sent.Succeeded() || !received.Succeeded()) return Invalidate();
		const auto* message = std::get_if<RemoteObject>(&sent.Document()->Value());
		const auto* response = std::get_if<RemoteObject>(&received.Document()->Value());
		if (!message || !response) return Invalidate();
		const auto* method = Field<std::wstring>(*message, L"method");
		const auto* result = Field<RemoteObject>(*response, L"result");
		if (!method || !result) return Invalidate();
		const auto phase = Current();
		if (*method == L"watchDirectories") {
			const auto* count = Field<std::int64_t>(*result, L"count");
			if (!count || *count != 1) return Invalidate();
			if (phase == Phase::Opening) m_phase = Phase::Armed;
			else if (phase == Phase::Relisted) m_phase = Phase::Rearmed;
			else Invalidate();
		}
		else if (*method == L"list") {
			if (phase == Phase::Armed) m_phase = Phase::Baseline;
			else if (phase == Phase::Overflow) m_phase = Phase::Relisted;
			else if (phase == Phase::Rearmed) m_phase = Phase::Verified;
			else if (phase == Phase::Changed) m_phase = Phase::Recovered;
		}
		else if (*method == L"pollChanges") {
			const auto* overflow = Field<bool>(*result, L"overflow");
			const auto* paths = Field<JsoncValue::Array>(*result, L"paths");
			if (!overflow || !paths) return Invalidate();
			if (*overflow) {
				if (phase != Phase::Baseline || !paths->empty()) return Invalidate();
				m_phase = Phase::Overflow;
			}
			else if (!paths->empty()) {
				const auto* directory = std::get_if<std::wstring>(&paths->front().Value());
				if (phase != Phase::Verified || paths->size() != 1 || !directory || !directory->empty()) return Invalidate();
				m_phase = Phase::Changed;
			}
		}
	}

private:
	template<class T>
	static const T* Field(const RemoteObject& object, std::wstring_view name)
	{
		const auto found = object.find(name);
		return found == object.end() ? nullptr : std::get_if<T>(&found->second.Value());
	}
	void Invalidate() noexcept { m_phase = Phase::Invalid; }
	std::atomic<Phase> m_phase{ Phase::Opening };
};

class ObservedTransport final : public IRemoteTransport {
public:
	ObservedTransport(std::unique_ptr<IRemoteTransport> transport, std::shared_ptr<WatchTrace> trace)
		: m_transport(std::move(transport)), m_trace(std::move(trace)) {}

	RemoteTransportResult Open(const RemoteConnectionOptions& options, std::stop_token stop, RemoteDeadline deadline) override
	{
		return m_transport->Open(options, stop, deadline);
	}

	RemoteTransportResult Exchange(std::string_view frame, std::stop_token stop, RemoteDeadline deadline) override
	{
		auto response = m_transport->Exchange(frame, stop, deadline);
		if (response.errorCode.empty()) m_trace->Observe(frame, response.frame);
		return response;
	}

	RemoteTransportResult CheckIdle() override { return m_transport->CheckIdle(); }
	bool Close() noexcept override { return m_transport->Close(); }

private:
	std::unique_ptr<IRemoteTransport> m_transport;
	std::shared_ptr<WatchTrace> m_trace;
};

class ExplorerConnection {
public:
	explicit ExplorerConnection(const std::wstring& config, std::shared_ptr<WatchTrace> trace = {})
		: session([config, trace = std::move(trace)]() -> std::unique_ptr<IRemoteTransport> {
			auto transport = config.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(config);
			if (!trace || !transport) return transport;
			return std::make_unique<ObservedTransport>(std::move(transport), trace);
		})
		, files(session) {}

	~ExplorerConnection()
	{
		files.Shutdown();
		session.Disconnect();
		EXPECT_TRUE(Until(session, [&] { return session.Snapshot().state != RemoteSessionState::Closing; }, 35s));
		EXPECT_TRUE(session.Snapshot().localCleanupConfirmed);
	}

	bool BeginConnect(const RemoteConnectionOptions& options) { return session.Connect(options); }

	void Poll(WatchPolling polling)
	{
		session.Poll();
		if (polling == WatchPolling::Enabled && session.IsConnected()) files.PollChanges();
	}

	bool Connect(const RemoteConnectionOptions& options)
	{
		return BeginConnect(options) && Until(session, [&] {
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

	const RemoteSessionSnapshot& Snapshot() const noexcept { return session.Snapshot(); }

private:
	friend class ExplorerTree;
	friend class ExplorerWindow;
	RemoteSession session;
	RemoteFiles files;
	std::optional<RemoteChanges> hint;
};

// Never adopt an existing tree. Remember only successful create/update ACKs
// and keep each file paired with the connection that owns its version token.
class ExplorerTree {
public:
	explicit ExplorerTree(ExplorerConnection& primary) : directory(NewDirectory()), owner(primary) {}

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

	bool RemoveWrittenFile(const std::wstring& path)
	{
		// Hand off the one permitted attempt before sending. A failed or
		// missing acknowledgement must not cause a second delete at teardown.
		auto ownedFile = entries.extract(path);
		if (ownedFile.empty()) return false;
		const auto& pin = ownedFile.mapped();
		return pin.connection->Delete(path, pin.version).Succeeded();
	}

	const std::wstring directory;

private:
	static std::wstring NewDirectory()
	{
		std::random_device random;
		return L"senext-explorer-" + std::to_wstring(::GetCurrentProcessId()) +
			L"-" + std::to_wstring(random()) + L"-" + std::to_wstring(random());
	}
	struct Pin {
		ExplorerConnection* connection;
		RemoteVersion version{};
	};
	ExplorerConnection& owner;
	std::map<std::wstring, Pin> entries;
	bool owned{};
};

struct ExplorerFixture final {
	const RemoteConnectionOptions options;
	const std::wstring config;
};

std::optional<ExplorerFixture> DisposableExplorerFixture(RemoteKind kind)
{
	const bool ssh = kind == RemoteKind::Ssh;
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_EDIT_FOLDER");
	const auto config = ssh ? FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG") : std::wstring();
	const auto target = FixtureVariable(ssh ? L"SAKURA_REMOTE_TEST_SSH_HOST" : L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	if (target.empty() || !folder.starts_with(L'/') || !folder.ends_with(L"/senext-edit-fixture")
		|| folder.find(L"/../") != std::wstring::npos || folder.find(L"/./") != std::wstring::npos
		|| (ssh && config.empty())) return std::nullopt;
	return ExplorerFixture{ { kind, target, folder }, config };
}

void LiveExplorer(RemoteKind kind)
{
	const auto fixture = DisposableExplorerFixture(kind);
	if (!fixture) GTEST_SKIP() << "Explicit disposable remote editing fixture required";
	const auto& options = fixture->options;
	ExplorerConnection primary(fixture->config);
	ExplorerConnection writer(fixture->config);
	ASSERT_TRUE(primary.Connect(options)) << primary.Snapshot().errorCode;
	const auto binding = BuildRemoteProjectIdentity(primary.Snapshot());
	ASSERT_TRUE(binding);
	ASSERT_TRUE(writer.Connect(options)) << writer.Snapshot().errorCode;
	ASSERT_TRUE(MatchesRemoteReconnect(*binding, writer.Snapshot()));
	ASSERT_NE(primary.Snapshot().sessionId, writer.Snapshot().sessionId);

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

// Keep the native controls and RemoteFiles on one owner thread. A busy queue
// must not starve the connection or the deadline. Preserve a pending quit.
template<class Predicate>
bool WaitForWindow(ExplorerConnection& connection, Predicate ready, WatchPolling polling = WatchPolling::Enabled)
{
	tests1::MessageDeadline deadline(35000);
	while (deadline.Pending()) {
		MSG message{};
		for (int n = 0; n < 64 && ::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++n) {
			if (message.message == WM_QUIT) {
				::PostQuitMessage(static_cast<int>(message.wParam));
				return false;
			}
			::TranslateMessage(&message);
			::DispatchMessageW(&message);
		}
		connection.Poll(polling);
		if (connection.Snapshot().state == RemoteSessionState::Failed) return false;
		if (ready()) return true;
		if (!deadline.Wait(10)) break;
	}
	return false;
}

using Window = cxx::WindowMessage::Handle;
using WindowOwner = cxx::ResourceHolder<&::DestroyWindow>;
using workbench::explorer::ExplorerFileActivationKind;

WindowOwner DisplayHost(const wchar_t* title)
{
	WindowOwner host{ ::CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", title,
		WS_OVERLAPPED | WS_CAPTION | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
		560, 450, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	if (host) {
		::ShowWindow(host.get(), SW_SHOWNOACTIVATE);
		::UpdateWindow(host.get());
	}
	return host;
}

// One test-created child directory is the entire remote root. Offer the real
// Explorer only the next explicitly chosen operation. A confirmation cannot
// authorize another path, another version, or a repeated submission.
class ExplorerWindow final {
public:
	explicit ExplorerWindow(ExplorerConnection& connection)
		: m_connection(connection), m_host(DisplayHost(L"Sakura Remote Explorer")) {}

	~ExplorerWindow()
	{
		m_tool.Close();
		// Never adopt a file discovered through listing or repeat an operation
		// with no acknowledgement. The enclosing tree refuses nonempty cleanup.
		if (m_owned && m_step == Step::Idle) {
			const auto cleaned = m_connection.Delete(m_owned->path, m_owned->version);
			EXPECT_TRUE(cleaned.Succeeded()) << cleaned.errorCode;
		}
		m_connection.files.Shutdown();
	}

	bool Open()
	{
		if (!m_host || !::IsWindowVisible(m_host.get())) return false;
		const auto& state = m_connection.Snapshot();
		m_tool.SetCommandCallback([](auto, auto) { ADD_FAILURE() << "Local command"; return false; });
		m_tool.SetRenameCommitCallback([](auto, auto) { ADD_FAILURE() << "Local rename"; });
		m_tool.SetCreateCommitCallback([](auto, auto, bool) { ADD_FAILURE() << "Local create"; });
		m_tool.SetRemoteRoot(state.canonicalPath, state.epoch, Operations(), [this](auto path, auto kind) {
			EXPECT_EQ(ExplorerFileActivationKind::Pinned, kind);
			m_activated.emplace_back(path);
		});
		if (!m_tool.Create(m_host.get())) return false;
		m_tool.Layout({ 0, 0, 520, 382 }, 96);
		m_tool.Activate();
		m_tree = ::FindWindowExW(m_tool.GetHwnd(), nullptr, WC_TREEVIEWW, nullptr);
		return m_tree && ::IsWindowVisible(m_tree) && m_tool.IsRemote()
			&& WaitForWindow(m_connection, [&] { return m_reconciledHints > 0; });
	}

	[[nodiscard]] std::size_t Hints() const noexcept { return m_hints; }
	[[nodiscard]] bool Visible(std::wstring_view name) const
	{
		const auto item = Find(name);
		RECT label{}, client{}, intersection{};
		return item && ::IsWindowVisible(m_tree) && TreeView_GetItemRect(m_tree, item, &label, TRUE)
			&& ::GetClientRect(m_tree, &client) && ::IntersectRect(&intersection, &client, &label);
	}

	bool Observe(std::wstring_view name, std::size_t before, bool present)
	{
		return WaitForWindow(m_connection, [&] {
			return m_reconciledHints > before && (present ? Visible(name) : Find(name) == nullptr);
		});
	}

	bool Create(const wchar_t* name, bool directory)
	{
		if (m_owned || m_step != Step::Idle || !m_tool.CreateEntryFromSelection(directory)) return false;
		m_step = directory ? Step::NewDirectory : Step::NewFile;
		m_target = name;
		if (!CommitLabel(name) || !WaitSelected(name)) return false;
		return m_owned && m_owned->type == (directory ? L"directory" : L"file")
			&& (directory || (!m_activated.empty() && m_activated.back() == name));
	}

	bool Rename(const wchar_t* name)
	{
		if (!m_owned || m_step != Step::Idle || !Selected(m_owned->path)) return false;
		if (!Key(m_tree, VK_F2)) return false;
		const auto old = m_owned->path;
		m_target = name;
		m_step = Step::Rename;
		return CommitLabel(name) && WaitSelected(name) && !Find(old);
	}

	bool Remove()
	{
		if (!m_owned || m_step != Step::Idle || !Selected(m_owned->path)) return false;
		const auto old = m_owned->path;
		const auto prompts = m_prompts;
		// Plain Delete is never a permanent delete. Declining Shift+Delete
		// must leave the same acknowledged item selected and actionable.
		if (!Key(m_tree, VK_DELETE) || m_prompts != prompts || !Selected(old)) return false;
		m_step = Step::Decline;
		if (!Key(m_tree, VK_DELETE, true) || m_prompts != prompts + 1 || m_step != Step::Idle
			|| !Selected(old) || !m_owned) return false;
		m_step = Step::Remove;
		return Key(m_tree, VK_DELETE, true) && m_prompts == prompts + 2 && WaitForWindow(m_connection, [&] {
			return m_step == Step::Idle && !m_owned && Find(old) == nullptr;
		});
	}

	bool Activate(std::wstring_view name)
	{
		const auto item = Find(name);
		if (!item || !Visible(name) || !TreeView_SelectItem(m_tree, item) || !Selected(name)) return false;
		const auto before = m_activated.size();
		return Key(m_tree, VK_RETURN) && WaitForWindow(m_connection, [&] {
			return m_activated.size() == before + 1 && m_activated.back() == name;
		});
	}

private:
	enum class Step { Idle, NewFile, NewDirectory, Rename, Remove, Decline, Approved, Sent, Failed };

	HTREEITEM Find(std::wstring_view name) const
	{
		for (auto item = TreeView_GetRoot(m_tree); item; item = TreeView_GetNextSibling(m_tree, item)) {
			wchar_t text[512]{};
			TVITEMW row{};
			row.mask = TVIF_TEXT;
			row.hItem = item;
			row.pszText = text;
			row.cchTextMax = static_cast<int>(std::size(text));
			if (!TreeView_GetItem(m_tree, &row)) {
				ADD_FAILURE() << "Cannot read Explorer row";
				return nullptr;
			}
			if (text == name) return item;
		}
		return nullptr;
	}

	bool Selected(std::wstring_view name) const
	{
		return Visible(name) && Find(name) == TreeView_GetSelection(m_tree);
	}

	bool WaitSelected(std::wstring_view name)
	{
		return WaitForWindow(m_connection, [&] {
			return m_step == Step::Failed || (m_step == Step::Idle && m_owned
				&& m_owned->path == name && Selected(name));
		}) && m_step == Step::Idle;
	}

	bool Key(Window control, UINT key, bool shift = false)
	{
		BYTE saved[256]{}, pressed[256]{};
		if (!control || !::IsWindowVisible(control) || !::GetKeyboardState(saved)) return false;
		pressed[VK_SHIFT] = shift ? 0x80 : 0;
		if (!::SetKeyboardState(pressed)) return false;
		MSG message{};
		message.hwnd = control;
		message.message = WM_KEYDOWN;
		message.wParam = key;
		const bool handled = m_tool.PreTranslateMessage(message);
		return ::SetKeyboardState(saved) && handled;
	}

	bool CommitLabel(const wchar_t* name)
	{
		const auto edit = TreeView_GetEditControl(m_tree);
		return edit && ::SetWindowTextW(edit, name) && Key(edit, VK_RETURN)
			&& !TreeView_GetEditControl(m_tree);
	}

	bool Confirm(std::wstring_view from, std::wstring_view to)
	{
		++m_prompts;
		if (!m_owned || m_owned->path != from) return false;
		if (m_step == Step::Decline && to.empty()) {
			m_step = Step::Idle;
			return false;
		}
		if (m_step == Step::Remove && to.empty()) m_target.clear();
		else if (m_step != Step::Rename || to.empty() || to != m_target) return false;
		m_step = Step::Approved;
		return true;
	}

	bool Authorized(std::wstring_view from, std::wstring_view to, const RemoteVersion& version) const
	{
		return m_step == Step::Approved && m_owned && m_owned->path == from && m_target == to
			&& m_owned->version == version && version.Matches(m_connection.Snapshot(), from);
	}

	RemoteFiles::Id Reject()
	{
		m_step = Step::Failed;
		ADD_FAILURE() << "Unexpected remote Explorer submission";
		return 0;
	}

	RemoteFiles::MetadataCallback Published(RemoteFiles::MetadataCallback receive, bool directory)
	{
		m_step = Step::Sent;
		return [this, receive = std::move(receive), directory](RemoteMetadata result) {
			const auto& session = m_connection.Snapshot();
			if (m_step == Step::Sent && result.Succeeded() && result.epoch == session.epoch
				&& result.entry.path == m_target && result.entry.type == (directory ? L"directory" : L"file")
				&& result.entry.version.Matches(session, m_target)) {
				m_owned = result.entry;
				m_step = Step::Idle;
			} else {
				m_step = Step::Failed;
				ADD_FAILURE() << "Unconfirmed Explorer change: " << result.errorCode;
			}
			receive(std::move(result));
		};
	}

	workbench::explorer::ExplorerRemoteOperations Operations()
	{
		return {
			.list = [this](std::wstring path, std::optional<RemoteCursor> cursor, RemoteFiles::PageCallback receive) {
				const auto observed = m_hints;
				const bool root = path.empty();
				return m_connection.files.List(std::move(path), std::move(cursor),
					[this, observed, root, receive = std::move(receive)](RemotePage page) {
						const bool complete = root && page.Succeeded() && !page.nextCursor && !page.unsupportedNames;
						receive(std::move(page));
						if (complete) m_reconciledHints = (std::max)(observed, m_reconciledHints);
					});
			},
			.cancel = [this](auto id) { (void)m_connection.files.Cancel(id); },
			.watch = [this](auto paths, RemoteFiles::WatchCallback receive) {
				auto& files = m_connection.files;
				if (paths.empty() || !receive) return files.WatchDirectories({}, {});
				files.WatchDirectories(std::move(paths),
					[this, receive = std::move(receive)](RemoteChanges changes) {
						if (changes.Succeeded() && changes.epoch == m_connection.Snapshot().epoch
							&& std::ranges::find(changes.paths, L"") != changes.paths.end()) ++m_hints;
						receive(std::move(changes));
					});
			},
			.create = [this](std::wstring path, bool directory, RemoteFiles::MetadataCallback receive) {
				if (m_owned || m_step != (directory ? Step::NewDirectory : Step::NewFile)
					|| path != m_target || path.find(L'/') != std::wstring::npos) return Reject();
				auto reply = Published(std::move(receive), directory);
				return directory ? m_connection.files.Mkdir(std::move(path), std::move(reply))
					: m_connection.files.Write(std::move(path), std::nullopt, {}, std::move(reply));
			},
			.rename = [this](std::wstring from, std::wstring to, RemoteVersion version,
				RemoteFiles::MetadataCallback receive) {
				if (to.empty() || !Authorized(from, to, version)) return Reject();
				return m_connection.files.Rename(std::move(from), std::move(to), std::move(version),
					Published(std::move(receive), false));
			},
			.remove = [this](std::wstring from, RemoteVersion version, RemoteFiles::ResultCallback receive) {
				if (!Authorized(from, {}, version)) return Reject();
				m_step = Step::Sent;
				return m_connection.files.Delete(std::move(from), std::move(version),
					[this, receive = std::move(receive)](RemoteFileResult result) {
						if (m_step == Step::Sent && result.Succeeded() && result.epoch == m_connection.Snapshot().epoch) {
							m_owned.reset();
							m_step = Step::Idle;
						} else {
							m_step = Step::Failed;
							ADD_FAILURE() << "Unconfirmed removal: " << result.errorCode;
						}
						receive(std::move(result));
					});
			},
			.confirmRemove = [this](auto from) { return Confirm(from, {}); },
			.confirmRename = [this](auto from, auto to) { return Confirm(from, to); },
			.inspectUnconfirmed = [this](auto receive) { m_connection.files.InspectUnconfirmed(std::move(receive)); },
		};
	}

	ExplorerConnection& m_connection;
	WindowOwner m_host;
	workbench::explorer::CExplorerTool m_tool;
	Window m_tree{};
	std::vector<std::wstring> m_activated;
	std::optional<RemoteEntry> m_owned;
	std::wstring m_target;
	Step m_step = Step::Idle;
	int m_prompts{};
	std::size_t m_hints{}, m_reconciledHints{};
};

// Only serialized bytes outlive the first page and its service. Never write
// to the developer profile or trust a stored URI as a connection credential.
namespace projects = workbench::projects;
namespace pages = workbench::viewcontainer;

class FixtureCatalog final : public projects::IProjectCatalogStore {
public:
	explicit FixtureCatalog(std::optional<std::string>& bytes) : m_bytes(bytes) {}
	projects::ProjectCatalogStoreLoadResult Load() override
	{
		using Status = projects::EProjectCatalogStoreLoadStatus;
		return { m_bytes ? Status::Succeeded : Status::NotFound, m_bytes, {} };
	}
	projects::ProjectCatalogStoreSaveResult Save(std::string payload) override
	{
		m_bytes = std::move(payload);
		return { projects::EProjectCatalogStoreSaveStatus::Succeeded, {} };
	}
private:
	std::optional<std::string>& m_bytes;
};

void ReopenProject(std::optional<std::string>& bytes, const RemoteProjectIdentity& expected,
	ExplorerConnection& next)
{
	using namespace projects;
	using cxx::WindowMessage;
	CProjectCatalogService catalog(std::make_unique<FixtureCatalog>(bytes));
	ASSERT_EQ(EProjectCatalogOutcome::Succeeded, catalog.Load().outcome);
	ASSERT_EQ(1U, catalog.Snapshot().size());
	auto host = DisplayHost(L"Sakura Projects");
	ASSERT_TRUE(host);
	int attempts = 0;
	const ProjectsPageOptions options{
		.projects = [&] { return std::optional(catalog.Snapshot()); },
		.workspace = [] { return config::WorkspaceContextSnapshot{}; },
		.workspaceRoot = [] { return std::wstring{}; },
		.repositoryRoots = [](const ProjectEntry&) {
			ADD_FAILURE() << "Remote Project requested local Git discovery";
			return std::optional<std::vector<std::wstring>>{};
		},
		.activateProject = [&](const ProjectEntry& project, bool current) {
			++attempts;
			const auto& saved = project.RemoteIdentity();
			if (attempts != 1 || current || project.Kind() != EProjectKind::Folder
				|| !saved || *saved != expected || project.Uri().ToString() != expected.uri
				|| !next.BeginConnect(saved->options)) return EProjectsActivationStatus::Failed;
			return EProjectsActivationStatus::FocusedCurrentWindow;
		},
		.activateWorktree = [](auto, bool) { return EProjectsActivationStatus::Failed; },
		.removeProject = [](const auto&) { return EProjectsRemovalStatus::Failed; },
		.connectedRemote = [] { return std::optional<RemoteProjectIdentity>{}; },
	};
	auto page = CreateProjectsPage(host.get(), options);
	ASSERT_TRUE(page);
	const auto parent = WindowMessage::ToWord(host.get());
	ASSERT_EQ(pages::EViewContainerPageReparentStatus::Reparented, page->Reparent(parent));
	ASSERT_EQ(pages::EViewContainerPageAttachStatus::Attached, page->Attach({
		"workbench.parts.sidebar", workbench::layout::EViewContainerLocation::Sidebar, parent }));
	auto* view = dynamic_cast<pages::IViewContainerPageProjection*>(page.get());
	ASSERT_NE(nullptr, view);
	const RECT bounds{ 0, 0, 520, 382 };
	view->LayoutProjection(bounds, bounds, 96);
	view->SetProjectionVisible(true);
	view->ActivateProjection();
	const auto surface = ::FindWindowExW(host.get(), nullptr, L"SakuraProjectsPage", nullptr);
	ASSERT_NE(nullptr, surface);
	const auto list = ::FindWindowExW(surface, nullptr, L"LISTBOX", nullptr);
	ASSERT_NE(nullptr, list);
	ASSERT_TRUE(::IsWindowVisible(list));
	ASSERT_EQ(1, WindowMessage::Send<int>(list, LB_GETCOUNT));
	const auto length = WindowMessage::Send<int>(list, LB_GETTEXTLEN, 0);
	ASSERT_GT(length, 0);
	std::wstring label(static_cast<std::size_t>(length) + 1, L'\0');
	ASSERT_EQ(length, WindowMessage::Send<int>(list, LB_GETTEXT, 0, label.data()));
	EXPECT_NE(std::wstring::npos, label.find(expected.options.target));
	EXPECT_NE(std::wstring::npos, label.find(expected.user));
	EXPECT_EQ(0, attempts);
	ASSERT_EQ(RemoteSessionState::Disconnected, next.Snapshot().state);
	ASSERT_EQ(0, WindowMessage::Send<int>(list, LB_SETCURSEL, 0));
	MSG enter{};
	enter.hwnd = list;
	enter.message = WM_KEYDOWN;
	enter.wParam = VK_RETURN;
	ASSERT_TRUE(view->PreTranslateProjection(enter));
	ASSERT_EQ(1, attempts);
	ASSERT_TRUE(WaitForWindow(next, [&] { return next.Snapshot().state == RemoteSessionState::Ready; }))
		<< next.Snapshot().errorCode;
	ASSERT_TRUE(MatchesRemoteReconnect(expected, next.Snapshot()));
	EXPECT_EQ(1, attempts);
	view->DeactivateProjection();
	EXPECT_EQ(pages::EViewContainerPageCloseStatus::Closed, page->Close());
}

void LiveExplorerWindow(RemoteKind kind)
{
	const auto fixture = DisposableExplorerFixture(kind);
	if (!fixture) GTEST_SKIP() << "Explicit disposable remote editing fixture required";

	ExplorerConnection owner(fixture->config);
	ExplorerConnection writer(fixture->config);
	ASSERT_TRUE(owner.Connect(fixture->options)) << owner.Snapshot().errorCode;
	ASSERT_EQ(fixture->options.workspace, owner.Snapshot().canonicalPath);
	ExplorerTree tree(owner);
	SCOPED_TRACE(::testing::Message() << tree.directory);
	const auto created = tree.Create();
	ASSERT_TRUE(created.Succeeded()) << created.errorCode;
	ASSERT_EQ(L"directory", created.entry.type);
	ASSERT_EQ(tree.directory, created.entry.path);

	const RemoteConnectionOptions child{ kind, fixture->options.target, fixture->options.workspace + L"/" + tree.directory };
	ASSERT_TRUE(writer.Connect(child)) << writer.Snapshot().errorCode;
	ASSERT_EQ(child.workspace, writer.Snapshot().canonicalPath);
	const auto empty = writer.List(L"");
	ASSERT_TRUE(empty.Succeeded()) << empty.errorCode;
	ASSERT_TRUE(empty.entries.empty());
	ASSERT_FALSE(empty.nextCursor);
	ASSERT_EQ(0U, empty.unsupportedNames);

	const std::wstring external = L"Case:\u685c?.txt";
	const auto renamed = L"case:\u685c?.txt";
	const Bytes externalBytes{ 65, 13, 10, 66, 10 };
	std::optional<std::string> persisted;
	std::optional<RemoteProjectIdentity> identity;
	std::wstring firstSession;
	{
		ExplorerConnection primary(fixture->config);
		ASSERT_TRUE(primary.Connect(child)) << primary.Snapshot().errorCode;
		identity = BuildRemoteProjectIdentity(primary.Snapshot());
		ASSERT_TRUE(identity);
		ASSERT_TRUE(MatchesRemoteReconnect(*identity, writer.Snapshot()));
		firstSession = primary.Snapshot().sessionId;
		ASSERT_NE(firstSession, writer.Snapshot().sessionId);
		ExplorerWindow window(primary);
		ASSERT_TRUE(window.Open());
		ASSERT_FALSE(window.Visible(external));

		// The initial under-watch list has completed. The new row now needs
		// a real invalidation followed by a new list, with no manual refresh.
		const auto before = window.Hints();
		const auto added = tree.Write(writer, external, {}, externalBytes);
		ASSERT_TRUE(added.Succeeded()) << added.errorCode;
		ASSERT_TRUE(window.Observe(external, before, true));
		ASSERT_TRUE(window.Activate(external));
		const auto observed = primary.Stat(external);
		ASSERT_TRUE(observed.Succeeded()) << observed.errorCode;
		ASSERT_EQ(externalBytes, primary.Read(external, observed.entry.version).bytes);

		ASSERT_TRUE(window.Create(L"draft.txt", false));
		const auto draft = writer.Stat(L"draft.txt");
		ASSERT_TRUE(draft.Succeeded()) << draft.errorCode;
		EXPECT_EQ(0U, draft.entry.size);
		ASSERT_TRUE(window.Rename(renamed));
		EXPECT_EQ(L"not_found", writer.Stat(L"draft.txt").errorCode);
		ASSERT_TRUE(window.Visible(external));
		ASSERT_TRUE(window.Visible(renamed));
		ASSERT_TRUE(window.Activate(renamed));
		const auto moved = writer.Stat(renamed);
		ASSERT_TRUE(moved.Succeeded()) << moved.errorCode;
		EXPECT_EQ(0U, moved.entry.size);
		ASSERT_TRUE(window.Remove());
		EXPECT_EQ(L"not_found", writer.Stat(renamed).errorCode);
		EXPECT_EQ(externalBytes, writer.Read(external, added.entry.version).bytes);
		ASSERT_TRUE(window.Visible(external));

		ASSERT_TRUE(window.Create(L"EmptyFolder", true));
		const auto directory = writer.Stat(L"EmptyFolder");
		ASSERT_TRUE(directory.Succeeded()) << directory.errorCode;
		EXPECT_EQ(L"directory", directory.entry.type);
		ASSERT_TRUE(window.Remove());
		EXPECT_EQ(L"not_found", writer.Stat(L"EmptyFolder").errorCode);

		projects::CProjectCatalogService catalog(std::make_unique<FixtureCatalog>(persisted));
		ASSERT_EQ(projects::EProjectCatalogOutcome::Succeeded, catalog.Load().outcome);
		const auto uri = RemoteFileUri(identity->options);
		ASSERT_TRUE(uri);
		ASSERT_EQ(projects::EProjectCatalogOutcome::Succeeded,
			catalog.RecordSuccessfulOpen({ projects::EProjectKind::Folder, *uri, tree.directory, *identity }).outcome);
		ASSERT_TRUE(persisted);
		ASSERT_FALSE(persisted->empty());
	}

	// The first session, native projection and project service are gone.
	// Selection in a new Projects page must explicitly reconnect the saved
	// identity. The newly bound Explorer must subscribe to its own watch.
	ExplorerConnection restarted(fixture->config);
	ASSERT_NO_FATAL_FAILURE(ReopenProject(persisted, *identity, restarted));
	ASSERT_NE(firstSession, restarted.Snapshot().sessionId);
	ASSERT_NE(writer.Snapshot().sessionId, restarted.Snapshot().sessionId);
	ExplorerWindow reopened(restarted);
	ASSERT_TRUE(reopened.Open());
	ASSERT_TRUE(reopened.Activate(external));
	EXPECT_FALSE(reopened.Visible(renamed));
	EXPECT_FALSE(reopened.Visible(L"EmptyFolder"));
	const auto reloaded = restarted.Stat(external);
	ASSERT_TRUE(reloaded.Succeeded()) << reloaded.errorCode;
	EXPECT_EQ(externalBytes, restarted.Read(external, reloaded.entry.version).bytes);
	const auto before = reopened.Hints();
	ASSERT_TRUE(tree.RemoveWrittenFile(external));
	ASSERT_TRUE(reopened.Observe(external, before, false));
	EXPECT_EQ(L"not_found", restarted.Stat(external).errorCode);
}

TEST(RemoteExplorerWindowLiveTest, Wsl) { LiveExplorerWindow(RemoteKind::Wsl); }
TEST(RemoteExplorerWindowLiveTest, Ssh) { LiveExplorerWindow(RemoteKind::Ssh); }

enum class OverflowCause { ReadBudget, KernelQueue };

// A task bound to the same disposable project opens only the two pinned
// regular files, without writing or truncating either one. Alternating their
// names prevents Linux from coalescing adjacent IN_CLOSE_WRITE events.
//
// The agent intentionally stops at a single 64 KiB read. It cannot report a
// kernel marker buried beyond that read. A second inotify descriptor watching
// the SAME directory therefore drains the full burst independently. It must
// see either every event with no marker, or the kernel's actual wd=-1 marker.
constexpr wchar_t kInotifyBurst[] = LR"PY(
import ctypes, os, signal, stat, struct, sys

signal.alarm(15)
root, first, second, cause = sys.argv[1:]
names = (first, second)
assert cause in ('budget', 'kernel')
assert os.getcwd() == root and os.path.basename(root).startswith('senext-explorer-')
assert os.path.basename(os.path.dirname(root)) == 'senext-edit-fixture'
assert len(set(names)) == 2 and set(os.listdir('.')) == set(names)
assert all('/' not in name and name not in ('.', '..') for name in names)
files = [os.stat(name, follow_symlinks=False) for name in names]
assert all(stat.S_ISREG(s.st_mode) and s.st_nlink == 1 for s in files)
with open('/proc/sys/fs/inotify/max_queued_events', encoding='ascii') as source:
    limit = int(source.read())
assert 512 <= limit <= 65536
total = 300 if cause == 'budget' else limit + 8
close_write, overflow = 0x00000008, 0x00004000
libc = ctypes.CDLL(None, use_errno=True)
queue = libc.inotify_init1(os.O_NONBLOCK | os.O_CLOEXEC)
assert queue >= 0
try:
    watch = libc.inotify_add_watch(queue, b'.', close_write)
    assert watch >= 0
    for n in range(total):
        index = n % 2
        fd = os.open(names[index], os.O_WRONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK)
        try:
            assert os.path.samestat(files[index], os.fstat(fd))
        finally:
            os.close(fd)
    event = struct.Struct('=iIII')
    seen = markers = size = 0
    while True:
        try:
            data = os.read(queue, 65536)
        except BlockingIOError:
            break
        assert data
        size += len(data)
        offset = 0
        while offset < len(data):
            wd, mask, cookie, length = event.unpack_from(data, offset)
            offset += event.size
            assert offset + length <= len(data)
            if mask & overflow:
                assert wd == -1 and length == 0
                markers += 1
            else:
                assert wd == watch and mask == close_write
                assert data[offset:offset+length].split(b'\0', 1)[0] == os.fsencode(names[seen % 2])
                seen += 1
            offset += length
finally:
    os.close(queue)
print('inotify', limit, total, seen, markers, size, flush=True)
)PY";

void GenerateWatchBurst(ExplorerConnection& connection, const std::wstring& config, OverflowCause cause,
	const std::wstring& first, const std::wstring& second)
{
	const auto& snapshot = connection.Snapshot();
	auto status = std::make_shared<RemoteTerminalStatus>();
	auto task = CreateRemoteTaskBackend(snapshot, status, [config] { return CreateRemoteTerminalProcess(config); });
	ASSERT_TRUE(task);
	const terminal::TerminalLaunchOptions launch{
		L"/usr/bin/python3", { L"-I", L"-S", L"-c", kInotifyBurst, snapshot.canonicalPath,
			first, second, cause == OverflowCause::ReadBudget ? L"budget" : L"kernel" },
		snapshot.canonicalPath, { 120, 24 }
	};
	ASSERT_TRUE(IsValidRemoteTaskLaunch(launch, snapshot.canonicalPath));
	ASSERT_TRUE(task->Start(launch).succeeded);
	std::string output;
	bool eof = false;
	const bool finished = WaitForWindow(connection, [&] {
		std::array<std::uint8_t, 512> bytes{};
		const auto read = task->ReadOutput(bytes, 10ms);
		if (read.status == terminal::TerminalBackendReadStatus::Timeout) return false;
		if (read.status == terminal::TerminalBackendReadStatus::Data) {
			if (read.bytesTransferred == 0 || read.bytesTransferred > bytes.size()
				|| output.size() + read.bytesTransferred > 4096) return true;
			output.append(reinterpret_cast<const char*>(bytes.data()), read.bytesTransferred);
			return false;
		}
		eof = read.status == terminal::TerminalBackendReadStatus::EndOfFile;
		return true;
	}, WatchPolling::Paused);
	if (!finished || !eof) task->RequestGracefulClose();
	const auto exit = task->WaitForExit(10s);
	task->Close();
	EXPECT_TRUE(status->localCleanupConfirmed.load());
	EXPECT_TRUE(status->stopConfirmed.load());
	ASSERT_TRUE(finished && eof) << status->errorCode.load();
	ASSERT_EQ(terminal::TerminalBackendExitStatus::Exited, exit.status);
	ASSERT_EQ(0U, exit.exitCode);
	std::istringstream report(output);
	std::string tag;
	std::size_t limit{}, emitted{}, delivered{}, markers{}, size{};
	ASSERT_TRUE(static_cast<bool>(report >> tag >> limit >> emitted >> delivered >> markers >> size));
	EXPECT_EQ("inotify", tag);
	EXPECT_TRUE((report >> std::ws).eof());
	ASSERT_GE(limit, 512U);
	ASSERT_LE(limit, 65536U);
	if (cause == OverflowCause::ReadBudget) {
		EXPECT_EQ(300U, emitted);
		EXPECT_LT(emitted, limit);
		EXPECT_GT(size, 64U * 1024U);
		EXPECT_EQ(emitted, delivered);
		EXPECT_EQ(0U, markers);
	} else {
		EXPECT_GT(emitted, limit);
		EXPECT_EQ(limit, delivered);
		EXPECT_EQ(1U, markers);
	}
}

void LiveWatchOverflow(RemoteKind kind, OverflowCause cause)
{
	const auto fixture = DisposableExplorerFixture(kind);
	if (!fixture) GTEST_SKIP() << "Explicit disposable remote editing fixture required";
	ExplorerConnection owner(fixture->config);
	ExplorerConnection writer(fixture->config);
	ASSERT_TRUE(owner.Connect(fixture->options)) << owner.Snapshot().errorCode;
	ASSERT_EQ(fixture->options.workspace, owner.Snapshot().canonicalPath);
	ExplorerTree tree(owner);
	SCOPED_TRACE(::testing::Message() << tree.directory);
	const auto directory = tree.Create();
	ASSERT_TRUE(directory.Succeeded()) << directory.errorCode;
	ASSERT_EQ(L"directory", directory.entry.type);
	ASSERT_EQ(tree.directory, directory.entry.path);

	const RemoteConnectionOptions root{ kind, fixture->options.target, fixture->options.workspace + L"/" + tree.directory };
	ASSERT_TRUE(writer.Connect(root)) << writer.Snapshot().errorCode;
	ASSERT_EQ(root.workspace, writer.Snapshot().canonicalPath);
	const auto empty = writer.List(L"");
	ASSERT_TRUE(empty.Succeeded()) << empty.errorCode;
	ASSERT_TRUE(empty.entries.empty());
	ASSERT_FALSE(empty.nextCursor);
	ASSERT_EQ(0U, empty.unsupportedNames);

	// The two alternating names give the budget case a large record size.
	// The kernel case uses short records and exceeds the actual queue length.
	const std::wstring stem(cause == OverflowCause::ReadBudget ? 225 : 1, L'x');
	const auto first = L"a" + stem + L".txt";
	const auto second = L"b" + stem + L".txt";
	const Bytes original{ 'o', 'k', '\n' };
	const auto left = tree.Write(writer, first, {}, original);
	ASSERT_TRUE(left.Succeeded()) << left.errorCode;
	const auto right = tree.Write(writer, second, {}, original);
	ASSERT_TRUE(right.Succeeded()) << right.errorCode;
	ASSERT_TRUE(left.entry.version.Matches(writer.Snapshot(), first));
	ASSERT_TRUE(right.entry.version.Matches(writer.Snapshot(), second));

	const auto trace = std::make_shared<WatchTrace>();
	ExplorerConnection primary(fixture->config, trace);
	ASSERT_TRUE(primary.Connect(root)) << primary.Snapshot().errorCode;
	ASSERT_EQ(root.workspace, primary.Snapshot().canonicalPath);
	const auto identity = BuildRemoteProjectIdentity(primary.Snapshot());
	ASSERT_TRUE(identity);
	ASSERT_TRUE(MatchesRemoteReconnect(*identity, writer.Snapshot()));
	ASSERT_NE(primary.Snapshot().sessionId, writer.Snapshot().sessionId);
	ExplorerWindow window(primary);
	ASSERT_TRUE(window.Open());
	ASSERT_TRUE(window.Visible(first));
	ASSERT_TRUE(window.Visible(second));
	const std::wstring marker = L"after-overflow.txt";
	ASSERT_FALSE(window.Visible(marker));

	// The primary stream is serialized. This stat fences any outstanding
	// poll before the burst. The UI and session keep pumping, with only
	// new pollChanges requests held until the external edit is complete.
	ASSERT_TRUE(primary.Stat(first).Succeeded());
	ASSERT_EQ(WatchTrace::Phase::Baseline, trace->Current());
	const auto initial = window.Hints();
	ASSERT_NO_FATAL_FAILURE(GenerateWatchBurst(primary, fixture->config, cause, first, second));
	const auto added = tree.Write(writer, marker, {}, original);
	ASSERT_TRUE(added.Succeeded()) << added.errorCode;
	ASSERT_EQ(WatchTrace::Phase::Baseline, trace->Current());
	ASSERT_EQ(initial, window.Hints());
	ASSERT_FALSE(window.Visible(marker));

	// The first hint forces a complete list. The second verifies the new
	// subscription under watch. Neither operation is a manual refresh.
	ASSERT_TRUE(window.Observe(marker, initial + 1, true)) << static_cast<int>(trace->Current());
	ASSERT_EQ(WatchTrace::Phase::Verified, trace->Current());
	ASSERT_EQ(initial + 2, window.Hints());
	ASSERT_TRUE(window.Activate(marker));
	ASSERT_TRUE(window.Visible(first));
	ASSERT_TRUE(window.Visible(second));
	EXPECT_EQ(original, writer.Read(first, left.entry.version).bytes);
	EXPECT_EQ(original, writer.Read(second, right.entry.version).bytes);

	// A real external edit after the recovery must still reach the HWND
	// through a normal, non-overflow poll and a new authoritative list.
	const auto recovered = window.Hints();
	ASSERT_TRUE(tree.RemoveWrittenFile(marker));
	ASSERT_TRUE(window.Observe(marker, recovered, false)) << static_cast<int>(trace->Current());
	EXPECT_EQ(WatchTrace::Phase::Recovered, trace->Current());
	EXPECT_EQ(recovered + 1, window.Hints());
	EXPECT_TRUE(window.Visible(first));
	EXPECT_TRUE(window.Visible(second));
}

TEST(RemoteExplorerOverflowLiveTest, WslReadBudget) { LiveWatchOverflow(RemoteKind::Wsl, OverflowCause::ReadBudget); }
TEST(RemoteExplorerOverflowLiveTest, SshReadBudget) { LiveWatchOverflow(RemoteKind::Ssh, OverflowCause::ReadBudget); }
TEST(RemoteExplorerOverflowLiveTest, WslKernelQueue) { LiveWatchOverflow(RemoteKind::Wsl, OverflowCause::KernelQueue); }
TEST(RemoteExplorerOverflowLiveTest, SshKernelQueue) { LiveWatchOverflow(RemoteKind::Ssh, OverflowCause::KernelQueue); }

} // namespace
