/*! @file */
#include "pch.h"
#include "terminal/window/TerminalHeaderLayout.h"
#include "terminal/window/TerminalTabPresentation.h"
#include "terminal/window/CTerminalTool.h"
#include "remote/terminal/RemoteTerminalBackend.h"
#include "remote/identity/RemoteIdentity.h"
#include "../../remote/RemoteTransferFixture.h"
#include "terminal/window/CTerminalWnd.h"
#include "terminal/tmux/TmuxCli.h"
#include "terminal/tmux/TmuxRuntimeAdapter.h"
#include "terminal/tmux/TmuxWaitChannelService.h"
#include "terminal/window/TerminalFontMetrics.h"
#include "terminal/window/TerminalRenderMapping.h"
#include "terminal/window/TerminalViewportGeometry.h"
#include "workbench/panel/CBottomPanelTool.h"
#include "workbench/ports/CPortsTool.h"
#include "debug/runtime/LocalDebugService.h"
#include "debug/window/DebugWorkbenchTool.h"
#include "terminal/model/TerminalModel.h"
#include "terminal/input/SakuraTerminalInputAdapter.h"
#include "theme/CThemeService.h"

#include <RichEdit.h>
#include <commctrl.h>
#include <shlobj.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

namespace {

using namespace std::chrono_literals;

struct BackendState {
	explicit BackendState( std::string output ) : scriptedOutput(std::move(output)) {}

	std::atomic<int> startCalls{};
	std::atomic<int> gracefulCloseCalls{};
	std::atomic<int> forceTerminateCalls{};
	std::atomic<int> closeCalls{};
	std::atomic<bool> closed{};
	std::atomic<bool> reachedEof{};
	std::atomic_uint exitCode{};
	std::atomic<bool> blockWrites{};
	std::atomic<bool> failWrites{};
	std::atomic<bool> writeEntered{};
	std::atomic<std::size_t> writtenBytes{};
	std::atomic<std::size_t> outputOffset{};
	// Fixed at creation; the reader worker reads it without a lock.
	const std::string scriptedOutput;
	std::wstring workingDirectory;
	terminal::TerminalLaunchOptions launch;
	terminal::TerminalSize initialSize{};
	bool failStart{};
	// Job notifications (#402): the listener the session installed and the job
	// membership ObserveJobProcesses reports, both guarded by jobMutex.
	mutable std::mutex jobMutex;
	terminal::TerminalJobProcessListener jobListener;
	std::vector<terminal::TerminalBackendJobProcess> jobProcesses;
	std::atomic<int> jobObservations{};

	void SetJobProcesses( std::vector<terminal::TerminalBackendJobProcess> processes )
	{
		const std::lock_guard lock(jobMutex);
		jobProcesses = std::move(processes);
	}

	//! Delivers one hint the way the ConPTY notification worker would.
	bool NotifyJobProcess( terminal::TerminalJobProcessEvent event )
	{
		terminal::TerminalJobProcessListener listener;
		{
			const std::lock_guard lock(jobMutex);
			listener = jobListener;
		}
		if( !listener ) return false;
		listener(event);
		return true;
	}
};

class ToolFakeBackend final : public terminal::ITerminalBackend {
public:
	explicit ToolFakeBackend( std::shared_ptr<BackendState> state )
		: m_state(std::move(state))
	{
	}

	terminal::TerminalStartResult Start( const terminal::TerminalLaunchOptions& options ) override
	{
		++m_state->startCalls;
		m_state->launch = options;
		m_state->workingDirectory = options.workingDirectory;
		m_state->initialSize = options.initialSize;
		if( m_state->failStart ) return terminal::TerminalStartResult::Failure(ERROR_ACCESS_DENIED, L"denied");
		return terminal::TerminalStartResult::Success();
	}

	terminal::TerminalBackendReadResult ReadOutput( std::span<std::uint8_t> destination, std::chrono::milliseconds timeout ) override
	{
		const auto offset = m_state->outputOffset.load();
		if( offset < m_state->scriptedOutput.size() ) {
			const auto count = std::min(destination.size(), m_state->scriptedOutput.size() - offset);
			std::memcpy(destination.data(), m_state->scriptedOutput.data() + offset, count);
			m_state->outputOffset.store(offset + count);
			return { terminal::TerminalBackendReadStatus::Data, count, 0 };
		}
		std::this_thread::sleep_for(std::min(timeout, 2ms));
		return m_state->closed || m_state->reachedEof ? terminal::TerminalBackendReadResult{ terminal::TerminalBackendReadStatus::EndOfFile, 0, 0 }
			: terminal::TerminalBackendReadResult{};
	}

	terminal::TerminalBackendWriteResult WriteInput( std::span<const std::uint8_t> source ) override
	{
		m_state->writeEntered.store(true);
		while( m_state->blockWrites.load() && !m_state->closed.load() ) std::this_thread::sleep_for(1ms);
		if( m_state->failWrites.load() ) return { terminal::TerminalBackendWriteStatus::Failed, 0, ERROR_BROKEN_PIPE };
		m_state->writtenBytes.fetch_add(source.size());
		return { terminal::TerminalBackendWriteStatus::Completed, source.size(), 0 };
	}

	terminal::TerminalBackendOperationResult Resize( terminal::TerminalSize ) override { return { true, 0 }; }
	void SetJobProcessListener( terminal::TerminalJobProcessListener listener ) noexcept override
	{
		const std::lock_guard lock(m_state->jobMutex);
		m_state->jobListener = std::move(listener);
	}
	std::optional<terminal::TerminalBackendJobProcesses> ObserveJobProcesses() const noexcept override
	{
		++m_state->jobObservations;
		const std::lock_guard lock(m_state->jobMutex);
		return terminal::TerminalBackendJobProcesses{ m_state->jobProcesses, false };
	}
	void RequestGracefulClose() noexcept override { ++m_state->gracefulCloseCalls; }
	terminal::TerminalBackendExitResult WaitForExit( std::chrono::milliseconds ) noexcept override { return { terminal::TerminalBackendExitStatus::Exited, m_state->exitCode.load(), 0 }; }
	void ForceTerminate() noexcept override { ++m_state->forceTerminateCalls; }
	void Close() noexcept override
	{
		if( !m_state->closed.exchange(true) ) ++m_state->closeCalls;
	}

private:
	std::shared_ptr<BackendState> m_state;
};

struct ToolHarness {
	std::mutex mutex;
	std::vector<std::shared_ptr<BackendState>> backends;
	std::string scriptedOutput;
	bool failStart{};
	bool blockWrites{};

	terminal::TerminalTabManagerDependencies Dependencies()
	{
		terminal::TerminalTabManagerDependencies dependencies;
		dependencies.createSession = [this](terminal::TerminalSessionCallbacks callbacks) {
			std::shared_ptr<BackendState> state;
			{
				const std::lock_guard lock(mutex);
				state = std::make_shared<BackendState>(scriptedOutput);
				state->failStart = failStart;
				state->blockWrites.store(blockWrites);
				backends.push_back(state);
			}
			return std::make_unique<terminal::CTerminalSession>(std::make_unique<ToolFakeBackend>(state), std::move(callbacks));
		};
		dependencies.resolveLaunch = [](terminal::TerminalSize size, std::wstring_view workingDirectory) {
			terminal::TerminalLaunchOptions options;
			options.executablePath = L"C:\\Program Files\\PowerShell\\7\\pwsh.exe";
			options.arguments = { L"-NoLogo" };
			options.workingDirectory.assign(workingDirectory);
			options.initialSize = size;
			return std::optional<terminal::TerminalLaunchOptions>(std::move(options));
		};
		return dependencies;
	}
};

HWND CreateHiddenParentWindow()
{
	return ::CreateWindowExW(0, L"STATIC", L"Terminal tool test parent", WS_OVERLAPPED,
		CW_USEDEFAULT, CW_USEDEFAULT, 800, 600, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
}

class ScopedNeutralKeyboardState final {
public:
	ScopedNeutralKeyboardState()
	{
		m_restore = ::GetKeyboardState(m_saved.data()) != FALSE;
		std::array<BYTE, 256> neutral{};
		m_applied = ::SetKeyboardState(neutral.data()) != FALSE;
	}

	~ScopedNeutralKeyboardState()
	{
		if( m_restore ) static_cast<void>(::SetKeyboardState(m_saved.data()));
	}

	[[nodiscard]] bool Applied() const noexcept { return m_applied; }

	[[nodiscard]] bool SetDown( int virtualKey ) const
	{
		std::array<BYTE, 256> state{};
		if( !m_applied || ::GetKeyboardState(state.data()) == FALSE ) return false;
		state[virtualKey] |= 0x80;
		return ::SetKeyboardState(state.data()) != FALSE;
	}

private:
	std::array<BYTE, 256> m_saved{};
	bool m_restore{};
	bool m_applied{};
};

//! Dispatches the tool's queued application messages (wakes, never WM_TIMER).
void PumpToolMessages( HWND window )
{
	MSG message{};
	while( ::PeekMessageW(&message, window, WM_APP, 0xBFFF, PM_REMOVE) ) {
		::TranslateMessage(&message);
		::DispatchMessageW(&message);
	}
}

template<typename Predicate>
bool WaitUntil( Predicate&& predicate, std::chrono::milliseconds timeout = 500ms )
{
	const auto deadline = std::chrono::steady_clock::now() + timeout;
	while( std::chrono::steady_clock::now() < deadline ) {
		if( predicate() ) return true;
		std::this_thread::sleep_for(1ms);
	}
	return predicate();
}
remote::RemoteSessionSnapshot BoundTerminalWorkspace()
{
	remote::RemoteSessionSnapshot snapshot;
	snapshot.state = remote::RemoteSessionState::Ready;
	snapshot.epoch = 4;
	snapshot.options = { remote::RemoteKind::Wsl, L"Distro", L"/home/user/My App" };
	snapshot.canonicalPath = snapshot.options.workspace;
	snapshot.sessionId = std::wstring(64, L'e');
	snapshot.hello = {
		{ L"user", std::wstring(L"user") },
		{ L"uid", std::int64_t{ 1000 } },
		{ L"machineId", std::wstring(64, L'a') },
		{ L"sessionId", snapshot.sessionId },
	};
	snapshot.folder = {
		{ L"path", snapshot.canonicalPath },
		{ L"device", std::int64_t{ 32 } },
		{ L"inode", std::int64_t{ 100 } },
		{ L"version", std::wstring(64, L'b') },
	};
	return snapshot;
}

// Real native viewport, async drop capture, session writer and PTY transport
// codec. Only the Linux endpoint and the modal answer are scripted.
class TerminalRemoteTransferTest : public ::testing::Test {
protected:
	using Phase = remote::RemoteTransferPhase;
	static constexpr int pasteButton = 11;
	static constexpr int cancelButton = 12;
	ToolHarness local;
	terminal::CTerminalTool tool{ local.Dependencies() };
	HWND parent{};
	std::filesystem::path directory;
	std::filesystem::path file;
	std::shared_ptr<remote::test::TransferScript> script = std::make_shared<remote::test::TransferScript>();
	std::shared_ptr<remote::RemoteTerminalStatus> source;
	std::uint64_t original{};
	int prompts{};
	std::function<bool()> answer = [] { return false; };

	void SetUp() override
	{
		const auto path = std::filesystem::temp_directory_path() / (L"sakura-transfer-" +
			std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()));
		ASSERT_TRUE(std::filesystem::create_directory(path));
		directory = path;
		file = directory / L"test '\u65e5\u672c.png";
		std::ofstream(file, std::ios::binary) << "abc";
		parent = CreateHiddenParentWindow();
		ASSERT_NE(nullptr, parent);
		ASSERT_TRUE(tool.Create(parent));
		tool.Layout({ 0, 0, 850, 250 }, 96);
		terminal::TerminalPanelActions actions;
		actions.confirmRemotePaste = [this](std::wstring_view text) {
			++prompts;
			EXPECT_NE(text.npos, text.find(L"Ubuntu"));
			EXPECT_NE(text.npos, text.find(L"/tmp/sakura-terminal-1000/"));
			EXPECT_NE(text.npos, text.find(file.filename().wstring()));
			EXPECT_EQ(text.npos, text.find(directory.wstring()));
			return answer();
		};
		tool.SetPanelActions(std::move(actions));
		ASSERT_TRUE(tool.BindRemoteWorkspace(remote::test::BoundTransferProject(), [this](const auto& binding, auto status) {
			if( !source ) source = status;
			return remote::CreateRemoteTerminalBackend(binding, status, [wire = script] {
				return std::make_unique<remote::test::TransferChannel>(wire);
			});
		}));
		tool.Activate();
		ASSERT_TRUE(source);
		ASSERT_TRUE(Until([&] { return source->phase == remote::RemoteTerminalPhase::Running &&
			source->transfer.Capture().Available(); }));
		ASSERT_TRUE(tool.ActiveTerminalId());
		original = *tool.ActiveTerminalId();
		ASSERT_NE(nullptr, tool.RendererForTab(original));
	}

	void TearDown() override
	{
		script->pauseChunk = false;
		script->pauseIo = false;
		tool.Close();
		if( parent ) ::DestroyWindow(parent);
		EXPECT_TRUE(local.backends.empty());
		if( !directory.empty() ) {
			std::error_code error;
			std::filesystem::remove(file, error);
			EXPECT_FALSE(error);
			std::filesystem::remove(directory, error);
			EXPECT_FALSE(error);
		}
	}

	template<class Predicate>
	bool Until(Predicate predicate)
	{
		return WaitUntil([&] {
			PumpToolMessages(tool.GetHwnd());
			MSG event{};
			while( ::PeekMessageW(&event, tool.GetHwnd(), WM_TIMER, WM_TIMER, PM_REMOVE) ) ::DispatchMessageW(&event);
			return predicate();
		}, 4s);
	}

	void Drop()
	{
		const auto renderer = tool.RendererForTab(original);
		ASSERT_NE(nullptr, renderer);
		const auto& name = file.native();
		const auto memory = ::GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + (name.size() + 2) * sizeof(wchar_t));
		ASSERT_NE(nullptr, memory);
		auto* drop = static_cast<DROPFILES*>(::GlobalLock(memory));
		if( !drop ) {
			::GlobalFree(memory);
			FAIL() << "Cannot lock drop data.";
		}
		drop->pFiles = sizeof(DROPFILES);
		drop->fWide = TRUE;
		std::memcpy(drop + 1, name.data(), name.size() * sizeof(wchar_t));
		::GlobalUnlock(memory);
		// WM_DROPFILES passes ownership to the viewport's DragFinish.
		::SendMessageW(renderer->GetHwnd(), WM_DROPFILES, reinterpret_cast<WPARAM>(memory), 0);
	}

	bool Shown(int button)
	{
		const auto child = ::GetDlgItem(tool.GetHwnd(), button);
		return child && (::GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE);
	}

	void Click(int button)
	{
		ASSERT_TRUE(Shown(button));
		::SendMessageW(::GetDlgItem(tool.GetHwnd(), button), BM_CLICK, 0, 0);
	}
};

TEST_F(TerminalRemoteTransferTest, DropWaitsForExplicitOriginalPaneConsentAndNeverReplays)
{
	ASSERT_NO_FATAL_FAILURE(Drop());
	ASSERT_TRUE(Until([&] { return Shown(pasteButton); }));
	EXPECT_TRUE(script->abcData);
	EXPECT_TRUE(script->abcDigest);
	EXPECT_EQ(0u, script->pasteCalls.load());
	ASSERT_NO_FATAL_FAILURE(Click(pasteButton));
	EXPECT_EQ(1, prompts);
	EXPECT_EQ(0u, script->pasteCalls.load());
	EXPECT_EQ(Phase::PastePending, source->transfer.Snapshot().phase);
	answer = [] { return true; };
	ASSERT_NO_FATAL_FAILURE(Click(pasteButton));
	ASSERT_TRUE(Until([&] { return source->transfer.Snapshot().phase == Phase::InputAccepted && !Shown(pasteButton); }));
	EXPECT_EQ(2, prompts);
	EXPECT_EQ(1u, script->pasteCalls.load());
	EXPECT_EQ(0u, script->keyCalls.load());
}

TEST_F(TerminalRemoteTransferTest, IMEAndPaneChangesDuringConsentFenceInputAndPreserveCancellation)
{
	ASSERT_NO_FATAL_FAILURE(Drop());
	ASSERT_TRUE(Until([&] { return Shown(pasteButton); }));
	answer = [&] {
		const auto pane = tool.RendererForTab(original)->GetHwnd();
		::SendMessageW(pane, WM_IME_STARTCOMPOSITION, 0, 0);
		::SendMessageW(pane, WM_IME_ENDCOMPOSITION, 0, 0);
		return true;
	};
	ASSERT_NO_FATAL_FAILURE(Click(pasteButton));
	EXPECT_EQ(Phase::PastePending, source->transfer.Snapshot().phase);
	answer = [&] {
		EXPECT_TRUE(tool.SplitTerminalRight());
		return true;
	};
	ASSERT_NO_FATAL_FAILURE(Click(pasteButton));
	EXPECT_EQ(2, prompts);
	EXPECT_NE(tool.ActiveTerminalId(), original);
	EXPECT_EQ(0u, script->pasteCalls.load());
	ASSERT_TRUE(tool.SelectTerminal(original));
	ASSERT_NO_FATAL_FAILURE(Click(cancelButton));
	ASSERT_TRUE(Until([&] { return source->transfer.Snapshot().phase == Phase::Cancelled && !Shown(cancelButton); }));
	EXPECT_EQ(1u, script->abortCalls.load());
	EXPECT_EQ(0u, script->pasteCalls.load());
}

TEST_F(TerminalRemoteTransferTest, CancelDuringTransferAndRejectDuplicateWhileTheWorkerIsBusy)
{
	script->pauseChunk = true;
	ASSERT_NO_FATAL_FAILURE(Drop());
	ASSERT_TRUE(Until([&] { return script->chunkCalls && Shown(cancelButton); }));
	ASSERT_NO_FATAL_FAILURE(Drop());
	ASSERT_NO_FATAL_FAILURE(Click(cancelButton));
	script->pauseChunk = false;
	ASSERT_TRUE(Until([&] { return source->transfer.Snapshot().phase == Phase::Cancelled && !Shown(cancelButton); }));
	EXPECT_EQ(1u, script->beginCalls.load());
	EXPECT_EQ(1u, script->abortCalls.load());
	EXPECT_EQ(0u, script->pasteCalls.load());
	EXPECT_EQ(0u, script->keyCalls.load());
}

TEST_F(TerminalRemoteTransferTest, LostPasteAcknowledgementRetiresControlsWithoutRetry)
{
	script->loseInputAck = true;
	answer = [] { return true; };
	ASSERT_NO_FATAL_FAILURE(Drop());
	ASSERT_TRUE(Until([&] { return Shown(pasteButton); }));
	ASSERT_NO_FATAL_FAILURE(Click(pasteButton));
	ASSERT_TRUE(Until([&] { return source->transfer.Snapshot().phase == Phase::InputOutcomeUnknown
		&& !Shown(cancelButton) && !Shown(pasteButton); }));
	tool.DisconnectRemoteWorkspace();
	EXPECT_EQ(1u, script->pasteCalls.load());
	EXPECT_EQ(0u, script->keyCalls.load());
}

TEST_F(TerminalRemoteTransferTest, PendingKeyboardInputPreventsCaptureAndPreservesTheKey)
{
	script->pauseIo = true;
	ASSERT_TRUE(Until([&] { return script->ioBlocked.load(); }));
	::SendMessageW(tool.RendererForTab(original)->GetHwnd(), WM_CHAR, L'a', 1);
	ASSERT_NO_FATAL_FAILURE(Drop());
	EXPECT_FALSE(Shown(cancelButton));
	EXPECT_FALSE(Shown(pasteButton));
	script->pauseIo = false;
	ASSERT_TRUE(Until([&] { return script->keyCalls.load() == 1; }));
	EXPECT_EQ(Phase::Idle, source->transfer.Snapshot().phase);
	EXPECT_EQ(0u, script->beginCalls.load());
	EXPECT_EQ(0u, script->pasteCalls.load());
}

TEST_F(TerminalRemoteTransferTest, ReceiverRefusalStaysPendingAndExpiredLeaseCannotPaste)
{
	script->refusePaste = true;
	answer = [] { return true; };
	ASSERT_NO_FATAL_FAILURE(Drop());
	ASSERT_TRUE(Until([&] { return Shown(pasteButton); }));
	ASSERT_NO_FATAL_FAILURE(Click(pasteButton));
	ASSERT_TRUE(Until([&] { return source->transfer.Snapshot().errorCode == L"receiver_changed" && Shown(pasteButton); }));
	EXPECT_EQ(1u, script->pasteCalls.load());
	EXPECT_EQ(1, prompts);
	script->refusePaste = false;
	script->expirePaste = true;
	ASSERT_NO_FATAL_FAILURE(Click(pasteButton));
	ASSERT_TRUE(Until([&] { return source->transfer.Snapshot().phase == Phase::Expired &&
		!Shown(pasteButton) && !Shown(cancelButton); }));
	EXPECT_EQ(2, prompts);
	EXPECT_EQ(2u, script->pasteCalls.load());
	EXPECT_EQ(0u, script->keyCalls.load());
}

namespace {
std::wstring PaneTopText( const terminal::CTerminalWnd& pane );
}

terminal::TerminalCreateRequest RemoteTaskRequest(std::uint8_t operation)
{
	terminal::TerminalCreateRequest request;
	request.operationId.value[0] = operation;
	request.origin = terminal::TerminalInstanceOrigin::Task;
	request.environmentPolicy = terminal::TerminalChildEnvironmentPolicy::TaskWithoutHarnessShim;
	request.launch.executablePath = L"/usr/bin/make";
	request.launch.arguments = { L"test case" };
	request.launch.workingDirectory = L"/home/user/My App";
	request.launch.initialSize = { 80, 24 };
	request.taskRunId = "test-" + std::to_string(operation);
	return request;
}

struct RemoteTaskPanel {
	ToolHarness local;
	HWND parent = CreateHiddenParentWindow();
	terminal::CTerminalTool tool{ local.Dependencies() };
	remote::RemoteSessionSnapshot project = BoundTerminalWorkspace();
	std::vector<std::shared_ptr<BackendState>> tasks;
	std::vector<std::shared_ptr<remote::RemoteTerminalStatus>> statuses;
	std::vector<std::shared_ptr<BackendState>> shells;

	bool Bind()
	{
		return tool.BindRemoteWorkspace(project, [this](const auto&, auto status) {
			status->phase = remote::RemoteTerminalPhase::Running;
			shells.push_back(std::make_shared<BackendState>("interactive"));
			return std::make_unique<ToolFakeBackend>(shells.back());
		}, [this](const auto& connected, auto status) {
			EXPECT_EQ(project.epoch, connected.epoch);
			status->phase = remote::RemoteTerminalPhase::Running;
			statuses.push_back(std::move(status));
			tasks.push_back(std::make_shared<BackendState>("task-" + std::to_string(tasks.size() + 1)));
			return std::make_unique<ToolFakeBackend>(tasks.back());
		});
	}

	~RemoteTaskPanel()
	{
		tool.Close();
		if( parent ) ::DestroyWindow(parent);
	}
};

TEST(TerminalTool, RemoteTaskProjectionTracksTheExactPtyWithNoInteractiveOrLocalFallback)
{
	RemoteTaskPanel panel;
	auto& tool = panel.tool;
	const auto epoch = panel.project.epoch;
	ASSERT_TRUE(tool.Create(panel.parent));
	tool.Layout({ 0, 0, 720, 260 }, 96);
	EXPECT_FALSE(tool.RemoteTaskRuntime(epoch));
	ASSERT_TRUE(panel.Bind());
	const auto runtime = tool.RemoteTaskRuntime(epoch);
	ASSERT_TRUE(runtime);
	EXPECT_FALSE(tool.RemoteTaskRuntime(epoch + 1));
	auto unsafe = RemoteTaskRequest(1);
	unsafe.environmentPolicy = terminal::TerminalChildEnvironmentPolicy::InteractiveWithHarnessShim;
	EXPECT_FALSE(runtime->CreateInstance(unsafe).Succeeded());
	EXPECT_TRUE(panel.tasks.empty());
	const auto first = runtime->CreateInstance(RemoteTaskRequest(2));
	const auto second = runtime->CreateInstance(RemoteTaskRequest(3));
	ASSERT_TRUE(first.Succeeded());
	ASSERT_TRUE(second.Succeeded());
	ASSERT_EQ(2u, panel.tasks.size());
	EXPECT_EQ(L"/usr/bin/make", panel.tasks[1]->launch.executablePath);
	EXPECT_EQ((std::vector<std::wstring>{ L"test case" }), panel.tasks[1]->launch.arguments);
	EXPECT_TRUE(panel.tasks[1]->launch.prependPathDirectories.empty());
	EXPECT_FALSE(tool.AttachTaskTerminal(first.instanceId, L"local", true));
	EXPECT_FALSE(tool.AttachRemoteTaskTerminal(epoch + 1, first.instanceId, L"obsolete", true));
	// Project in the opposite order to launch. A single "last launch"
	// status would incorrectly gate keyboard input on the wrong process.
	panel.statuses.front()->phase = remote::RemoteTerminalPhase::Starting;
	const auto shown = tool.AttachRemoteTaskTerminal(epoch, second.instanceId, L"second", true);
	ASSERT_TRUE(shown);
	tool.Activate();
	const auto silent = tool.AttachRemoteTaskTerminal(epoch, first.instanceId, L"first", false);
	ASSERT_TRUE(silent);
	EXPECT_EQ(shown, tool.ActiveTerminalId());
	EXPECT_EQ(L"second", tool.ActiveTerminalTitle());
	const auto* renderer = tool.RendererForTab(*shown);
	ASSERT_NE(nullptr, renderer);
	EXPECT_EQ(runtime->Model(second.instanceId), renderer->Model());
	ASSERT_TRUE(WaitUntil([&] {
		PumpToolMessages(tool.GetHwnd());
		return PaneTopText(*renderer).starts_with(L"task-2");
	}, 3s));
	::SendMessageW(renderer->GetHwnd(), WM_CHAR, L'a', 1);
	ASSERT_TRUE(WaitUntil([&] { return panel.tasks[1]->writtenBytes == 1; }));
	EXPECT_EQ(0u, panel.tasks.front()->writtenBytes.load());
	EXPECT_EQ(silent, tool.AttachRemoteTaskTerminal(epoch, first.instanceId, L"first", true));
	ASSERT_TRUE(tool.RendererForTab(*silent));
	const HWND target = tool.RendererForTab(*silent)->GetHwnd();
	::SendMessageW(target, WM_CHAR, L'b', 1);
	panel.statuses.front()->phase = remote::RemoteTerminalPhase::Running;
	::SendMessageW(target, WM_CHAR, L'c', 1);
	ASSERT_TRUE(WaitUntil([&] { return panel.tasks.front()->writtenBytes == 1; }));
	EXPECT_FALSE(tool.RestartTerminal(*silent));
	EXPECT_EQ(2u, tool.TabCount());
	EXPECT_TRUE(panel.shells.empty());
	EXPECT_TRUE(panel.local.backends.empty());
	ASSERT_TRUE(tool.DeleteTerminal(*silent));
	EXPECT_FALSE(tool.AttachRemoteTaskTerminal(epoch, first.instanceId, L"closed", true));
	tool.DisconnectRemoteWorkspace();
	EXPECT_FALSE(tool.RemoteTaskRuntime(epoch));
	EXPECT_FALSE(tool.AttachRemoteTaskTerminal(epoch, second.instanceId, L"stale", true));
	EXPECT_FALSE(runtime->CreateInstance(RemoteTaskRequest(4)).Succeeded());
	EXPECT_TRUE(WaitUntil([&] { return panel.tasks.front()->closed && panel.tasks.back()->closed; }, 3s));
}

