/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"
#include "platform/foundation/ListenerRegistry.h"
#include <numeric>
#include <iterator>
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/tasks/TaskExecutionService.h"

#include "remote/identity/RemoteIdentity.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <thread>
#include <utility>

namespace workbench::tasks {
namespace {

using TaskListenerRegistry = platform::foundation::ListenerRegistry<
	std::uint64_t, TaskExecutionListener, ITaskExecutionSubscription>;

// A reservation must reach both its lookup and its replay journal before
// becoming visible. The caller holds the service mutex for the whole scope.
template<class Map>
class PendingInsertion final {
public:
	PendingInsertion(Map& entries, typename Map::iterator position) noexcept
		: m_entries(entries), m_position(position) {}
	PendingInsertion(const PendingInsertion&) = delete;
	PendingInsertion& operator=(const PendingInsertion&) = delete;
	~PendingInsertion() { if (!m_committed) m_entries.erase(m_position); }
	void Commit() noexcept { m_committed = true; }

private:
	Map& m_entries;
	const typename Map::iterator m_position;
	bool m_committed{};
};

constexpr std::size_t kMaximumOperationIdBytes = 160;
constexpr std::size_t kMaximumDiagnosticCharacters = 4'096;
constexpr std::size_t kMaximumTaskLabelCharacters = 256;
constexpr std::size_t kMaximumTaskArguments = 64;
constexpr std::size_t kMaximumTaskPayloadCharacters = 64U * 1024U;
constexpr std::uint16_t kMaximumTerminalColumns = 1'000;
constexpr std::uint16_t kMaximumTerminalRows = 1'000;

bool IsBoundedText(const std::wstring_view value, const std::size_t maximum = 4'096) noexcept
{
	return !value.empty() && value.size() <= maximum
		&& std::none_of(value.begin(), value.end(), [](const wchar_t character) { return character <= 0x1f || character == 0x7f; });
}

bool IsBoundedArgument(const std::wstring_view value) noexcept
{
	return value.size() <= 4'096
		&& std::none_of(value.begin(), value.end(), [](const wchar_t character) { return character <= 0x1f || character == 0x7f; });
}

bool IsValidStartDefinition(const TaskExecutionStartRequest& request) noexcept
{
	const auto& definition = request.Definition();
	if (!definition.IsRunnable() || !IsBoundedText(definition.Label(), kMaximumTaskLabelCharacters)
		|| !IsBoundedText(definition.Command()) || definition.Arguments().size() > kMaximumTaskArguments
		|| definition.Environment().size() > 64
		|| (definition.WorkingDirectory() && !IsBoundedText(*definition.WorkingDirectory()))
		|| request.InitialSize().Empty()
		|| request.InitialSize().Columns() > kMaximumTerminalColumns || request.InitialSize().Rows() > kMaximumTerminalRows) return false;
	std::size_t total = definition.Label().size() + definition.Command().size();
	if (definition.WorkingDirectory()) total += definition.WorkingDirectory()->size();
	for (const auto& argument : definition.Arguments()) {
		// Empty arguments are meaningful process/shell tokens and must survive
		// unchanged; only their size and control-character content are bounded.
		if (!IsBoundedArgument(argument) || argument.size() > kMaximumTaskPayloadCharacters - total) return false;
		total += argument.size();
	}
	for (const auto& [name, value] : definition.Environment()) {
		if (!IsBoundedText(name, 128) || name.find(L'=') != std::wstring::npos
			|| value.size() > 16 * 1024 || value.find(L'\0') != std::wstring::npos) return false;
		total += name.size() + value.size();
	}
	return total <= kMaximumTaskPayloadCharacters;
}

bool IsLinuxPath(std::wstring_view path) noexcept
{
	return remote::IsRemoteWorkspaceValid(path) && path.find(L'\\') == path.npos &&
		std::none_of(path.begin(), path.end(), [](wchar_t c) { return c >= 0x80 && c <= 0x9f; });
}

bool ResolveLinuxDirectory(const std::wstring& folder, std::wstring& directory)
{
	// Lexical POSIX operations only. The Linux backend validates traversal
	// and symlinks again at execution time.
	if (!directory.starts_with(L'/')) {
		std::wstring_view relative = directory;
		while (relative.starts_with(L"./")) relative.remove_prefix(2);
		if (relative == L"." || relative.empty()) directory = folder;
		else directory = folder + (folder == L"/" ? L"" : L"/") + std::wstring(relative);
	}
	return IsLinuxPath(directory) && directory.starts_with(folder) &&
		(folder == L"/" || directory.size() == folder.size() || directory[folder.size()] == L'/');
}

// Resolve exactly once, against the artifact's own folder. Text inserted from
// the filesystem must never be reparsed as a template or executable script.
std::optional<TaskTerminalLaunchRequest> PrepareTaskLaunch(const TaskExecutionStartRequest& request)
{
	const auto& definition = request.Definition();
	std::optional<TaskRemoteScope> remoteScope;
	std::wstring folder;
	const bool linuxSource = definition.SourceUri() && definition.SourceUri()->Scheme() == L"vscode-remote";
	const bool linuxFolder = definition.FolderUri() && definition.FolderUri()->Scheme() == L"vscode-remote";
	if (linuxSource || linuxFolder) {
		if (!linuxSource || !linuxFolder) return std::nullopt;
		const auto& source = *definition.SourceUri();
		const auto& root = *definition.FolderUri();
		remoteScope.emplace(root, definition.Generation());
		if (!remoteScope->IsValid() || !source.HasAuthority() || source.Query() || source.Fragment() ||
			source.Authority() != root.Authority()) return std::nullopt;
		folder = root.Path();
		const auto expected = folder + (folder == L"/" ? L".vscode/tasks.json" : L"/.vscode/tasks.json");
		if (source.Path() != expected) return std::nullopt;
	}
	else if (definition.FolderUri()) {
		auto path = definition.FolderUri()->ToWindowsPath();
		if (!path || !IsBoundedText(*path.Value()) || !std::filesystem::path(*path.Value()).is_absolute()) return std::nullopt;
		folder = std::move(path).TakeValue();
	}
	constexpr std::wstring_view placeholder = L"${workspaceFolder}";
	std::size_t total = definition.Label().size();
	const auto expand = [&](std::wstring_view input, std::wstring& result, std::size_t maximum = 4096) {
		while (true) {
			const auto pos = input.find(L"${");
			if (pos == std::wstring_view::npos) break;
			if (folder.empty() || !input.substr(pos).starts_with(placeholder)
				|| result.size() + pos + folder.size() > maximum) return false;
			result.append(input.substr(0, pos)).append(folder);
			input.remove_prefix(pos + placeholder.size());
			if (linuxFolder && folder == L"/" && input.starts_with(L'/')) input.remove_prefix(1);
		}
		if (result.size() + input.size() > maximum) return false;
		result.append(input);
		total += result.size();
		return total <= kMaximumTaskPayloadCharacters;
	};
	std::wstring workingDirectory;
	std::wstring executable;
	std::vector<std::wstring> processArguments;
	std::vector<terminal::TerminalEnvironmentOverride> overrides;
	if (definition.WorkingDirectory()) {
		if (!expand(*definition.WorkingDirectory(), workingDirectory)) return std::nullopt;
		if (linuxFolder) {
			total -= workingDirectory.size();
			if (!ResolveLinuxDirectory(folder, workingDirectory)) return std::nullopt;
			total += workingDirectory.size();
		}
		else {
			const std::filesystem::path directory(workingDirectory);
			if (directory.is_relative()) {
				if (folder.empty() || directory.has_root_path()) return std::nullopt;
				total -= workingDirectory.size();
				workingDirectory = (std::filesystem::path(folder) / directory).lexically_normal().native();
				if (!IsBoundedText(workingDirectory)) return std::nullopt;
				total += workingDirectory.size();
			}
		}
	}
	else {
		workingDirectory = folder;
		total += folder.size();
	}
	std::wstring shellCommand;
	std::vector<std::wstring> shellArguments;
	bool shellCommandIsPath = false;
	const bool shell = definition.ExecutionKind() == ETaskExecutionKind::Shell;
	if (shell && definition.Command().find(placeholder) != std::wstring::npos) {
		// Only support the executable form. Substituting user-controlled paths
		// into arbitrary shell source would require a shell-specific parser.
		if (!definition.Command().starts_with(placeholder) || definition.Command().size() <= placeholder.size()
			|| (definition.Command()[placeholder.size()] != L'/' &&
				(linuxFolder || definition.Command()[placeholder.size()] != L'\\'))) return std::nullopt;
		shellCommandIsPath = true;
	}
	if (!expand(definition.Command(), shell ? shellCommand : executable)) return std::nullopt;
	if (linuxFolder && shellCommandIsPath && !IsLinuxPath(shellCommand)) return std::nullopt;
	auto& arguments = shell ? shellArguments : processArguments;
	arguments.reserve(definition.Arguments().size());
	const auto& sources = definition.Arguments();
	if (!std::accumulate(sources.begin(), sources.end(), true, [&](bool valid, const auto& argument) {
		return valid && expand(argument, arguments.emplace_back());
	})) return std::nullopt;
	overrides.reserve(definition.Environment().size());
	for (const auto& [name, value] : definition.Environment()) {
		if (linuxFolder && name.find(L"${") != name.npos) return std::nullopt;
		total += name.size();
		std::wstring resolved;
		if (!expand(value, resolved, 16 * 1024)) return std::nullopt;
		overrides.push_back({ name, std::move(resolved) });
	}
	terminal::TerminalLaunchOptions options{ std::move(executable), std::move(processArguments),
		std::move(workingDirectory), request.InitialSize() };
	options.ReplaceEnvironment(std::move(overrides));
	return std::optional<TaskTerminalLaunchRequest>(std::in_place,
		definition.ExecutionKind(), std::move(options), std::move(shellCommand),
		std::move(shellArguments), shellCommandIsPath, std::move(remoteScope));
}

std::wstring BoundedDiagnostic(const std::wstring_view value) noexcept
{
	// A missing diagnostic must never prevent the terminal transition itself.
	try { return std::wstring(value.substr(0, kMaximumDiagnosticCharacters)); }
	catch (const std::bad_alloc&) { return {}; }
}

void AppendToken(std::string& destination, const std::string_view value)
{
	destination.append(std::to_string(value.size()));
	destination.push_back(':');
	destination.append(value);
	destination.push_back(';');
}

void AppendWideToken(std::string& destination, const std::wstring_view value)
{
	AppendToken(destination, std::string(reinterpret_cast<const char*>(value.data()), value.size() * sizeof(wchar_t)));
}

void AppendOperation(std::string& destination, const TaskExecutionOperation& operation)
{
	AppendToken(destination, operation.Id());
	AppendToken(destination, operation.ExpectedRevision() ? std::to_string(*operation.ExpectedRevision()) : "-");
}

std::string StartFingerprint(const TaskExecutionStartRequest& request)
{
	std::string result("start;");
	AppendOperation(result, request.Operation());
	const auto& definition = request.Definition();
	AppendWideToken(result, definition.Label());
	AppendToken(result, std::to_string(static_cast<unsigned int>(definition.ExecutionKind())));
	AppendWideToken(result, definition.Command());
	AppendToken(result, std::to_string(definition.Arguments().size()));
	for (const auto& argument : definition.Arguments()) AppendWideToken(result, argument);
	AppendWideToken(result, definition.WorkingDirectory().value_or(L""));
	AppendWideToken(result, definition.FolderUri() ? definition.FolderUri()->ToString() : L"");
	if (definition.FolderUri() && definition.FolderUri()->Scheme() == L"vscode-remote") {
		AppendWideToken(result, definition.SourceUri()->ToString());
		AppendToken(result, std::to_string(definition.Generation()));
		AppendToken(result, std::to_string(definition.Revision()));
	}
	AppendToken(result, std::to_string(definition.Environment().size()));
	for (const auto& [name, value] : definition.Environment()) {
		AppendWideToken(result, name);
		AppendWideToken(result, value);
	}
	AppendToken(result, std::to_string(request.InitialSize().Columns()));
	AppendToken(result, std::to_string(request.InitialSize().Rows()));
	return result;
}

std::string MutationFingerprint(const char* verb, const TaskExecutionRunMutationRequest& request)
{
	std::string result(verb);
	result.push_back(';');
	AppendOperation(result, request.operation);
	AppendToken(result, std::to_string(request.runId));
	return result;
}

ETaskExecutionChangeKind ChangeForState(const ETaskExecutionRunState state) noexcept
{
	switch (state) {
	case ETaskExecutionRunState::Starting: return ETaskExecutionChangeKind::RunStarted;
	case ETaskExecutionRunState::Running: return ETaskExecutionChangeKind::RunRunning;
	case ETaskExecutionRunState::Cancelling: return ETaskExecutionChangeKind::RunCancelling;
	case ETaskExecutionRunState::Closing: return ETaskExecutionChangeKind::RunClosing;
	case ETaskExecutionRunState::Exited: return ETaskExecutionChangeKind::RunExited;
	case ETaskExecutionRunState::Cancelled: return ETaskExecutionChangeKind::RunCancelled;
	case ETaskExecutionRunState::Failed: return ETaskExecutionChangeKind::RunFailed;
	case ETaskExecutionRunState::Closed: return ETaskExecutionChangeKind::RunClosed;
	}
	return ETaskExecutionChangeKind::RunFailed;
}

} // namespace

bool TaskRemoteScope::IsValid() const noexcept
{
	if (!generation || folderUri.Scheme() != L"vscode-remote" || !folderUri.HasAuthority() ||
		folderUri.Query() || folderUri.Fragment() || !IsLinuxPath(folderUri.Path())) return false;
	const std::wstring_view authority = folderUri.Authority();
	constexpr std::wstring_view wsl = L"wsl+";
	constexpr std::wstring_view ssh = L"ssh-remote+";
	return (authority.starts_with(wsl) && remote::IsValidRemoteTarget(remote::RemoteKind::Wsl, authority.substr(wsl.size()))) ||
		(authority.starts_with(ssh) && remote::IsValidRemoteTarget(remote::RemoteKind::Ssh, authority.substr(ssh.size())));
}

bool TaskRemoteScope::Matches(const TaskRemoteScope& other) const noexcept
{
	return IsValid() && other.IsValid() && generation == other.generation &&
		folderUri.Authority() == other.folderUri.Authority() && folderUri.Path() == other.folderUri.Path();
}

struct TaskExecutionService::Impl final : std::enable_shared_from_this<Impl> {
	enum class EStopLifecycle : std::uint8_t { Active, Stopping, Stopped };
	struct Run final {
	private:
		friend struct Impl;
		friend class TaskExecutionService;
		std::uint64_t id{};
		std::wstring label;
		ETaskExecutionKind executionKind{};
		ETaskExecutionRunState state{ ETaskExecutionRunState::Starting };
		std::uint32_t exitCode{};
		std::wstring diagnostic;
		std::shared_ptr<ITaskExecutionSession> session;
		std::shared_ptr<ITaskRunObserver> observer;
		std::string closingOperationId;
		std::string closingFingerprint;
		ETaskExecutionOperationReason closeFailureReason{ ETaskExecutionOperationReason::None };
		bool startupInFlight{};
	};
	class CompletedOperation final {
		friend struct Impl;
		friend class TaskExecutionService;
		std::string fingerprint;
		TaskExecutionOperationResult result;
	public:
		CompletedOperation(std::string key, const TaskExecutionOperationResult& outcome)
			: fingerprint(std::move(key)), result(outcome) {}
	};
	class PendingNotification final {
		friend struct Impl;
		TaskExecutionServiceChange change;
		std::vector<std::shared_ptr<const TaskExecutionListener>> targets;
	public:
		PendingNotification() = default;
		PendingNotification(TaskExecutionServiceChange event, TaskListenerRegistry& subscriptions)
			: change(std::move(event)), targets(subscriptions.Snapshot()) {}
	};

private:
	friend class TaskExecutionService;
	std::mutex mutex;
	std::condition_variable startupCondition;
	std::condition_variable stopCondition;
	std::condition_variable notificationDrainCondition;
	std::shared_ptr<ITaskExecutionSessionFactory> factory;
	const TaskExecutionServiceLimits limits;
	const TaskRunObserverFactory runObserverFactory;
	std::map<std::uint64_t, Run> runs;
	std::map<std::string, CompletedOperation, std::less<>> completedOperations;
	std::deque<std::string> completedOperationOrder;
	const std::shared_ptr<TaskListenerRegistry> subscriptions = std::make_shared<TaskListenerRegistry>();
	std::deque<PendingNotification> pendingNotifications;
	std::uint64_t revision{ 1 };
	std::uint64_t nextRunId{ 1 };
	std::size_t activeRunCount{};
	std::uint64_t droppedNotificationCount{};
	std::uint64_t nextSubscriptionId{ 1 };
	bool drainingNotifications{};
	std::thread::id notificationDrainerThread;
	bool stopped{};
	std::size_t inFlightStartCount{};
	std::optional<std::chrono::steady_clock::time_point> stopDeadline;
	EStopLifecycle stopLifecycle{ EStopLifecycle::Active };
	std::thread::id stopOwnerThread;
	TaskExecutionOperationResult completedStopResult;
	bool dispatcherDeferredStopRequested{};
	inline static thread_local Impl* s_notificationDispatchingImpl{};
public:

	[[nodiscard]] bool TakeDispatcherDeferredStopRequest()
	{
		std::lock_guard lock(mutex);
		if (!dispatcherDeferredStopRequested || stopLifecycle != EStopLifecycle::Active || inFlightStartCount != 0) return false;
		dispatcherDeferredStopRequested = false;
		return true;
	}

	void PublishStopResultNoexcept(TaskExecutionOperationResult& result) noexcept
	{
		// Stop publication deliberately keeps its own result diagnostic empty. The
		// per-run terminal diagnostic remains in the snapshot, while this avoids a
		// final string allocation from trapping every later Stop caller in Stopping.
		result.diagnostic.clear();
		// Stop already rejected further admissions. Release captures outside the model lock.
		subscriptions->Clear();
		std::lock_guard lock(mutex);
		result.revision = revision;
		completedStopResult.status = result.status;
		completedStopResult.reason = result.reason;
		completedStopResult.revision = result.revision;
		completedStopResult.runId = result.runId;
		completedStopResult.errorCode = result.errorCode;
		completedStopResult.diagnostic.clear();
		stopOwnerThread = {};
		stopLifecycle = EStopLifecycle::Stopped;
		stopCondition.notify_all();
	}

	[[nodiscard]] TaskExecutionOperationResult Stop();

	void ProcessDeferredStop() noexcept
	{
		// A listener is still on the stack when a nested mutation returns early;
		// preserve the request for the outer notification owner instead of trying
		// to Stop recursively from the dispatcher.
		if (s_notificationDispatchingImpl == this) return;
		if (!TakeDispatcherDeferredStopRequest()) return;
		if (!platform::foundation::CallbackBoundary::Try([&] { (void)Stop(); })) {
			// Stop publishes a terminal result after it becomes the owner. If an
			// exception happened before ownership, retain one request for a later
			// safe notification boundary instead of losing it.
			std::lock_guard lock(mutex);
			if (stopLifecycle == EStopLifecycle::Active) dispatcherDeferredStopRequested = true;
		}
	}

	explicit Impl(std::shared_ptr<ITaskExecutionSessionFactory> initialFactory, TaskExecutionServiceLimits initialLimits,
		TaskRunObserverFactory initialObserverFactory)
		: factory(std::move(initialFactory)), limits(initialLimits.Effective()),
		runObserverFactory(std::move(initialObserverFactory)) {}

	[[nodiscard]] TaskExecutionOperationResult Current(const ETaskExecutionOperationStatus status, const ETaskExecutionOperationReason reason) const noexcept
	{
		return { status, reason, revision, std::nullopt, 0, {} };
	}

	void RememberLocked(std::string operationId, std::string fingerprint, const TaskExecutionOperationResult& result)
	{
		if (const auto found = completedOperations.find(operationId); found != completedOperations.end()) {
			found->second = CompletedOperation { std::move(fingerprint), result };
			return;
		}
		// Commit the lookup and its eviction position together. An allocation
		// failure must not leave an invisible, permanently retained reservation.
		const auto entry = completedOperations.emplace(operationId, CompletedOperation{ std::move(fingerprint), result }).first;
		PendingInsertion pending(completedOperations, entry);
		completedOperationOrder.push_back(std::move(operationId));
		pending.Commit();
		while (completedOperationOrder.size() > limits.maximumRememberedOperations) {
			const auto oldest = std::move(completedOperationOrder.front());
			completedOperationOrder.pop_front();
			completedOperations.erase(oldest);
		}
	}