TEST(TerminalTool, RemoteTaskFailureRevealsOnceAndCloseOnExitLeavesTheOriginalShell)
{
	RemoteTaskPanel panel;
	auto& tool = panel.tool;
	ASSERT_TRUE(tool.Create(panel.parent));
	tool.Layout({ 0, 0, 720, 260 }, 96);
	ASSERT_TRUE(panel.Bind());
	tool.Activate();
	const auto epoch = panel.project.epoch;
	const auto runtime = tool.RemoteTaskRuntime(epoch);
	ASSERT_TRUE(runtime);
	const auto shell = tool.ActiveTerminalId();
	ASSERT_TRUE(shell);
	ASSERT_EQ(1u, panel.shells.size());
	const auto interactive = runtime->CollectionSnapshot();
	ASSERT_TRUE(interactive);
	ASSERT_FALSE(interactive->sessions.empty());
	const auto& windows = interactive->sessions.front().windows;
	ASSERT_FALSE(windows.empty());
	ASSERT_FALSE(windows.front().panes.empty());
	EXPECT_FALSE(tool.AttachRemoteTaskTerminal(epoch, windows.front().panes.front().instanceId, L"wrong origin", true));
	int reveals = 0;
	tool.SetTaskFailureRevealSink([&] { ++reveals; });
	const auto task = runtime->CreateInstance(RemoteTaskRequest(1));
	ASSERT_TRUE(task.Succeeded());
	const auto hidden = tool.AttachRemoteTaskTerminal(epoch, task.instanceId, L"silent", false, false, true);
	ASSERT_TRUE(hidden);
	EXPECT_EQ(shell, tool.ActiveTerminalId());
	panel.tasks.front()->exitCode = 7;
	panel.tasks.front()->reachedEof = true;
	ASSERT_TRUE(WaitUntil([&] {
		PumpToolMessages(tool.GetHwnd());
		return reveals && tool.ActiveTerminalId() == hidden;
	}, 3s));
	EXPECT_EQ(1, reveals);
	panel.statuses.front()->phase = remote::RemoteTerminalPhase::Exited;
	EXPECT_TRUE(tool.EnsureSessionStarted());
	ASSERT_TRUE(tool.SelectTerminal(*shell));
	const auto once = runtime->CreateInstance(RemoteTaskRequest(2));
	ASSERT_TRUE(once.Succeeded());
	ASSERT_TRUE(tool.AttachRemoteTaskTerminal(epoch, once.instanceId, L"temporary", false, true));
	panel.tasks.back()->reachedEof = true;
	ASSERT_TRUE(WaitUntil([&] {
		PumpToolMessages(tool.GetHwnd());
		return tool.TabCount() == 2;
	}, 3s));
	EXPECT_EQ(shell, tool.ActiveTerminalId());
	EXPECT_EQ(1, reveals);
	EXPECT_EQ(1u, panel.shells.size());
	EXPECT_FALSE(panel.shells.front()->closed);
	++panel.project.epoch;
	ASSERT_TRUE(panel.Bind());
	EXPECT_NE(runtime, tool.RemoteTaskRuntime(panel.project.epoch));
	EXPECT_FALSE(tool.AttachRemoteTaskTerminal(epoch, task.instanceId, L"previous", true));
	EXPECT_FALSE(runtime->CreateInstance(RemoteTaskRequest(3)).Succeeded());
	tool.ReturnToLocalWorkspace();
	EXPECT_FALSE(tool.RemoteTaskRuntime(panel.project.epoch));
	EXPECT_FALSE(tool.AttachRemoteTaskTerminal(panel.project.epoch, once.instanceId, L"wrong workspace", true));
	EXPECT_TRUE(panel.local.backends.empty());
}

TEST(TerminalTool, RemotePanelIsolatesLinuxSplitsRestartsAndDisconnectFromLocalShells)
{
	ToolHarness local;
	std::vector<std::shared_ptr<BackendState>> shells;
	auto connected = BoundTerminalWorkspace();
	auto factory = [&](const remote::RemoteSessionSnapshot& binding,
		std::shared_ptr<remote::RemoteTerminalStatus> status) {
		EXPECT_EQ(connected.options.workspace, binding.canonicalPath);
		EXPECT_EQ(connected.options.target, binding.options.target);
		EXPECT_EQ(connected.epoch, binding.epoch);
		status->phase = remote::RemoteTerminalPhase::Running;
		shells.push_back(std::make_shared<BackendState>(""));
		return std::make_unique<ToolFakeBackend>(shells.back());
	};
	terminal::CTerminalTool tool(local.Dependencies());
	tool.SetWorkingDirectory(L"C:\\local");
	tool.Activate();
	ASSERT_TRUE(tool.SplitTerminalRight());
	const auto localId = tool.ActiveTerminalId();
	ASSERT_TRUE(localId);
	ASSERT_EQ(2u, local.backends.size());
	ASSERT_TRUE(tool.BindRemoteWorkspace(connected, factory));
	ASSERT_EQ(1u, shells.size());
	EXPECT_FALSE(tool.SelectTerminal(*localId));
	EXPECT_TRUE(tool.EnsureSessionStarted());
	EXPECT_TRUE(tool.BindRemoteWorkspace(connected, factory));
	EXPECT_EQ(1u, shells.size());
	tool.SetWorkingDirectory(L"C:\\other");
	ASSERT_TRUE(tool.SplitTerminalDown());
	ASSERT_TRUE(tool.HasTerminalSplit());
	const auto split = tool.ActiveTerminalId();
	ASSERT_TRUE(split);
	EXPECT_TRUE(tool.RestartTerminal(*split));
	ASSERT_EQ(3u, shells.size());
	for( const auto& shell : shells ) {
		EXPECT_EQ(L"/bin/bash", shell->launch.executablePath);
		EXPECT_TRUE(shell->launch.workingDirectory.empty());
		EXPECT_TRUE(shell->launch.arguments.empty());
		EXPECT_TRUE(shell->launch.environmentOverrides.empty());
		EXPECT_TRUE(shell->launch.prependPathDirectories.empty());
	}
	EXPECT_FALSE(tool.AddTerminalWithInput(L"C:\\work", "local command"));
	EXPECT_FALSE(tool.RunInFirstPromptTerminalOrAdd(L"", "local command"));
	EXPECT_FALSE(tool.SwitchWorkspace({ L"before", L"after", L"C:\\local", true }).Succeeded());
	EXPECT_TRUE(tool.GroupLayoutSnapshot().groups.empty());
	EXPECT_TRUE(tool.TerminalProjectionSnapshot().empty());
	EXPECT_EQ(2u, local.backends.size());
	EXPECT_EQ(0, local.backends.front()->closeCalls.load());

	++connected.epoch;
	ASSERT_TRUE(tool.BindRemoteWorkspace(connected, factory));
	ASSERT_EQ(4u, shells.size());
	EXPECT_FALSE(tool.SelectTerminal(*split));
	EXPECT_FALSE(tool.HasTerminalSplit());
	tool.DisconnectRemoteWorkspace();
	EXPECT_EQ(0u, tool.TabCount());
	EXPECT_FALSE(tool.EnsureSessionStarted());
	EXPECT_FALSE(tool.AddTerminal());
	EXPECT_FALSE(tool.SplitTerminalRight());
	tool.Activate();
	EXPECT_EQ(2u, local.backends.size());
	EXPECT_EQ(4u, shells.size());
	for( const auto& shell : shells ) {
		EXPECT_TRUE(WaitUntil([&] { return shell->closeCalls.load() == 1; }));
	}
	tool.ReturnToLocalWorkspace();
	EXPECT_TRUE(tool.HasTerminalSplit());
	EXPECT_EQ(localId, tool.ActiveTerminalId());
	ASSERT_TRUE(tool.AddTerminal());
	ASSERT_EQ(3u, local.backends.size());
	EXPECT_EQ(L"C:\\local", local.backends.back()->workingDirectory);
	tool.Close();
}

TEST(TerminalTool, UnverifiedRemoteBindingCannotFallBackToLocalOrReplayInput)
{
	ToolHarness local;
	auto connected = BoundTerminalWorkspace();
	connected.browsing = true;
	terminal::CTerminalTool tool(local.Dependencies());
	EXPECT_FALSE(tool.BindRemoteWorkspace(connected));
	tool.Activate();
	EXPECT_FALSE(tool.EnsureSessionStarted());
	EXPECT_FALSE(tool.AddTerminal());
	EXPECT_TRUE(local.backends.empty());
	EXPECT_EQ(0u, tool.TabCount());

	connected.browsing = false;
	connected.options.kind = remote::RemoteKind::Ssh;
	connected.options.target = L"linux-alias";
	auto shell = std::make_shared<BackendState>("");
	std::shared_ptr<remote::RemoteTerminalStatus> phase;
	ASSERT_TRUE(tool.BindRemoteWorkspace(connected,
		[&](const auto& binding, auto status) {
			EXPECT_EQ(remote::RemoteKind::Ssh, binding.options.kind);
			phase = std::move(status);
			return std::make_unique<ToolFakeBackend>(shell);
		}));
	ASSERT_TRUE(phase);
	EXPECT_FALSE(tool.EnsureSessionStarted());
	EXPECT_FALSE(tool.AddTerminalWithInput(L"", "command"));
	phase->phase = remote::RemoteTerminalPhase::Running;
	EXPECT_TRUE(tool.EnsureSessionStarted());
	phase->phase = remote::RemoteTerminalPhase::Failed;
	EXPECT_FALSE(tool.EnsureSessionStarted());
	EXPECT_EQ(0u, shell->writtenBytes.load());
	EXPECT_TRUE(local.backends.empty());
	tool.Close();
	EXPECT_TRUE(WaitUntil([&] { return shell->closeCalls.load() == 1; }));
}

TEST(TerminalTool, RemoteRendererRejectsEarlyOrFailedInputAndDropsAnOldWakeAfterDisconnect)
{
	ToolHarness local;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(local.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout({ 0, 0, 500, 240 }, 96);
	auto shell = std::make_shared<BackendState>("");
	std::shared_ptr<remote::RemoteTerminalStatus> phase;
	ASSERT_TRUE(tool.BindRemoteWorkspace(BoundTerminalWorkspace(), [&](const auto&, auto status) {
		phase = std::move(status);
		return std::make_unique<ToolFakeBackend>(shell);
	}));
	EXPECT_EQ(0u, tool.TabCount());
	tool.Activate();
	ASSERT_TRUE(phase);
	ASSERT_TRUE(tool.ActiveTerminalId());
	const auto id = *tool.ActiveTerminalId();
	auto* renderer = tool.RendererForTab(id);
	ASSERT_NE(nullptr, renderer);
	::SendMessageW(renderer->GetHwnd(), WM_CHAR, L'a', 1);
	ASSERT_EQ(1u, tool.TabCount());
	EXPECT_FALSE(tool.Tabs().front().interactiveInputAccepted);
	phase->phase = remote::RemoteTerminalPhase::Running;
	ASSERT_TRUE(phase->onReady);
	phase->onReady();
	::SendMessageW(renderer->GetHwnd(), WM_CHAR, L'b', 1);
	EXPECT_TRUE(WaitUntil([&] { return shell->writtenBytes.load() == 1; }));
	phase->phase = remote::RemoteTerminalPhase::Failed;
	::SendMessageW(renderer->GetHwnd(), WM_CHAR, L'c', 1);
	tool.DisconnectRemoteWorkspace();
	MSG message{};
	while( ::PeekMessageW(&message, tool.GetHwnd(), WM_APP, 0xbfff, PM_REMOVE) ) ::DispatchMessageW(&message);
	EXPECT_EQ(0u, tool.TabCount());
	EXPECT_FALSE(tool.RendererForTab(id));
	EXPECT_TRUE(local.backends.empty());
	EXPECT_TRUE(WaitUntil([&] { return shell->closeCalls.load() == 1; }));
	EXPECT_EQ(1u, shell->writtenBytes.load());
	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, DefersFirstSessionUntilActivationAndKeepsItWhileDeactivated)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	EXPECT_EQ(0u, tool.TabCount());
	EXPECT_FALSE(tool.HasStartedAnySession());
	EXPECT_FALSE(tool.HasCreatedRenderer());
	tool.Deactivate();
	EXPECT_TRUE(harness.backends.empty());
	EXPECT_FALSE(tool.HasCreatedRenderer());

	tool.SetWorkingDirectory(L"C:\\work folder");
	tool.Activate();
	ASSERT_EQ(1u, tool.TabCount());
	ASSERT_EQ(1u, harness.backends.size());
	EXPECT_TRUE(tool.HasStartedAnySession());
	// Unit tests intentionally activate without an HWND.  Session startup must
	// still work, while renderer creation remains deferred until a visible host
	// has supplied a layout rectangle.
	EXPECT_FALSE(tool.HasCreatedRenderer());
	EXPECT_EQ(L"C:\\work folder", harness.backends[0]->workingDirectory);

	tool.Deactivate();
	EXPECT_EQ(0, harness.backends[0]->closeCalls.load());
	EXPECT_EQ(terminal::TerminalSessionState::Running, tool.Tabs()[0].state);
	tool.Close();
	EXPECT_TRUE(WaitUntil([&] { return harness.backends[0]->closeCalls.load() == 1; }));
}

TEST(TerminalTool, ScreenPresetCreatesAndMovesBetweenTerminalGroups)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetShortcutPreset(terminal::TerminalShortcutPreset::Screen);
	tool.Activate();

	ASSERT_EQ(1u, tool.TabCount());
	const auto first = tool.ActiveTerminalId();
	ASSERT_TRUE(first.has_value());

	const terminal::TerminalPresetKey prefix{ 'A', false, true, false };
	const terminal::TerminalPresetKey newTerminal{ 'C', false, false, false };
	const terminal::TerminalPresetKey nextTerminalBySpace{ VK_SPACE, false, false, false };
	const terminal::TerminalPresetKey nextTerminal{ 'N', false, false, false };
	const terminal::TerminalPresetKey previousTerminal{ 'P', false, false, false };

	ASSERT_TRUE(tool.DispatchShortcutPresetKey(prefix));
	ASSERT_TRUE(tool.DispatchShortcutPresetKey(newTerminal));
	ASSERT_EQ(2u, tool.TabCount());
	const auto second = tool.ActiveTerminalId();
	ASSERT_TRUE(second.has_value());
	EXPECT_NE(*first, *second);

	ASSERT_TRUE(tool.DispatchShortcutPresetKey(prefix));
	ASSERT_TRUE(tool.DispatchShortcutPresetKey(previousTerminal));
	EXPECT_EQ(first, tool.ActiveTerminalId());

	ASSERT_TRUE(tool.DispatchShortcutPresetKey(prefix));
	ASSERT_TRUE(tool.DispatchShortcutPresetKey(nextTerminalBySpace));
	EXPECT_EQ(second, tool.ActiveTerminalId());

	ASSERT_TRUE(tool.DispatchShortcutPresetKey(prefix));
	ASSERT_TRUE(tool.DispatchShortcutPresetKey(nextTerminal));
	EXPECT_EQ(first, tool.ActiveTerminalId());

	ASSERT_TRUE(tool.DispatchShortcutPresetKey(prefix));
	ASSERT_TRUE(tool.DispatchShortcutPresetKey(previousTerminal));
	EXPECT_EQ(second, tool.ActiveTerminalId());

	tool.Close();
}

TEST(TerminalTool, DefersRendererUntilItsFirstNonEmptyLayout)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);

	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	EXPECT_FALSE(tool.HasCreatedRenderer());

	const RECT collapsed{};
	tool.Layout(collapsed, 96);
	EXPECT_FALSE(tool.HasCreatedRenderer());

	const RECT visible{ 0, 0, 480, 240 };
	tool.Layout(visible, 96);
	EXPECT_TRUE(tool.HasCreatedRenderer());

	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, RendererSizeInvalidatesBeforeItReceivesFocus)
{
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalWnd renderer;
	ASSERT_TRUE(renderer.Create(parent, ::GetModuleHandleW(nullptr)));
	terminal::TerminalModel model(80, 24);
	renderer.SetModel(&model);

	const RECT visible{ 0, 0, 480, 240 };
	::SetWindowPos(parent, nullptr, -32000, -32000, 800, 600, SWP_NOACTIVATE | SWP_NOZORDER);
	::ShowWindow(parent, SW_SHOWNOACTIVATE);
	renderer.Layout(visible, 96);
	ASSERT_TRUE(::ValidateRect(renderer.GetHwnd(), nullptr));
	::SendMessageW(renderer.GetHwnd(), WM_SIZE, SIZE_RESTORED, MAKELPARAM(480, 240));
	RECT update{};
	EXPECT_TRUE(::GetUpdateRect(renderer.GetHwnd(), &update, FALSE));
	EXPECT_NE(renderer.GetHwnd(), ::GetFocus());

	renderer.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, RendererSizesPtyFromTheGridInsideTheApportionedPadding)
{
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalWnd renderer;
	ASSERT_TRUE(renderer.Create(parent, ::GetModuleHandleW(nullptr)));

	terminal::TerminalSize observed{};
	renderer.SetResizeSink([&observed](terminal::TerminalSize size) { observed = size; });
	const auto spec = theme::CThemeService::FontSpec(theme::ThemeFontKind::Terminal);
	const auto family = theme::CThemeService::ResolveFontFamily(theme::ThemeFontKind::Terminal);
	// Revisit 96 DPI to exercise recreation as well as first realization. Use
	// enough rows that sizing from the old 1.2-em estimate cannot round to the
	// same row count as the actual font line box.
	for( const unsigned int dpi : { 96U, 120U, 144U, 192U, 240U, 96U } ) {
		SCOPED_TRACE(dpi);
		auto metrics = terminal::CalculateTerminalFontMetrics(spec.pointSize, dpi);
		const HDC dc = ::CreateCompatibleDC(nullptr);
		EXPECT_NE(nullptr, dc);
		if( dc == nullptr ) continue;
		for( const int weight : { spec.weight, static_cast<int>(FW_BOLD) } ) {
			const HFONT font = ::CreateFontW(-metrics.fontPixelHeight, 0, 0, 0, weight,
				FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
				CLEARTYPE_NATURAL_QUALITY, FIXED_PITCH | FF_MODERN, family);
			EXPECT_NE(nullptr, font);
			if( font == nullptr ) continue;
			const auto previous = ::SelectObject(dc, font);
			TEXTMETRICW measured{};
			EXPECT_TRUE(::GetTextMetricsW(dc, &measured));
			metrics.cellHeight = std::max(metrics.cellHeight,
				static_cast<int>(measured.tmAscent + measured.tmDescent));
			::SelectObject(dc, previous);
			::DeleteObject(font);
		}
		::DeleteDC(dc);
		const auto geometry = terminal::TerminalViewportGeometry::FromDpi(dpi);
		constexpr std::uint16_t expectedColumns = 10;
		constexpr std::uint16_t expectedRows = 20;
		const RECT bounds{ 0, 0,
			geometry.GridOriginX() + metrics.cellWidth * expectedColumns + geometry.padding,
			geometry.GridOriginY() + metrics.cellHeight * expectedRows + geometry.padding };

		renderer.Layout(bounds, dpi);
		EXPECT_EQ(expectedColumns, observed.columns);
		EXPECT_EQ(expectedRows, observed.rows);
		EXPECT_EQ(observed.columns, renderer.GetTerminalSize().columns);
		EXPECT_EQ(observed.rows, renderer.GetTerminalSize().rows);
	}

	renderer.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, PrintableKeyDownIsClaimedAndStillBecomesACharMessage)
{
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalWnd renderer;
	ASSERT_TRUE(renderer.Create(parent, ::GetModuleHandleW(nullptr)));
	terminal::SakuraTerminalInputAdapter inputAdapter;
	renderer.SetInputAdapter(&inputAdapter);
	std::string received;
	renderer.SetInputSink([&received](std::span<const std::uint8_t> bytes) {
		received.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		return terminal::TerminalQueueInputResult::Accepted;
	});

	// Empty the thread queue so the pump below can only observe what this key
	// produced.
	MSG stale{};
	while( ::PeekMessageW(&stale, nullptr, 0, 0, PM_REMOVE) ) {}
	// This test directly constructs a MSG instead of retrieving it from the
	// thread queue. Arrange the modifier state after creating the HWND and
	// draining its queue so a later physical-key synchronization cannot turn the
	// synthetic printable key into a VT command.
	ScopedNeutralKeyboardState keyboardState;
	ASSERT_TRUE(keyboardState.Applied());

	// TranslateMessage needs the real scan code to produce a WM_CHAR.
	const LPARAM keyLParam = static_cast<LPARAM>(1 | (::MapVirtualKeyW('A', MAPVK_VK_TO_VSC) << 16));
	MSG keyDown{ renderer.GetHwnd(), WM_KEYDOWN, static_cast<WPARAM>('A'), keyLParam };
	// The terminal claims the printable key itself.  The frame runs
	// TranslateAccelerator after this hook against the legacy key-assignment
	// table, and a translated accelerator consumes the WM_KEYDOWN so that
	// TranslateMessage never runs and no WM_CHAR is ever produced.
	EXPECT_TRUE(renderer.PreTranslateMessage(keyDown));
	// Claiming it sends nothing by itself: TranslateMessage posts the WM_CHAR to
	// this thread's queue, and the shell bytes appear only once it is dispatched.
	EXPECT_TRUE(received.empty());

	bool sawCharMessage = false;
	MSG queued{};
	while( ::PeekMessageW(&queued, nullptr, 0, 0, PM_REMOVE) ) {
		if( queued.message == WM_CHAR && queued.hwnd == renderer.GetHwnd() ) sawCharMessage = true;
		::DispatchMessageW(&queued);
	}
	EXPECT_TRUE(sawCharMessage);
	EXPECT_EQ("a", received);

	renderer.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, QueueFullInteractiveInputIsRetriedInsteadOfSilentlyDiscarded)
{
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalWnd renderer;
	ASSERT_TRUE(renderer.Create(parent, ::GetModuleHandleW(nullptr)));
	terminal::SakuraTerminalInputAdapter inputAdapter;
	renderer.SetInputAdapter(&inputAdapter);
	std::string received;
	std::atomic<int> calls{};
	renderer.SetInputSink([&](std::span<const std::uint8_t> bytes) {
		if( calls.fetch_add(1) == 0 ) return terminal::TerminalQueueInputResult::QueueFull;
		received.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		return terminal::TerminalQueueInputResult::Accepted;
	});

	::SendMessageW(renderer.GetHwnd(), WM_CHAR, L'x', 1);
	EXPECT_TRUE(received.empty());
	::SendMessageW(renderer.GetHwnd(), WM_TIMER, 0x5345, 0);
	EXPECT_EQ("x", received);
	EXPECT_GE(calls.load(), 2);

	renderer.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, BottomPanelLayoutNeverInvertsContentWhileShrinking)
{
	using workbench::panel::CalculateBottomPanelVerticalLayout;

	const auto collapsed = CalculateBottomPanelVerticalLayout(12, 34, 28);
	EXPECT_EQ(12, collapsed.headerHeight);
	EXPECT_EQ(12, collapsed.contentTop);
	EXPECT_EQ(0, collapsed.contentHeight);
	EXPECT_EQ(0, collapsed.outputSelectorHeight);

	const auto visible = CalculateBottomPanelVerticalLayout(200, 34, 28);
	EXPECT_EQ(34, visible.headerHeight);
	EXPECT_EQ(34, visible.contentTop);
	EXPECT_EQ(166, visible.contentHeight);
	EXPECT_EQ(28, visible.outputSelectorHeight);

	const auto page = workbench::panel::CalculateBottomPanelPageLayout(640, visible);
	EXPECT_EQ(0, page.wrapperBounds.left);
	EXPECT_EQ(34, page.wrapperBounds.top);
	EXPECT_EQ(640, page.wrapperBounds.right);
	EXPECT_EQ(200, page.wrapperBounds.bottom);
	EXPECT_EQ(0, page.contentBounds.left);
	EXPECT_EQ(0, page.contentBounds.top);
	EXPECT_EQ(640, page.contentBounds.right);
	EXPECT_EQ(166, page.contentBounds.bottom);
}