	[[nodiscard]] std::optional<TaskExecutionOperationResult> ReplayLocked(const TaskExecutionOperation& operation, const std::string_view fingerprint)
	{
		const auto found = completedOperations.find(operation.Id());
		if (found == completedOperations.end()) return std::nullopt;
		if (found->second.fingerprint != fingerprint) return Current(ETaskExecutionOperationStatus::Conflict, ETaskExecutionOperationReason::OperationIdConflict);
		auto result = found->second.result;
		result.status = ETaskExecutionOperationStatus::Replayed;
		result.revision = revision;
		return result;
	}

	void RecordDroppedNotificationLocked() noexcept
	{
		if (droppedNotificationCount != std::numeric_limits<std::uint64_t>::max()) ++droppedNotificationCount;
	}

	void QueueNotificationLocked(const Run& run)
	{
		if (pendingNotifications.size() >= limits.maximumPendingNotifications) {
			RecordDroppedNotificationLocked();
			return;
		}
		if (!platform::foundation::CallbackBoundary::Try([&] {
			pendingNotifications.emplace_back(
				TaskExecutionServiceChange{ revision, run.id, ChangeForState(run.state), run.state }, *subscriptions);
		})) {
			RecordDroppedNotificationLocked();
		}
	}

	void PruneTerminalRunsLocked()
	{
		while (runs.size() > limits.maximumRetainedRuns) {
			auto terminal = std::find_if(runs.begin(), runs.end(), [](const auto& entry) { return IsTerminalTaskRunState(entry.second.state); });
			if (terminal == runs.end()) return;
			runs.erase(terminal);
		}
	}

	void DeliverNotifications()
	{
		{
			std::lock_guard lock(mutex);
			if (drainingNotifications || pendingNotifications.empty()) return;
			drainingNotifications = true;
			notificationDrainerThread = std::this_thread::get_id();
		}
		// Copying or destroying a listener can also reenter Stop. Defer it until
		// this dispatcher has released every acquired batch.
		class DispatchScope final {
			Impl* previous;
		public:
			explicit DispatchScope(Impl* current) : previous(Impl::s_notificationDispatchingImpl) { Impl::s_notificationDispatchingImpl = current; }
			~DispatchScope() { Impl::s_notificationDispatchingImpl = previous; }
		} dispatchScope(this);
		for (;;) {
			PendingNotification pending;
			{
				std::lock_guard lock(mutex);
				if (pendingNotifications.empty()) {
					drainingNotifications = false;
					notificationDrainerThread = {};
					notificationDrainCondition.notify_all();
					return;
				}
				pending = std::move(pendingNotifications.front());
				pendingNotifications.pop_front();
			}
			std::vector<TaskExecutionListener> listeners;
			if (!platform::foundation::CallbackBoundary::Try([&] {
				listeners.reserve(pending.targets.size());
				std::ranges::transform(pending.targets, std::back_inserter(listeners),
					[](const auto& target) -> const TaskExecutionListener& { return *target; });
			})) {
				std::lock_guard lock(mutex);
				RecordDroppedNotificationLocked();
				continue;
			}
			for (const auto& listener : listeners) {
				/* Listener faults are isolated from service progress. */
				(void)platform::foundation::CallbackBoundary::Try([&] { listener(pending.change); });
			}
		}
	}

	void DrainNotificationsForStop()
	{
		DeliverNotifications();
		if (s_notificationDispatchingImpl == this) return;
		std::unique_lock lock(mutex);
		if (drainingNotifications && notificationDrainerThread != std::this_thread::get_id()) {
			notificationDrainCondition.wait(lock, [this] { return !drainingNotifications; });
		}
	}

	// The observer sees every drained output chunk outside the model lock, in
	// the session's arrival order, while the run is still non-terminal.
	void ForwardRunOutput(const std::uint64_t runId, const std::span<const std::uint8_t> bytes)
	{
		std::shared_ptr<ITaskRunObserver> observer;
		{
			std::lock_guard lock(mutex);
			const auto found = runs.find(runId);
			if (found == runs.end() || IsTerminalTaskRunState(found->second.state)) return;
			observer = found->second.observer;
		}
		if (observer) observer->OnOutput(bytes);
	}

	// Exit, startup failure and joined close all compete for one terminal
	// transition. Prepare any optional storage before updating the run so an
	// allocation failure cannot leave a terminal run consuming an active slot.
	void FinishRun(const std::uint64_t runId, const ETaskExecutionRunState state,
		const std::uint32_t exitCode, const std::wstring_view message,
		const ETaskExecutionOperationReason failure = ETaskExecutionOperationReason::SessionCloseHostFailure)
	{
		const auto diagnostic = BoundedDiagnostic(message);
		auto snapshotDiagnostic = BoundedDiagnostic(diagnostic);
		std::shared_ptr<ITaskRunObserver> observer;
		std::shared_ptr<ITaskExecutionSession> retired;
		{
			std::lock_guard lock(mutex);
			const auto found = runs.find(runId);
			if (found == runs.end() || IsTerminalTaskRunState(found->second.state)) return;
			auto& run = found->second;
			if (run.state == ETaskExecutionRunState::Closing && state == ETaskExecutionRunState::Failed) {
				run.closeFailureReason = failure;
			}
			run.state = state;
			run.exitCode = exitCode;
			run.diagnostic = std::move(snapshotDiagnostic);
			retired = std::move(run.session);
			observer = std::move(run.observer);
			if (activeRunCount != 0) --activeRunCount;
			if (revision != std::numeric_limits<std::uint64_t>::max()) ++revision;
			QueueNotificationLocked(run);
			PruneTerminalRunsLocked();
		}
		// The session destructor can enter host code. The observer must finish
		// the projection before listeners see the terminal notification.
		retired.reset();
		if (observer) observer->OnTerminal(state, exitCode, diagnostic);
		DeliverNotifications();
	}

	void CompleteFromSession(const std::uint64_t runId, const TaskSessionExit& exit)
	{
		const auto state = exit.Kind() == ETaskSessionExitKind::Exited ? ETaskExecutionRunState::Exited
			: exit.Kind() == ETaskSessionExitKind::Cancelled ? ETaskExecutionRunState::Cancelled : ETaskExecutionRunState::Failed;
		FinishRun(runId, state, exit.ExitCode(), exit.Diagnostic());
		ProcessDeferredStop();
	}

	void EndStartup(const std::uint64_t runId) noexcept
	{
		{
			std::lock_guard lock(mutex);
			if (const auto found = runs.find(runId); found != runs.end()) found->second.startupInFlight = false;
			if (inFlightStartCount != 0) --inFlightStartCount;
		}
		startupCondition.notify_all();
	}

	[[nodiscard]] std::chrono::steady_clock::time_point CloseDeadline()
	{
		std::lock_guard lock(mutex);
		return stopDeadline.value_or(std::chrono::steady_clock::now() + limits.sessionCloseTimeout);
	}

	[[nodiscard]] static TaskExecutionSessionCloseResult CloseSession(
		const std::shared_ptr<ITaskExecutionSession>& session,
		const std::chrono::steady_clock::time_point deadline)
	{
		if (!session) return TaskExecutionSessionCloseResult::HostFailure(0, L"task session was unavailable during close");
		session->BeginClose();
		return session->WaitForClose(deadline);
	}

	void FinalizeCloseAfterQuiescence(const std::uint64_t runId, const TaskExecutionSessionCloseResult& result)
	{
		if (result.Kind() == ETaskExecutionSessionCloseKind::Closed) {
			FinishRun(runId, ETaskExecutionRunState::Closed, 0, {});
			return;
		}
		const bool timedOut = result.Kind() == ETaskExecutionSessionCloseKind::TimedOut;
		std::wstring_view diagnostic = result.Diagnostic();
		if (diagnostic.empty()) diagnostic = timedOut ? L"task session close timed out" : L"task session close failed";
		FinishRun(runId, ETaskExecutionRunState::Failed, result.ErrorCode(), diagnostic,
			timedOut ? ETaskExecutionOperationReason::SessionCloseTimedOut : ETaskExecutionOperationReason::SessionCloseHostFailure);
	}