TEST(BottomPanelComposite, OutputViewTitleKeepsUpstreamOrderAndFilterWidth)
{
	using workbench::panel::CalculateOutputViewTitleLayout;
	using workbench::panel::OutputViewTitlePreferredWidth;
	const workbench::panel::OutputViewTitleMetrics metrics{
		.actionWidth = 28, .actionCount = 3, .selectorWidth = 200, .selectorGap = 4,
		.filterMinimumWidth = 150, .filterMaximumWidth = 200, .filterMargin = 10 };
	EXPECT_EQ(84 + 4 + 200 + 10 + 200, OutputViewTitlePreferredWidth(metrics, true));
	EXPECT_EQ(84 + 4 + 200, OutputViewTitlePreferredWidth(metrics, false));

	// Wide enough: [filter 200][10][selector 200][4][3 actions], right-aligned.
	const auto wide = CalculateOutputViewTitleLayout(100, 1000, metrics, true);
	EXPECT_EQ(916, wide.actionsLeft);
	EXPECT_EQ(200, wide.selectorWidth);
	EXPECT_EQ(712, wide.selectorLeft);
	EXPECT_EQ(200, wide.filterWidth);
	EXPECT_EQ(502, wide.filterLeft);
	EXPECT_LT(wide.filterLeft + wide.filterWidth, wide.selectorLeft);

	// Focused: the filter takes its 400px maximum when there is room.
	auto focusedMetrics = metrics;
	focusedMetrics.filterMaximumWidth = 400;
	const auto focused = CalculateOutputViewTitleLayout(100, 1000, focusedMetrics, true);
	EXPECT_EQ(400, focused.filterWidth);
	EXPECT_EQ(302, focused.filterLeft);

	// Narrow: the filter shrinks to the room left, and below its minimum it is hidden.
	const auto narrow = CalculateOutputViewTitleLayout(0, 450, metrics, true);
	EXPECT_EQ(181, narrow.selectorWidth);
	EXPECT_EQ(171, narrow.filterWidth);
	EXPECT_EQ(0, narrow.filterLeft);
	const auto hidden = CalculateOutputViewTitleLayout(0, 400, metrics, true);
	EXPECT_EQ(156, hidden.selectorWidth);
	EXPECT_EQ(0, hidden.filterWidth);

	// The filter in the body row leaves the title without it.
	const auto body = CalculateOutputViewTitleLayout(100, 1000, metrics, false);
	EXPECT_EQ(0, body.filterWidth);
	EXPECT_EQ(712, body.selectorLeft);

	// An inverted region never yields a negative width.
	const auto inverted = CalculateOutputViewTitleLayout(500, 100, metrics, true);
	EXPECT_EQ(0, inverted.filterWidth);
	EXPECT_EQ(0, inverted.selectorWidth);
}

TEST(BottomPanelComposite, UsesCanonicalContainerIdsAndKeepsUserRequestsSeparateFromApply)
{
	using namespace workbench::panel;

	// These values come from WorkbenchIds, the repository's one accepted copy of
	// the upstream VS Code ViewContainer IDs. Terminal is deliberately `terminal`.
	EXPECT_EQ(std::string_view("terminal"), containerIds::Terminal);
	EXPECT_EQ(std::string_view("workbench.panel.markers"), containerIds::Problems);
	EXPECT_EQ(std::string_view("workbench.panel.output"), containerIds::Output);
	EXPECT_EQ(std::string_view("~remote.forwardedPortsContainer"), containerIds::Ports);
	EXPECT_EQ(std::string_view("workbench.panel.repl"), containerIds::DebugConsole);
	EXPECT_EQ(EBottomPanelContainerSupport::Supported,
		ClassifyBottomPanelContainer(containerIds::Terminal));
	EXPECT_EQ(EBottomPanelContainerSupport::Supported,
		ClassifyBottomPanelContainer(containerIds::Problems));
	EXPECT_EQ(EBottomPanelContainerSupport::Supported,
		ClassifyBottomPanelContainer(containerIds::Output));
	EXPECT_EQ(EBottomPanelContainerSupport::Unsupported,
		ClassifyBottomPanelContainer(containerIds::Ports));
	EXPECT_EQ(EBottomPanelContainerSupport::Unsupported,
		ClassifyBottomPanelContainer(containerIds::DebugConsole));
	EXPECT_EQ(EBottomPanelContainerSupport::Invalid,
		ClassifyBottomPanelContainer("workbench.panel.unknown"));

	CBottomPanelTool panel;
	EXPECT_EQ(containerIds::Terminal, panel.ActiveContainerId());
	EXPECT_FALSE(panel.AttachedContainerId().has_value());
	ASSERT_NE(nullptr, panel.Terminal());
	EXPECT_EQ(0u, panel.Terminal()->TabCount());

	int callbackCalls = 0;
	std::string_view lastRequested;
	panel.SetContainerSelectionCallback([&](const std::string_view containerId) {
		++callbackCalls;
		lastRequested = containerId;
		return true;
	});
	EXPECT_TRUE(panel.RequestContainerSelection(containerIds::Problems));
	EXPECT_EQ(1, callbackCalls);
	EXPECT_EQ(containerIds::Problems, lastRequested);
	// Accepted user intent does not optimistically apply selection or focus.
	EXPECT_EQ(containerIds::Terminal, panel.ActiveContainerId());
	EXPECT_EQ(0u, panel.Terminal()->TabCount());

	EXPECT_TRUE(panel.ApplyActiveContainer(containerIds::Problems));
	EXPECT_EQ(1, callbackCalls);
	EXPECT_EQ(containerIds::Problems, panel.ActiveContainerId());
	// A repeated valid user request is still delivered exactly once.
	EXPECT_TRUE(panel.RequestContainerSelection(containerIds::Problems));
	EXPECT_EQ(2, callbackCalls);
	panel.SetContainerSelectionCallback([&](const std::string_view containerId) {
		++callbackCalls;
		lastRequested = containerId;
		return false;
	});
	EXPECT_FALSE(panel.RequestContainerSelection(containerIds::Output));
	EXPECT_EQ(3, callbackCalls);
	EXPECT_EQ(containerIds::Output, lastRequested);
	EXPECT_EQ(containerIds::Problems, panel.ActiveContainerId());

	EXPECT_FALSE(panel.RequestContainerSelection(containerIds::Ports));
	EXPECT_FALSE(panel.RequestContainerSelection(containerIds::DebugConsole));
	EXPECT_FALSE(panel.RequestContainerSelection("workbench.panel.unknown"));
	EXPECT_FALSE(panel.ApplyActiveContainer(containerIds::Ports));
	EXPECT_FALSE(panel.ApplyActiveContainer("workbench.panel.unknown"));
	EXPECT_EQ(3, callbackCalls);
	EXPECT_EQ(containerIds::Problems, panel.ActiveContainerId());
	EXPECT_FALSE(panel.AttachedContainerId().has_value());
	EXPECT_EQ(0u, panel.Terminal()->TabCount());

	panel.Close();
}

TEST(BottomPanelComposite, DebugAndConnectedPortsFollowCommittedSelectionAndDetachWithoutClosing)
{
	using namespace workbench::panel;
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	debug::runtime::LocalDebugService service;
	debug::window::DebugWorkbenchTool console(service, debug::window::DebugSurface::Console);
	workbench::ports::CPortsTool ports;
	CBottomPanelTool panel(harness.Dependencies());
	panel.SetAuxiliaryTools(&console, &ports);
	ASSERT_TRUE(panel.Create(parent));
	panel.Layout({ 0, 0, 900, 320 }, 96);
	const HWND bar = ::FindWindowExW(parent, nullptr, L"SakuraBottomPanel", nullptr);
	ASSERT_NE(nullptr, bar);
	const auto visible = [](HWND window) {
		return window && (::GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE) != 0;
	};
	const HWND consoleTab = ::GetDlgItem(bar, 103);
	const HWND portsTab = ::GetDlgItem(bar, 104);
	ASSERT_NE(nullptr, portsTab);
	ASSERT_TRUE(visible(consoleTab));
	EXPECT_FALSE(visible(portsTab));
	panel.SetPortsAvailable(true);
	EXPECT_FALSE(panel.SupportsContainer(containerIds::Ports));
	EXPECT_FALSE(panel.RequestTabSelection(BottomPanelTab::Ports));
	EXPECT_EQ(nullptr, console.GetHwnd());
	EXPECT_EQ(nullptr, ports.GetHwnd());

	std::optional<BottomPanelTab> request;
	panel.SetTabSelectionCallback([&](BottomPanelTab tab) {
		request = tab;
		return true;
	});
	::SendMessageW(consoleTab, BM_CLICK, 0, 0);
	EXPECT_EQ(BottomPanelTab::DebugConsole, request);
	EXPECT_EQ(BottomPanelTab::Terminal, panel.ActiveTab());
	ASSERT_TRUE(panel.ApplyActiveContainer(containerIds::DebugConsole));
	ASSERT_EQ(EBottomPanelPageAttachStatus::Attached, panel.AttachActivePage());
	const HWND consolePage = console.GetHwnd();
	ASSERT_TRUE(visible(consolePage));
	EXPECT_EQ(bar, ::GetParent(consolePage));
	EXPECT_EQ(BottomPanelTab::DebugConsole, panel.ActiveTab());
	EXPECT_FALSE(visible(panel.Terminal()->GetHwnd()));

	const auto portBinding = BoundTerminalWorkspace();
	ASSERT_TRUE(ports.SetConnection({ .transport = workbench::ports::PortConnection::Transport::Wsl,
		.target = portBinding.options.target, .epoch = portBinding.epoch,
		.identity = remote::BuildRemoteProjectIdentity(portBinding) }));
	panel.SetPortsAvailable(true);
	ASSERT_TRUE(visible(portsTab));
	LONG previous = 0;
	for (int id : { 101, 102, 103, 100, 104 }) {
		RECT bounds{};
		ASSERT_TRUE(::GetWindowRect(::GetDlgItem(bar, id), &bounds));
		::MapWindowPoints(nullptr, bar, reinterpret_cast<POINT*>(&bounds), 2);
		EXPECT_EQ(previous, bounds.left);
		EXPECT_GT(bounds.right, bounds.left);
		previous = bounds.right;
	}
	::SendMessageW(portsTab, BM_CLICK, 0, 0);
	EXPECT_EQ(BottomPanelTab::Ports, request);
	EXPECT_EQ(BottomPanelTab::DebugConsole, panel.ActiveTab());
	ASSERT_TRUE(panel.ApplyActiveContainer(containerIds::Ports));
	ASSERT_EQ(EBottomPanelPageAttachStatus::Attached, panel.AttachActivePage());
	EXPECT_FALSE(visible(consolePage));
	const HWND portsPage = ports.GetHwnd();
	ASSERT_TRUE(visible(portsPage));
	ASSERT_EQ(EBottomPanelPageDetachStatus::Detached, panel.DetachActivePage());
	EXPECT_TRUE(ports.IsConnected());
	EXPECT_FALSE(visible(portsPage));
	ASSERT_EQ(EBottomPanelPageAttachStatus::Attached, panel.AttachActivePage());
	EXPECT_EQ(portsPage, ports.GetHwnd());
	ports.Disconnect();
	panel.SetPortsAvailable(false);
	EXPECT_FALSE(visible(portsPage));
	EXPECT_FALSE(visible(portsTab));
	EXPECT_FALSE(panel.AttachedContainerId());
	EXPECT_EQ(EBottomPanelPageAttachStatus::Failed, panel.AttachActivePage());
	EXPECT_EQ(BottomPanelTab::Ports, panel.ActiveTab());
	ASSERT_TRUE(panel.ApplyActiveContainer(containerIds::DebugConsole));
	ASSERT_EQ(EBottomPanelPageAttachStatus::Attached, panel.AttachActivePage());
	panel.RefreshStrings();
	panel.Layout({ 0, 0, 420, 200 }, 144);
	EXPECT_EQ(consolePage, console.GetHwnd());
	EXPECT_TRUE(visible(consolePage));
	EXPECT_TRUE(harness.backends.empty());
	panel.Close();
	EXPECT_FALSE(::IsWindow(portsPage));
	EXPECT_FALSE(::IsWindow(consolePage));
	::DestroyWindow(parent);
}

TEST(BottomPanelComposite, DoubleClickOnPaintedProblemTextOpensTheExactResourceAndPosition)
{
	using namespace workbench::panel;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	CBottomPanelTool panel;
	ASSERT_TRUE(panel.Create(parent));
	panel.Layout({ 0, 0, 640, 320 }, 96);
	const workbench::win32::ProblemsPanelEntry expected{
		L"vscode-remote://wsl+Test/home/app/source/Case.c", { 1, 2, 1, 8 },
		workbench::win32::EProblemsPanelSeverity::Error, L"senext-build-failure", L"gcc" };
	std::vector<workbench::win32::ProblemsPanelEntry> opened;
	panel.SetProblemActivationCallback([&](const auto& entry) { opened.push_back(entry); });
	panel.SetProblemsSnapshot({ .revision = 1, .entries = { expected } });
	ASSERT_TRUE(panel.ApplyActiveContainer(containerIds::Problems));
	const HWND bar = ::FindWindowExW(parent, nullptr, L"SakuraBottomPanel", nullptr);
	ASSERT_NE(nullptr, bar);
	const HWND tree = ::FindWindowExW(bar, nullptr, WC_TREEVIEWW, nullptr);
	ASSERT_NE(nullptr, tree);
	const auto group = TreeView_GetRoot(tree);
	ASSERT_NE(nullptr, group);
	const auto marker = TreeView_GetChild(tree, group);
	ASSERT_NE(nullptr, marker);
	RECT row{};
	ASSERT_TRUE(TreeView_GetItemRect(tree, marker, &row, FALSE));
	ASSERT_TRUE(TreeView_SelectItem(tree, group));
	const auto point = MAKELPARAM(99, (row.top + row.bottom) / 2);
	::PostMessageW(tree, WM_LBUTTONDOWN, MK_LBUTTON, point);
	::PostMessageW(tree, WM_LBUTTONUP, 0, point);
	::PostMessageW(tree, WM_LBUTTONDBLCLK, MK_LBUTTON, point);
	::PostMessageW(tree, WM_LBUTTONUP, 0, point);
	MSG mouse{};
	while (::PeekMessageW(&mouse, tree, WM_MOUSEFIRST, WM_MOUSELAST, PM_REMOVE)) ::DispatchMessageW(&mouse);
	EXPECT_EQ(marker, TreeView_GetSelection(tree));
	EXPECT_EQ(std::vector{ expected }, opened);
	panel.Close();
	::DestroyWindow(parent);
}

TEST(BottomPanelComposite, DetachSwitchAndMessageRoutingPreserveTerminalUntilExplicitClose)
{
	using namespace workbench::panel;

	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	const HWND focusOwner = ::CreateWindowExW(0, L"STATIC", L"focus owner",
		WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 40, 20, parent, nullptr,
		::GetModuleHandleW(nullptr), nullptr);
	ASSERT_NE(nullptr, focusOwner);
	::ShowWindow(parent, SW_SHOWNOACTIVATE);

	CBottomPanelTool panel(harness.Dependencies());
	ASSERT_TRUE(panel.Create(parent));
	panel.Layout({ 0, 0, 640, 320 }, 96);
	workbench::win32::ProblemsPanelSnapshot problems;
	problems.revision = 3;
	problems.entries.push_back({ L"file:///C:/workspace/main.cpp", { 1, 2, 1, 8 },
		workbench::win32::EProblemsPanelSeverity::Error, L"error", L"compiler", L"main.cpp:2:3" });
	panel.SetProblemsSnapshot(std::move(problems));
	workbench::win32::OutputPanelSnapshot output;
	output.revision = 4;
	output.activeChannelId = "git";
	output.channels.push_back({ .channelId = "git", .label = L"Git",
		.projectedText = L"git status", .visible = true, .lastShowPreservedFocus = true });
	panel.SetOutputSnapshot(std::move(output));
	ASSERT_EQ(std::optional<std::string>("git"), panel.SelectedOutputChannelId());
	ASSERT_EQ(std::optional<std::string_view>(containerIds::Terminal),
		panel.AttachedContainerId());
	panel.Activate();
	ASSERT_EQ(1u, harness.backends.size());
	ASSERT_EQ(1u, panel.Terminal()->TabCount());

	ScopedNeutralKeyboardState keyboard;
	ASSERT_TRUE(keyboard.Applied());
	ASSERT_TRUE(keyboard.SetDown(VK_CONTROL));
	ASSERT_TRUE(keyboard.SetDown(VK_SHIFT));
	MSG split{};
	split.hwnd = panel.Terminal()->GetHwnd();
	split.message = WM_KEYDOWN;
	split.wParam = '5';
	EXPECT_TRUE(panel.PreTranslateMessage(split));
	ASSERT_EQ(2u, harness.backends.size());
	EXPECT_EQ(2u, panel.Terminal()->TabCount());

	::SetFocus(focusOwner);
	ASSERT_EQ(focusOwner, ::GetFocus());
	EXPECT_FALSE(panel.RequestContainerSelection(containerIds::Ports));
	EXPECT_FALSE(panel.ApplyActiveContainer(containerIds::DebugConsole));
	EXPECT_FALSE(panel.RequestContainerSelection("workbench.panel.unknown"));
	EXPECT_EQ(containerIds::Terminal, panel.ActiveContainerId());
	EXPECT_EQ(focusOwner, ::GetFocus());
	EXPECT_EQ(0, harness.backends[0]->closeCalls.load());
	EXPECT_EQ(0, harness.backends[1]->closeCalls.load());
	EXPECT_TRUE(panel.ApplyActiveContainer(containerIds::Problems));
	EXPECT_EQ(focusOwner, ::GetFocus());
	EXPECT_FALSE(panel.PreTranslateMessage(split));
	EXPECT_EQ(2u, harness.backends.size());
	EXPECT_EQ(0, harness.backends[0]->closeCalls.load());
	EXPECT_EQ(0, harness.backends[1]->closeCalls.load());

	EXPECT_EQ(EBottomPanelPageDetachStatus::Detached, panel.DetachActivePage());
	EXPECT_EQ(EBottomPanelPageDetachStatus::AlreadyDetached, panel.DetachActivePage());
	EXPECT_FALSE(panel.AttachedContainerId().has_value());
	panel.Activate();
	EXPECT_EQ(focusOwner, ::GetFocus());
	EXPECT_EQ(0, harness.backends[0]->closeCalls.load());
	EXPECT_EQ(0, harness.backends[1]->closeCalls.load());

	EXPECT_EQ(EBottomPanelPageAttachStatus::Attached, panel.AttachActivePage());
	EXPECT_EQ(EBottomPanelPageAttachStatus::AlreadyAttached, panel.AttachActivePage());
	ASSERT_EQ(std::optional<std::string_view>(containerIds::Problems),
		panel.AttachedContainerId());
	panel.Activate();
	EXPECT_NE(focusOwner, ::GetFocus());

	EXPECT_TRUE(panel.ApplyActiveContainer(containerIds::Output));
	EXPECT_EQ(containerIds::Output, panel.ActiveContainerId());
	EXPECT_TRUE(panel.ApplyActiveContainer(containerIds::Terminal));
	EXPECT_EQ(containerIds::Terminal, panel.ActiveContainerId());
	EXPECT_EQ(0, harness.backends[0]->closeCalls.load());
	EXPECT_EQ(0, harness.backends[1]->closeCalls.load());

	EXPECT_EQ(EBottomPanelPageDetachStatus::Detached, panel.DetachActivePage());
	EXPECT_FALSE(panel.PreTranslateMessage(split));
	EXPECT_EQ(2u, harness.backends.size());
	EXPECT_EQ(EBottomPanelPageAttachStatus::Attached, panel.AttachActivePage());
	EXPECT_TRUE(panel.PreTranslateMessage(split));
	ASSERT_EQ(3u, harness.backends.size());
	EXPECT_EQ(3u, panel.Terminal()->TabCount());

	panel.Close();
	panel.Close();
	for (const auto& backend : harness.backends) {
		EXPECT_TRUE(WaitUntil([&] { return backend->closeCalls.load() == 1; }));
		EXPECT_EQ(1, backend->closeCalls.load());
	}
	EXPECT_EQ(EBottomPanelPageAttachStatus::Closed, panel.AttachActivePage());
	EXPECT_EQ(EBottomPanelPageDetachStatus::Closed, panel.DetachActivePage());
	::DestroyWindow(parent);
}

TEST(BottomPanelComposite, OutputKeepsOneRuleAndCentersTheChannelWithinTheHeader)
{
	using namespace workbench::panel;
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	CBottomPanelTool panel(harness.Dependencies());
	ASSERT_TRUE(panel.Create(parent));
	ASSERT_TRUE(panel.ApplyActiveContainer(containerIds::Output));
	ASSERT_EQ(EBottomPanelPageAttachStatus::Attached, panel.AttachActivePage());
	const auto window = ::FindWindowExW(parent, nullptr, L"SakuraBottomPanel", nullptr);
	ASSERT_NE(nullptr, window);
	const auto body = ::FindWindowExW(window, nullptr, MSFTEDIT_CLASS, nullptr);
	const auto selector = ::FindWindowExW(window, nullptr, L"COMBOBOX", nullptr);
	ASSERT_NE(nullptr, body);
	ASSERT_NE(nullptr, selector);
	// Simulate both native theme passes after the control has been created.
	::SetWindowLongW(body, GWL_STYLE, ::GetWindowLongW(body, GWL_STYLE) | WS_BORDER);
	::SetWindowLongW(body, GWL_EXSTYLE, ::GetWindowLongW(body, GWL_EXSTYLE) | WS_EX_CLIENTEDGE);
	EXPECT_EQ(0L, ::GetWindowLongW(body, GWL_STYLE) & WS_BORDER);
	EXPECT_EQ(0L, ::GetWindowLongW(body, GWL_EXSTYLE) & WS_EX_CLIENTEDGE);
	for (const auto dpi : { 96U, 144U, 192U, 96U }) {
		panel.Layout({ 0, 0, 2600, 640 }, dpi);
		RECT panelRect{}, field{}, content{};
		::GetWindowRect(window, &panelRect);
		::GetWindowRect(selector, &field);
		::GetWindowRect(body, &content);
		EXPECT_GT(field.right, field.left);
		EXPECT_GT(field.top, panelRect.top);
		EXPECT_LT(field.bottom, content.top);
		EXPECT_NEAR(field.top - panelRect.top, content.top - field.bottom, 1);
	}
	panel.Close();
	::DestroyWindow(parent);
}

TEST(BottomPanelComposite, FilterKeepsItsEditAndFocusWhenTheTitleRunsOutOfRoom)
{
	using namespace workbench::panel;
	ToolHarness harness;
	const auto parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	debug::runtime::LocalDebugService service;
	debug::window::DebugWorkbenchTool console(service, debug::window::DebugSurface::Console);
	CBottomPanelTool panel(harness.Dependencies());
	panel.SetAuxiliaryTools(&console, nullptr);
	ASSERT_TRUE(panel.Create(parent));
	panel.SetPanelActions({ .closePanel = [] {}, .toggleMaximize = [] {} });
	const auto window = ::FindWindowExW(parent, nullptr, L"SakuraBottomPanel", nullptr);
	ASSERT_NE(nullptr, window);
	for (const auto id : { containerIds::Output, containerIds::Problems }) {
		const bool output = id == containerIds::Output;
		ASSERT_TRUE(panel.ApplyActiveContainer(id));
		ASSERT_EQ(EBottomPanelPageAttachStatus::Attached, panel.AttachActivePage());
		const auto edit = ::GetDlgItem(window, output ? 116 : 110);
		ASSERT_NE(nullptr, edit);
		for (const unsigned int dpi : { 96U, 144U, 192U }) {
			const auto layout = [&](int width) {
				panel.Layout({ 0, 0, ::MulDiv(width, dpi, 96), ::MulDiv(320, dpi, 96) }, dpi);
			};
			layout(1300);
			::SetFocus(edit);
			::SetWindowTextW(edit, L"keep");
			::SendMessageW(edit, EM_SETSEL, 1, 3);
			for (const int width : { 1300, 840, 600, 580, 480, 400, 580, 840, 1300 }) {
				SCOPED_TRACE(::testing::Message() << id << " width " << width << " dpi " << dpi);
				layout(width);
				RECT field{}, panelRect{};
				::GetWindowRect(edit, &field);
				::GetWindowRect(window, &panelRect);
				EXPECT_TRUE(::GetWindowLongPtrW(edit, GWL_STYLE) & WS_VISIBLE);
				EXPECT_GT(field.right - field.left, ::MulDiv(100, dpi, 96));
				EXPECT_GE(field.left, panelRect.left);
				EXPECT_LE(field.right, panelRect.right);
				const int header = ::MulDiv(34, dpi, 96);
				if (width == 1300) EXPECT_LE(field.bottom - panelRect.top, header);
				if (width <= 600 || (width == 840 && output)) EXPECT_GE(field.top - panelRect.top, header);
				EXPECT_EQ(edit, ::GetFocus());
				EXPECT_EQ(MAKELONG(1, 3), ::SendMessageW(edit, EM_GETSEL, 0, 0));
				wchar_t text[16]{};
				::GetWindowTextW(edit, text, _countof(text));
				EXPECT_STREQ(L"keep", text);
			}
		}
	}
	panel.Close();
	::DestroyWindow(parent);
}