	[[nodiscard]] TaskExecutionOperationResult CompleteCloseOperationLocked(
		const TaskExecutionRunMutationRequest& request,
		const std::string_view fingerprint)
	{
		const auto found = runs.find(request.runId);
		if (found == runs.end()) return Current(ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::RunNotFound);
		const auto& run = found->second;
		TaskExecutionOperationResult result { ETaskExecutionOperationStatus::Succeeded, ETaskExecutionOperationReason::None, revision, request.runId,
			run.exitCode, run.diagnostic };
		if (run.state == ETaskExecutionRunState::Failed) {
			result.status = ETaskExecutionOperationStatus::Rejected;
			result.reason = run.closeFailureReason == ETaskExecutionOperationReason::None
				? ETaskExecutionOperationReason::SessionCloseHostFailure : run.closeFailureReason;
		}
		RememberLocked(request.operation.Id(), std::string(fingerprint), result);
		return result;
	}
};

TaskExecutionServiceLimits TaskExecutionServiceLimits::Effective() const noexcept
{
	const auto capacity = [](std::size_t value) { return value ? value : std::size_t{ 1 }; };
	return { capacity(maximumActiveRuns), capacity(maximumRetainedRuns), capacity(maximumSubscriptions),
		capacity(maximumRememberedOperations), capacity(maximumPendingNotifications),
		(std::max)(sessionCloseTimeout, std::chrono::milliseconds::zero()) };
}

TaskExecutionService::TaskExecutionService(std::shared_ptr<ITaskExecutionSessionFactory> factory)
	: TaskExecutionService(std::move(factory), TaskExecutionServiceLimits{}) {}

TaskExecutionService::TaskExecutionService(std::shared_ptr<ITaskExecutionSessionFactory> factory,
	TaskExecutionServiceLimits limits)
	: TaskExecutionService(std::move(factory), limits, {}) {}

TaskExecutionService::TaskExecutionService(std::shared_ptr<ITaskExecutionSessionFactory> factory,
	TaskExecutionServiceLimits limits, TaskRunObserverFactory runObserverFactory)
	: m_impl(std::make_shared<Impl>(std::move(factory), limits, std::move(runObserverFactory)))
{
}

TaskExecutionService::~TaskExecutionService()
{
	// Stop publishes the terminal result for any concurrent callers. An
	// exceptional wait in this destructor cannot escape to its owner.
	(void)platform::foundation::CallbackBoundary::Try([&] { (void)m_impl->Stop(); });
}

void TaskExecutionService::ProcessDeferredStop()
{
	m_impl->ProcessDeferredStop();
}

bool TaskExecutionService::IsValidOperationId(const std::string_view value) noexcept
{
	return !value.empty() && value.size() <= kMaximumOperationIdBytes
		&& std::all_of(value.begin(), value.end(), [](const unsigned char character) {
			return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z')
				|| (character >= '0' && character <= '9') || character == '.' || character == '-' || character == '_' || character == ':';
		});
}

TaskExecutionOperationResult TaskExecutionService::Start(const TaskExecutionStartRequest& request)
{
	if (!IsValidOperationId(request.Operation().Id())) return { ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::InvalidOperationId };
	if ((request.Definition().ExecutionKind() != ETaskExecutionKind::Shell
			&& request.Definition().ExecutionKind() != ETaskExecutionKind::Process)
		|| request.Definition().UnsupportedCapabilities() != ETaskUnsupportedCapability::None) {
		return { ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::UnsupportedTask };
	}
	if (!IsValidStartDefinition(request)) return { ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::InvalidTask };
	const auto launch = PrepareTaskLaunch(request);
	if (!launch) {
		return { ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::UnsupportedTask,
			0, std::nullopt, 0, L"The task's folder, variables or expanded launch options could not be resolved." };
	}
	const auto fingerprint = StartFingerprint(request);
	std::uint64_t runId{};
	std::shared_ptr<ITaskExecutionSessionFactory> factory;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped) return m_impl->Current(ETaskExecutionOperationStatus::Stopped, ETaskExecutionOperationReason::None);
		if (const auto replay = m_impl->ReplayLocked(request.Operation(), fingerprint)) return *replay;
		if (request.Operation().ExpectedRevision() && *request.Operation().ExpectedRevision() != m_impl->revision) {
			return m_impl->Current(ETaskExecutionOperationStatus::StaleRevision, ETaskExecutionOperationReason::ExpectedRevisionMismatch);
		}
		if (!m_impl->factory) return m_impl->Current(ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::FactoryUnavailable);
		if (m_impl->activeRunCount >= m_impl->limits.maximumActiveRuns) {
			return m_impl->Current(ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::MaximumActiveRuns);
		}
		if (m_impl->nextRunId == std::numeric_limits<std::uint64_t>::max() || m_impl->revision == std::numeric_limits<std::uint64_t>::max()) {
			return m_impl->Current(ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::InvalidTask);
		}
		runId = m_impl->nextRunId;
		Impl::Run reservedRun;
		reservedRun.id = runId;
		reservedRun.label = request.Definition().Label();
		reservedRun.executionKind = request.Definition().ExecutionKind();
		reservedRun.startupInFlight = true;
		const auto run = m_impl->runs.emplace(runId, std::move(reservedRun)).first;
		PendingInsertion pending(m_impl->runs, run);
		m_impl->RememberLocked(request.Operation().Id(), fingerprint,
			{ ETaskExecutionOperationStatus::Started, ETaskExecutionOperationReason::None, m_impl->revision + 1, runId });
		pending.Commit();
		++m_impl->nextRunId;
		++m_impl->activeRunCount;
		++m_impl->inFlightStartCount;
		++m_impl->revision;
		m_impl->QueueNotificationLocked(run->second);
		factory = m_impl->factory;
	}
	// The reservation is now visible. Release it exactly once after all host
	// work, including a late session's close, and then honor deferred Stop.
	class StartupFinalizer final {
	public:
		StartupFinalizer(std::shared_ptr<Impl> owner, std::uint64_t id) noexcept
			: m_owner(std::move(owner)), m_id(id) {}
		~StartupFinalizer()
		{
			m_owner->EndStartup(m_id);
			m_owner->ProcessDeferredStop();
		}
	private:
		const std::shared_ptr<Impl> m_owner;
		const std::uint64_t m_id;
	} startupFinalizer{ m_impl, runId };
	m_impl->DeliverNotifications();
	bool stoppedBeforeCreation{};
	TaskExecutionOperationResult stoppedBeforeCreationResult;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped) {
			stoppedBeforeCreation = true;
			stoppedBeforeCreationResult = m_impl->Current(ETaskExecutionOperationStatus::Stopped, ETaskExecutionOperationReason::None);
		}
	}
	if (stoppedBeforeCreation) {
		// No factory call was made, so there is no host resource to join. This
		// Start invocation owns terminal completion for its reservation.
		m_impl->FinalizeCloseAfterQuiescence(runId, TaskExecutionSessionCloseResult::Closed());
		return stoppedBeforeCreationResult;
	}

	// The run observer is bound before the session exists, so every drained
	// output chunk and the single terminal transition are observable from the
	// first byte. A factory that throws or declines leaves the run unobserved.
	if (m_impl->runObserverFactory) {
		auto observer = platform::foundation::CallbackBoundary::Invoke(
			[&] { return m_impl->runObserverFactory(runId, request.Definition()); },
			[]() noexcept { return std::shared_ptr<ITaskRunObserver>{}; });
		if (observer) {
			std::lock_guard lock(m_impl->mutex);
			if (const auto found = m_impl->runs.find(runId);
				found != m_impl->runs.end() && !IsTerminalTaskRunState(found->second.state)) {
				found->second.observer = std::move(observer);
			}
		}
	}

	auto rejectStart = [&](const ETaskExecutionOperationReason reason, const std::uint32_t errorCode,
		const std::wstring_view diagnostic, const bool ownsTerminal, const terminal::TerminalInstanceId terminalId = {}) {
		TaskExecutionOperationResult result{ ETaskExecutionOperationStatus::Rejected, reason, 0, runId, errorCode,
			BoundedDiagnostic(diagnostic), terminalId };
		{
			// A terminal listener may replay Start synchronously. Replace the
			// provisional success before exposing the failure to that listener.
			std::lock_guard lock(m_impl->mutex);
			if (const auto remembered = m_impl->completedOperations.find(request.Operation().Id());
				remembered != m_impl->completedOperations.end() && remembered->second.result.runId == runId) {
				remembered->second.result = { result.status, reason, m_impl->revision, runId, errorCode,
					BoundedDiagnostic(diagnostic), terminalId };
			}
		}
		if (ownsTerminal) m_impl->FinishRun(runId, ETaskExecutionRunState::Failed, errorCode, diagnostic);
		std::lock_guard lock(m_impl->mutex);
		result.revision = m_impl->revision;
		if (!m_impl->stopped) m_impl->RememberLocked(request.Operation().Id(), fingerprint, result);
		if (const auto found = m_impl->runs.find(runId); found != m_impl->runs.end()
			&& found->second.state == ETaskExecutionRunState::Failed && !found->second.closingOperationId.empty()) {
			TaskExecutionRunMutationRequest closeRequest{ { found->second.closingOperationId, std::nullopt }, runId };
			(void)m_impl->CompleteCloseOperationLocked(closeRequest, found->second.closingFingerprint);
		}
		return result;
	};

	// The callback objects and the shared session control block are part of
	// creation. If the latter allocation fails, the unique owner still joins
	// the host before this reservation becomes terminal.
	std::unique_ptr<ITaskExecutionSession> created;
	std::shared_ptr<ITaskExecutionSession> session;
	const bool factoryReturned = platform::foundation::CallbackBoundary::Try([&] {
		const std::weak_ptr<Impl> weakImpl = m_impl;
		const TaskExecutionSessionCallbacks callbacks{
			[weakImpl, runId](TaskSessionExit exit) noexcept {
				if (const auto impl = weakImpl.lock()) impl->CompleteFromSession(runId, exit);
			},
			[weakImpl, runId](const std::span<const std::uint8_t> bytes) noexcept {
				if (const auto impl = weakImpl.lock()) impl->ForwardRunOutput(runId, bytes);
			}
		};
		created = factory->Create(callbacks);
		session = std::move(created);
	});
	if (!session) {
		if (created) {
			created->BeginClose();
			(void)created->WaitForClose(m_impl->CloseDeadline());
		}
		const auto diagnostic = factoryReturned ? L"task terminal factory did not create a session"
			: L"task terminal factory threw an exception";
		return rejectStart(ETaskExecutionOperationReason::FactoryUnavailable, 0, diagnostic, true);
	}
	bool cancelledBeforeStart{};
	bool closingBeforeStart{};
	bool terminalBeforeStart{};
	bool stoppedAfterCreation{};
	TaskExecutionOperationResult stoppedResult;
	{
		std::lock_guard lock(m_impl->mutex);
		stoppedAfterCreation = m_impl->stopped;
		if (stoppedAfterCreation) stoppedResult = m_impl->Current(ETaskExecutionOperationStatus::Stopped, ETaskExecutionOperationReason::None);
		else if (const auto found = m_impl->runs.find(runId); found == m_impl->runs.end() || IsTerminalTaskRunState(found->second.state)) terminalBeforeStart = true;
		else {
			found->second.session = session;
			cancelledBeforeStart = found->second.state == ETaskExecutionRunState::Cancelling;
			closingBeforeStart = found->second.state == ETaskExecutionRunState::Closing;
		}
	}
	if (stoppedAfterCreation) {
		const auto closeResult = Impl::CloseSession(session, m_impl->CloseDeadline());
		m_impl->FinalizeCloseAfterQuiescence(runId, closeResult);
		return stoppedResult;
	}
	if (terminalBeforeStart) {
		(void)Impl::CloseSession(session, m_impl->CloseDeadline());
		TaskExecutionOperationResult result;
		{
			std::lock_guard lock(m_impl->mutex);
			const auto found = m_impl->runs.find(runId);
			result = { ETaskExecutionOperationStatus::Started, ETaskExecutionOperationReason::None, m_impl->revision, runId,
				found == m_impl->runs.end() ? 0 : found->second.exitCode, found == m_impl->runs.end() ? L"task closed before session start" : found->second.diagnostic };
			m_impl->RememberLocked(request.Operation().Id(), fingerprint, result);
		}
		return result;
	}
	if (cancelledBeforeStart) {
		m_impl->FinishRun(runId, ETaskExecutionRunState::Cancelled, 0, L"task cancelled before session start");
		(void)Impl::CloseSession(session, m_impl->CloseDeadline());
		TaskExecutionOperationResult result;
		{
			std::lock_guard lock(m_impl->mutex);
			result = { ETaskExecutionOperationStatus::Started, ETaskExecutionOperationReason::None, m_impl->revision, runId };
			m_impl->RememberLocked(request.Operation().Id(), fingerprint, result);
		}
		return result;
	}
	if (closingBeforeStart) {
		const auto closeResult = Impl::CloseSession(session, m_impl->CloseDeadline());
		m_impl->FinalizeCloseAfterQuiescence(runId, closeResult);
		TaskExecutionOperationResult startResult;
		{
			std::lock_guard lock(m_impl->mutex);
			const auto found = m_impl->runs.find(runId);
			if (found != m_impl->runs.end() && !found->second.closingOperationId.empty()) {
				TaskExecutionRunMutationRequest closeRequest { { found->second.closingOperationId, std::nullopt }, runId };
				(void)m_impl->CompleteCloseOperationLocked(closeRequest, found->second.closingFingerprint);
			}
			startResult = { ETaskExecutionOperationStatus::Started, ETaskExecutionOperationReason::None, m_impl->revision, runId };
			m_impl->RememberLocked(request.Operation().Id(), fingerprint, startResult);
		}
		return startResult;
	}

	auto startResult = TaskExecutionSessionStartResult::Failure(0, {});
	bool ownsFailure = true;
	if (!platform::foundation::CallbackBoundary::Try([&] { startResult = session->Start(*launch); })) {
		// Start may throw after launching the host. Claim the published session
		// unless a concurrent close, Stop or exit already took responsibility.
		{
			std::lock_guard lock(m_impl->mutex);
			const auto found = m_impl->runs.find(runId);
			ownsFailure = found != m_impl->runs.end() && found->second.session == session
				&& found->second.state != ETaskExecutionRunState::Closing;
			if (ownsFailure) found->second.session.reset();
		}
		if (ownsFailure) (void)Impl::CloseSession(session, m_impl->CloseDeadline());
		startResult = TaskExecutionSessionStartResult::Failure(0, BoundedDiagnostic(L"task session start threw an exception"));
	}
	if (!startResult.Succeeded()) {
		return rejectStart(ETaskExecutionOperationReason::SessionStartFailed, startResult.ErrorCode(),
			startResult.Diagnostic(), ownsFailure, startResult.TerminalId());
	}
	{
		std::lock_guard lock(m_impl->mutex);
		if (!m_impl->stopped) {
			if (const auto found = m_impl->runs.find(runId); found != m_impl->runs.end() && found->second.state == ETaskExecutionRunState::Starting) {
				found->second.state = ETaskExecutionRunState::Running;
				++m_impl->revision;
				m_impl->QueueNotificationLocked(found->second);
			}
		}
	}
	m_impl->DeliverNotifications();
	TaskExecutionOperationResult result;
	{
		std::lock_guard lock(m_impl->mutex);
		result = { ETaskExecutionOperationStatus::Started, ETaskExecutionOperationReason::None, m_impl->revision,
			runId, startResult.ErrorCode(), BoundedDiagnostic(startResult.Diagnostic()), startResult.TerminalId() };
		m_impl->RememberLocked(request.Operation().Id(), fingerprint, result);
		if (const auto found = m_impl->runs.find(runId); found != m_impl->runs.end()
			&& found->second.state == ETaskExecutionRunState::Failed && !found->second.closingOperationId.empty()) {
			TaskExecutionRunMutationRequest closeRequest { { found->second.closingOperationId, std::nullopt }, runId };
			(void)m_impl->CompleteCloseOperationLocked(closeRequest, found->second.closingFingerprint);
		}
	}
	return result;
}