TEST(BottomPanelComposite, OutputBodyBackgroundFollowsThePanelRoleNotTheSystemWindowColor)
{
	using namespace workbench::panel;

	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);

	CBottomPanelTool panel(harness.Dependencies());
	ASSERT_TRUE(panel.Create(parent));
	panel.Layout({ 0, 0, 640, 320 }, 96);

	const HWND panelWindow = ::FindWindowExW(parent, nullptr, L"SakuraBottomPanel", nullptr);
	ASSERT_NE(nullptr, panelWindow);
	// The Output page's plain-text Rich Edit; the plain-EDIT fallback keeps its
	// own WM_CTLCOLOREDIT/WM_CTLCOLORSTATIC path and is not the surface checked here.
	const HWND outputText = ::FindWindowExW(panelWindow, nullptr, MSFTEDIT_CLASS, nullptr);
	ASSERT_NE(nullptr, outputText);

	// EM_SETBKGNDCOLOR's return value is the background the control actually
	// paints behind the text area, so reading it back with a sentinel answers
	// "what is behind the empty body" rather than "what the palette asked for".
	// With the system-color flag set, the stored value is COLOR_WINDOW's
	// resolved COLORREF and the body goes white regardless of the palette.
	const auto appliedBackground = [&panel, outputText](const theme::ThemePalette& palette) {
		panel.SetPalette(palette);
		return static_cast<COLORREF>(::SendMessageW(outputText, EM_SETBKGNDCOLOR, 0, RGB(0x12, 0x34, 0x56)));
	};

	EXPECT_EQ(theme::CThemeService::PaletteFor(theme::ThemeMode::Dark).bottomPanel.ToColorRef(),
		appliedBackground(theme::CThemeService::PaletteFor(theme::ThemeMode::Dark)));
	EXPECT_EQ(theme::CThemeService::PaletteFor(theme::ThemeMode::Light).bottomPanel.ToColorRef(),
		appliedBackground(theme::CThemeService::PaletteFor(theme::ThemeMode::Light)));
	EXPECT_EQ(theme::CThemeService::HighContrastPalette().bottomPanel.ToColorRef(),
		appliedBackground(theme::CThemeService::HighContrastPalette()));

	panel.Close();
	::DestroyWindow(parent);
}

TEST(BottomPanelComposite, OutputBodyTextKeepsThePaletteColorAcrossAFontChange)
{
	using namespace workbench::panel;

	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);

	CBottomPanelTool panel(harness.Dependencies());
	ASSERT_TRUE(panel.Create(parent));
	const HWND panelWindow = ::FindWindowExW(parent, nullptr, L"SakuraBottomPanel", nullptr);
	ASSERT_NE(nullptr, panelWindow);
	const HWND outputText = ::FindWindowExW(panelWindow, nullptr, MSFTEDIT_CLASS, nullptr);
	ASSERT_NE(nullptr, outputText);

	const auto palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	panel.SetPalette(palette);
	workbench::win32::OutputPanelSnapshot snapshot;
	snapshot.revision = 1;
	snapshot.activeChannelId = "git";
	workbench::win32::OutputPanelChannel channel;
	channel.channelId = "git";
	channel.label = L"Git";
	channel.projectedText = L"> git status\r\n> git log\r\n";
	channel.visible = true;
	snapshot.channels.push_back(channel);
	panel.SetOutputSnapshot(snapshot);
	ASSERT_TRUE(panel.ApplyActiveContainer(containerIds::Output));

	// The color every character of the body is painted in, read back from the
	// control itself; the selection is restored so the read changes nothing.
	struct TextColor {
		COLORREF color;
		bool automatic;
	};
	const auto bodyTextColor = [outputText] {
		CHARRANGE saved{};
		::SendMessageW(outputText, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&saved));
		CHARRANGE all{ 0, -1 };
		::SendMessageW(outputText, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&all));
		CHARFORMAT2W format{};
		format.cbSize = sizeof(format);
		::SendMessageW(outputText, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&format));
		::SendMessageW(outputText, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&saved));
		EXPECT_NE(0u, format.dwMask & CFM_COLOR) << "the body holds more than one text color";
		return TextColor{ format.crTextColor, (format.dwEffects & CFE_AUTOCOLOR) != 0 };
	};
	const auto defaultTextColor = [outputText] {
		CHARFORMAT2W format{};
		format.cbSize = sizeof(format);
		::SendMessageW(outputText, EM_GETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&format));
		return TextColor{ format.crTextColor, (format.dwEffects & CFE_AUTOCOLOR) != 0 };
	};
	const auto expectPaletteText = [&](const char* step) {
		const auto body = bodyTextColor();
		EXPECT_FALSE(body.automatic) << step;
		EXPECT_EQ(palette.primaryText.ToColorRef(), body.color) << step;
		const auto initial = defaultTextColor();
		EXPECT_FALSE(initial.automatic) << step;
		EXPECT_EQ(palette.primaryText.ToColorRef(), initial.color) << step;
	};
	ASSERT_GT(::GetWindowTextLengthW(outputText), 0);
	expectPaletteText("before the first layout");

	// The first layout creates the panel font and a DPI change recreates it;
	// each sends WM_SETFONT to the body with no new Output line (#420).
	CHARRANGE caret{ 3, 3 };
	::SendMessageW(outputText, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&caret));
	panel.Layout({ 0, 0, 640, 320 }, 96);
	expectPaletteText("after the first layout");
	panel.Layout({ 0, 0, 640, 320 }, 144);
	expectPaletteText("after a DPI change");
	CHARRANGE after{};
	::SendMessageW(outputText, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&after));
	EXPECT_EQ(caret.cpMin, after.cpMin);
	EXPECT_EQ(caret.cpMax, after.cpMax);

	ASSERT_TRUE(panel.ApplyActiveContainer(containerIds::Terminal));
	ASSERT_TRUE(panel.ApplyActiveContainer(containerIds::Output));
	expectPaletteText("after switching back to Output");

	// The panel host sends its own chrome font to every descendant before each
	// tool layout (CWorkbenchPanelHost::LayoutTool), with no new Output line and
	// no font change the tool itself made. The body's colors must survive a
	// WM_SETFONT from any sender.
	const auto foreignFont = static_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
	ASSERT_NE(nullptr, foreignFont);
	::SendMessageW(outputText, WM_SETFONT, reinterpret_cast<WPARAM>(foreignFont), TRUE);
	expectPaletteText("after another owner's WM_SETFONT");
	panel.Layout({ 0, 0, 640, 320 }, 144);
	expectPaletteText("after the layout that follows it");

	panel.Close();
	::DestroyWindow(parent);
}

TEST(BottomPanelComposite, OutputBodyIsAWrappedEditorSurfaceWithTheUpstreamMargin)
{
	using namespace workbench::panel;

	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);

	CBottomPanelTool panel(harness.Dependencies());
	ASSERT_TRUE(panel.Create(parent));
	const HWND panelWindow = ::FindWindowExW(parent, nullptr, L"SakuraBottomPanel", nullptr);
	ASSERT_NE(nullptr, panelWindow);
	const HWND outputText = ::FindWindowExW(panelWindow, nullptr, MSFTEDIT_CLASS, nullptr);
	ASSERT_NE(nullptr, outputText);

	workbench::win32::OutputPanelSnapshot snapshot;
	snapshot.revision = 1;
	snapshot.activeChannelId = "git";
	workbench::win32::OutputPanelChannel channel;
	channel.channelId = "git";
	channel.label = L"Git";
	channel.projectedText = L"> git " + std::wstring(400, L'x') + L"\r\n";
	channel.visible = true;
	snapshot.channels.push_back(channel);
	panel.SetOutputSnapshot(snapshot);
	ASSERT_TRUE(panel.ApplyActiveContainer(containerIds::Output));
	panel.Layout({ 0, 0, 640, 320 }, 96);

	const auto defaultFace = [outputText] {
		CHARFORMAT2W format{};
		format.cbSize = sizeof(format);
		::SendMessageW(outputText, EM_GETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&format));
		return std::wstring(format.szFaceName);
	};
	const std::wstring editorFace = theme::CThemeService::ResolveFontFamily(theme::ThemeFontKind::Editor);
	const std::wstring chromeFace = theme::CThemeService::ResolveFontFamily(theme::ThemeFontKind::Chrome);
	ASSERT_NE(editorFace, chromeFace);
	EXPECT_EQ(editorFace, defaultFace()) << "the Output view is a read-only editor (#422)";

	// The panel host sends its chrome font to every descendant before each
	// tool layout; the body keeps the editor font.
	const auto foreignFont = static_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
	ASSERT_NE(nullptr, foreignFont);
	::SendMessageW(outputText, WM_SETFONT, reinterpret_cast<WPARAM>(foreignFont), TRUE);
	EXPECT_EQ(editorFace, defaultFace()) << "after another owner's WM_SETFONT";

	// lineDecorationsWidth: 20 puts the text 20 DIP in; wordWrap: 'on' wraps
	// the 400-character line at the window edge.
	RECT formatting{};
	::SendMessageW(outputText, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&formatting));
	EXPECT_GE(formatting.left, 20);
	EXPECT_GT(::SendMessageW(outputText, EM_GETLINECOUNT, 0, 0), 2);

	panel.Layout({ 0, 0, 640, 320 }, 144);
	::SendMessageW(outputText, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&formatting));
	EXPECT_GE(formatting.left, 30) << "the margin follows the DPI";
	EXPECT_EQ(editorFace, defaultFace()) << "after a DPI change";

	panel.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, RendererInvalidatesWhenRestoredFromZeroHeight)
{
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalWnd renderer;
	ASSERT_TRUE(renderer.Create(parent, ::GetModuleHandleW(nullptr)));
	terminal::TerminalModel model(80, 24);
	renderer.SetModel(&model);
	::SetWindowPos(parent, nullptr, -32000, -32000, 800, 600, SWP_NOACTIVATE | SWP_NOZORDER);
	::ShowWindow(parent, SW_SHOWNOACTIVATE);

	renderer.Layout(RECT{ 0, 0, 480, 0 }, 96);
	renderer.Layout(RECT{ 0, 0, 480, 240 }, 96);
	RECT client{};
	ASSERT_TRUE(::GetClientRect(renderer.GetHwnd(), &client));
	EXPECT_EQ(480, client.right - client.left);
	EXPECT_EQ(240, client.bottom - client.top);
	RECT update{};
	EXPECT_TRUE(::GetUpdateRect(renderer.GetHwnd(), &update, FALSE));

	renderer.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, SessionInputResetDropsBackpressuredBytesBeforeRebinding)
{
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalWnd renderer;
	ASSERT_TRUE(renderer.Create(parent, ::GetModuleHandleW(nullptr)));
	std::string received;
	renderer.SetInputSink([](std::span<const std::uint8_t>) {
		return terminal::TerminalQueueInputResult::QueueFull;
	});
	::SendMessageW(renderer.GetHwnd(), WM_CHAR, L'旧', 1);

	renderer.ResetSessionInputState();
	renderer.SetInputSink([&received](std::span<const std::uint8_t> bytes) {
		received.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		return terminal::TerminalQueueInputResult::Accepted;
	});
	::SendMessageW(renderer.GetHwnd(), WM_TIMER, 0x5345, 0);
	EXPECT_TRUE(received.empty());

	renderer.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, ImeCharacterFallbackEncodesCommittedJapaneseAsUtf8Once)
{
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalWnd renderer;
	ASSERT_TRUE(renderer.Create(parent, ::GetModuleHandleW(nullptr)));
	std::string received;
	renderer.SetInputSink([&received](std::span<const std::uint8_t> bytes) {
		received.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		return terminal::TerminalQueueInputResult::Accepted;
	});

	::SendMessageW(renderer.GetHwnd(), WM_IME_CHAR, L'日', 1);
	::SendMessageW(renderer.GetHwnd(), WM_IME_CHAR, L'本', 1);
	EXPECT_EQ(std::string("\xe6\x97\xa5\xe6\x9c\xac", 6), received);

	renderer.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, ImeCompositionCommitsTheCompleteJapaneseResultExactlyOnce)
{
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	int reads = 0;
	terminal::CTerminalWnd renderer([&reads](HWND, std::wstring& result) {
		++reads;
		result = L"日本語";
		return true;
	});
	ASSERT_TRUE(renderer.Create(parent, ::GetModuleHandleW(nullptr)));
	std::string received;
	renderer.SetInputSink([&received](std::span<const std::uint8_t> bytes) {
		received.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		return terminal::TerminalQueueInputResult::Accepted;
	});

	::SendMessageW(renderer.GetHwnd(), WM_IME_COMPOSITION, 0, GCS_RESULTSTR);
	EXPECT_EQ(1, reads);
	EXPECT_EQ(std::string("\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", 9), received);

	renderer.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, VisibleLayoutBeforeActivationUsesViewportSizeForFirstSession)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);

	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	const RECT visible{ 0, 0, 480, 240 };
	tool.Layout(visible, 96);
	ASSERT_TRUE(tool.HasCreatedRenderer());

	tool.Activate();
	ASSERT_EQ(1u, harness.backends.size());
	EXPECT_GT(harness.backends[0]->initialSize.columns, 1);
	EXPECT_GT(harness.backends[0]->initialSize.rows, 1);

	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, RestoredVisiblePanelStartsExactlyOneSessionWithoutTakingFocus)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	const HWND focusOwner = ::CreateWindowExW(0, L"STATIC", L"focus owner", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
		0, 0, 40, 20, parent, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	ASSERT_NE(nullptr, focusOwner);
	::ShowWindow(parent, SW_SHOWNOACTIVATE);
	::SetFocus(focusOwner);
	const HWND focusBefore = ::GetFocus();

	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout({ 0, 30, 480, 240 }, 96);
	ASSERT_TRUE(tool.EnsureSessionStarted());
	EXPECT_EQ(1u, tool.TabCount());
	EXPECT_EQ(1u, harness.backends.size());
	EXPECT_EQ(focusBefore, ::GetFocus());
	EXPECT_TRUE(tool.EnsureSessionStarted());
	EXPECT_EQ(1u, tool.TabCount());
	EXPECT_EQ(1u, harness.backends.size());
	EXPECT_EQ(focusBefore, ::GetFocus());

	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, FirstOutputDrainDoesNotWaitForFrameTimer)
{
	ToolHarness harness;
	harness.scriptedOutput = "\x1b]0;Claude Code\x07";
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);

	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout({ 0, 0, 480, 240 }, 96);
	tool.Activate();
	ASSERT_EQ(1u, harness.backends.size());
	ASSERT_TRUE(WaitUntil([&] {
		return harness.backends[0]->outputOffset.load() == harness.scriptedOutput.size();
	}));

	// Dispatch only application messages. WM_TIMER is deliberately excluded so
	// this fails if the leading output drain is deferred to the 16 ms frame timer.
	MSG message{};
	while( ::PeekMessageW(&message, tool.GetHwnd(), WM_APP, 0xBFFF, PM_REMOVE) ) {
		::TranslateMessage(&message);
		::DispatchMessageW(&message);
	}
	ASSERT_EQ(1u, tool.Tabs().size());
	// This test owns drain latency, not display policy: the raw OSC title is what
	// proves the leading drain ran, and the tab title is resolved elsewhere.
	EXPECT_EQ(L"Claude Code", tool.Tabs().front().sequenceTitle);
	EXPECT_EQ(L"Claude Code", tool.ActiveTerminalTitle());

	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, FirstSessionFailureIsReportedWithoutRemovingTheFailedTab)
{
	ToolHarness harness;
	harness.failStart = true;
	terminal::CTerminalTool tool(harness.Dependencies());

	EXPECT_FALSE(tool.EnsureSessionStarted());
	ASSERT_EQ(1u, tool.TabCount());
	ASSERT_EQ(1u, tool.Tabs().size());
	EXPECT_EQ(terminal::TerminalSessionState::Failed, tool.Tabs().front().state);
	EXPECT_EQ(ERROR_ACCESS_DENIED, tool.Tabs().front().errorCode);
	tool.Close();
}

TEST(TerminalTool, DrainReportsCompletedSynchronizedFrameEvenWhenNextFrameIsOpen)
{
	ToolHarness harness;
	harness.scriptedOutput = "\x1b[?2026hClaude ready\x1b[?2026l\x1b[?2026hnext";
	std::atomic<int> outputNotifications{};
	terminal::TerminalTabManager manager(harness.Dependencies(), [&outputNotifications](const terminal::TerminalTabEvent& event) {
		if( event.kind == terminal::TerminalTabEventKind::OutputAvailable ) ++outputNotifications;
	});
	const auto id = manager.Activate({ 80, 24 }, L"C:\\workspace");
	ASSERT_TRUE(id.has_value());
	for( int attempt = 0; attempt < 100 && outputNotifications.load() == 0; ++attempt ) std::this_thread::sleep_for(2ms);
	ASSERT_GT(outputNotifications.load(), 0);

	const auto drained = manager.DrainOutput(*id);
	EXPECT_TRUE(drained.found);
	EXPECT_TRUE(drained.active);
	EXPECT_TRUE(drained.synchronizedOutputCommitted);
	EXPECT_EQ(harness.scriptedOutput.size(), drained.bytesDrained);
	ASSERT_NE(nullptr, manager.Model(*id));
	EXPECT_TRUE(manager.Model(*id)->Modes().synchronizedOutput);
	manager.Close();
}

TEST(TerminalTool, DrainPublishesScrollbackMutationExactlyOnce)
{
	ToolHarness harness;
	harness.scriptedOutput = "a\r\nb\r\n";
	std::atomic<int> outputNotifications{};
	terminal::TerminalTabManager manager(harness.Dependencies(), [&outputNotifications](const terminal::TerminalTabEvent& event) {
		if( event.kind == terminal::TerminalTabEventKind::OutputAvailable ) ++outputNotifications;
	});
	const auto id = manager.Activate({ 8, 1 }, L"C:\\workspace");
	ASSERT_TRUE(id.has_value());
	ASSERT_TRUE(WaitUntil([&] { return outputNotifications.load() > 0; }));

	const auto first = manager.DrainOutput(*id);
	EXPECT_EQ(2u, first.scrollbackChange.Appended());
	EXPECT_EQ(0u, first.scrollbackChange.Evicted());
	EXPECT_FALSE(first.scrollbackChange.Cleared());
	EXPECT_FALSE(manager.DrainOutput(*id).scrollbackChange.Changed());
	manager.Close();
}

TEST(TerminalTool, AttachAnnouncesOutputThatWasStillUndrainedAtTheDetach)
{
	ToolHarness harness;
	harness.scriptedOutput = "still here\r\n";
	std::atomic<int> outputNotifications{};
	terminal::TerminalTabManager manager(harness.Dependencies(), [&outputNotifications](const terminal::TerminalTabEvent& event) {
		if( event.kind == terminal::TerminalTabEventKind::OutputAvailable ) ++outputNotifications;
	});
	const auto id = manager.Activate({ 80, 24 }, L"C:\\workspace");
	ASSERT_TRUE(id.has_value());
	ASSERT_TRUE(WaitUntil([&] { return outputNotifications.load() > 0; }));
	ASSERT_EQ(1u, harness.backends.size());
	ASSERT_TRUE(WaitUntil([&] { return harness.backends[0]->outputOffset.load() == harness.scriptedOutput.size(); }));

	// Output availability is an edge: the session raises it once for a queued
	// batch and re-arms only when that batch is drained. Leave the batch
	// undrained and detach the projection the way a workspace switch does. The
	// session keeps running with nothing routed to it, so the edge for this
	// batch has already been spent and can never be raised again.
	auto projection = manager.DetachTabs();
	ASSERT_EQ(1u, projection.tabs.size());
	const auto spent = outputNotifications.load();
	EXPECT_FALSE(WaitUntil([&] { return outputNotifications.load() > spent; }, 50ms));

	// Attaching reconciles the level that edge stood for, so the pane is told
	// about the waiting output by the attach itself rather than by an edge that
	// is never coming.
	ASSERT_TRUE(manager.AttachTabs(std::move(projection)).Succeeded());
	EXPECT_EQ(spent + 1, outputNotifications.load());

	const auto drained = manager.DrainOutput(*id);
	EXPECT_TRUE(drained.found);
	EXPECT_EQ(harness.scriptedOutput.size(), drained.bytesDrained);
	manager.Close();
}

TEST(TerminalTool, AppliesScrollbackLimitToExistingFutureAndRestartedModels)
{
	ToolHarness harness;
	terminal::TerminalTabManager manager(harness.Dependencies());
	EXPECT_EQ(terminal::TerminalModel::kDefaultScrollbackLines, manager.ScrollbackLimit());
	EXPECT_TRUE(manager.SetScrollbackLimit(7).empty());

	const auto first = manager.Activate({ 8, 2 }, L"C:\\workspace");
	ASSERT_TRUE(first.has_value());
	auto* firstModel = manager.Model(*first);
	ASSERT_NE(nullptr, firstModel);
	EXPECT_EQ(7u, firstModel->ScrollbackLimit());
	for( int line = 0; line < 5; ++line ) {
		for( const auto character : std::wstring_view(L"line") ) firstModel->Print(character);
		firstModel->ExecuteControl(L'\r');
		firstModel->ExecuteControl(L'\n');
	}
	static_cast<void>(firstModel->ConsumeScrollbackChange());

	const auto changes = manager.SetScrollbackLimit(2);
	ASSERT_EQ(1u, changes.size());
	EXPECT_EQ(*first, changes.front().tabId);
	EXPECT_EQ(2u, firstModel->ScrollbackLimit());
	EXPECT_EQ(2u, firstModel->ScrollbackSize());
	EXPECT_GT(changes.front().change.Evicted(), 0u);

	const auto second = manager.AddTab({ 8, 2 }, L"C:\\workspace");
	ASSERT_TRUE(second.has_value());
	ASSERT_NE(nullptr, manager.Model(*second));
	EXPECT_EQ(2u, manager.Model(*second)->ScrollbackLimit());
	ASSERT_TRUE(manager.RestartTab(*first, { 8, 2 }, L"C:\\workspace"));
	ASSERT_NE(nullptr, manager.Model(*first));
	EXPECT_EQ(2u, manager.Model(*first)->ScrollbackLimit());

	EXPECT_TRUE(manager.SetScrollbackLimit(terminal::TerminalModel::kMaxScrollbackLines + 1).empty());
	EXPECT_EQ(terminal::TerminalModel::kMaxScrollbackLines, manager.ScrollbackLimit());
	manager.Close();
}

//! The OSC title is stored raw. A recognized Agent CLI reaches the visible tab
//! presentation through terminal.integrated.tabs.allowAgentCliTitle, while the
//! stable process/profile identity remains available as its fallback.
TEST(TerminalTool, OscTitleDoesNotReplaceStableHeaderProfileName)
{
	ToolHarness harness;
	harness.scriptedOutput = "\x1b]0;Claude Code\x07";
	std::atomic<int> outputNotifications{};
	terminal::TerminalTabManager manager(harness.Dependencies(), [&outputNotifications](const terminal::TerminalTabEvent& event) {
		if( event.kind == terminal::TerminalTabEventKind::OutputAvailable ) ++outputNotifications;
	});
	const auto id = manager.Activate({ 80, 24 }, L"C:\\workspace");
	ASSERT_TRUE(id.has_value());
	ASSERT_TRUE(WaitUntil([&] { return outputNotifications.load() > 0; }));

	const auto drained = manager.DrainOutput(*id);
	EXPECT_TRUE(drained.sequenceChanged);
	const auto tabs = manager.Snapshot();
	ASSERT_EQ(1u, tabs.size());
	EXPECT_EQ(L"Claude Code", tabs.front().sequenceTitle);
	EXPECT_EQ(L"pwsh", tabs.front().processName);
	EXPECT_EQ(L"pwsh", tabs.front().profileLabel);

	terminal::TerminalTabPresentationContext context;
	context.processName = tabs.front().processName;
	context.sequenceTitle = tabs.front().sequenceTitle;
	context.recognizedAgentCli = terminal::IsRecognizedAgentCliTitle(tabs.front().sequenceTitle);
	EXPECT_EQ(L"Claude Code", terminal::ResolveTerminalTabPresentation({}, context).title);

	terminal::TerminalTabPresentationSettings disallowed;
	disallowed.allowAgentCliTitle = false;
	EXPECT_EQ(L"pwsh", terminal::ResolveTerminalTabPresentation(disallowed, context).title);
	manager.Close();
}

TEST(TerminalTool, DeferredProtocolResponseFinalizesWhenTheSessionStops)
{
	ToolHarness harness;
	harness.scriptedOutput = "\x1b[6n";
	harness.blockWrites = true;
	std::atomic<int> outputNotifications{};
	terminal::TerminalTabManager manager(harness.Dependencies(), [&outputNotifications](const terminal::TerminalTabEvent& event) {
		if( event.kind == terminal::TerminalTabEventKind::OutputAvailable ) ++outputNotifications;
	});
	const auto id = manager.Activate({ 80, 24 }, L"C:\\workspace");
	ASSERT_TRUE(id.has_value());
	ASSERT_EQ(1u, harness.backends.size());
	// The cursor-position request arrives on the reader worker. Draining before
	// the session has queued it parses nothing and generates no reply (#331).
	ASSERT_TRUE(WaitUntil([&] { return outputNotifications.load() > 0; }));
	std::vector<std::uint8_t> fill(terminal::CTerminalSession::kInputLimitBytes, 0x41);
	ASSERT_EQ(terminal::TerminalQueueInputResult::Accepted, manager.QueueInput(*id, fill));
	ASSERT_TRUE(WaitUntil([&] { return harness.backends[0]->writeEntered.load(); }));

	const auto drained = manager.DrainOutput(*id);
	EXPECT_TRUE(drained.protocolInputPending);
	EXPECT_TRUE(manager.HasPendingProtocolInput(*id));
	harness.backends[0]->failWrites.store(true);
	harness.backends[0]->blockWrites.store(false);
	ASSERT_TRUE(WaitUntil([&] { return manager.Snapshot().front().state == terminal::TerminalSessionState::Failed; }));
	EXPECT_EQ(terminal::TerminalQueueInputResult::NotRunning, manager.FlushPendingProtocolInput(*id));
	EXPECT_FALSE(manager.HasPendingProtocolInput(*id));
	manager.Close();
}

TEST(TerminalTool, SupportsAddSelectRestartAndDeleteAcrossTabs)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.Activate();
	const auto first = tool.ActiveTerminalId();
	ASSERT_TRUE(first.has_value());
	const auto second = tool.AddTerminal();
	ASSERT_TRUE(second.has_value());
	EXPECT_EQ(2u, tool.TabCount());
	// New Terminal starts a new group; it must not implicitly split the
	// currently visible terminal.  Splitting is reserved for Split Terminal.
	EXPECT_FALSE(tool.HasTerminalSplit());
	EXPECT_EQ(second, tool.ActiveTerminalId());
	EXPECT_TRUE(tool.SelectTerminal(*first));
	EXPECT_EQ(first, tool.ActiveTerminalId());
	EXPECT_TRUE(tool.RestartTerminal(*first));
	EXPECT_EQ(3u, harness.backends.size());
	EXPECT_TRUE(WaitUntil([&] { return harness.backends[0]->closeCalls.load() == 1; }));
	EXPECT_TRUE(tool.DeleteTerminal(*second));
	EXPECT_EQ(1u, tool.TabCount());
	EXPECT_FALSE(tool.DeleteTerminal(*second));
	tool.Close();
}

// VS Code TerminalGroup removes a focused instance by activating the instance
// now at the same index in that group, or the last one when the removed
// instance was last. Closing a split must never switch to another group just
// because that group's terminal was created earlier.
TEST(TerminalTool, ClosingAFocusedSplitPaneKeepsItsOwnGroupActive)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.Activate();
	const auto first = tool.ActiveTerminalId();
	ASSERT_TRUE(first.has_value());
	const auto otherGroup = tool.AddTerminal();
	ASSERT_TRUE(otherGroup.has_value());
	ASSERT_TRUE(tool.SelectTerminal(*first));

	ASSERT_TRUE(tool.SplitTerminalRight());
	const auto middle = tool.ActiveTerminalId();
	ASSERT_TRUE(tool.SplitTerminalRight());
	const auto last = tool.ActiveTerminalId();
	ASSERT_TRUE(middle.has_value());
	ASSERT_TRUE(last.has_value());

	ASSERT_TRUE(tool.SelectTerminal(*middle));
	EXPECT_TRUE(tool.CloseTerminalSplit());
	EXPECT_EQ(last, tool.ActiveTerminalId());
	EXPECT_TRUE(tool.HasTerminalSplit());

	EXPECT_TRUE(tool.CloseTerminalSplit());
	EXPECT_EQ(first, tool.ActiveTerminalId());
	EXPECT_FALSE(tool.HasTerminalSplit());
	EXPECT_EQ(2u, tool.TabCount());
	tool.Close();
}

TEST(TerminalTool, RestartClearsOldSequenceState)
{
	ToolHarness harness;
	harness.scriptedOutput = "\x1b]0;Old process title\x07";
	std::atomic<int> outputNotifications{};
	auto dependencies = harness.Dependencies();
	auto createSession = std::move(dependencies.createSession);
	std::atomic<std::size_t> sessionIndex{};
	dependencies.createSession = [&harness, createSession = std::move(createSession), &sessionIndex](
		terminal::TerminalSessionCallbacks callbacks) {
		if( sessionIndex.fetch_add(1) == 1 ) {
			const std::lock_guard lock(harness.mutex);
			harness.scriptedOutput.clear();
		}
		return createSession(std::move(callbacks));
	};
	terminal::TerminalTabManager manager(std::move(dependencies), [&outputNotifications](const terminal::TerminalTabEvent& event) {
		if( event.kind == terminal::TerminalTabEventKind::OutputAvailable ) ++outputNotifications;
	});
	const auto id = manager.Activate({ 80, 24 }, L"C:\\workspace");
	ASSERT_TRUE(id.has_value());
	ASSERT_TRUE(WaitUntil([&] { return outputNotifications.load() > 0; }));
	const auto drained = manager.DrainOutput(*id);
	ASSERT_TRUE(drained.sequenceChanged);
	ASSERT_EQ(L"Old process title", manager.Snapshot().front().sequenceTitle);

	ASSERT_TRUE(manager.RestartTab(*id, { 80, 24 }, L"C:\\workspace"));
	const auto restarted = manager.Snapshot();
	ASSERT_EQ(1u, restarted.size());
	EXPECT_EQ(L"", restarted.front().sequenceTitle);
	EXPECT_EQ(2u, harness.backends.size());
	manager.Close();
}

TEST(TerminalTool, SupportsArbitraryFlatSplitGroupsAndClosesTheFocusedPane)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetWorkingDirectory(L"C:\\split workspace");
	tool.Activate();
	const auto left = tool.ActiveTerminalId();
	ASSERT_TRUE(left.has_value());

	ASSERT_TRUE(tool.SplitTerminalRight());
	EXPECT_TRUE(tool.HasTerminalSplit());
	EXPECT_EQ(2u, tool.TabCount());
	EXPECT_EQ(terminal::TerminalPaneOrientation::Horizontal, tool.ActivePaneOrientation());
	EXPECT_NE(left, tool.ActiveTerminalId());
	ASSERT_EQ(2u, harness.backends.size());
	EXPECT_EQ(L"C:\\split workspace", harness.backends[1]->workingDirectory);
	ASSERT_TRUE(tool.SplitTerminalRight());
	EXPECT_TRUE(tool.HasTerminalSplit());
	EXPECT_EQ(3u, tool.TabCount());
	ASSERT_EQ(3u, harness.backends.size());
	EXPECT_EQ(L"C:\\split workspace", harness.backends[2]->workingDirectory);
	ASSERT_TRUE(tool.SplitTerminalDown());
	EXPECT_EQ(4u, tool.TabCount());
	EXPECT_EQ(terminal::TerminalPaneOrientation::Vertical, tool.ActivePaneOrientation());
	ASSERT_EQ(4u, harness.backends.size());

	EXPECT_TRUE(tool.CloseTerminalSplit());
	EXPECT_TRUE(tool.HasTerminalSplit());
	EXPECT_EQ(3u, tool.TabCount());
	EXPECT_TRUE(WaitUntil([&] { return harness.backends[3]->closeCalls.load() == 1; }));
	EXPECT_TRUE(tool.CloseTerminalSplit());
	EXPECT_TRUE(tool.HasTerminalSplit());
	EXPECT_EQ(2u, tool.TabCount());
	EXPECT_TRUE(WaitUntil([&] { return harness.backends[2]->closeCalls.load() == 1; }));
	EXPECT_TRUE(tool.CloseTerminalSplit());
	EXPECT_FALSE(tool.HasTerminalSplit());
	EXPECT_EQ(1u, tool.TabCount());
	tool.Close();
	EXPECT_TRUE(WaitUntil([&] { return harness.backends[0]->closeCalls.load() == 1; }));
}

TEST(TerminalTool, SplitCreatesThreeNativeViewportsAndRightTerminalList)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	const RECT visible{ 0, 0, 900, 320 };
	tool.Layout(visible, 96);
	tool.Activate();
	ASSERT_TRUE(tool.SplitTerminalRight());
	ASSERT_TRUE(tool.SplitTerminalRight());
	EXPECT_EQ(3u, tool.VisiblePaneCount());
	EXPECT_TRUE(tool.HasTerminalTabsList());

	const HWND first = ::FindWindowExW(tool.GetHwnd(), nullptr, L"SakuraNativeTerminalWindow", nullptr);
	ASSERT_NE(nullptr, first);
	const HWND second = ::FindWindowExW(tool.GetHwnd(), first, L"SakuraNativeTerminalWindow", nullptr);
	ASSERT_NE(nullptr, second);
	const HWND third = ::FindWindowExW(tool.GetHwnd(), second, L"SakuraNativeTerminalWindow", nullptr);
	ASSERT_NE(nullptr, third);
	EXPECT_EQ(nullptr, ::FindWindowExW(tool.GetHwnd(), third, L"SakuraNativeTerminalWindow", nullptr));
	RECT firstBefore{};
	RECT secondBefore{};
	RECT thirdBefore{};
	ASSERT_TRUE(::GetWindowRect(first, &firstBefore));
	ASSERT_TRUE(::GetWindowRect(second, &secondBefore));
	ASSERT_TRUE(::GetWindowRect(third, &thirdBefore));
	EXPECT_LT(firstBefore.left, secondBefore.left);
	EXPECT_LT(secondBefore.left, thirdBefore.left);
	EXPECT_LE(firstBefore.right, secondBefore.left);
	EXPECT_LE(secondBefore.right, thirdBefore.left);
	EXPECT_GT(firstBefore.right - firstBefore.left, 200);
	EXPECT_GT(secondBefore.right - secondBefore.left, 200);
	EXPECT_GT(thirdBefore.right - thirdBefore.left, 200);
	EXPECT_EQ(firstBefore.right - firstBefore.left, secondBefore.right - secondBefore.left);
	EXPECT_EQ(secondBefore.right - secondBefore.left, thirdBefore.right - thirdBefore.left);
	const RECT tabs = tool.TerminalTabsBounds();
	EXPECT_LT(tabs.left, tabs.right);
	EXPECT_EQ(120, tabs.right - tabs.left);
	POINT tabsOrigin{ tabs.left, tabs.top };
	::ClientToScreen(tool.GetHwnd(), &tabsOrigin);
	EXPECT_LE(thirdBefore.right, tabsOrigin.x);

	const auto snapshots = tool.Tabs();
	ASSERT_EQ(3u, snapshots.size());
	::SendMessageW(tool.GetHwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
		MAKELPARAM(tabs.left + 4, tabs.top + 8));
	EXPECT_EQ(snapshots.front().id, tool.ActiveTerminalId());

	POINT divider{ firstBefore.right, firstBefore.top + 20 };
	::ScreenToClient(tool.GetHwnd(), &divider);
	::SendMessageW(tool.GetHwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(divider.x + 1, divider.y));
	::SendMessageW(tool.GetHwnd(), WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(divider.x + 80, divider.y));
	::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(divider.x + 80, divider.y));
	RECT firstAfter{};
	ASSERT_TRUE(::GetWindowRect(first, &firstAfter));
	EXPECT_GT(firstAfter.right - firstAfter.left, firstBefore.right - firstBefore.left);

	// A narrow panel still gives every pane the VS Code 80 px minimum while the
	// right list remains at its 120 px default when it fits.
	const RECT narrow{ 0, 0, 420, 320 };
	tool.Layout(narrow, 96);
	RECT firstNarrow{};
	RECT secondNarrow{};
	RECT thirdNarrow{};
	ASSERT_TRUE(::GetWindowRect(first, &firstNarrow));
	ASSERT_TRUE(::GetWindowRect(second, &secondNarrow));
	ASSERT_TRUE(::GetWindowRect(third, &thirdNarrow));
	EXPECT_GE(firstNarrow.right - firstNarrow.left, 80);
	EXPECT_GE(secondNarrow.right - secondNarrow.left, 80);
	EXPECT_GE(thirdNarrow.right - thirdNarrow.left, 80);
	EXPECT_EQ(4, secondNarrow.left - firstNarrow.right);
	EXPECT_EQ(4, thirdNarrow.left - secondNarrow.right);
	EXPECT_EQ(0L, ::GetWindowLongPtrW(first, GWL_STYLE) & WS_VSCROLL);
	EXPECT_EQ(0L, ::GetWindowLongPtrW(second, GWL_STYLE) & WS_VSCROLL);
	EXPECT_EQ(0L, ::GetWindowLongPtrW(third, GWL_STYLE) & WS_VSCROLL);

	EXPECT_TRUE(tool.CloseTerminalSplit());
	EXPECT_EQ(2u, tool.VisiblePaneCount());
	EXPECT_TRUE(tool.HasTerminalTabsList());
	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, SplitDownOnlySplitsTheFocusedPane)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout({ 0, 0, 900, 420 }, 96);
	tool.Activate();
	ASSERT_TRUE(tool.SplitTerminalRight());
	ASSERT_TRUE(tool.SplitTerminalDown());
	EXPECT_EQ(terminal::TerminalPaneOrientation::Vertical, tool.ActivePaneOrientation());

	const HWND first = ::FindWindowExW(tool.GetHwnd(), nullptr, L"SakuraNativeTerminalWindow", nullptr);
	ASSERT_NE(nullptr, first);
	const HWND second = ::FindWindowExW(tool.GetHwnd(), first, L"SakuraNativeTerminalWindow", nullptr);
	ASSERT_NE(nullptr, second);
	const HWND third = ::FindWindowExW(tool.GetHwnd(), second, L"SakuraNativeTerminalWindow", nullptr);
	ASSERT_NE(nullptr, third);
	RECT firstRect{};
	RECT secondRect{};
	RECT thirdRect{};
	ASSERT_TRUE(::GetWindowRect(first, &firstRect));
	ASSERT_TRUE(::GetWindowRect(second, &secondRect));
	ASSERT_TRUE(::GetWindowRect(third, &thirdRect));
	EXPECT_EQ(firstRect.top, secondRect.top);
	EXPECT_EQ(firstRect.bottom, thirdRect.bottom);
	EXPECT_LT(firstRect.right, secondRect.left);
	EXPECT_EQ(secondRect.left, thirdRect.left);
	EXPECT_EQ(secondRect.right, thirdRect.right);
	// An odd client width can leave the two integer pixel rectangles one pixel
	// apart even though the split weights are equal.
	EXPECT_LE(std::abs((firstRect.right - firstRect.left) - (secondRect.right - secondRect.left)), 1);
	EXPECT_LT(secondRect.bottom, thirdRect.top);
	EXPECT_EQ(secondRect.bottom - secondRect.top, thirdRect.bottom - thirdRect.top);

	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, SplitDownStacksNativeViewportsVertically)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout({ 0, 0, 900, 420 }, 96);
	tool.Activate();
	ASSERT_TRUE(tool.SplitTerminalDown());
	ASSERT_TRUE(tool.SplitTerminalDown());
	EXPECT_EQ(3u, tool.VisiblePaneCount());
	EXPECT_EQ(terminal::TerminalPaneOrientation::Vertical, tool.ActivePaneOrientation());

	const HWND first = ::FindWindowExW(tool.GetHwnd(), nullptr, L"SakuraNativeTerminalWindow", nullptr);
	ASSERT_NE(nullptr, first);
	const HWND second = ::FindWindowExW(tool.GetHwnd(), first, L"SakuraNativeTerminalWindow", nullptr);
	ASSERT_NE(nullptr, second);
	const HWND third = ::FindWindowExW(tool.GetHwnd(), second, L"SakuraNativeTerminalWindow", nullptr);
	ASSERT_NE(nullptr, third);
	RECT firstRect{};
	RECT secondRect{};
	RECT thirdRect{};
	ASSERT_TRUE(::GetWindowRect(first, &firstRect));
	ASSERT_TRUE(::GetWindowRect(second, &secondRect));
	ASSERT_TRUE(::GetWindowRect(third, &thirdRect));
	EXPECT_LT(firstRect.top, secondRect.top);
	EXPECT_LT(secondRect.top, thirdRect.top);
	EXPECT_LE(firstRect.bottom, secondRect.top);
	EXPECT_LE(secondRect.bottom, thirdRect.top);
	EXPECT_EQ(firstRect.left, secondRect.left);
	EXPECT_EQ(secondRect.left, thirdRect.left);
	EXPECT_GE(firstRect.bottom - firstRect.top, 80);
	EXPECT_GE(secondRect.bottom - secondRect.top, 80);
	EXPECT_GE(thirdRect.bottom - thirdRect.top, 80);
	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, TabPresentationSettingsUseGroupVisibilityAndMoveListLeftWithoutRestart)
{
	// Runtime events arrive on session workers. Repeating the complete projection
	// lifetime makes iterator ownership and late-callback defects deterministic
	// without sharing a manager, HWND, or backend between iterations.
	for( int iteration = 0; iteration < 64; ++iteration ) {
		SCOPED_TRACE(iteration);
		ToolHarness harness;
		const auto parent = CreateHiddenParentWindow();
		ASSERT_NE(nullptr, parent);
		terminal::CTerminalTool tool(harness.Dependencies());
		ASSERT_TRUE(tool.Create(parent));
		tool.Layout({ 0, 0, 900, 320 }, 96);
		tool.Activate();
		ASSERT_TRUE(tool.SplitTerminalRight());
		ASSERT_TRUE(tool.HasTerminalTabsList());
		const auto startsBefore = harness.backends.size();

		terminal::TerminalTabPresentationSettings settings;
		settings.hideCondition = terminal::TerminalTabsHideCondition::SingleGroup;
		settings.location = terminal::TerminalTabsLocation::Left;
		tool.SetTabPresentationSettings(settings);
		EXPECT_FALSE(tool.HasTerminalTabsList());
		EXPECT_EQ(startsBefore, harness.backends.size());

		// New Terminal creates a second group. singleGroup must use group count,
		// not the three terminal instances now owned by the manager.
		ASSERT_TRUE(tool.AddTerminal().has_value());
		EXPECT_TRUE(tool.HasTerminalTabsList());
		const RECT tabs = tool.TerminalTabsBounds();
		EXPECT_EQ(0, tabs.left);
		EXPECT_EQ(120, tabs.right - tabs.left);
		EXPECT_GE(tabs.right, 0);
		EXPECT_EQ(startsBefore + 1, harness.backends.size());

		tool.Close();
		::DestroyWindow(parent);
	}
}

TEST(TerminalTool, TerminalListFocusKeepsVsCodeSplitKeybindingInTheTerminalUi)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout({ 0, 0, 900, 320 }, 96);
	tool.Activate();
	ASSERT_TRUE(tool.SplitTerminalRight());
	ASSERT_TRUE(tool.HasTerminalTabsList());

	// A single click places focus on the terminal list's host HWND. The VS Code
	// terminal commands must still apply there, not only to a native pane child.
	const RECT tabs = tool.TerminalTabsBounds();
	::SendMessageW(tool.GetHwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
		MAKELPARAM(tabs.left + 4, tabs.top + 8));
	ScopedNeutralKeyboardState keyboardState;
	ASSERT_TRUE(keyboardState.Applied());
	ASSERT_TRUE(keyboardState.SetDown(VK_CONTROL));
	ASSERT_TRUE(keyboardState.SetDown(VK_SHIFT));
	MSG split{ tool.GetHwnd(), WM_KEYDOWN, static_cast<WPARAM>('5'), 0 };
	EXPECT_TRUE(tool.PreTranslateMessage(split));
	EXPECT_EQ(3u, tool.VisiblePaneCount());
	EXPECT_EQ(3u, tool.TabCount());

	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, TerminalListScrollsWhenArbitraryGroupsExceedItsHeight)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	// The terminal content has only enough height for a few list rows.
	tool.Layout({ 0, 0, 900, 100 }, 96);
	tool.Activate();
	for( int count = 0; count < 4; ++count ) ASSERT_TRUE(tool.SplitTerminalRight());
	const auto snapshots = tool.Tabs();
	ASSERT_EQ(5u, snapshots.size());
	const RECT tabs = tool.TerminalTabsBounds();
	ASSERT_LT(tabs.top, tabs.bottom);

	POINT listPoint{ tabs.left + 4, tabs.top + 8 };
	::ClientToScreen(tool.GetHwnd(), &listPoint);
	::SendMessageW(tool.GetHwnd(), WM_MOUSEWHEEL,
		MAKEWPARAM(0, static_cast<WORD>(-3 * WHEEL_DELTA)), MAKELPARAM(listPoint.x, listPoint.y));
	::SendMessageW(tool.GetHwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
		MAKELPARAM(tabs.left + 4, tabs.top + 8));
	// With 70 px of content height and 24-DIP rows only two rows fit. The first
	// visible row advanced to the fourth session, which was initially clipped.
	EXPECT_EQ(snapshots[3].id, tool.ActiveTerminalId());

	tool.Close();
	::DestroyWindow(parent);
}

//! #415 Phase 4: the terminal list follows the group layout model: groups in
//! order, each group's terminals in leaf order, with VS Code's tree-glyph
//! prefixes inside the label (upstream terminalTabsList.ts). Creation order
//! alone would read T1, T2, T3.
TEST(TerminalTool, TerminalListFollowsGroupLayoutOrderWithSplitPrefixes)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.Activate();
	const auto first = tool.ActiveTerminalId();
	ASSERT_TRUE(first.has_value());
	const auto second = tool.AddTerminal();
	ASSERT_TRUE(second.has_value());
	ASSERT_TRUE(tool.SelectTerminal(*first));
	ASSERT_TRUE(tool.SplitTerminalRight());
	const auto third = tool.ActiveTerminalId();
	ASSERT_TRUE(third.has_value());

	// T1's group reads T1, T3 in leaf order before T2's group.
	auto rows = tool.TerminalListRows();
	ASSERT_EQ(3u, rows.size());
	EXPECT_EQ(*first, rows[0].tab.id);
	EXPECT_EQ(*third, rows[1].tab.id);
	EXPECT_EQ(*second, rows[2].tab.id);
	EXPECT_EQ(terminal::TerminalSplitPosition::First, rows[0].splitPosition);
	EXPECT_EQ(terminal::TerminalSplitPosition::Last, rows[1].splitPosition);
	EXPECT_EQ(terminal::TerminalSplitPosition::None, rows[2].splitPosition);
	EXPECT_TRUE(rows[0].label.starts_with(L"\u250C "));
	EXPECT_TRUE(rows[1].label.starts_with(L"\u2514 "));
	EXPECT_EQ(std::wstring::npos, rows[2].label.find_first_of(L"\u250C\u251C\u2514"));

	// A second split inserts its leaf after the focused one and gains the
	// middle glyph: T1, T3, T4, then T2's group.
	ASSERT_TRUE(tool.SplitTerminalRight());
	const auto fourth = tool.ActiveTerminalId();
	ASSERT_TRUE(fourth.has_value());
	rows = tool.TerminalListRows();
	ASSERT_EQ(4u, rows.size());
	EXPECT_EQ(*first, rows[0].tab.id);
	EXPECT_EQ(*third, rows[1].tab.id);
	EXPECT_EQ(*fourth, rows[2].tab.id);
	EXPECT_EQ(*second, rows[3].tab.id);
	EXPECT_EQ(terminal::TerminalSplitPosition::Middle, rows[1].splitPosition);
	EXPECT_EQ(terminal::TerminalSplitPosition::Last, rows[2].splitPosition);
	EXPECT_TRUE(rows[1].label.starts_with(L"\u251C "));
	EXPECT_TRUE(rows[2].label.starts_with(L"\u2514 "));
	tool.Close();
}

TEST(TerminalTool, HeaderMaximizeAndCloseButtonsInvokeFrameOwnedActionsOnRelease)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	int maximizeCalls = 0;
	int closeCalls = 0;
	bool maximized = false;
	tool.SetPanelActions({
		.closePanel = [&] { ++closeCalls; },
		.toggleMaximize = [&] {
			++maximizeCalls;
			maximized = !maximized;
		},
		.isMaximized = [&] { return maximized; },
	});
	const RECT visible{ 0, 0, 640, 320 };
	tool.Layout(visible, 96);

	const auto layout = terminal::CalculateTerminalHeaderLayout(visible, 96);
	const auto click = [&](terminal::TerminalHeaderTarget target) {
		const auto rect = layout.RectFor(target);
		const int x = rect.left + (rect.right - rect.left) / 2;
		const int y = rect.top + (rect.bottom - rect.top) / 2;
		::SendMessageW(tool.GetHwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
		::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(x, y));
	};
	click(terminal::TerminalHeaderTarget::Maximize);
	EXPECT_EQ(1, maximizeCalls);
	EXPECT_TRUE(maximized);
	click(terminal::TerminalHeaderTarget::Close);
	EXPECT_EQ(1, closeCalls);

	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, HeaderActionsStayEnabledForMultipleSplitPanes)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout({ 0, 0, 640, 320 }, 96);
	tool.Activate();
	ASSERT_TRUE(tool.SplitTerminalRight());
	ASSERT_EQ(2u, tool.TabCount());
	ASSERT_TRUE(tool.HasTerminalSplit());

	const auto layout = terminal::CalculateTerminalHeaderLayout({ 0, 0, 640, 320 }, 96);
	const auto split = layout.RectFor(terminal::TerminalHeaderTarget::Split);
	ASSERT_LT(split.left, split.right);
	const int x = split.left + (split.right - split.left) / 2;
	const int y = split.top + (split.bottom - split.top) / 2;
	::SendMessageW(tool.GetHwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
	::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(x, y));

	// Two panes are still one terminal group, matching VS Code's action
	// visibility condition. If the header were disabled, the second click
	// would leave the count at two.
	EXPECT_EQ(3u, tool.TabCount());

	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, SecondTerminalGroupRemovesHeaderSplitAndKillInsteadOfDisablingThem)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	const RECT visible{ 0, 0, 640, 320 };
	tool.Layout(visible, 96);
	tool.Activate();
	ASSERT_TRUE(tool.AddTerminal().has_value());
	ASSERT_EQ(2u, tool.TabCount());
	ASSERT_FALSE(tool.HasTerminalSplit());

	// VS Code drops the active-terminal entry and Split/Kill once the tab list
	// shows two groups, so New and the dropdown move up next to More. The old
	// layout put Split under this point, and Split was disabled there.
	const auto layout = terminal::CalculateTerminalHeaderLayout(visible, 96, true, 30,
		terminal::TerminalHeaderActionVisibility{ false, false });
	const auto add = layout.RectFor(terminal::TerminalHeaderTarget::New);
	ASSERT_LT(add.left, add.right);
	const int x = add.left + (add.right - add.left) / 2;
	const int y = add.top + (add.bottom - add.top) / 2;
	::SendMessageW(tool.GetHwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
	::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(x, y));

	EXPECT_EQ(3u, tool.TabCount());
	EXPECT_FALSE(tool.HasTerminalSplit());

	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, HeaderSplitDownButtonStacksANewPane)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	const RECT visible{ 0, 0, 640, 320 };
	tool.Layout(visible, 96);
	tool.Activate();
	ASSERT_EQ(1u, tool.TabCount());
	ASSERT_FALSE(tool.HasTerminalSplit());

	// Fork extension beside VS Code's Split action: the visible Split Down
	// button adds a stacked pane without requiring Alt.
	const auto layout = terminal::CalculateTerminalHeaderLayout(visible, 96);
	const auto splitDown = layout.RectFor(terminal::TerminalHeaderTarget::SplitDown);
	ASSERT_LT(splitDown.left, splitDown.right);
	const int x = splitDown.left + (splitDown.right - splitDown.left) / 2;
	const int y = splitDown.top + (splitDown.bottom - splitDown.top) / 2;
	::SendMessageW(tool.GetHwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
	::SendMessageW(tool.GetHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(x, y));

	EXPECT_EQ(2u, tool.TabCount());
	EXPECT_TRUE(tool.HasTerminalSplit());
	EXPECT_EQ(terminal::TerminalPaneOrientation::Vertical, tool.ActivePaneOrientation());

	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, NewSessionsUseNewWorkspaceButExistingSessionsKeepOriginalCwd)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetWorkingDirectory(L"C:\\first");
	tool.Activate();
	tool.SetWorkingDirectory(L"C:\\second");
	ASSERT_TRUE(tool.AddTerminal().has_value());
	ASSERT_EQ(2u, harness.backends.size());
	EXPECT_EQ(L"C:\\first", harness.backends[0]->workingDirectory);
	EXPECT_EQ(L"C:\\second", harness.backends[1]->workingDirectory);
	tool.Close();
}