TaskExecutionOperationResult TaskExecutionService::Cancel(const TaskExecutionRunMutationRequest& request)
{
	if (!IsValidOperationId(request.operation.Id())) return { ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::InvalidOperationId };
	const auto fingerprint = MutationFingerprint("cancel", request);
	std::shared_ptr<ITaskExecutionSession> session;
	TaskExecutionOperationResult result;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped) return m_impl->Current(ETaskExecutionOperationStatus::Stopped, ETaskExecutionOperationReason::None);
		if (const auto replay = m_impl->ReplayLocked(request.operation, fingerprint)) return *replay;
		if (request.operation.ExpectedRevision() && *request.operation.ExpectedRevision() != m_impl->revision) return m_impl->Current(ETaskExecutionOperationStatus::StaleRevision, ETaskExecutionOperationReason::ExpectedRevisionMismatch);
		const auto found = m_impl->runs.find(request.runId);
		if (found == m_impl->runs.end()) return m_impl->Current(ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::RunNotFound);
		if (IsTerminalTaskRunState(found->second.state)) return m_impl->Current(ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::RunAlreadyTerminal);
		if (found->second.state == ETaskExecutionRunState::Closing) return m_impl->Current(ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::RunClosing);
		result = { ETaskExecutionOperationStatus::Succeeded, ETaskExecutionOperationReason::None, m_impl->revision + 1, request.runId };
		m_impl->RememberLocked(request.operation.Id(), fingerprint, result);
		found->second.state = ETaskExecutionRunState::Cancelling;
		++m_impl->revision;
		m_impl->QueueNotificationLocked(found->second);
		session = found->second.session;
	}
	m_impl->DeliverNotifications();
	if (session) session->RequestCancel();
	ProcessDeferredStop();
	return result;
}

TaskExecutionOperationResult TaskExecutionService::Close(const TaskExecutionRunMutationRequest& request)
{
	if (!IsValidOperationId(request.operation.Id())) return { ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::InvalidOperationId };
	const auto fingerprint = MutationFingerprint("close", request);
	std::shared_ptr<ITaskExecutionSession> session;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped) return m_impl->Current(ETaskExecutionOperationStatus::Stopped, ETaskExecutionOperationReason::None);
		if (const auto replay = m_impl->ReplayLocked(request.operation, fingerprint)) return *replay;
		const auto found = m_impl->runs.find(request.runId);
		if (found == m_impl->runs.end()) return m_impl->Current(ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::RunNotFound);
		if (found->second.state == ETaskExecutionRunState::Closing) {
			if (found->second.closingOperationId == request.operation.Id() && found->second.closingFingerprint == fingerprint) {
				return { ETaskExecutionOperationStatus::Started, ETaskExecutionOperationReason::SessionClosePending, m_impl->revision, request.runId };
			}
			return m_impl->Current(ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::RunClosing);
		}
		if (request.operation.ExpectedRevision() && *request.operation.ExpectedRevision() != m_impl->revision) return m_impl->Current(ETaskExecutionOperationStatus::StaleRevision, ETaskExecutionOperationReason::ExpectedRevisionMismatch);
		if (IsTerminalTaskRunState(found->second.state)) return m_impl->Current(ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::RunAlreadyTerminal);
		found->second.closingOperationId = request.operation.Id();
		found->second.closingFingerprint = fingerprint;
		found->second.state = ETaskExecutionRunState::Closing;
		++m_impl->revision;
		m_impl->QueueNotificationLocked(found->second);
		session = found->second.session;
	}
	m_impl->DeliverNotifications();
	if (!session) {
		TaskExecutionOperationResult pending;
		{
			std::lock_guard lock(m_impl->mutex);
			pending = { ETaskExecutionOperationStatus::Started, ETaskExecutionOperationReason::SessionClosePending, m_impl->revision, request.runId };
		}
		ProcessDeferredStop();
		return pending;
	}
	const auto closeResult = Impl::CloseSession(session, std::chrono::steady_clock::now() + m_impl->limits.sessionCloseTimeout);
	m_impl->FinalizeCloseAfterQuiescence(request.runId, closeResult);
	TaskExecutionOperationResult result;
	{
		std::lock_guard lock(m_impl->mutex);
		result = m_impl->CompleteCloseOperationLocked(request, fingerprint);
	}
	ProcessDeferredStop();
	return result;
}