TEST(TerminalTool, FirstPromptRequiresARunningUntouchedTerminalInTheSameFolder)
{
	terminal::TerminalTabSnapshot tab;
	tab.state = terminal::TerminalSessionState::Running;
	tab.initialWorkingDirectory = L"C:\\Work\\Project";
	EXPECT_TRUE(terminal::IsTerminalAtFirstPrompt(tab, L"C:\\Work\\Project"));
	EXPECT_TRUE(terminal::IsTerminalAtFirstPrompt(tab, L"c:\\work\\project\\")) << "case and a trailing separator do not matter";
	EXPECT_FALSE(terminal::IsTerminalAtFirstPrompt(tab, L"C:\\Work\\Other"));
	EXPECT_FALSE(terminal::IsTerminalAtFirstPrompt(tab, L"C:\\Work"));
	EXPECT_FALSE(terminal::IsTerminalAtFirstPrompt(tab, L"")) << "an empty folder never matches";

	auto touched = tab;
	touched.interactiveInputAccepted = true;
	EXPECT_FALSE(terminal::IsTerminalAtFirstPrompt(touched, L"C:\\Work\\Project"));
	for( const auto state : { terminal::TerminalSessionState::Idle, terminal::TerminalSessionState::Starting,
		terminal::TerminalSessionState::Closing, terminal::TerminalSessionState::Exited,
		terminal::TerminalSessionState::Failed } ) {
		auto stopped = tab;
		stopped.state = state;
		EXPECT_FALSE(terminal::IsTerminalAtFirstPrompt(stopped, L"C:\\Work\\Project"));
	}
	auto noDirectory = tab;
	noDirectory.initialWorkingDirectory.clear();
	EXPECT_FALSE(terminal::IsTerminalAtFirstPrompt(noDirectory, L"C:\\Work\\Project"));
}

TEST(TerminalTool, ProtocolRepliesDoNotCountAsInteractiveInput)
{
	ToolHarness harness;
	harness.scriptedOutput = "\x1b[6n";
	std::atomic<int> outputNotifications{};
	terminal::TerminalTabManager manager(harness.Dependencies(), [&outputNotifications](const terminal::TerminalTabEvent& event) {
		if( event.kind == terminal::TerminalTabEventKind::OutputAvailable ) ++outputNotifications;
	});
	const auto id = manager.Activate({ 80, 24 }, L"C:\\workspace");
	ASSERT_TRUE(id.has_value());
	ASSERT_EQ(1u, harness.backends.size());
	ASSERT_TRUE(WaitUntil([&] { return outputNotifications.load() > 0; }));
	// The cursor-position report is the terminal's own reply, sent as Protocol.
	static_cast<void>(manager.DrainOutput(*id));
	ASSERT_TRUE(WaitUntil([&] { return harness.backends[0]->writtenBytes.load() > 0; }))
		<< "the reply must really reach the backend for this test to mean anything";
	EXPECT_FALSE(manager.Snapshot().front().interactiveInputAccepted);

	const std::uint8_t key[] = { 'a' };
	ASSERT_EQ(terminal::TerminalQueueInputResult::Accepted, manager.QueueInput(*id, key));
	EXPECT_TRUE(manager.Snapshot().front().interactiveInputAccepted);
	manager.Close();
}

TEST(TerminalTool, ResumeInputRunsInTheUntouchedDefaultShellInsteadOfANewTerminal)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetWorkingDirectory(L"C:\\project");
	tool.Activate();
	ASSERT_EQ(1u, tool.TabCount());
	ASSERT_EQ(1u, harness.backends.size());
	const auto defaultShell = tool.ActiveTerminalId();
	ASSERT_TRUE(defaultShell.has_value());

	// The default shell has received nothing yet, so it runs the first command.
	const auto first = tool.RunInFirstPromptTerminalOrAdd(L"C:\\project", "claude --resume one\r");
	ASSERT_TRUE(first.has_value());
	EXPECT_TRUE(first->reused);
	EXPECT_EQ(*defaultShell, first->tabId);
	EXPECT_EQ(1u, tool.TabCount());
	EXPECT_EQ(1u, harness.backends.size());
	EXPECT_TRUE(tool.Tabs().front().interactiveInputAccepted);

	// It is no longer at its first prompt: the next command opens a terminal.
	const auto second = tool.RunInFirstPromptTerminalOrAdd(L"C:\\project", "codex resume two\r");
	ASSERT_TRUE(second.has_value());
	EXPECT_FALSE(second->reused);
	EXPECT_NE(*defaultShell, second->tabId);
	EXPECT_EQ(2u, tool.TabCount());
	ASSERT_EQ(2u, harness.backends.size());
	EXPECT_EQ(L"C:\\project", harness.backends[1]->workingDirectory);
	tool.Close();
}

TEST(TerminalTool, ResumeInputOpensANewTerminalWhenNoShellIsAtItsFirstPrompt)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout({ 0, 0, 480, 240 }, 96);

	// No terminal at all: a new one is opened, as AddTerminalWithInput does.
	const auto opened = tool.RunInFirstPromptTerminalOrAdd(L"C:\\project", "claude --resume one\r");
	ASSERT_TRUE(opened.has_value());
	EXPECT_FALSE(opened->reused);
	ASSERT_EQ(1u, harness.backends.size());

	// An untouched shell in another folder is not this session's folder.
	tool.SetWorkingDirectory(L"C:\\elsewhere");
	ASSERT_TRUE(tool.AddTerminal().has_value());
	ASSERT_EQ(2u, harness.backends.size());
	const auto otherFolder = tool.RunInFirstPromptTerminalOrAdd(L"C:\\project", "claude --resume two\r");
	ASSERT_TRUE(otherFolder.has_value());
	EXPECT_FALSE(otherFolder->reused);
	ASSERT_EQ(3u, harness.backends.size());

	// An untouched shell that already hosts an agent (a program started it, not
	// typed input) is never handed a second session.
	tool.SetWorkingDirectory(L"C:\\project");
	const auto hosting = tool.AddTerminal();
	ASSERT_TRUE(hosting.has_value());
	ASSERT_EQ(4u, harness.backends.size());
	harness.backends[3]->SetJobProcesses({ { 10, 100, L"pwsh.exe" }, { 20, 200, L"claude.exe" } });
	const auto busy = tool.RunInFirstPromptTerminalOrAdd(L"C:\\project", "claude --resume three\r");
	ASSERT_TRUE(busy.has_value());
	EXPECT_FALSE(busy->reused);
	EXPECT_NE(*hosting, busy->tabId);
	EXPECT_EQ(5u, harness.backends.size());
	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, FocusReportsTakeTheReportSinkAndQueueBehindBackpressuredInput)
{
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalWnd renderer;
	ASSERT_TRUE(renderer.Create(parent, ::GetModuleHandleW(nullptr)));
	terminal::SakuraTerminalInputAdapter inputAdapter;
	// ConPTY requests focus events (DECSET 1004) in its first output.
	inputAdapter.SetMode(1004, true);
	renderer.SetInputAdapter(&inputAdapter);
	std::string typed;
	std::string reported;
	bool inputFull = false;
	renderer.SetInputSink([&](std::span<const std::uint8_t> bytes) {
		if( inputFull ) return terminal::TerminalQueueInputResult::QueueFull;
		typed.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		return terminal::TerminalQueueInputResult::Accepted;
	});
	renderer.SetReportSink([&reported](std::span<const std::uint8_t> bytes) {
		reported.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		return terminal::TerminalQueueInputResult::Accepted;
	});

	::SendMessageW(renderer.GetHwnd(), WM_SETFOCUS, 0, 0);
	::SendMessageW(renderer.GetHwnd(), WM_KILLFOCUS, 0, 0);
	EXPECT_EQ("\x1b[I\x1b[O", reported);
	EXPECT_TRUE(typed.empty()) << "a focus change is not typing at the prompt";

	// Behind backpressured keys a report keeps its byte order instead of
	// overtaking them through the report sink.
	reported.clear();
	inputFull = true;
	::SendMessageW(renderer.GetHwnd(), WM_CHAR, L'x', 1);
	::SendMessageW(renderer.GetHwnd(), WM_SETFOCUS, 0, 0);
	EXPECT_TRUE(reported.empty());
	inputFull = false;
	::SendMessageW(renderer.GetHwnd(), WM_TIMER, 0x5345, 0);
	EXPECT_EQ("x\x1b[I", typed);

	// Without a report sink the report keeps the ordinary input path.
	typed.clear();
	renderer.SetReportSink({});
	::SendMessageW(renderer.GetHwnd(), WM_KILLFOCUS, 0, 0);
	EXPECT_EQ("\x1b[O", typed);

	renderer.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, AFocusedDefaultShellIsStillAtItsFirstPrompt)
{
	ToolHarness harness;
	harness.scriptedOutput = "\x1b[?9001h\x1b[?1004h";
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout({ 0, 0, 480, 240 }, 96);
	tool.SetWorkingDirectory(L"C:\\project");
	tool.Activate();
	ASSERT_EQ(1u, harness.backends.size());
	const auto defaultShell = tool.ActiveTerminalId();
	ASSERT_TRUE(defaultShell.has_value());
	const HWND viewport = ::FindWindowExW(tool.GetHwnd(), nullptr, L"SakuraNativeTerminalWindow", nullptr);
	ASSERT_NE(nullptr, viewport);

	// Once the parser has applied DECSET 1004, focusing and leaving the
	// terminal really sends focus reports to the backend.
	ASSERT_TRUE(WaitUntil([&] {
		PumpToolMessages(tool.GetHwnd());
		::SendMessageW(viewport, WM_SETFOCUS, 0, 0);
		::SendMessageW(viewport, WM_KILLFOCUS, 0, 0);
		return harness.backends[0]->writtenBytes.load() > 0;
	}, 2s));
	EXPECT_FALSE(tool.Tabs().front().interactiveInputAccepted);

	const auto resumed = tool.RunInFirstPromptTerminalOrAdd(L"C:\\project", "claude --resume one\r");
	ASSERT_TRUE(resumed.has_value());
	EXPECT_TRUE(resumed->reused);
	EXPECT_EQ(*defaultShell, resumed->tabId);
	EXPECT_EQ(1u, harness.backends.size());
	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, WorkspaceSwitchPreservesLiveSessionsAndRecursiveGroupStateAcrossABA)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetWorkingDirectory(L"C:\\first");
	tool.Activate();
	ASSERT_TRUE(tool.AddTerminal().has_value());
	ASSERT_TRUE(tool.SplitTerminalRight());
	ASSERT_EQ(3u, tool.TabCount());
	ASSERT_TRUE(tool.HasTerminalSplit());
	ASSERT_EQ(terminal::TerminalPaneOrientation::Horizontal, tool.ActivePaneOrientation());
	ASSERT_TRUE(tool.SplitTerminalDown());
	ASSERT_EQ(4u, tool.TabCount());
	ASSERT_EQ(terminal::TerminalPaneOrientation::Vertical, tool.ActivePaneOrientation());
	const auto originalActive = tool.ActiveTerminalId();
	const auto originalTabs = tool.Tabs();
	const auto originalProjection = tool.TerminalProjectionSnapshot();
	ASSERT_EQ(4u, originalTabs.size());
	ASSERT_EQ(4u, originalProjection.size());

	const auto toB = tool.SwitchWorkspace({
		L"folder:A",
		L"folder:B",
		L"C:\\second",
		true });
	EXPECT_EQ(terminal::TerminalWorkspaceSwitchOutcome::Created, toB.outcome);
	EXPECT_EQ(4u, toB.savedTabCount);
	EXPECT_EQ(0u, toB.restoredTabCount);
	EXPECT_EQ(1u, toB.startedTabCount);
	EXPECT_FALSE(toB.oldProjectionRestored);
	EXPECT_EQ(1u, tool.TabCount());
	EXPECT_FALSE(tool.HasTerminalSplit());
	ASSERT_EQ(5u, harness.backends.size());
	for( std::size_t index = 0; index < 4; ++index ) {
		EXPECT_EQ(0, harness.backends[index]->closeCalls.load());
	}
	EXPECT_EQ(L"C:\\second", harness.backends[4]->workingDirectory);
	EXPECT_TRUE(tool.HasWorkspaceProjection(L"folder:A"));

	const auto backToA = tool.SwitchWorkspace({
		L"folder:B",
		L"folder:A",
		L"C:\\first",
		true });
	EXPECT_EQ(terminal::TerminalWorkspaceSwitchOutcome::Attached, backToA.outcome);
	EXPECT_EQ(1u, backToA.savedTabCount);
	EXPECT_EQ(4u, backToA.restoredTabCount);
	EXPECT_EQ(0u, backToA.startedTabCount);
	EXPECT_EQ(4u, tool.TabCount());
	EXPECT_TRUE(tool.HasTerminalSplit());
	EXPECT_EQ(terminal::TerminalPaneOrientation::Vertical, tool.ActivePaneOrientation());
	EXPECT_EQ(originalActive, tool.ActiveTerminalId());
	ASSERT_EQ(5u, harness.backends.size());

	const auto restoredTabs = tool.Tabs();
	const auto restoredProjection = tool.TerminalProjectionSnapshot();
	ASSERT_EQ(originalTabs.size(), restoredTabs.size());
	ASSERT_EQ(originalProjection.size(), restoredProjection.size());
	for( std::size_t index = 0; index < originalTabs.size(); ++index ) {
		EXPECT_EQ(originalTabs[index].id, restoredTabs[index].id);
		EXPECT_EQ(originalProjection[index].tabId, restoredProjection[index].tabId);
		EXPECT_EQ(originalProjection[index].instanceId, restoredProjection[index].instanceId);
	}
	for( const auto& backend : harness.backends ) {
		EXPECT_EQ(0, backend->closeCalls.load());
	}
	tool.Close();
}

TEST(TerminalTool, HiddenWorkspaceSwitchToNoStateStaysProcessFreeUntilReveal)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetWorkingDirectory(L"C:\\first");
	tool.Activate();
	ASSERT_EQ(1u, tool.TabCount());

	const auto hidden = tool.SwitchWorkspace({
		L"folder:A",
		L"folder:B",
		L"C:\\second",
		false });
	EXPECT_EQ(terminal::TerminalWorkspaceSwitchOutcome::Detached, hidden.outcome);
	EXPECT_EQ(1u, hidden.savedTabCount);
	EXPECT_EQ(0u, hidden.restoredTabCount);
	EXPECT_EQ(0u, hidden.startedTabCount);
	EXPECT_EQ(0u, tool.TabCount());
	ASSERT_EQ(1u, harness.backends.size());
	EXPECT_EQ(0, harness.backends[0]->closeCalls.load());

	const auto reveal = tool.SwitchWorkspace({
		L"folder:B",
		L"folder:B",
		L"C:\\second",
		true });
	EXPECT_EQ(terminal::TerminalWorkspaceSwitchOutcome::Created, reveal.outcome);
	EXPECT_EQ(1u, reveal.startedTabCount);
	ASSERT_EQ(2u, harness.backends.size());
	EXPECT_EQ(L"C:\\second", harness.backends[1]->workingDirectory);
	tool.Close();
}

TEST(TerminalTool, WorkspaceSwitchStartFailureRestoresOldProjection)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetWorkingDirectory(L"C:\\first");
	tool.Activate();
	const auto originalActive = tool.ActiveTerminalId();
	const auto originalProjection = tool.TerminalProjectionSnapshot();
	ASSERT_EQ(1u, originalProjection.size());
	harness.failStart = true;

	const auto failed = tool.SwitchWorkspace({
		L"folder:A",
		L"folder:B",
		L"C:\\second",
		true });
	EXPECT_EQ(terminal::TerminalWorkspaceSwitchOutcome::StartFailed, failed.outcome);
	EXPECT_TRUE(failed.oldProjectionRestored);
	EXPECT_EQ(ERROR_ACCESS_DENIED, failed.errorCode);
	ASSERT_EQ(1u, tool.TabCount());
	EXPECT_EQ(originalActive, tool.ActiveTerminalId());
	const auto restoredProjection = tool.TerminalProjectionSnapshot();
	ASSERT_EQ(1u, restoredProjection.size());
	EXPECT_EQ(originalProjection[0].tabId, restoredProjection[0].tabId);
	EXPECT_EQ(originalProjection[0].instanceId, restoredProjection[0].instanceId);
	ASSERT_EQ(2u, harness.backends.size());
	EXPECT_EQ(L"C:\\second", harness.backends[1]->workingDirectory);
	EXPECT_EQ(0, harness.backends[0]->closeCalls.load());
	tool.Close();
}

TEST(TerminalTool, DestructiveWorkspaceResetClosesAllTabsAndCreatesOneReplacement)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetWorkingDirectory(L"C:\\first");
	tool.Activate();
	ASSERT_TRUE(tool.AddTerminal().has_value());
	ASSERT_TRUE(tool.SplitTerminalRight());
	ASSERT_EQ(3u, tool.TabCount());

	const auto reset = tool.ResetForWorkspace(L"C:\\second", true);
	EXPECT_EQ(terminal::TerminalWorkspaceResetOutcome::Restarted, reset.outcome);
	EXPECT_EQ(3u, reset.clearedTabCount);
	EXPECT_FALSE(reset.closeDeadlineExceeded);
	EXPECT_EQ(1u, tool.TabCount());
	ASSERT_EQ(4u, harness.backends.size());
	for( std::size_t index = 0; index < 3; ++index ) {
		EXPECT_TRUE(WaitUntil([&, index] { return harness.backends[index]->closeCalls.load() == 1; }));
	}
	EXPECT_EQ(L"C:\\second", harness.backends[3]->workingDirectory);
	tool.Close();
}

TEST(TerminalTool, CloseTerminatesDetachedWorkspaceSessions)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetWorkingDirectory(L"C:\\first");
	tool.Activate();
	ASSERT_TRUE(tool.AddTerminal().has_value());
	ASSERT_EQ(2u, tool.TabCount());
	ASSERT_TRUE(tool.SwitchWorkspace({ L"folder:A", L"folder:B", L"C:\\second", true }).Succeeded());
	ASSERT_EQ(3u, harness.backends.size());

	tool.Close();
	for( std::size_t index = 0; index < harness.backends.size(); ++index ) {
		EXPECT_TRUE(WaitUntil([&, index] { return harness.backends[index]->closeCalls.load() == 1; }));
	}
}

//! #402 Phase A: agent presence is event-driven. Only an agent start/exit hint
//! wakes the UI thread, the job (not the hint) decides presence, and a refresh
//! re-observes without echoing through the sink.
TEST(TerminalTool, AgentPresenceFollowsJobHintsWithoutPolling)
{
	using terminal::TerminalJobProcessEventKind;
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);

	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout({ 0, 0, 480, 240 }, 96);
	int sinkCalls = 0;
	tool.SetAgentPresenceSink([&sinkCalls] { ++sinkCalls; });
	tool.Activate();
	ASSERT_EQ(1u, harness.backends.size());
	auto& backend = *harness.backends[0];
	ASSERT_TRUE(WaitUntil([&] {
		const std::lock_guard lock(backend.jobMutex);
		return static_cast<bool>(backend.jobListener);
	})) << "an interactive session must install the job listener";
	backend.SetJobProcesses({ { 10, 100, L"pwsh.exe" } });
	PumpToolMessages(tool.GetHwnd());
	EXPECT_TRUE(tool.AgentPresence(false).empty());
	EXPECT_EQ(0, sinkCalls);

	// A non-agent child never wakes the UI thread, so it is never observed.
	const int observationsBefore = backend.jobObservations.load();
	ASSERT_TRUE(backend.NotifyJobProcess({ TerminalJobProcessEventKind::Started, 11, L"node.exe" }));
	PumpToolMessages(tool.GetHwnd());
	EXPECT_EQ(observationsBefore, backend.jobObservations.load());
	EXPECT_EQ(0, sinkCalls);

	// An agent start is observed once and reported once.
	backend.SetJobProcesses({ { 10, 100, L"pwsh.exe" }, { 20, 200, L"claude.exe" } });
	ASSERT_TRUE(backend.NotifyJobProcess({ TerminalJobProcessEventKind::Started, 20, L"claude.exe" }));
	ASSERT_TRUE(backend.NotifyJobProcess({ TerminalJobProcessEventKind::Started, 20, L"claude.exe" }));
	PumpToolMessages(tool.GetHwnd());
	EXPECT_EQ(observationsBefore + 1, backend.jobObservations.load()) << "duplicate hints coalesce";
	EXPECT_EQ(1, sinkCalls);
	auto presence = tool.AgentPresence(false);
	ASSERT_EQ(1u, presence.size());
	EXPECT_EQ(terminal::TerminalAgentKind::ClaudeCode, presence[0].kind);
	EXPECT_EQ(tool.ActiveTerminalId(), presence[0].tabId);
	EXPECT_TRUE(presence[0].instanceId.IsValid());
	const auto projection = tool.TerminalProjectionSnapshot();
	ASSERT_EQ(1u, projection.size());
	EXPECT_EQ(projection[0].instanceId, presence[0].instanceId);

	// An exit of an untracked process is filtered; the agent's exit is not.
	ASSERT_TRUE(backend.NotifyJobProcess({ TerminalJobProcessEventKind::Exited, 11, {} }));
	PumpToolMessages(tool.GetHwnd());
	EXPECT_EQ(1, sinkCalls);
	backend.SetJobProcesses({ { 10, 100, L"pwsh.exe" } });
	ASSERT_TRUE(backend.NotifyJobProcess({ TerminalJobProcessEventKind::Exited, 20, {} }));
	PumpToolMessages(tool.GetHwnd());
	EXPECT_EQ(2, sinkCalls);
	EXPECT_TRUE(tool.AgentPresence(false).empty());

	// A lost hint is recovered by an explicit refresh, which does not echo.
	backend.SetJobProcesses({ { 10, 100, L"pwsh.exe" }, { 30, 300, L"devin.exe" } });
	EXPECT_TRUE(tool.AgentPresence(false).empty());
	presence = tool.AgentPresence(true);
	ASSERT_EQ(1u, presence.size());
	EXPECT_EQ(terminal::TerminalAgentKind::Devin, presence[0].kind);
	EXPECT_EQ(2, sinkCalls);

	// Deleting the terminal drops its presence and reports it.
	ASSERT_TRUE(tool.DeleteTerminal(presence[0].tabId));
	EXPECT_TRUE(tool.AgentPresence(false).empty());
	EXPECT_EQ(3, sinkCalls);

	tool.Close();
	EXPECT_TRUE(tool.AgentPresence(true).empty());
	::DestroyWindow(parent);
}

TEST(TerminalTool, AgentPresenceCarriesTheGlyphStrippedSessionTitle)
{
	using terminal::TerminalJobProcessEventKind;
	ToolHarness harness;
	// Claude Code's working title: U+25D0 then the session name, in UTF-8.
	harness.scriptedOutput = "\x1b]0;\xE2\x97\x90 Fix login bug\x07";
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);

	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout({ 0, 0, 480, 240 }, 96);
	int sinkCalls = 0;
	tool.SetAgentPresenceSink([&sinkCalls] { ++sinkCalls; });
	tool.Activate();
	ASSERT_EQ(1u, harness.backends.size());
	auto& backend = *harness.backends[0];
	ASSERT_TRUE(WaitUntil([&] {
		const std::lock_guard lock(backend.jobMutex);
		return static_cast<bool>(backend.jobListener);
	}));
	backend.SetJobProcesses({ { 10, 100, L"pwsh.exe" }, { 20, 200, L"claude.exe" } });
	ASSERT_TRUE(backend.NotifyJobProcess({ TerminalJobProcessEventKind::Started, 20, L"claude.exe" }));
	// The title and the job hint drain in either order; both end at one row
	// whose hover text is the session name without the spinner glyph.
	ASSERT_TRUE(WaitUntil([&] {
		PumpToolMessages(tool.GetHwnd());
		const auto presence = tool.AgentPresence(false);
		return presence.size() == 1u && presence[0].sessionTitle == L"Fix login bug";
	}, 2000ms));
	EXPECT_EQ(terminal::TerminalAgentKind::ClaudeCode, tool.AgentPresence(false)[0].kind);
	EXPECT_GE(sinkCalls, 1);
	EXPECT_LE(sinkCalls, 2);

	tool.Close();
	::DestroyWindow(parent);
}


terminal::HarnessOperationId MakeOperation( std::uint8_t value )
{
	terminal::HarnessOperationId id;
	id.value[0] = value;
	return id;
}

//! A runtime the test drives directly, the way the tmux facade does: the
//! panel only projects it.
std::shared_ptr<terminal::CTerminalRuntimeService> SharedRuntime( ToolHarness& harness )
{
	auto base = harness.Dependencies();
	terminal::TerminalRuntimeServiceDependencies runtime;
	runtime.createSession = std::move(base.createSession);
	runtime.resolveLaunch = std::move(base.resolveLaunch);
	return std::make_shared<terminal::CTerminalRuntimeService>(std::move(runtime));
}

std::optional<std::uint64_t> TabForPane( const terminal::CTerminalTool& tool, terminal::TerminalPaneId paneId )
{
	for( const auto& record : tool.TerminalProjectionSnapshot() ) {
		if( record.paneId == paneId ) return record.tabId;
	}
	return std::nullopt;
}

TEST(TerminalTool, TmuxCreatedWindowsAndPanesJoinThePanelAndLeaveWithTheirPanes)
{
	ToolHarness harness;
	const auto runtime = SharedRuntime(harness);
	auto dependencies = harness.Dependencies();
	dependencies.runtimeService = runtime;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(std::move(dependencies));
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 900, 320 }, 96);
	tool.Activate();
	PumpToolMessages(tool.GetHwnd());
	ASSERT_EQ(1u, tool.TabCount());
	const auto original = tool.TerminalProjectionSnapshot().front();

	// tmux split-window -h, run in the panel's terminal: a split in its group.
	terminal::TerminalPaneSplitRequest split;
	split.operationId = MakeOperation(1);
	split.paneId = original.paneId;
	split.orientation = terminal::TerminalPaneOrientation::Horizontal;
	const auto right = runtime->SplitPane(split);
	ASSERT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, right.code);
	PumpToolMessages(tool.GetHwnd());
	ASSERT_EQ(2u, tool.TabCount());
	EXPECT_EQ(2u, tool.VisiblePaneCount());
	const auto rightTab = TabForPane(tool, *right.paneId);
	ASSERT_TRUE(rightTab.has_value());
	EXPECT_EQ(rightTab, tool.ActiveTerminalId());
	EXPECT_EQ(terminal::TerminalPaneOrientation::Horizontal, tool.ActivePaneOrientation());

	// tmux new-window -d: another terminal group; the selection stays.
	terminal::TerminalWindowCreateRequest create;
	create.operationId = MakeOperation(2);
	create.sessionId = original.sessionId;
	create.detached = true;
	const auto background = runtime->CreateTerminalWindow(create);
	ASSERT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, background.code);
	PumpToolMessages(tool.GetHwnd());
	ASSERT_EQ(3u, tool.TabCount());
	EXPECT_EQ(2u, tool.VisiblePaneCount());
	EXPECT_EQ(rightTab, tool.ActiveTerminalId());
	ASSERT_TRUE(TabForPane(tool, *background.paneId).has_value());

	// tmux kill-pane of the split: its tab goes, its group-mate is selected.
	terminal::TerminalPaneCloseRequest close;
	close.operationId = MakeOperation(3);
	close.paneId = *right.paneId;
	ASSERT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, runtime->ClosePane(close).code);
	PumpToolMessages(tool.GetHwnd());
	ASSERT_EQ(2u, tool.TabCount());
	EXPECT_EQ(1u, tool.VisiblePaneCount());
	EXPECT_EQ(original.tabId, tool.ActiveTerminalId());

	// Closing the panel's own terminal closes only its pane: the tmux window
	// in the same session survives as the remaining terminal.
	ASSERT_TRUE(tool.DeleteTerminal(original.tabId));
	PumpToolMessages(tool.GetHwnd());
	ASSERT_EQ(1u, tool.TabCount());
	EXPECT_EQ(TabForPane(tool, *background.paneId), tool.ActiveTerminalId());
	const auto snapshot = runtime->CollectionSnapshot();
	ASSERT_TRUE(snapshot.has_value());
	ASSERT_EQ(1u, snapshot->sessions.size());
	ASSERT_EQ(1u, snapshot->sessions.front().windows.size());
	EXPECT_EQ(*background.windowId, snapshot->sessions.front().windows.front().id);

	tool.Close();
	runtime->BeginClose();
	EXPECT_NE(terminal::TerminalRuntimeCloseWaitStatus::InProgress,
		runtime->WaitForClose(std::chrono::steady_clock::now() + 5s).status);
	::DestroyWindow(parent);
}

//! The whole editor-side tmux path (CLI, caller-relative resolver, adapter,
//! runtime) driven from the panel's own terminal, as the bridge does (#403).
TEST(TerminalTool, TmuxWindowCommandsFromThePanelTerminalMoveThePanel)
{
	ToolHarness harness;
	const auto runtime = SharedRuntime(harness);
	auto dependencies = harness.Dependencies();
	dependencies.runtimeService = runtime;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(std::move(dependencies));
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 900, 320 }, 96);
	tool.Activate();
	PumpToolMessages(tool.GetHwnd());
	ASSERT_EQ(1u, tool.TabCount());
	const auto original = tool.TerminalProjectionSnapshot().front();

	terminal::tmux::TmuxWaitChannelService waits;
	auto adapter = terminal::tmux::TmuxRuntimeAdapter::ForConcrete(*runtime, waits);
	terminal::tmux::TmuxCallerContext caller;
	caller.paneId = original.paneId;
	const auto tmux = [&]( const std::vector<std::string>& argv ) {
		auto response = terminal::tmux::TmuxCli::Run(argv, adapter, {}, {}, caller);
		PumpToolMessages(tool.GetHwnd());
		return response;
	};
	const auto firstLine = []( const std::string& text ) { return text.substr(0, text.find('\n')); };

	const auto self = tmux({ "display-message", "-p", "#{window_id}" });
	ASSERT_TRUE(self.Succeeded()) << self.stderrText;
	const auto ownWindow = firstLine(self.stdoutText);

	const auto created = tmux({ "new-window", "-P", "-F", "#{window_id}" });
	ASSERT_TRUE(created.Succeeded()) << created.stderrText;
	const auto newWindow = firstLine(created.stdoutText);
	ASSERT_EQ(2u, tool.TabCount());
	EXPECT_NE(original.tabId, tool.ActiveTerminalId());

	const auto back = tmux({ "select-window", "-t", ownWindow });
	ASSERT_TRUE(back.Succeeded()) << back.stderrText;
	EXPECT_EQ(original.tabId, tool.ActiveTerminalId());

	const auto killed = tmux({ "kill-window", "-t", newWindow });
	ASSERT_TRUE(killed.Succeeded()) << killed.stderrText;
	EXPECT_EQ(1u, tool.TabCount());
	EXPECT_EQ(original.tabId, tool.ActiveTerminalId());

	adapter.BeginShutdown();
	tool.Close();
	runtime->BeginClose();
	EXPECT_NE(terminal::TerminalRuntimeCloseWaitStatus::InProgress,
		runtime->WaitForClose(std::chrono::steady_clock::now() + 5s).status);
	::DestroyWindow(parent);
}

//! VS Code unsplit appends the active leaf and selects its old-group successor.
TEST(TerminalTool, UnsplitSelectsTheOldGroupSuccessor)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.Activate();
	const auto first = tool.ActiveTerminalId();
	ASSERT_TRUE(first);
	ASSERT_TRUE(tool.SplitTerminalRight());
	const auto second = tool.ActiveTerminalId();
	ASSERT_TRUE(second);
	ASSERT_TRUE(tool.SelectTerminal(*first));
	EXPECT_TRUE(tool.UnsplitTerminal());
	const auto rows = tool.TerminalListRows();
	ASSERT_EQ(2u, rows.size());
	EXPECT_EQ(*second, rows[0].tab.id);
	EXPECT_EQ(*first, rows[1].tab.id);
	EXPECT_EQ(second, tool.ActiveTerminalId());
	EXPECT_FALSE(tool.UnsplitTerminal());
	tool.Close();
}

//! VS Code join offers other singletons and activates the picked terminal.
TEST(TerminalTool, JoinCandidatesAndSelectionFollowTerminalListOrder)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.Activate();
	const auto first = tool.ActiveTerminalId();
	const auto second = tool.AddTerminal();
	const auto third = tool.AddTerminal();
	ASSERT_TRUE(first && second && third);
	ASSERT_TRUE(tool.SelectTerminal(*first));
	EXPECT_EQ((std::vector<std::uint64_t>{ *second, *third }), tool.JoinCandidates());
	ASSERT_TRUE(tool.JoinTerminals(*third));
	const auto layout = tool.GroupLayoutSnapshot();
	ASSERT_EQ(2u, layout.groups.size());
	EXPECT_EQ((std::vector<std::uint64_t>{ *third, *first }), layout.groups[1].tabIds);
	EXPECT_EQ(third, tool.ActiveTerminalId());
	tool.Close();
}

//! tmux swap follows the active pane; break selects its newly appended window.
TEST(TerminalTool, TmuxSwapAndBreakKeepTheActiveTerminal)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetShortcutPreset(terminal::TerminalShortcutPreset::Tmux);
	tool.Activate();
	const auto first = tool.ActiveTerminalId();
	ASSERT_TRUE(first);
	ASSERT_TRUE(tool.SplitTerminalRight());
	const auto second = tool.ActiveTerminalId();
	ASSERT_TRUE(second);
	const terminal::TerminalPresetKey prefix{ 'B', false, true, false };
	ASSERT_TRUE(tool.DispatchShortcutPresetKey(prefix));
	ASSERT_TRUE(tool.DispatchShortcutPresetKey({ VK_OEM_4, true, false, false }));
	auto layout = tool.GroupLayoutSnapshot();
	ASSERT_EQ(1u, layout.groups.size());
	EXPECT_EQ((std::vector<std::uint64_t>{ *second, *first }), layout.groups[0].tabIds);
	EXPECT_EQ(second, tool.ActiveTerminalId());
	ASSERT_TRUE(tool.DispatchShortcutPresetKey(prefix));
	ASSERT_TRUE(tool.DispatchShortcutPresetKey({ '1', true, false, false }));
	layout = tool.GroupLayoutSnapshot();
	ASSERT_EQ(2u, layout.groups.size());
	EXPECT_EQ((std::vector<std::uint64_t>{ *first }), layout.groups[0].tabIds);
	EXPECT_EQ((std::vector<std::uint64_t>{ *second }), layout.groups[1].tabIds);
	EXPECT_EQ(second, tool.ActiveTerminalId());
	tool.Close();
}

//! Runtime tmux pane and window identities survive panel-only unsplit moves.
TEST(TerminalTool, TmuxPaneIdentitySurvivesUnsplitAndWindowClose)
{
	ToolHarness harness;
	const auto runtime = SharedRuntime(harness);
	auto dependencies = harness.Dependencies();
	dependencies.runtimeService = runtime;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(std::move(dependencies));
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 900, 320 }, 96);
	tool.Activate();
	PumpToolMessages(tool.GetHwnd());
	const auto original = tool.TerminalProjectionSnapshot().front();
	terminal::tmux::TmuxWaitChannelService waits;
	auto adapter = terminal::tmux::TmuxRuntimeAdapter::ForConcrete(*runtime, waits);
	terminal::tmux::TmuxCallerContext caller;
	caller.paneId = original.paneId;
	const auto tmux = [&]( const std::vector<std::string>& argv ) {
		auto result = terminal::tmux::TmuxCli::Run(argv, adapter, {}, {}, caller);
		PumpToolMessages(tool.GetHwnd());
		return result;
	};
	const auto firstLine = []( const std::string& text ) { return text.substr(0, text.find(char(10))); };
	const auto window = tmux({ "display-message", "-p", "#{window_id}" });
	ASSERT_TRUE(window.Succeeded()) << window.stderrText;
	const auto split = tmux({ "split-window", "-h", "-P" });
	ASSERT_TRUE(split.Succeeded()) << split.stderrText;
	const auto pane = firstLine(split.stdoutText);
	const auto moved = tool.ActiveTerminalId();
	ASSERT_TRUE(moved);
	ASSERT_TRUE(tool.UnsplitTerminal(*moved));
	const auto select = tmux({ "select-pane", "-t", pane });
	ASSERT_TRUE(select.Succeeded()) << select.stderrText;
	EXPECT_EQ(moved, tool.ActiveTerminalId());
	const auto extra = tmux({ "split-window", "-h", "-t", pane, "-P" });
	ASSERT_TRUE(extra.Succeeded()) << extra.stderrText;
	const auto layout = tool.GroupLayoutSnapshot();
	ASSERT_EQ(2u, layout.groups.size());
	EXPECT_EQ(2u, layout.groups.back().tabIds.size());
	const auto kill = tmux({ "kill-pane", "-t", pane });
	ASSERT_TRUE(kill.Succeeded()) << kill.stderrText;
	EXPECT_EQ(2u, tool.TabCount());
	for( const auto& tab : tool.Tabs() ) EXPECT_NE(*moved, tab.id);
	const auto killedWindow = tmux({ "kill-window", "-t", firstLine(window.stdoutText) });
	ASSERT_TRUE(killedWindow.Succeeded()) << killedWindow.stderrText;
	EXPECT_EQ(0u, tool.TabCount());
	adapter.BeginShutdown();
	tool.Close();
	runtime->BeginClose();
	EXPECT_NE(terminal::TerminalRuntimeCloseWaitStatus::InProgress,
		runtime->WaitForClose(std::chrono::steady_clock::now() + 5s).status);
	::DestroyWindow(parent);
}

TEST(TerminalTool, TmuxPresetClosePaneClosesALonePane)
{
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetShortcutPreset(terminal::TerminalShortcutPreset::Tmux);
	tool.Activate();
	ASSERT_EQ(1u, tool.TabCount());

	const terminal::TerminalPresetKey prefix{ 'B', false, true, false };
	const terminal::TerminalPresetKey closePane{ 'X', false, false, false };
	ASSERT_TRUE(tool.DispatchShortcutPresetKey(prefix));
	EXPECT_TRUE(tool.DispatchShortcutPresetKey(closePane));
	EXPECT_EQ(0u, tool.TabCount());

	tool.Close();
}

TEST(TerminalTool, RestoredGroupInstallsItsTreeAndReusesTheUntouchedDefaultShell)
{
	// #415 Phase 3: one recorded group of two agents side by side with a
	// shell below the right one restores the same tree; the untouched
	// default shell runs the first agent leaf, and nothing extra exists.
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetWorkingDirectory(L"C:\\project");
	tool.Activate();
	ASSERT_EQ(1u, tool.TabCount());
	ASSERT_EQ(1u, harness.backends.size());
	const auto defaultShell = tool.ActiveTerminalId();
	ASSERT_TRUE(defaultShell.has_value());

	terminal::TerminalRestoreGroup group;
	group.leaves = {
		{ .workingDirectory = L"C:\\project", .input = "claude --resume one\r",
			.reuseFirstPrompt = true },
		{ .workingDirectory = L"C:\\project", .input = "codex resume two\r" },
		{ .workingDirectory = L"C:\\project\\sub" },
	};
	// root(horizontal): agent0 | split(vertical): agent1 / shell.
	group.nodes = {
		{ .leaf = 0 },
		{ .leaf = 1 },
		{ .leaf = 2 },
		{ .orientation = terminal::TerminalPaneOrientation::Vertical,
			.children = { 1, 2 }, .weights = { 700, 300 } },
		{ .orientation = terminal::TerminalPaneOrientation::Horizontal,
			.children = { 0, 3 }, .weights = { 600, 400 } },
	};
	group.root = 4;

	const auto result = tool.RestoreTerminalGroupLayout({ std::move(group) },
		std::pair{ std::size_t{ 0 }, std::size_t{ 0 } });
	ASSERT_EQ(1u, result.leafTabIds.size());
	ASSERT_EQ(3u, result.leafTabIds[0].size());
	for( const auto& tabId : result.leafTabIds[0] ) EXPECT_TRUE(tabId.has_value());

	// The default shell took the first agent leaf; the other leaves created
	// their own terminals. Nothing extra exists: three tabs in one group.
	EXPECT_EQ(*defaultShell, *result.leafTabIds[0][0]);
	EXPECT_EQ(3u, tool.TabCount());
	EXPECT_EQ(3u, harness.backends.size());
	EXPECT_TRUE(tool.Tabs().front().interactiveInputAccepted);
	EXPECT_EQ(L"C:\\project\\sub", harness.backends[2]->workingDirectory);
	EXPECT_EQ(*defaultShell, tool.ActiveTerminalId());

	// The restored tree is the recorded one, with the reused shell as leaf 0.
	const auto snapshot = tool.GroupLayoutSnapshot();
	ASSERT_EQ(1u, snapshot.groups.size());
	const auto& restored = snapshot.groups[0];
	EXPECT_EQ((std::vector<std::uint64_t>{ *result.leafTabIds[0][0],
		*result.leafTabIds[0][1], *result.leafTabIds[0][2] }), restored.tabIds);
	ASSERT_EQ(5u, restored.nodes.size());
	EXPECT_EQ(*result.leafTabIds[0][0], restored.nodes[0].leafId);
	EXPECT_EQ(*result.leafTabIds[0][1], restored.nodes[1].leafId);
	EXPECT_EQ(*result.leafTabIds[0][2], restored.nodes[2].leafId);
	EXPECT_EQ(terminal::TerminalPaneOrientation::Vertical, restored.nodes[3].orientation);
	EXPECT_EQ((std::vector<std::size_t>{ 1, 2 }), restored.nodes[3].children);
	EXPECT_EQ((std::vector<int>{ 700, 300 }), restored.nodes[3].weights);
	EXPECT_EQ(terminal::TerminalPaneOrientation::Horizontal, restored.nodes[4].orientation);
	EXPECT_EQ((std::vector<std::size_t>{ 0, 3 }), restored.nodes[4].children);
	EXPECT_EQ((std::vector<int>{ 600, 400 }), restored.nodes[4].weights);
	EXPECT_EQ(4u, restored.root);
	EXPECT_EQ(*defaultShell, snapshot.activeTabId);
	tool.Close();
}

TEST(TerminalTool, RestoredGroupCollapsesADroppedLeafAndKeepsTheSurvivor)
{
	// A leaf that never gets a terminal collapses its split like a missing
	// session: the surviving neighbour takes its place and the group still
	// installs.
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetWorkingDirectory(L"C:\\project");
	tool.Activate();
	ASSERT_EQ(1u, tool.TabCount());

	terminal::TerminalRestoreGroup group;
	group.leaves = {
		{ .workingDirectory = L"C:\\project", .input = "claude --resume one\r" },
		// The caller dropped this leaf after its command could not be built.
		{ .drop = true },
	};
	group.nodes = {
		{ .leaf = 0 },
		{ .leaf = 1 },
		{ .orientation = terminal::TerminalPaneOrientation::Horizontal,
			.children = { 0, 1 }, .weights = { 600, 400 } },
	};
	group.root = 2;

	const auto result = tool.RestoreTerminalGroupLayout({ std::move(group) },
		std::pair{ std::size_t{ 0 }, std::size_t{ 0 } });
	ASSERT_EQ(1u, result.leafTabIds.size());
	EXPECT_TRUE(result.leafTabIds[0][0].has_value());
	EXPECT_FALSE(result.leafTabIds[0][1].has_value());
	// No leaf asked to reuse the first-prompt shell, so the default shell
	// keeps its own group and the restored group is appended after it. The
	// split collapsed: the restored tree is the surviving leaf alone.
	const auto snapshot = tool.GroupLayoutSnapshot();
	ASSERT_EQ(2u, snapshot.groups.size());
	const auto& restored = snapshot.groups[1];
	EXPECT_EQ((std::vector<std::uint64_t>{ *result.leafTabIds[0][0] }), restored.tabIds);
	ASSERT_EQ(1u, restored.nodes.size());
	EXPECT_TRUE(restored.nodes[0].children.empty());
	tool.Close();
}

TEST(TerminalTool, RestoredGroupInstallsNothingWhenEveryTerminalFails)
{
	// Leaves whose sessions never start are counted and the install ends
	// without a half-built group.
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetWorkingDirectory(L"C:\\project");
	tool.Activate();
	ASSERT_EQ(1u, tool.TabCount());

	terminal::TerminalRestoreGroup group;
	group.leaves = {
		{ .workingDirectory = L"C:\\project", .input = "claude --resume one\r" },
		{ .workingDirectory = L"C:\\project", .input = "codex resume two\r" },
	};
	group.nodes = {
		{ .leaf = 0 },
		{ .leaf = 1 },
		{ .orientation = terminal::TerminalPaneOrientation::Horizontal,
			.children = { 0, 1 }, .weights = { 600, 400 } },
	};
	group.root = 2;

	// Fail every backend start after the default shell's.
	harness.failStart = true;
	const auto result = tool.RestoreTerminalGroupLayout({ std::move(group) }, std::nullopt);
	ASSERT_EQ(1u, result.leafTabIds.size());
	EXPECT_FALSE(result.leafTabIds[0][0].has_value());
	EXPECT_FALSE(result.leafTabIds[0][1].has_value());
	EXPECT_EQ(1u, tool.TabCount());
	EXPECT_EQ(1u, tool.GroupLayoutSnapshot().groups.size());
	tool.Close();
}

TEST(TerminalTool, RestoredGroupLeavesNoStrayShellWhenTheActiveLeafIsAShell)
{
	// The untouched default shell is reused only for the FIRST session leaf:
	// when the plan's first leaf is a shell, no reuse happens and the default
	// shell keeps its own group.
	ToolHarness harness;
	terminal::CTerminalTool tool(harness.Dependencies());
	tool.SetWorkingDirectory(L"C:\\project");
	tool.Activate();
	ASSERT_EQ(1u, tool.TabCount());
	const auto defaultShell = tool.ActiveTerminalId();
	ASSERT_TRUE(defaultShell.has_value());

	terminal::TerminalRestoreGroup group;
	group.leaves = {
		{ .workingDirectory = L"C:\\project\\sub" },
		{ .workingDirectory = L"C:\\project", .input = "claude --resume one\r" },
	};
	group.nodes = {
		{ .leaf = 0 },
		{ .leaf = 1 },
		{ .orientation = terminal::TerminalPaneOrientation::Horizontal,
			.children = { 0, 1 }, .weights = { 600, 400 } },
	};
	group.root = 2;
	const auto result = tool.RestoreTerminalGroupLayout({ std::move(group) },
		std::pair{ std::size_t{ 0 }, std::size_t{ 1 } });
	ASSERT_EQ(1u, result.leafTabIds.size());
	// The default shell was not consumed: three terminals, its own group
	// still holds it, the restored group appended after it.
	EXPECT_EQ(3u, tool.TabCount());
	EXPECT_NE(*defaultShell, *result.leafTabIds[0][1]);
	const auto snapshot = tool.GroupLayoutSnapshot();
	ASSERT_EQ(2u, snapshot.groups.size());
	EXPECT_EQ((std::vector<std::uint64_t>{ *defaultShell }), snapshot.groups[0].tabIds);
	EXPECT_EQ(2u, snapshot.groups[1].tabIds.size());
	EXPECT_EQ(*result.leafTabIds[0][1], snapshot.activeTabId);
	tool.Close();
}

// #415 Phase 6: drag and drop of terminals. Messages are sent synchronously and
// the two timers (list hover 0x5348, pane long press) are elapsed by sending
// WM_TIMER, so no test waits for real time.
constexpr UINT_PTR kTestDropHoverTimer = 0x5348;

POINT TerminalListRowPoint( const terminal::CTerminalTool& tool, std::size_t index )
{
	const RECT tabs = tool.TerminalTabsBounds();
	return { tabs.left + 20, tabs.top + static_cast<LONG>(index) * 24 + 12 };
}

std::vector<std::uint64_t> TerminalListOrder( const terminal::CTerminalTool& tool )
{
	std::vector<std::uint64_t> ids;
	for( const auto& row : tool.TerminalListRows() ) ids.push_back(row.tab.id);
	return ids;
}

//! A pane window's rectangle in the tool's client coordinates.
RECT PaneClientRect( const terminal::CTerminalTool& tool, HWND pane )
{
	RECT rect{};
	::GetWindowRect(pane, &rect);
	::MapWindowPoints(nullptr, tool.GetHwnd(), reinterpret_cast<POINT*>(&rect), 2);
	return rect;
}

std::vector<HWND> VisiblePaneWindows( const terminal::CTerminalTool& tool )
{
	std::vector<HWND> result;
	for( HWND child = ::FindWindowExW(tool.GetHwnd(), nullptr, L"SakuraNativeTerminalWindow", nullptr); child;
		child = ::FindWindowExW(tool.GetHwnd(), child, L"SakuraNativeTerminalWindow", nullptr) ) {
		result.push_back(child);
	}
	return result;
}

//! Visible drop overlays owned by `owner` (the test's top-level parent).
std::size_t VisibleDropOverlays( HWND owner )
{
	std::size_t count = 0;
	for( HWND overlay = ::FindWindowExW(nullptr, nullptr, L"SakuraTerminalDropOverlay", nullptr); overlay;
		overlay = ::FindWindowExW(nullptr, overlay, L"SakuraTerminalDropOverlay", nullptr) ) {
		if( ::GetWindow(overlay, GW_OWNER) == owner && ::IsWindowVisible(overlay) ) ++count;
	}
	return count;
}

LPARAM PointLParam( POINT point )
{
	return MAKELPARAM(point.x, point.y);
}