TaskExecutionOperationResult TaskExecutionService::Impl::Stop()
{
	TaskExecutionOperationResult result;
	std::chrono::steady_clock::time_point deadline;
	std::shared_ptr<ITaskExecutionSessionFactory> retiredFactory;
	{
		std::unique_lock lock(mutex);
		if (s_notificationDispatchingImpl == this) {
			if (stopLifecycle == EStopLifecycle::Active) dispatcherDeferredStopRequested = true;
			return Current(ETaskExecutionOperationStatus::Deferred, ETaskExecutionOperationReason::StopInProgress);
		}
		if (stopLifecycle == EStopLifecycle::Stopped) return completedStopResult;
		if (stopLifecycle == EStopLifecycle::Stopping) {
			if (stopOwnerThread == std::this_thread::get_id()) {
				return Current(ETaskExecutionOperationStatus::Deferred, ETaskExecutionOperationReason::StopInProgress);
			}
			stopCondition.wait(lock, [this] { return stopLifecycle == EStopLifecycle::Stopped; });
			return completedStopResult;
		}
		stopLifecycle = EStopLifecycle::Stopping;
		stopOwnerThread = std::this_thread::get_id();
		stopped = true;
		deadline = std::chrono::steady_clock::now() + limits.sessionCloseTimeout;
		stopDeadline = deadline;
		for (auto& [id, run] : runs) {
			if (IsTerminalTaskRunState(run.state)) continue;
			run.state = ETaskExecutionRunState::Closing;
			if (revision != std::numeric_limits<std::uint64_t>::max()) ++revision;
			QueueNotificationLocked(run);
		}
		retiredFactory = std::move(factory);
		completedOperations.clear();
		completedOperationOrder.clear();
		PruneTerminalRunsLocked();
		result = { ETaskExecutionOperationStatus::Succeeded, ETaskExecutionOperationReason::None, revision };
	}
	// From this point every path publishes a terminal outcome for joining
	// callers. No session can be published after stopped was set. A late
	// factory result is joined by its Start owner using the same deadline.
	retiredFactory.reset();
	if (!platform::foundation::CallbackBoundary::Try([&] {
		DeliverNotifications();
		auto reject = [&](const ETaskExecutionOperationReason reason, const std::uint32_t code = 0) {
			if (result.status == ETaskExecutionOperationStatus::Rejected) return;
			result.status = ETaskExecutionOperationStatus::Rejected;
			result.reason = reason;
			result.errorCode = code;
		};

		// Advance by stable run ID. A completion can erase a retained record
		// while host code runs, so never keep an iterator across a host call.
		auto visitSessions = [&](auto visit) {
			std::uint64_t cursor{};
			for (;;) {
				std::shared_ptr<ITaskExecutionSession> session;
				{
					std::lock_guard lock(mutex);
					auto next = runs.upper_bound(cursor);
					while (next != runs.end() && IsTerminalTaskRunState(next->second.state)) ++next;
					if (next == runs.end()) return;
					cursor = next->first;
					session = next->second.session;
					if (!session && next->second.startupInFlight) continue;
				}
				if (session) {
					visit(cursor, *session);
				} else {
					FinishRun(cursor, ETaskExecutionRunState::Failed, 0, L"task session was unavailable during shutdown");
					reject(ETaskExecutionOperationReason::SessionCloseHostFailure);
				}
			}
		};
		visitSessions([](std::uint64_t, ITaskExecutionSession& session) { session.BeginClose(); });
		visitSessions([&](const std::uint64_t runId, ITaskExecutionSession& session) {
			const auto close = session.WaitForClose(deadline);
			FinalizeCloseAfterQuiescence(runId, close);
			if (close.Kind() != ETaskExecutionSessionCloseKind::Closed) {
				reject(close.Kind() == ETaskExecutionSessionCloseKind::TimedOut
					? ETaskExecutionOperationReason::SessionCloseTimedOut : ETaskExecutionOperationReason::SessionCloseHostFailure,
					close.ErrorCode());
			}
		});
		{
			std::unique_lock lock(mutex);
			if (!startupCondition.wait_until(lock, deadline, [this] { return inFlightStartCount == 0; })) {
				reject(ETaskExecutionOperationReason::SessionCloseTimedOut);
			}
		}
		DrainNotificationsForStop();
	})) {
		result = { ETaskExecutionOperationStatus::Rejected, ETaskExecutionOperationReason::SessionCloseHostFailure };
	}
	PublishStopResultNoexcept(result);
	return result;
}

TaskExecutionOperationResult TaskExecutionService::Stop()
{
	return m_impl->Stop();
}

TaskExecutionServiceSnapshot TaskExecutionService::Snapshot() const
{
	std::lock_guard lock(m_impl->mutex);
	std::vector<TaskExecutionRunSnapshot> runs;
	runs.reserve(m_impl->runs.size());
	for (const auto& [id, run] : m_impl->runs) {
		runs.emplace_back(id, run.label, run.executionKind, run.state, run.exitCode, run.diagnostic);
	}
	return { m_impl->revision, m_impl->stopped, m_impl->droppedNotificationCount, std::move(runs) };
}

TaskExecutionSubscription TaskExecutionService::Observe(TaskExecutionListener listener)
{
	if (!listener) return {};
	const auto target = std::make_shared<const TaskExecutionListener>(std::move(listener));
	std::lock_guard lock(m_impl->mutex);
	if (m_impl->stopped || m_impl->nextSubscriptionId == std::numeric_limits<std::uint64_t>::max()) return {};
	auto connection = TaskListenerRegistry::AttachPrepared(
		m_impl->subscriptions, m_impl->nextSubscriptionId, target, m_impl->limits.maximumSubscriptions);
	if (connection) ++m_impl->nextSubscriptionId;
	return connection;
}

} // namespace workbench::tasks