TEST(TerminalTool, DraggingAListRowOntoAnotherGroupsRowMovesTheWholeGroup)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 900, 320 }, 96);
	tool.Activate();
	const auto first = tool.ActiveTerminalId();
	const auto second = tool.AddTerminal();
	const auto third = tool.AddTerminal();
	ASSERT_TRUE(first && second && third);
	ASSERT_TRUE(tool.HasTerminalTabsList());
	ASSERT_EQ((std::vector<std::uint64_t>{ *first, *second, *third }), TerminalListOrder(tool));
	const HWND window = tool.GetHwnd();

	// A click without movement only selects the row.
	::SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, PointLParam(TerminalListRowPoint(tool, 0)));
	::SendMessageW(window, WM_LBUTTONUP, 0, PointLParam(TerminalListRowPoint(tool, 0)));
	EXPECT_EQ(*first, tool.ActiveTerminalId());
	EXPECT_EQ((std::vector<std::uint64_t>{ *first, *second, *third }), TerminalListOrder(tool));

	// Dragging the first group onto the third group's row puts it after that
	// group (upstream moveGroup: a lower source index lands after the target).
	::SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, PointLParam(TerminalListRowPoint(tool, 0)));
	EXPECT_EQ(window, ::GetCapture());
	::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, PointLParam(TerminalListRowPoint(tool, 1)));
	::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, PointLParam(TerminalListRowPoint(tool, 2)));
	EXPECT_EQ((std::vector<std::uint64_t>{ *first, *second, *third }), TerminalListOrder(tool));
	::SendMessageW(window, WM_LBUTTONUP, 0, PointLParam(TerminalListRowPoint(tool, 2)));
	EXPECT_EQ((std::vector<std::uint64_t>{ *second, *third, *first }), TerminalListOrder(tool));
	EXPECT_EQ(*first, tool.ActiveTerminalId());
	EXPECT_NE(window, ::GetCapture());

	// Back onto the first row: a higher source index lands before the target.
	::SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, PointLParam(TerminalListRowPoint(tool, 2)));
	::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, PointLParam(TerminalListRowPoint(tool, 0)));
	::SendMessageW(window, WM_LBUTTONUP, 0, PointLParam(TerminalListRowPoint(tool, 0)));
	EXPECT_EQ((std::vector<std::uint64_t>{ *first, *second, *third }), TerminalListOrder(tool));
	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, DraggingARowToTheListsEmptyAreaMovesItsGroupToTheEnd)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 900, 320 }, 96);
	tool.Activate();
	const auto first = tool.ActiveTerminalId();
	const auto second = tool.AddTerminal();
	const auto third = tool.AddTerminal();
	ASSERT_TRUE(first && second && third);
	const HWND window = tool.GetHwnd();
	const POINT empty = TerminalListRowPoint(tool, 5);
	ASSERT_LT(empty.y, tool.TerminalTabsBounds().bottom - 24);

	::SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, PointLParam(TerminalListRowPoint(tool, 0)));
	::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, PointLParam(empty));
	::SendMessageW(window, WM_LBUTTONUP, 0, PointLParam(empty));
	EXPECT_EQ((std::vector<std::uint64_t>{ *second, *third, *first }), TerminalListOrder(tool));

	// The last group is already at the end: nothing changes.
	::SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, PointLParam(TerminalListRowPoint(tool, 2)));
	::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, PointLParam(empty));
	::SendMessageW(window, WM_LBUTTONUP, 0, PointLParam(empty));
	EXPECT_EQ((std::vector<std::uint64_t>{ *second, *third, *first }), TerminalListOrder(tool));
	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, HoveringARowActivatesItsGroupAndAPaneEdgeDropJoinsIt)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 900, 320 }, 96);
	tool.Activate();
	const auto first = tool.ActiveTerminalId();
	const auto second = tool.AddTerminal();
	ASSERT_TRUE(first && second);
	const HWND window = tool.GetHwnd();

	// Drag T2's row. Its press shows T2's own group; resting on T1's row
	// activates T1's group so T1's pane can take the drop.
	::SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, PointLParam(TerminalListRowPoint(tool, 1)));
	::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, PointLParam(TerminalListRowPoint(tool, 0)));
	EXPECT_EQ(*second, tool.ActiveTerminalId());
	::SendMessageW(window, WM_TIMER, kTestDropHoverTimer, 0);
	EXPECT_EQ(*first, tool.ActiveTerminalId());
	const auto panes = VisiblePaneWindows(tool);
	ASSERT_EQ(1u, panes.size());
	const RECT target = PaneClientRect(tool, panes[0]);
	const POINT leftEdge{ target.left + 10, (target.top + target.bottom) / 2 };
	::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, PointLParam(leftEdge));
	// Only the target half is shown: T2's pane is not visible to dim.
	EXPECT_EQ(1u, VisibleDropOverlays(parent));
	::SendMessageW(window, WM_LBUTTONUP, 0, PointLParam(leftEdge));
	EXPECT_EQ(0u, VisibleDropOverlays(parent));

	const auto snapshot = tool.GroupLayoutSnapshot();
	ASSERT_EQ(1u, snapshot.groups.size());
	EXPECT_EQ((std::vector<std::uint64_t>{ *second, *first }), snapshot.groups[0].tabIds);
	EXPECT_EQ(*second, snapshot.activeTabId);
	EXPECT_EQ(2u, tool.VisiblePaneCount());
	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, LongPressOnAPaneGrabsItAndDropsItOnTheNearestEdge)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 900, 320 }, 96);
	tool.Activate();
	const auto first = tool.ActiveTerminalId();
	ASSERT_TRUE(tool.SplitTerminalRight());
	const auto second = tool.ActiveTerminalId();
	ASSERT_TRUE(first && second);
	auto panes = VisiblePaneWindows(tool);
	ASSERT_EQ(2u, panes.size());
	const HWND window = tool.GetHwnd();

	// Moving past the drag rectangle before the long press keeps the press an
	// ordinary selection: the elapsed timer grabs nothing.
	::SendMessageW(panes[1], WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
	::SendMessageW(panes[1], WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(80, 40));
	::SendMessageW(panes[1], WM_TIMER, terminal::CTerminalWnd::kPaneLongPressTimerId, 0);
	EXPECT_NE(window, ::GetCapture());
	::SendMessageW(panes[1], WM_LBUTTONUP, 0, MAKELPARAM(80, 40));
	EXPECT_EQ(0u, VisibleDropOverlays(parent));

	// A held press grabs the pane: the tool takes the pointer and dims it.
	::SendMessageW(panes[1], WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
	::SendMessageW(panes[1], WM_TIMER, terminal::CTerminalWnd::kPaneLongPressTimerId, 0);
	EXPECT_EQ(window, ::GetCapture());
	EXPECT_EQ(1u, VisibleDropOverlays(parent));
	const RECT target = PaneClientRect(tool, panes[0]);
	const POINT leftEdge{ target.left + 10, (target.top + target.bottom) / 2 };
	::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, PointLParam(leftEdge));
	EXPECT_EQ(2u, VisibleDropOverlays(parent));
	::SendMessageW(window, WM_LBUTTONUP, 0, PointLParam(leftEdge));
	EXPECT_EQ(0u, VisibleDropOverlays(parent));
	EXPECT_NE(window, ::GetCapture());

	auto snapshot = tool.GroupLayoutSnapshot();
	ASSERT_EQ(1u, snapshot.groups.size());
	EXPECT_EQ((std::vector<std::uint64_t>{ *second, *first }), snapshot.groups[0].tabIds);
	EXPECT_EQ(*second, snapshot.activeTabId);

	// The bottom half of the other pane stacks the grabbed one below it.
	panes = VisiblePaneWindows(tool);
	ASSERT_EQ(2u, panes.size());
	const HWND grabbed = panes[0];
	::SendMessageW(grabbed, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
	::SendMessageW(grabbed, WM_TIMER, terminal::CTerminalWnd::kPaneLongPressTimerId, 0);
	const RECT other = PaneClientRect(tool, panes[1]);
	const POINT bottomEdge{ (other.left + other.right) / 2, other.bottom - 5 };
	::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, PointLParam(bottomEdge));
	::SendMessageW(window, WM_LBUTTONUP, 0, PointLParam(bottomEdge));
	snapshot = tool.GroupLayoutSnapshot();
	ASSERT_EQ(1u, snapshot.groups.size());
	EXPECT_EQ((std::vector<std::uint64_t>{ *first, *second }), snapshot.groups[0].tabIds);
	const auto& root = snapshot.groups[0].nodes[snapshot.groups[0].root];
	EXPECT_EQ(terminal::TerminalPaneOrientation::Vertical, root.orientation);
	tool.Close();
	::DestroyWindow(parent);
}

TEST(TerminalTool, EscapeRightPressAndCaptureLossCancelATerminalDrag)
{
	ToolHarness harness;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 900, 320 }, 96);
	tool.Activate();
	const auto first = tool.ActiveTerminalId();
	ASSERT_TRUE(tool.SplitTerminalRight());
	const auto second = tool.ActiveTerminalId();
	ASSERT_TRUE(first && second);
	const HWND window = tool.GetHwnd();
	const auto before = tool.GroupLayoutSnapshot().groups[0].tabIds;

	const auto grab = [&] {
		const auto panes = VisiblePaneWindows(tool);
		::SendMessageW(panes[1], WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
		::SendMessageW(panes[1], WM_TIMER, terminal::CTerminalWnd::kPaneLongPressTimerId, 0);
		const RECT target = PaneClientRect(tool, panes[0]);
		const POINT leftEdge{ target.left + 10, (target.top + target.bottom) / 2 };
		::SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, PointLParam(leftEdge));
		return leftEdge;
	};

	// Esc, wherever focus is, ends the drag and never reaches the shell.
	auto point = grab();
	ASSERT_EQ(2u, VisibleDropOverlays(parent));
	MSG escape{ VisiblePaneWindows(tool)[1], WM_KEYDOWN, VK_ESCAPE, 0 };
	EXPECT_TRUE(tool.PreTranslateMessage(escape));
	EXPECT_EQ(0u, VisibleDropOverlays(parent));
	EXPECT_NE(window, ::GetCapture());
	::SendMessageW(window, WM_LBUTTONUP, 0, PointLParam(point));
	EXPECT_EQ(before, tool.GroupLayoutSnapshot().groups[0].tabIds);

	// A right press cancels, and its release does not open the context menu.
	point = grab();
	::SendMessageW(window, WM_RBUTTONDOWN, MK_LBUTTON | MK_RBUTTON, PointLParam(point));
	EXPECT_EQ(0u, VisibleDropOverlays(parent));
	::SendMessageW(window, WM_RBUTTONUP, MK_LBUTTON, PointLParam(point));
	::SendMessageW(window, WM_LBUTTONUP, 0, PointLParam(point));
	EXPECT_EQ(before, tool.GroupLayoutSnapshot().groups[0].tabIds);

	// Losing capture (another window took the pointer) cancels.
	point = grab();
	ASSERT_EQ(window, ::GetCapture());
	::ReleaseCapture();
	EXPECT_EQ(0u, VisibleDropOverlays(parent));
	::SendMessageW(window, WM_LBUTTONUP, 0, PointLParam(point));
	EXPECT_EQ(before, tool.GroupLayoutSnapshot().groups[0].tabIds);

	// Closing the tool mid-drag leaves no overlay behind.
	static_cast<void>(grab());
	ASSERT_EQ(2u, VisibleDropOverlays(parent));
	tool.Close();
	EXPECT_EQ(0u, VisibleDropOverlays(parent));
	::DestroyWindow(parent);
}

TEST(TerminalTool, LongPressNeedsADropTargetAndReleasesAReportingApplicationsPress)
{
	ToolHarness harness;
	// SGR mouse reporting: the application receives the press and the release.
	harness.scriptedOutput = "\x1b[?1000h\x1b[?1006h";
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(harness.Dependencies());
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 900, 320 }, 96);
	tool.Activate();
	const HWND window = tool.GetHwnd();

	// One terminal has nowhere to go: the long press stays an ordinary press.
	const auto panes = VisiblePaneWindows(tool);
	ASSERT_EQ(1u, panes.size());
	::SendMessageW(panes[0], WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
	::SendMessageW(panes[0], WM_TIMER, terminal::CTerminalWnd::kPaneLongPressTimerId, 0);
	EXPECT_NE(window, ::GetCapture());
	::SendMessageW(panes[0], WM_LBUTTONUP, 0, MAKELPARAM(40, 40));

	ASSERT_TRUE(tool.SplitTerminalRight());
	ASSERT_GE(harness.backends.size(), 2u);
	const auto& backend = harness.backends[1];
	const auto split = tool.ActiveTerminalId();
	ASSERT_TRUE(split);
	auto* pane = tool.RendererForTab(*split);
	ASSERT_NE(nullptr, pane);
	// ReadOutput can publish its byte offset before the UI receives the
	// wake that applies both mouse modes to this pane.
	ASSERT_TRUE(WaitUntil([&] {
		PumpToolMessages(window);
		const auto* model = pane->Model();
		return model && model->Modes().mouseButtonTracking && model->Modes().mouseSgrEncoding;
	}, 2000ms));
	ASSERT_EQ(2u, VisiblePaneWindows(tool).size());
	const auto baseline = backend->writtenBytes.load();
	::SendMessageW(pane->GetHwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
	ASSERT_TRUE(WaitUntil([&] { return backend->writtenBytes.load() > baseline; }, 2000ms));
	const auto afterPress = backend->writtenBytes.load();
	::SendMessageW(pane->GetHwnd(), WM_TIMER, terminal::CTerminalWnd::kPaneLongPressTimerId, 0);
	EXPECT_EQ(window, ::GetCapture());
	// The release is the press's SGR sequence with a final 'm': the same length.
	EXPECT_TRUE(WaitUntil([&] { return backend->writtenBytes.load() == afterPress + (afterPress - baseline); }, 2000ms));
	::SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(40, 40));
	EXPECT_NE(window, ::GetCapture());
	tool.Close();
	::DestroyWindow(parent);
}

// ---- Phase 17 D1: the resize's scrollback change must reach the pane ----

namespace {

std::wstring PaneRowText( const terminal::TerminalRow& row )
{
	std::wstring text;
	for( const auto& cell : row.cells ) {
		if( cell.continuation ) continue;
		if( cell.length != 0 ) text.append(cell.Text());
	}
	return text;
}

void ModelPrint( terminal::TerminalModel& model, std::u32string_view text )
{
	for( const auto ch : text ) {
		if( ch < 32 ) model.ExecuteControl(static_cast<wchar_t>(ch));
		else model.Print(ch);
	}
}

std::wstring PaneTopText( const terminal::CTerminalWnd& pane )
{
	const auto top = pane.GetViewportDiagnostic().topRow;
	const auto* row = terminal::GetTerminalRow(*pane.Model(), top);
	return row ? PaneRowText(*row) : std::wstring();
}

} // namespace

// T1a / D1(a): a panel rows-only shrink driven through the real
// `ResizeTab -> resize -> ApplyScrollbackChange` chain must keep the
// scrolled pane's top text and its selection text.
TEST(TerminalTool, PaneRowsShrinkKeepsTheScrolledTopAndSelection)
{
	ToolHarness harness;
	std::string output;
	for( int line = 0; line < 80; ++line )
		output += "L" + std::to_string(line) + " filler text padding to one hundred columns of width filler text filler text filler\r\n";
	harness.scriptedOutput = output;
	const auto runtime = SharedRuntime(harness);
	auto dependencies = harness.Dependencies();
	dependencies.runtimeService = runtime;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(std::move(dependencies));
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 800, 400 }, 96);
	tool.Activate();
	PumpToolMessages(tool.GetHwnd());
	ASSERT_EQ(1u, tool.TabCount());
	const auto tabId = *tool.ActiveTerminalId();
	auto* pane = tool.RendererForTab(tabId);
	ASSERT_NE(nullptr, pane);
	ASSERT_TRUE(WaitUntil([&] {
		PumpToolMessages(tool.GetHwnd());
		return pane->Model() && pane->Model()->ScrollbackSize() > 0;
	}, 2000ms));
	const auto panes = VisiblePaneWindows(tool);
	ASSERT_EQ(1u, panes.size());
	for( int wheel = 0; wheel < 6; ++wheel )
		::SendMessageW(panes[0], WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
	const auto before = pane->GetViewportDiagnostic();
	ASSERT_GT(before.scrollOffset, 0u);
	const auto topText = PaneTopText(*pane);
	ASSERT_FALSE(topText.empty());
	// Select inside the scrolled viewport: the points sit in scrollback space.
	::SendMessageW(panes[0], WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(8, 40));
	::SendMessageW(panes[0], WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(240, 80));
	::SendMessageW(panes[0], WM_LBUTTONUP, 0, MAKELPARAM(240, 80));
	ASSERT_TRUE(pane->HasSelection());
	const auto selected = pane->SelectedText();
	ASSERT_FALSE(selected.empty());

	// A rows-only shrink through the tool's real relayout path.
	tool.Layout(RECT{ 0, 0, 800, 200 }, 96);
	PumpToolMessages(tool.GetHwnd());
	const auto after = PaneTopText(*pane);
	ASSERT_FALSE(after.empty());
	EXPECT_EQ(topText, after);
	EXPECT_EQ(selected, pane->SelectedText());
	tool.Close();
	runtime->BeginClose();
	::DestroyWindow(parent);
}

// T1 / D1(a): a column reflow through the tool's real relayout path must
// keep the scrolled pane's top text and its selection text.
TEST(TerminalTool, PaneColumnReflowKeepsTheScrolledTopAndSelection)
{
	ToolHarness harness;
	std::string output;
	for( int line = 0; line < 80; ++line )
		output += "L" + std::to_string(line) + " filler text padding to one hundred columns of width filler text filler text filler\r\n";
	harness.scriptedOutput = output;
	const auto runtime = SharedRuntime(harness);
	auto dependencies = harness.Dependencies();
	dependencies.runtimeService = runtime;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(std::move(dependencies));
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 800, 400 }, 96);
	tool.Activate();
	PumpToolMessages(tool.GetHwnd());
	ASSERT_EQ(1u, tool.TabCount());
	const auto tabId = *tool.ActiveTerminalId();
	auto* pane = tool.RendererForTab(tabId);
	ASSERT_NE(nullptr, pane);
	ASSERT_TRUE(WaitUntil([&] {
		PumpToolMessages(tool.GetHwnd());
		return pane->Model() && pane->Model()->ScrollbackSize() > 0;
	}, 2000ms));
	const auto panes = VisiblePaneWindows(tool);
	ASSERT_EQ(1u, panes.size());
	for( int wheel = 0; wheel < 6; ++wheel )
		::SendMessageW(panes[0], WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
	ASSERT_GT(pane->GetViewportDiagnostic().scrollOffset, 0u);
	const auto topText = PaneTopText(*pane);
	ASSERT_FALSE(topText.empty());
	::SendMessageW(panes[0], WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(8, 40));
	::SendMessageW(panes[0], WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(240, 80));
	::SendMessageW(panes[0], WM_LBUTTONUP, 0, MAKELPARAM(240, 80));
	ASSERT_TRUE(pane->HasSelection());
	const auto selected = pane->SelectedText();
	ASSERT_FALSE(selected.empty());

	// Halve the client width: a column reflow through ResizeTab.
	tool.Layout(RECT{ 0, 0, 400, 400 }, 96);
	PumpToolMessages(tool.GetHwnd());
	const auto after = PaneTopText(*pane);
	ASSERT_FALSE(after.empty());
	EXPECT_EQ(topText.substr(0, after.size()), after);
	EXPECT_EQ(selected, pane->SelectedText());
	tool.Close();
	runtime->BeginClose();
	::DestroyWindow(parent);
}

// T1b / D1(b): a runtime `Resize` whose change is drained once and applied
// to the pane must keep the same scrolled top text.
TEST(TerminalTool, RuntimeResizeDrainsIntoThePaneAndAnchors)
{
	ToolHarness harness;
	std::string output;
	for( int line = 0; line < 80; ++line )
		output += "L" + std::to_string(line) + " filler text padding to one hundred columns of width filler text filler text filler\r\n";
	harness.scriptedOutput = output;
	const auto runtime = SharedRuntime(harness);
	auto dependencies = harness.Dependencies();
	dependencies.runtimeService = runtime;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(std::move(dependencies));
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 800, 400 }, 96);
	tool.Activate();
	PumpToolMessages(tool.GetHwnd());
	ASSERT_EQ(1u, tool.TabCount());
	const auto tabId = *tool.ActiveTerminalId();
	auto* pane = tool.RendererForTab(tabId);
	ASSERT_NE(nullptr, pane);
	const auto instanceId = tool.TerminalProjectionSnapshot().front().instanceId;
	ASSERT_TRUE(instanceId.IsValid());
	ASSERT_TRUE(WaitUntil([&] {
		PumpToolMessages(tool.GetHwnd());
		return pane->Model() && pane->Model()->ScrollbackSize() > 0;
	}, 2000ms));
	const auto panes = VisiblePaneWindows(tool);
	ASSERT_EQ(1u, panes.size());
	for( int wheel = 0; wheel < 6; ++wheel )
		::SendMessageW(panes[0], WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
	ASSERT_GT(pane->GetViewportDiagnostic().scrollOffset, 0u);
	const auto topText = PaneTopText(*pane);
	ASSERT_FALSE(topText.empty());

	// A column reflow through the runtime path, drained once and applied
	// as the pane sink does.
	const auto instance = runtime->Instance(instanceId);
	ASSERT_TRUE(instance != nullptr);
	terminal::TerminalResizeRequest resize;
	resize.operationId = MakeOperation(7);
	resize.target = instance->Snapshot().coordinate;
	resize.size = { static_cast<std::uint16_t>(pane->Model()->Columns() / 2),
		static_cast<std::uint16_t>(pane->Model()->RowCount()) };
	ASSERT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, runtime->Resize(resize).code);
	const auto drained = runtime->DrainOutput(instanceId);
	pane->ApplyScrollbackChange(drained.scrollbackChange);
	const auto after = PaneTopText(*pane);
	ASSERT_FALSE(after.empty());
	EXPECT_EQ(topText.substr(0, after.size()), after);
	tool.Close();
	runtime->BeginClose();
	::DestroyWindow(parent);
}

// T1c / D1(c): two resizes plus output drained at once must apply each
// renumbering and each append exactly once, in order.
TEST(TerminalTool, OrderedResizesAndOutputApplyEachStepInOrder)
{
	ToolHarness harness;
	std::string output;
	for( int line = 0; line < 80; ++line )
		output += "L" + std::to_string(line) + " filler text padding to one hundred columns of width filler text filler text filler\r\n";
	harness.scriptedOutput = output;
	const auto runtime = SharedRuntime(harness);
	auto dependencies = harness.Dependencies();
	dependencies.runtimeService = runtime;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(std::move(dependencies));
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 800, 400 }, 96);
	tool.Activate();
	PumpToolMessages(tool.GetHwnd());
	ASSERT_EQ(1u, tool.TabCount());
	const auto tabId = *tool.ActiveTerminalId();
	auto* pane = tool.RendererForTab(tabId);
	ASSERT_NE(nullptr, pane);
	const auto instanceId = tool.TerminalProjectionSnapshot().front().instanceId;
	ASSERT_TRUE(instanceId.IsValid());
	ASSERT_TRUE(WaitUntil([&] {
		PumpToolMessages(tool.GetHwnd());
		return pane->Model() && pane->Model()->ScrollbackSize() > 0;
	}, 2000ms));
	const auto panes = VisiblePaneWindows(tool);
	ASSERT_EQ(1u, panes.size());
	for( int wheel = 0; wheel < 6; ++wheel )
		::SendMessageW(panes[0], WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
	ASSERT_GT(pane->GetViewportDiagnostic().scrollOffset, 0u);
	const auto topText = PaneTopText(*pane);
	ASSERT_FALSE(topText.empty());

	// Two column resizes plus output before a single drain.
	const auto instance = runtime->Instance(instanceId);
	ASSERT_TRUE(instance != nullptr);
	const auto columns = pane->Model()->Columns();
	const auto rows = pane->Model()->RowCount();
	terminal::TerminalResizeRequest first;
	first.operationId = MakeOperation(8);
	first.target = instance->Snapshot().coordinate;
	first.size = { static_cast<std::uint16_t>(columns / 2), static_cast<std::uint16_t>(rows) };
	ASSERT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, runtime->Resize(first).code);
	terminal::TerminalResizeRequest second;
	second.operationId = MakeOperation(9);
	second.target = instance->Snapshot().coordinate;
	second.size = { static_cast<std::uint16_t>(columns / 4), static_cast<std::uint16_t>(rows) };
	ASSERT_EQ(terminal::TerminalRuntimeOperationCode::Succeeded, runtime->Resize(second).code);
	// More output lands between the resize and the drain.
	auto* model = runtime->Model(instanceId);
	ASSERT_NE(nullptr, model);
	ModelPrint(*model, U"post-resize output line\r\n");
	const auto drained = runtime->DrainOutput(instanceId);
	pane->ApplyScrollbackChange(drained.scrollbackChange);
	const auto after = PaneTopText(*pane);
	ASSERT_FALSE(after.empty());
	EXPECT_EQ(topText.substr(0, after.size()), after);
	tool.Close();
	runtime->BeginClose();
	::DestroyWindow(parent);
}

// Phase 18 item 4: a layout change altering rows AND columns at once,
// driven through the real `CTerminalTool -> ResizeTab -> instance ->
// sink` path, must keep the scrolled pane's top text and its selection
// text (D7's anchor must not read the new row count).
TEST(TerminalTool, PaneRowsAndColumnsShrinkKeepsTheScrolledTopAndSelection)
{
	ToolHarness harness;
	std::string output;
	for( int line = 0; line < 80; ++line )
		output += "L" + std::to_string(line) + " filler text padding to one hundred columns of width filler text filler text filler\r\n";
	harness.scriptedOutput = output;
	const auto runtime = SharedRuntime(harness);
	auto dependencies = harness.Dependencies();
	dependencies.runtimeService = runtime;
	const HWND parent = CreateHiddenParentWindow();
	ASSERT_NE(nullptr, parent);
	terminal::CTerminalTool tool(std::move(dependencies));
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 800, 400 }, 96);
	tool.Activate();
	PumpToolMessages(tool.GetHwnd());
	ASSERT_EQ(1u, tool.TabCount());
	const auto tabId = *tool.ActiveTerminalId();
	auto* pane = tool.RendererForTab(tabId);
	ASSERT_NE(nullptr, pane);
	ASSERT_TRUE(WaitUntil([&] {
		PumpToolMessages(tool.GetHwnd());
		return pane->Model() && pane->Model()->ScrollbackSize() > 0;
	}, 2000ms));
	const auto panes = VisiblePaneWindows(tool);
	ASSERT_EQ(1u, panes.size());
	for( int wheel = 0; wheel < 6; ++wheel )
		::SendMessageW(panes[0], WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
	ASSERT_GT(pane->GetViewportDiagnostic().scrollOffset, 0u);
	const auto topText = PaneTopText(*pane);
	ASSERT_FALSE(topText.empty());
	::SendMessageW(panes[0], WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(8, 40));
	::SendMessageW(panes[0], WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(240, 80));
	::SendMessageW(panes[0], WM_LBUTTONUP, 0, MAKELPARAM(240, 80));
	ASSERT_TRUE(pane->HasSelection());
	const auto selected = pane->SelectedText();
	ASSERT_FALSE(selected.empty());

	// Halve width AND height: rows and columns change in one relayout.
	tool.Layout(RECT{ 0, 0, 400, 200 }, 96);
	PumpToolMessages(tool.GetHwnd());
	const auto after = PaneTopText(*pane);
	ASSERT_FALSE(after.empty());
	EXPECT_EQ(topText.substr(0, after.size()), after);
	EXPECT_EQ(selected, pane->SelectedText());
	tool.Close();
	runtime->BeginClose();
	::DestroyWindow(parent);
}

} // namespace
