/*! @file
 * @brief Window lifetime and UI projections for a single Linux workspace.
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include "window/CEditWnd.h"

#include "CSelectLang.h"
#include "config/app_constants.h"
#include "config/system_constants.h"
#include "_main/CProcess.h"
#include "theme/CThemeService.h"
#include "sakura_rc.h"
#include "doc/CEditDoc.h"
#include "terminal/presentation/CTerminalTool.h"
#include "view/CEditView.h"
#include "remote/config/RemoteSettings.h"
#include "remote/development/RemoteDevelopment.h"
#include "remote/development/RemoteReplace.h"
#include "remote/development/RemoteNativeSearch.h"
#include "remote/editor/RemoteEditor.h"
#include "remote/identity/RemoteIdentity.h"
#include "remote/tasks/RemoteTaskWorkspace.h"
#include "workbench/commands/WorkbenchCommandRegistry.h"
#include "workbench/commands/ApiCommandArguments.h"
#include "workbench/problems/MarkerPositionAdapter.h"
#include "remote/presentation/RemoteConnectionDialog.h"
#include "remote/presentation/RemoteGrepDialog.h"
#include "remote/presentation/RemoteMarkdownImages.h"
#include "markdown/MarkdownParser.h"
#include "tex/TexDocument.h"
#include "tex/TexPreview.h"
#include "remote/presentation/RemoteSaveAsDialog.h"
#include "workbench/editor/CEditDocLegacyEditorBackend.h"
#include "workbench/IWorkbenchRuntime.h"
#include "workbench/editor/CEditorServiceLegacyAdapter.h"
#include "workbench/editor/EditorCommandIds.h"
#include "workbench/editor/SenpReadonlyEditorController.h"
#include "workbench/explorer/CExplorerTool.h"
#include "workbench/layout/WorkbenchIds.h"
#include "workbench/panel/CBottomPanelTool.h"
#include "workbench/ports/CPortsTool.h"
#include "workbench/projects/ProjectCatalogService.h"
#include "workbench/quickinput/CQuickInputDialog.h"
#include <algorithm>
#include <map>
#include "workbench/recent/RecentlyOpenedWorkspaceService.h"
#include "workbench/search/CSearchWorkbenchTool.h"
#include "workbench/scm/CScmWorkbenchTool.h"

namespace {
using State = remote::RemoteSessionState;
std::wstring RemoteText(UINT id)
{
	return std::wstring(CSelectLang::LoadStringW(id));
}

void ReportRemote(cxx::WindowMessage::Handle parent, UINT id, std::wstring_view detail = {})
{
	auto text = RemoteText(id);
	if (!detail.empty()) text.append(L"\n\n").append(detail.substr(0, 512));
	::MessageBoxW(parent, text.c_str(), GSTR_APPNAME, MB_OK | MB_ICONWARNING);
}

// Modal pickers pump the editor's normal session timer. Release the
// reentrancy guard on cancellation, teardown and exceptions too.
struct PickerScope {
	bool& active;
	explicit PickerScope(bool& value) : active(value) { active = true; }
	~PickerScope() { active = false; }
};

std::wstring HostLabel(const remote::RemoteConnectionOptions& options)
{
	return (options.kind == remote::RemoteKind::Wsl ? L"WSL: " : L"SSH: ") + options.target;
}
} // namespace

struct CEditWnd::RemoteWindow {
	RemoteWindow(CEditDoc& document, config::IConfigurationService& profile)
		: editor(document, session, files), settings(session, files, profile) {}
private:
	friend class CEditWnd;
	remote::RemoteSession session;
	remote::RemoteFiles files{ session };
	remote::RemoteMarkdownImages markdownImages{ session, files };
	std::shared_ptr<remote::RemoteTaskWorkspace> tasks;
	// Modal pickers can dispatch a session timer or another file operation.
	// Even a new request for the same URI invalidates the original selection.
	[[nodiscard]] bool MatchesRequest(std::uint64_t ticket, std::wstring_view source) const
	{
		return request == ticket && editor.Uri() == source;
	}
	bool TaskSourceBusy(bool modified) const
	{
		return editor.IsOpen() && editor.Path() == L".vscode/tasks.json"
			&& (modified || editor.Busy() || editor.OutcomeUnknown());
	}
	remote::RemoteDevelopment development{ session };
	remote::RemoteEditor editor;
	const std::shared_ptr<remote::RemoteNativeSearch> search =
		std::make_shared<remote::RemoteNativeSearch>(session, development, files);
	remote::RemoteReplace replace{ session, files, search.get() };
	remote::RemoteSettings settings;
	std::optional<remote::RemoteProjectIdentity> identity;
	remote::RemoteFiles::Id reading = 0;
	std::map<std::wstring, std::size_t> gitListIds;
	bool changingTree = false;
	std::uint64_t request = 0;
	bool online = false;
	bool provisional = false;
	bool polling = false;
public:
	// Store one immutable receipt on this connection. Never carry a
	// pointer to the editor, or a close disposition, in a posted message.
	struct PendingClose {
		const CloseTarget target = CloseTarget::NoResume;
		const std::wstring source;
		const std::uint64_t revision{};
		const std::uint64_t epoch{};
		const std::uint64_t ticket{};
	};
	void QueueClose(PendingClose close) { closeAfterSave.emplace(std::move(close)); }
	std::optional<PendingClose> TakeClose()
	{
		auto close = std::move(closeAfterSave);
		closeAfterSave.reset();
		return close;
	}
private:
	std::optional<PendingClose> closeAfterSave;
	bool recoveryEnabled = false;
	std::wstring label;

public:
	void Register(workbench::IWorkbenchRuntime& runtime) const
	{
		if (!identity) return;
		auto uri = remote::RemoteFileUri(identity->options);
		if (!uri) return;
		const auto& path = identity->options.workspace;
		const auto title = (path == L"/" ? path : path.substr(path.rfind(L'/') + 1))
			+ L" - " + HostLabel(identity->options);
		if (auto catalog = runtime.Projects()) {
			(void)catalog->RecordSuccessfulOpen({
				workbench::projects::EProjectKind::Folder, *uri, title, identity });
		}
		if (auto recent = runtime.RecentlyOpenedWorkspaces()) {
			(void)recent->RecordSuccessfulOpen({
				workbench::recent::ERecentlyOpenedWorkspaceKind::Folder, *uri, title, identity });
		}
	}
};

bool CEditWnd::AllowRemoteTransition() const
{
	if (!m_remoteWindow || (!m_remoteWindow->replace.Busy() && !m_remoteWindow->changingTree
		&& !m_remoteWindow->development.GitBusy() && !(m_scmTool && m_scmTool->RemoteGitBusy()))) return true;
	ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_BUSY);
	return false;
}

config::ConfigurationReadSnapshotResult CEditWnd::ReadEditorAppearance(
	const std::vector<std::string>& keys) const
{
	if (m_remoteWindow) {
		if (m_remoteWindow->settings.Target()) return m_remoteWindow->settings.ReadSnapshot(keys);
		const config::ConfigurationTarget profile{ m_workbenchRuntime->Bootstrap().UserDataProfile().SelectedProfileId() };
		return m_workbenchRuntime->Configuration().ReadSnapshot(keys, profile);
	}
	return m_workbenchRuntime->Configuration().ReadSnapshot(keys, BuildWorkbenchConfigurationTarget());
}

void CEditWnd::ReloadRemoteSettings()
{
	if (const auto window = m_remoteWindow; window && window->online) window->settings.Reload();
}

const remote::RemoteProjectIdentity* CEditWnd::ConnectedRemote() const noexcept
{
	return m_remoteWindow && m_remoteWindow->online && m_remoteWindow->identity
		? &*m_remoteWindow->identity : nullptr;
}

CEditWnd::GrepTarget CEditWnd::CurrentGrepTarget() const noexcept
{
	if (m_remotePickerOpen) return GrepTarget::Unavailable;
	if (!m_remoteWindow) {
		return GetDocument() && GetDocument()->IsRemoteDocument() ? GrepTarget::Unavailable : GrepTarget::Local;
	}
	return ConnectedRemote() && m_searchTool && !m_remoteWindow->replace.Busy()
		&& m_remoteWindow->session.CanSend(L"search") ? GrepTarget::Remote : GrepTarget::Unavailable;
}

void CEditWnd::ShowRemoteGrep(bool replace, CEditView* source)
{
	if (CurrentGrepTarget() != GrepTarget::Remote || !AllowRemoteTransition()) return;
	const auto window = m_remoteWindow;
	const auto epoch = window->session.Snapshot().epoch;
	const auto generation = m_remoteGeneration;
	const auto current = [&] {
		return ::IsWindow(GetHwnd()) && window == m_remoteWindow && generation == m_remoteGeneration
			&& epoch == window->session.Snapshot().epoch && CurrentGrepTarget() == GrepTarget::Remote;
	};

	// Do not copy the local search or replace history into a Linux request.
	// Only an attached pane presenting this remote document can supply text.
	std::wstring initial;
	if (source && ShowsDocumentEditor() && GetDocument()->FindAttachedView(source)
		&& RemoteInputMatches(window->editor.Uri())
		&& (source->GetSelectionInfo().IsTextSelected() || source->ViewSettings().m_sSearch.m_bCaretTextForSearch)) {
		CNativeW selected;
		source->GetCurrentTextForSearch(selected, false);
		if (selected.GetStringLength() > 0) initial = selected.GetStringPtr();
	}
	if (!current()) return;
	auto query = [&] {
		PickerScope picker(m_remotePickerOpen);
		return remote::window::PromptRemoteGrep(GetHwnd(), window->session.Snapshot().options,
			window->label, std::move(initial), replace);
	}();
	if (!query || !::IsWindow(GetHwnd())) return;

	// Both the modal loop and view activation can pump session events.
	// Search owns cancellation, pinned navigation and consent for each write.
	if (!current() || !ActivateBuiltinWorkbenchView(workbench::layout::ids::view::Search, true)
		|| !current() || !m_searchTool->RunRemoteGrep(epoch, std::move(*query), replace)) {
		if (::IsWindow(GetHwnd())) ReportRemote(GetHwnd(), STR_WORKBENCH_SEARCH_REMOTE_UNAVAILABLE);
	}
}

std::string_view CEditWnd::RemoteName() const noexcept
{
	if (!m_remoteWindow) return {};
	return m_remoteWindow->session.Snapshot().options.kind == remote::RemoteKind::Wsl ? "wsl" : "ssh-remote";
}

void CEditWnd::UpdateRemoteCaption()
{
	const auto& window = *m_remoteWindow;
	std::wstring caption;
	const auto* readonly = m_senpReadonlyEditors && m_presentedEditorInputId
		? m_senpReadonlyEditors->Workbench().Find(*m_presentedEditorInputId) : nullptr;
	if (readonly) caption.append(readonly->title).append(L" - ");
	else if (window.editor.IsOpen()) {
		if (GetDocument()->m_cDocEditor.IsModified()) caption = L"* ";
		caption.append(window.editor.Path()).append(L" - ");
	}
	caption.append(window.label).append(L" - ").append(GSTR_APPNAME);
	::SetWindowTextW(GetHwnd(), caption.c_str());
}

bool CEditWnd::ShowRemoteMenu()
{
	if (m_remotePickerOpen || !m_workbenchRuntime || !GetDocument()) return false;
	const auto current = m_remoteWindow;
	if (!current) return ConnectRemoteFolder(nullptr, false);
	enum : UINT { Open = 1, Reconnect, Disconnect, Ports, Local, Help };
	const auto menu = ::CreatePopupMenu();
	if (!menu) return false;
	const auto add = [&](UINT command, UINT text) {
		::AppendMenuW(menu, MF_STRING, command, RemoteText(text).c_str());
	};
	if (current->online) {
		add(Open, STR_WORKBENCH_REMOTE_OPEN_FOLDER);
		if (m_portsTool && m_portsTool->IsConnected()) add(Ports, STR_WORKBENCH_REMOTE_PORTS);
		add(Disconnect, STR_WORKBENCH_REMOTE_DISCONNECT);
	} else {
		const auto state = current->session.Snapshot().state;
		if (state == State::Connecting || state == State::Bootstrapping)
			add(Disconnect, STR_WORKBENCH_REMOTE_DISCONNECT);
		else if (current->identity && state != State::Closing)
			add(Reconnect, STR_WORKBENCH_REMOTE_RECONNECT);
		if (!current->editor.IsOpen()) add(Local, STR_WORKBENCH_REMOTE_LEAVE);
	}
	add(Help, STR_WORKBENCH_REMOTE_HELP);
	RECT rect{};
	::GetWindowRect(m_cStatusBar.GetStatusHwnd(), &rect);
	const auto selected = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_BOTTOMALIGN,
		rect.left, rect.top, 0, GetHwnd(), nullptr);
	::DestroyMenu(menu);
	if (current != m_remoteWindow) return false;
	switch (selected) {
	case Help:
		::MessageBoxW(GetHwnd(), RemoteText(STR_WORKBENCH_REMOTE_GUIDE).c_str(),
			RemoteText(STR_WORKBENCH_REMOTE_HELP).c_str(), MB_OK | MB_ICONINFORMATION);
		return true;
	case Open: return ConnectRemoteFolder(nullptr, true);
	case Ports: return ActivateBuiltinWorkbenchView(workbench::layout::ids::view::Ports, true);
	case Disconnect:
		if (!AllowRemoteTransition()) return false;
		current->session.Disconnect();
		ProjectRemoteConnection();
		PollWorkbenchSessions();
		return true;
	case Reconnect:
		if (!current->identity || !current->session.Connect(current->identity->options)) return false;
		ProjectRemoteConnection();
		PollWorkbenchSessions();
		return true;
	case Local:
		if (current->editor.IsOpen() || current->editor.Busy() || !AllowRemoteTransition()) return false;
		CloseRemoteWindow();
		ApplyMiniMapSettings();
		ApplyIndentGuideSettings();
		UpdateCaption();
		return true;
	default: return false;
	}
}

bool CEditWnd::ConnectRemoteFolder(const remote::RemoteProjectIdentity* saved, bool sameTarget)
{
	if (m_remotePickerOpen || !m_workbenchRuntime || !GetDocument() || !m_explorerTool) return false;
	if (!AllowRemoteTransition()) return false;
	if (GetDocument()->m_cDocEditor.IsModified() || (m_remoteWindow && m_remoteWindow->editor.Busy())) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_BUSY);
		return false;
	}
	if (GetDocument()->m_cDocFile.GetFilePathClass().IsValidPath() || GetDocument()->IsRemoteDocument()
		|| m_workbenchRuntime->WorkspaceContext().Snapshot().Kind() != config::EWorkspaceKind::Empty) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_NO_LOCAL);
		return false;
	}
	const auto previous = m_remoteWindow;
	auto candidate = std::make_shared<RemoteWindow>(*GetDocument(), m_workbenchRuntime->Configuration());
	if (saved) {
		if (previous || !remote::IsValidRemoteProjectIdentity(*saved)) return false;
		candidate->identity = *saved;
		candidate->provisional = true;
		if (!candidate->session.Connect(saved->options)) return false;
	} else {
		remote::RemoteConnectionOptions options;
		if (sameTarget && previous) options = previous->session.Snapshot().options;
		const bool connected = [&] {
			PickerScope picker(m_remotePickerOpen);
			return remote::window::RemoteConnectionDialog::DoModal(
				GetHwnd(), candidate->session, std::move(options), sameTarget);
		}();
		if (!connected || !::IsWindow(GetHwnd()) || previous != m_remoteWindow
			|| GetDocument()->m_cDocEditor.IsModified() || !AllowRemoteTransition()) return false;
		const auto& snapshot = candidate->session.Snapshot();
		candidate->identity = remote::BuildRemoteProjectIdentity(snapshot);
		if (!candidate->identity) {
			ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_BINDING_CHANGED);
			return false;
		}
		if (previous && previous->identity && (candidate->identity->machineId != previous->identity->machineId
			|| candidate->identity->uid != previous->identity->uid || candidate->identity->user != previous->identity->user)) {
			ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_BINDING_CHANGED);
			return false;
		}
	}
	const auto process = CProcess::getInstance();
	const auto profile = process ? process->TryGetResolvedProfileDirectory() : std::nullopt;
	candidate->recoveryEnabled = profile && candidate->editor.EnableRecovery(*profile);
	CloseRemoteWindow(RemoteWindowExit::SwitchFolder);
	m_remoteWindow = std::move(candidate);
	ProjectRemoteConnection();
	PollWorkbenchSessions();
	return true;
}

void CEditWnd::ShowRemoteGitText(std::wstring resource, std::wstring title, std::wstring_view text)
{
	const auto palette = theme::CThemeService::EffectivePalette(
		m_pShareData->CommonSettings().m_sWindow.m_bDarkMode ? theme::ThemeMode::Dark : theme::ThemeMode::Light);
	if (!m_senpReadonlyEditors || m_senpReadonlyEditors->OpenGit(GetHwnd(), std::move(resource), std::move(title),
		text, palette, ::GetDpiForWindow(GetHwnd())) != workbench::editor::SenpReadonlyStatus::Succeeded) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_FAILED);
		return;
	}
	RefreshEditorCorePresentation();
}

workbench::commands::WorkbenchCommandExecutionResult CEditWnd::ExecuteRemoteOpenCommand(std::string_view argumentsJson)
{
	using Status = workbench::commands::EWorkbenchCommandExecutionStatus;
	const auto args = workbench::commands::ParseApiOpenArguments(argumentsJson);
	if (!args) return { Status::Failed, "malformed command arguments" };
	if (!ConnectedRemote() || !m_senpReadonlyEditors) return { Status::NotApplicable, "no connected Linux editor" };
	const auto owner = std::weak_ptr(m_remoteWindow);
	auto& service = m_remoteWindow->development;
	if (!service.GitAuthorized()) return { Status::Disabled, "authorize Linux Git first" };
	const auto id = service.GitRevision(args->resourceUri, [this, owner](const remote::RemoteGitRevision& result) {
		const auto live = owner.lock();
		if (!live || live != m_remoteWindow || !live->online || result.epoch != live->session.Snapshot().epoch) return;
		if (!result.Succeeded()) {
			if (result.errorCode != L"cancelled" && result.errorCode != L"disconnected" && result.errorCode != L"invalid_params")
				ReportRemote(GetHwnd(), STR_WORKBENCH_GIT_REMOTE_NO_REVISION, result.message);
			return;
		}
		ShowRemoteGitText(result.resourceUri, result.title, result.text);
	});
	// As with Linux SCM diffs, dispatch acknowledges submission. Only the
	// session-bound callback can publish a revision or report a read error.
	if (!id) return { Status::Unsupported, "Linux Git revision request rejected" };
	return { Status::Succeeded, {} };
}

workbench::commands::WorkbenchCommandExecutionResult CEditWnd::ExecuteRemoteDiffCommand(std::string_view argumentsJson)
{
	using Status = workbench::commands::EWorkbenchCommandExecutionStatus;
	const auto args = workbench::commands::ParseApiDiffArguments(argumentsJson);
	if (!args) return { Status::Failed, "malformed command arguments" };
	if (!ConnectedRemote() || !m_senpReadonlyEditors) return { Status::NotApplicable, "no connected Linux editor" };
	const auto window = m_remoteWindow;
	auto& service = window->development;
	if (!service.GitAuthorized()) return { Status::Disabled, "authorize Linux Git first" };
	if (window->reading || window->changingTree || window->editor.Busy() || window->replace.Busy())
		return { Status::Disabled, "Linux editor busy" };

	// Compare the text the user sees, including an unsaved working copy.
	const auto uri = std::wstring(window->editor.Uri());
	const auto revision = GetDocument()->m_cDocLineMgr.GetTextRevision();
	std::optional<remote::RemoteGitBuffer> buffer;
	if (!uri.empty() && (uri == args->originalUri || uri == args->modifiedUri)) {
		auto text = window->editor.WorkingText();
		if (!text) return { Status::Failed, "cannot capture Linux editor text" };
		buffer.emplace(remote::RemoteGitBuffer{ uri, std::move(*text) });
	}
	const auto id = service.GitCompare(args->originalUri, args->modifiedUri, std::move(buffer),
		[this, owner = std::weak_ptr(window), title = args->title, input = m_presentedEditorInputId,
			uri, revision](const remote::RemoteGitComparison& result) {
			const auto live = owner.lock();
			if (!live || live != m_remoteWindow || !live->online || result.epoch != live->session.Snapshot().epoch) return;
			if (!result.Succeeded()) {
				if (result.errorCode != L"cancelled" && result.errorCode != L"disconnected" && result.errorCode != L"invalid_params")
					ReportRemote(GetHwnd(), STR_WORKBENCH_GIT_REMOTE_NO_REVISION, result.message);
				return;
			}
			// A newer open, tab switch or edit owns the presentation.
			if (live->reading || live->editor.Uri() != uri || m_presentedEditorInputId != input
				|| revision != GetDocument()->m_cDocLineMgr.GetTextRevision()) return;
			if (!ShowRemoteGitComparison(result, title)) ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_FAILED);
		});
	if (!id) return { Status::Unsupported, "Linux Git comparison rejected" };
	return { Status::Succeeded, {} };
}

void CEditWnd::ProjectRemoteConnection()
{
	const auto window = m_remoteWindow;
	if (!window) return;
	const auto& state = window->session.Snapshot();
	window->online = window->session.IsConnected();
	window->markdownImages.Reset();
	if (!window->online) m_texPreview.reset();
	if (GetDocument()->IsRemoteDocument()) ObserveMarkdownPreviewSource();
	window->label = HostLabel(state.options);
	if (!window->online) {
		window->label += L" - " + RemoteText(state.state == State::Connecting || state.state == State::Bootstrapping
			? STR_WORKBENCH_EXPLORER_REMOTE_LOADING : STR_WORKBENCH_REMOTE_DISCONNECTED);
	}
	m_cStatusBar.SetRemoteHost(window->label);
	UpdateCaption();
	if (!window->online) {
		++window->request;
		window->reading = 0;
		window->settings.Reset();
		ApplyMiniMapSettings();
		ApplyIndentGuideSettings();
		BindRemoteTasks();
		if (m_terminalTool) m_terminalTool->DisconnectRemoteWorkspace();
		if (m_scmTool) m_scmTool->SetRemoteSource(&window->development, 0, {});
		if (m_portsTool) m_portsTool->Disconnect();
		if (m_bottomPanelTool) m_bottomPanelTool->SetPortsAvailable(false);
		m_explorerTool->SetRemoteRoot(window->label, 0, {}, {});
		if (m_searchTool) m_searchTool->SetRemoteRoot(0, {}, {}, {});
		return;
	}
	using Port = workbench::ports::PortConnection;
	const auto generation = ++m_remoteGeneration;
	if (m_portsTool && m_bottomPanelTool) {
		const bool available = m_portsTool->SetConnection({
			state.options.kind == remote::RemoteKind::Wsl ? Port::Transport::Wsl : Port::Transport::Ssh,
			state.options.target, generation, window->identity });
		m_bottomPanelTool->SetPortsAvailable(available);
		if (m_terminalTool) m_terminalTool->SetRemotePortResolver(
			[this](std::uint16_t port) -> std::optional<std::uint16_t> {
				return m_portsTool ? m_portsTool->ForwardedLocalPort(port) : std::nullopt;
			});
	}
	auto& files = window->files;
	// A newly selected folder starts with the profile's settings. Do not
	// retain another folder's appearance while waiting for network I/O.
	ApplyMiniMapSettings();
	ApplyIndentGuideSettings();
	(void)window->settings.Bind(m_workbenchRuntime->Bootstrap().UserDataProfile().SelectedProfileId(),
		[this, owner = std::weak_ptr(window)] {
			const auto active = owner.lock();
			if (!active || active != m_remoteWindow || !active->online) return;
			ApplyMiniMapSettings();
			ApplyIndentGuideSettings();
			if (!active->settings.Diagnostic().empty()) {
				m_cStatusBar.SetStatusText(0, SBT_NOBORDERS, RemoteText(STR_WORKBENCH_REMOTE_SETTINGS_FAILED).c_str());
			}
		});
	if (m_terminalTool && !m_terminalTool->BindRemoteWorkspace(state)) m_terminalTool->DisconnectRemoteWorkspace();
	BindRemoteTasks();
	auto& development = window->development;
	const auto owner = std::weak_ptr(window);
	const auto showGit = [this, owner](std::wstring_view path, std::wstring_view query,
		std::wstring title, std::wstring_view text) {
		const auto live = owner.lock();
		if (!live || live != m_remoteWindow || !live->online || !m_senpReadonlyEditors) return;
		const auto uri = remote::RemoteFileUri(live->session.Snapshot().options, path);
		if (!uri) return;
		auto resource = uri->ToString();
		resource.replace(0, resource.find(L':'), L"git");
		resource.append(L"?").append(query);
		ShowRemoteGitText(std::move(resource), std::move(title), text);
	};
	if (m_scmTool) m_scmTool->SetRemoteSource(&development, state.epoch,
		[owner, showGit](remote::RemoteGitDiff diff) {
			const auto live = owner.lock();
			if (!live || diff.epoch != live->session.Snapshot().epoch) return;
			showGit(diff.path, diff.staged ? L"staged" : L"workingTree",
				diff.path.substr(diff.path.rfind(L'/') + 1) + L" (Git)", diff.patch);
		}, [this](std::wstring path) { OpenRemoteFile(std::move(path)); }, &state, {
			.prompt = [this](std::wstring_view title, std::wstring_view placeholder) -> std::optional<std::wstring> {
				CQuickInputDialog dialog(SQuickInputRequest::InputBox(title, placeholder));
				return dialog.DoModal(GetHwnd()).TakeText();
			},
			.showText = [owner, showGit](std::wstring_view title, std::wstring_view text) {
				const auto live = owner.lock();
				if (!live) return;
				// Reuse one readonly resource per list. Never put command output in a URI.
				auto& ids = live->gitListIds;
				const auto id = ids.try_emplace(std::wstring(title), ids.size()).first->second;
				showGit({}, L"list=" + std::to_wstring(id), std::wstring(title), text);
			},
			.allowMutation = [this, owner] {
				const auto live = owner.lock();
				return live && live == m_remoteWindow && live->online && !live->reading && !live->changingTree
					&& !live->replace.Busy() && !live->editor.Busy() && !live->editor.IsOpen()
					&& !live->editor.OutcomeUnknown() && !GetDocument()->m_cDocEditor.IsModified();
			},
			.changed = [this, owner] {
				const auto live = owner.lock();
				if (!live || live != m_remoteWindow || !live->online) return;
				m_explorerTool->Refresh();
				ReloadRemoteSettings();
			},
			.contextChanged = [this] { (void)RefreshWorkbenchCommandContext(); },
			.autoStash = [owner]() -> std::optional<bool> {
				const auto live = owner.lock();
				if (!live || !live->online) return {};
				return live->settings.GitAutoStash();
			},
		});
	// A modal confirmation can pump messages and change the active editor.
	// Recheck both the connection and the exact source subtree at dispatch.
	const auto canChange = [this, owner](std::wstring_view path) {
		const auto live = owner.lock();
		if (!live || live != m_remoteWindow || !live->online || live->changingTree || live->reading
			|| live->replace.Busy() || live->editor.Busy() || live->editor.OutcomeUnknown()
			|| live->development.GitBusy() || (m_scmTool && m_scmTool->RemoteGitBusy())) return false;
		if (!live->editor.IsOpen()) return true;
		const auto& open = live->editor.Path();
		return open != path && !(open.size() > path.size() && open.starts_with(path) && open[path.size()] == L'/');
	};
	const auto confirm = [this, owner, canChange](std::wstring_view path, std::wstring_view target) {
		const auto live = owner.lock();
		if (!live || !canChange(path)) {
			ReportRemote(GetHwnd(), STR_WORKBENCH_EXPLORER_REMOTE_CHANGE_BUSY);
			return false;
		}
		const auto captured = live->session.Snapshot();
		const auto uri = remote::RemoteFileUri(captured.options, path);
		if (!uri) return false;
		auto text = RemoteText(target.empty() ? STR_WORKBENCH_EXPLORER_REMOTE_CONFIRM_REMOVE
			: STR_WORKBENCH_EXPLORER_REMOTE_CONFIRM_RENAME);
		text += L"\n\n" + uri->ToString();
		if (!target.empty()) {
			const auto destination = remote::RemoteFileUri(captured.options, target);
			if (!destination) return false;
			text += L"\n\n" + destination->ToString();
		}
		return ::MessageBoxW(GetHwnd(), text.c_str(), GSTR_APPNAME, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES
			&& canChange(path) && live->session.Snapshot().epoch == captured.epoch;
	};
	const auto change = [this, owner, canChange]<typename Result>(std::wstring_view path,
		std::function<void(Result)> receive, auto start) -> remote::RemoteFiles::Id {
		const auto active = owner.lock();
		if (!active || !canChange(path)) {
			Result failure;
			failure.errorCode = L"busy";
			if (receive) receive(std::move(failure));
			return 0;
		}
		active->changingTree = true;
		return start(active->files, [this, owner, receive = std::move(receive)](Result result) {
			if (const auto live = owner.lock()) {
				live->changingTree = false;
				if (live == m_remoteWindow && live->online && result.Succeeded()) {
					ReloadRemoteSettings();
					if (m_scmTool) m_scmTool->Refresh();
				}
			}
			if (receive) receive(std::move(result));
		});
	};
	m_explorerTool->SetRemoteRoot(state.canonicalPath, state.epoch, {
		.list = [&files](auto path, auto cursor, auto receive) {
			return files.List(std::move(path), std::move(cursor), std::move(receive));
		},
		.cancel = [&files](auto id) { (void)files.Cancel(id); },
		.watch = [&files, owner = std::weak_ptr(window)](auto paths, auto receive) {
			if (paths.empty() || !receive) return files.WatchDirectories({}, {});
			files.WatchDirectories(std::move(paths), [owner, receive = std::move(receive)](remote::RemoteChanges changes) {
				if (auto live = owner.lock(); live && live->online && changes.Succeeded()) {
					if (std::ranges::any_of(changes.paths, [](const auto& path) {
						return path.empty() || path == L".vscode";
					})) live->settings.Reload();
				}
				receive(std::move(changes));
			});
		},
		.create = [change](std::wstring path, bool directory, remote::RemoteFiles::MetadataCallback receive) {
			return change(path, std::move(receive), [&](auto& service, auto done) {
				return directory ? service.Mkdir(std::move(path), std::move(done))
					: service.Write(std::move(path), std::nullopt, {}, std::move(done));
			});
		},
		.rename = [change](std::wstring path, std::wstring target, remote::RemoteVersion version,
			remote::RemoteFiles::MetadataCallback receive) {
			return change(path, std::move(receive), [&](auto& service, auto done) {
				return service.Rename(std::move(path), std::move(target), std::move(version), std::move(done));
			});
		},
		.remove = [change](std::wstring path, remote::RemoteVersion version, remote::RemoteFiles::ResultCallback receive) {
			return change(path, std::move(receive), [&](auto& service, auto done) {
				return service.Delete(std::move(path), std::move(version), std::move(done));
			});
		},
		.confirmRemove = [confirm](std::wstring_view path) { return confirm(path, {}); },
		.confirmRename = confirm,
		.inspectUnconfirmed = [&files](remote::RemoteFiles::ResultCallback receive) {
			files.InspectUnconfirmed(std::move(receive));
		},
	}, [this](std::wstring_view path, auto) { OpenRemoteFile(std::wstring(path)); });
	if (m_searchTool) m_searchTool->SetRemoteRoot(state.epoch, {
		.search = [&development](auto query, auto receive) {
			return development.Search(std::move(query), std::move(receive));
		},
		.cancel = [&development](auto id) { (void)development.Cancel(id); },
		.replace = [this, owner = std::weak_ptr(window)](const remote::RemoteSearchResults& result,
			std::optional<std::size_t> file, std::optional<std::size_t> match, auto query, bool consent,
			remote::RemoteReplace::Callback receive, std::function<void(std::size_t)> progress) -> std::uint64_t {
			const auto active = owner.lock();
			const bool held = active && active->editor.IsOpen() && (file
				? (*file < result.paths.size() && active->editor.Path() == result.paths[*file])
				: std::ranges::find(result.paths, active->editor.Path()) != result.paths.end());
			if (!active || active != m_remoteWindow || !active->online || active->reading || active->changingTree
				|| active->editor.Busy() || active->development.GitBusy() || (m_scmTool && m_scmTool->RemoteGitBusy()) || held) {
				remote::RemoteReplaceResult failure;
				failure.epoch = result.epoch;
				failure.errorCode = held ? L"active_file" : L"busy";
				if (held) failure.path = active->editor.Path();
				if (receive) receive(std::move(failure));
				return 0;
			}
			return active->replace.Replace(result, file, match, std::move(query), consent,
				[this, owner, receive = std::move(receive)](remote::RemoteReplaceResult reply) {
					if (const auto live = owner.lock(); live && live == m_remoteWindow) {
						if (reply.OutcomeUnknown()) ReportRemote(GetHwnd(), STR_WORKBENCH_SEARCH_REMOTE_UNCONFIRMED);
						// A later conflict does not undo a settings file that already committed.
						if (std::ranges::any_of(reply.Completed(), [](const auto& receipt) {
							return receipt.Replaced() && receipt.Path() == L".vscode/settings.json";
						})) ReloadRemoteSettings();
					}
					if (receive) receive(std::move(reply));
				}, std::move(progress));
		},
		.cancelReplace = [owner = std::weak_ptr(window)](auto id) {
			const auto live = owner.lock();
			return live && live->replace.Cancel(id);
		},
	}, [this](std::wstring_view path, const remote::RemoteVersion& version, std::int64_t line, int column, int) {
		using workbench::search::SearchEncoding;
		if (!m_searchTool) return;
		ECodeType code = CODE_AUTODETECT;
		switch (m_searchTool->PinnedEncoding()) {
		case SearchEncoding::Auto: break;
		case SearchEncoding::Utf8: code = CODE_UTF8; break;
		case SearchEncoding::Utf16LE: code = CODE_UNICODE; break;
		case SearchEncoding::Utf16BE: code = CODE_UNICODEBE; break;
		case SearchEncoding::Cp932: code = CODE_SJIS; break;
		}
		OpenRemoteFile(std::wstring(path), &version, line, column, code);
	}, window->search);
	window->provisional = false;
	window->Register(*m_workbenchRuntime);
	(void)ActivateBuiltinWorkbenchView(workbench::layout::ids::view::Explorer, true);
	if (window->editor.IsOpen()) {
		ReconcileRemoteSave(false);
	} else if (window->recoveryEnabled) {
		OfferRemoteRecovery(false);
	} else {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_BACKUP_FAILED);
	}
}

void CEditWnd::OfferRemoteRecovery(bool offline)
{
	const auto window = m_remoteWindow;
	const auto epoch = window->session.Snapshot().epoch;
	auto offer = [this, owner = std::weak_ptr(window), epoch, offline](const remote::RemoteFileResult& result) {
		const auto active = owner.lock();
		auto current = [&] {
			return active && active == m_remoteWindow && active->online != offline && !active->reading
				&& active->session.Snapshot().epoch == epoch;
		};
		if (!current()) return;
		// A failed reopen must release its provisional window on every
		// terminal path unless it now owns an explicitly restored document.
		auto dismiss = [this, owner, offline]() {
			const auto target = owner.lock();
			if (offline && target && target == m_remoteWindow && target->provisional && !target->editor.IsOpen()) {
				CloseRemoteWindow();
				UpdateCaption();
			}
		};
		if (!result.Succeeded()) {
			ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_BACKUP_FAILED, result.message);
			return dismiss();
		}
		const auto path = active->editor.RecoveryPath();
		if (path.empty()) return dismiss();
		const auto prompt = RemoteText(offline ? STR_WORKBENCH_REMOTE_RECOVER_OFFLINE : STR_WORKBENCH_REMOTE_RECOVER)
			+ L"\n\n" + active->label + L"\n" + std::wstring(path);
		const bool restore = ::MessageBoxW(GetHwnd(), prompt.c_str(), GSTR_APPNAME,
			MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES;
		if (!current()) return;
		auto finish = [this, owner, dismiss, restore](const remote::RemoteFileResult& status) {
			const auto target = owner.lock();
			if (!target || target != m_remoteWindow) return;
			if (restore) {
				if (status.Succeeded()) target->provisional = false;
				FinishRemoteOperation(status, RemoteInputChange::Opened);
			}
			dismiss();
		};
		auto adopt = [this] { return AdoptLoadedLegacyFile(); };
		if (offline) active->editor.RestoreOfflineRecovery(restore, adopt, std::move(finish));
		else active->editor.RestoreRecovery(restore, adopt, std::move(finish));
	};
	if (offline) window->editor.ProbeOfflineRecovery(*window->identity, std::move(offer));
	else window->editor.ProbeRecovery(std::move(offer));
}

bool CEditWnd::PollRemoteWindow()
{
	const auto window = m_remoteWindow;
	if (!window) return false;
	if (window->polling) return true;
	window->polling = true;
	const auto previous = window->session.Snapshot().state;
	window->session.Poll();
	if (window == m_remoteWindow) window->search->Poll();
	if (window == m_remoteWindow && window->recoveryEnabled) {
		if (const auto failure = window->editor.PollRecovery()) {
			ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_BACKUP_FAILED, failure->message);
		}
	}
	window->polling = false;
	if (m_remoteWindow != window) return false;
	const auto& state = window->session.Snapshot();
	if (state.state != previous) {
		if (window->session.IsConnected() && (!window->identity
			|| !remote::MatchesRemoteReconnect(*window->identity, state))) {
			window->session.Disconnect();
			ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_BINDING_CHANGED);
		}
		if (state.state == State::Failed) ReportRemote(GetHwnd(),
			window->provisional ? STR_WORKBENCH_REMOTE_OPEN_FAILED : STR_WORKBENCH_REMOTE_FAILED,
			state.diagnostic.empty() ? state.errorCode : state.diagnostic);
		if (m_remoteWindow != window) return false;
		if (window->provisional && (state.state == State::Failed || state.state == State::Disconnected)) {
			if (state.state == State::Failed && window->identity && window->recoveryEnabled) {
				ProjectRemoteConnection();
				OfferRemoteRecovery(true);
				return window == m_remoteWindow;
			}
			CloseRemoteWindow();
			UpdateCaption();
			return false;
		}
		ProjectRemoteConnection();
	}
	if (window->online && m_remoteWindow == window) {
		window->files.PollChanges();
		if (m_markdownPreviewVisible && window->editor.IsOpen())
			window->markdownImages.Poll(window->editor.Uri());
		else window->markdownImages.Reset();
	}
	return window == m_remoteWindow && (window->editor.Busy() || window->editor.IsOpen()
		|| (state.state != State::Failed && state.state != State::Disconnected));
}

void CEditWnd::CloseRemoteWindow(RemoteWindowExit next) noexcept
{
	auto window = std::move(m_remoteWindow);
	if (!window) return;
	++window->request;
	CloseWorkbenchServiceProjection();
	if (window->tasks) window->tasks->Disconnect();
	window->replace.Shutdown();
	window->settings.Reset();
	if (m_portsTool) m_portsTool->Disconnect();
	if (m_bottomPanelTool) m_bottomPanelTool->SetPortsAvailable(false);
	if (m_searchTool) m_searchTool->ClearRemoteRoot();
	if (m_scmTool) m_scmTool->SetRemoteSource(nullptr, 0, {});
	if (m_terminalTool) {
		m_terminalTool->SetRemotePortResolver({});
		m_terminalTool->ReturnToLocalWorkspace();
	}
	if (m_explorerTool) {
		if (next == RemoteWindowExit::SwitchFolder) {
			// The next folder is already accepted. Revoke the old provider before
			// stopping its services, without publishing a local workspace in between.
			m_explorerTool->SetRemoteRoot(window->label, 0, {}, {});
		} else {
			m_explorerTool->ClearRemoteRoot();
		}
	}
	window->search->Shutdown();
	window->development.Shutdown();
	window->markdownImages.Reset();
	m_texPreview.reset();
	window->files.Shutdown();
	window->session.Disconnect();
	m_cStatusBar.SetRemoteHost({});
	if (next == RemoteWindowExit::RestoreLocal && m_workbenchRuntime && m_bottomPanelTool) {
		(void)InitializeWorkbenchServiceProjection();
	}
}

void CEditWnd::BindRemoteTasks()
{
	const auto window = m_remoteWindow;
	CloseWorkbenchServiceProjection();
	if (window->tasks) window->tasks->Disconnect();
	const auto epoch = window->session.Snapshot().epoch;
	window->tasks = std::make_shared<remote::RemoteTaskWorkspace>(window->session, window->files,
		window->online && m_terminalTool ? m_terminalTool->RemoteTaskRuntime(epoch) : nullptr);
	if (!InitializeWorkbenchServiceProjection(&window->tasks->Markers(), &window->tasks->Output())) {
		window->tasks->Disconnect();
		ReportRemote(GetHwnd(), STR_WORKBENCH_TASK_REMOTE_UNAVAILABLE);
	}
	if (m_bottomPanelTool) m_bottomPanelTool->SetProblemsActiveDocument(
		window->online && window->editor.IsOpen() ? std::optional(RemoteDocumentResourceUri()) : std::nullopt);
}

std::wstring CEditWnd::RemoteDocumentResourceUri() const
{
	return m_remoteWindow && m_remoteWindow->editor.IsOpen() ? std::wstring(m_remoteWindow->editor.Uri()) : std::wstring();
}

std::shared_ptr<markdown::IMarkdownRemoteImageFetcher>
CEditWnd::PrepareMarkdownResources(markdown::ParseOptions& options)
{
	const auto* document = GetDocument();
	if (!document->IsRemoteDocument()) {
		options.BindLocalDocument(document->m_cDocFile.GetFilePath(), GetSemanticWorkspaceRoot());
		return {};
	}
	options.BindRemoteDocument();
	const auto window = m_remoteWindow;
	if (!window || !window->online || !window->editor.IsOpen()
		|| window->editor.Uri() != document->GetRemoteResourceUri()) return {};
	options.BindRemoteDocument(std::wstring(window->editor.Path()));
	return window->markdownImages.Begin(window->editor.Uri());
}

workbench::commands::WorkbenchCommandExecutionResult CEditWnd::PreviewRemoteTex()
{
	using Status = workbench::commands::EWorkbenchCommandExecutionStatus;
	const auto window = m_remoteWindow;
	const auto source = GetDocument()->GetRemoteResourceUri();
	if (!window || !window->online || !window->editor.IsOpen() || window->reading
		|| window->editor.Busy() || window->editor.Uri() != source || !RemoteInputMatches(source)) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_TEX_UNAVAILABLE);
		return { Status::NotApplicable, "remote TeX source is unavailable" };
	}
	const auto path = tex::PdfName(window->editor.Path());
	const auto& state = window->session.Snapshot();
	const auto uri = remote::RemoteFileUri(state.options, path);
	if (path.empty() || !uri) return { Status::Failed, "invalid Linux PDF name" };
	const auto ticket = ++window->request;
	window->reading = window->files.Read(path, std::nullopt, tex::kMaximumPdfBytes,
		[this, owner = std::weak_ptr(window), source, path, ticket, name = uri->ToString(), epoch = state.epoch]
		(remote::RemoteContent result) {
			const auto active = owner.lock();
			if (!active || active != m_remoteWindow || active->request != ticket) return;
			active->reading = 0;
			const auto& now = active->session.Snapshot();
			if (!active->session.IsConnected() || now.epoch != epoch || !RemoteInputMatches(source)) return;
			if (!result.Succeeded() || !result.version.Matches(now, path)) {
				ReportRemote(GetHwnd(), STR_WORKBENCH_TEX_UNAVAILABLE, result.message);
				return;
			}
			const auto started = tex::PreviewRemote(m_texPreview, GetHwnd(), name, std::move(result.bytes));
			if (started != tex::PreviewResult::Started) ReportRemote(GetHwnd(),
				started == tex::PreviewResult::Busy ? STR_WORKBENCH_TEX_BUSY : STR_WORKBENCH_TEX_INVALID);
		});
	return { Status::Succeeded, {} };
}

void CEditWnd::OpenMarkdownWorkspaceLink(std::wstring path)
{
	const auto window = m_remoteWindow;
	if (!window || !window->online || !m_markdownPreviewVisible || m_markdownPreviewDirty
		|| !GetDocument()->IsRemoteDocument()
		|| m_markdownPreviewRevision != GetDocument()->m_cDocLineMgr.GetTextRevision()) return;
	const auto& source = GetDocument()->GetRemoteResourceUri();
	if (source != m_markdownPreviewCommandState.SourceIdentity() || !window->markdownImages.Matches(source)
		|| !RemoteInputMatches(source) || !remote::RemoteFiles::ValidPath(path)) return;
	OpenRemoteFile(std::move(path));
}

void CEditWnd::MoveRemoteCaret(std::uint32_t line, std::uint32_t column)
{
	const auto& lines = GetDocument()->m_cDocLineMgr;
	const auto count = static_cast<std::uint32_t>((std::max)(CLogicInt(0), lines.GetLineCount()));
	const auto converted = workbench::problems::ConvertMarkerPositionToLogicPoint(line, column, count,
		[&lines](std::uint32_t index) -> std::wstring_view {
			const auto* source = lines.GetLine(CLogicInt(static_cast<int>(index)));
			if (!source) return {};
			return { source->GetPtr(), static_cast<std::size_t>((std::max)(CLogicInt(0), source->GetLengthWithoutEOL())) };
		});
	CLayoutPoint position;
	GetDocument()->m_cLayoutMgr.LogicToLayout(converted.position, &position);
	GetActiveView().GetCaret().MoveCursorProperly(position, true);
}

bool CEditWnd::NavigateRemoteProblem(std::wstring_view resource, std::uint32_t line, std::uint32_t column)
{
	const auto window = m_remoteWindow;
	if (!window || !window->online || !window->tasks || !window->tasks->Ready()
		|| window->reading || window->editor.Busy() || line >= INT_MAX || column >= INT_MAX) return false;
	const auto path = remote::RemoteWorkspaceRelativePath(window->session.Snapshot().options, resource);
	if (!path) return false;
	if (RemoteDocumentResourceUri() == resource) {
		MoveRemoteCaret(line, column);
		return true;
	}
	if (GetDocument()->m_cDocEditor.IsModified() || window->editor.OutcomeUnknown()) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_BUSY);
		return false;
	}
	OpenRemoteFile(*path, nullptr, line + 1, static_cast<int>(column + 1));
	return true;
}

workbench::tasks::TaskCommandSelection CEditWnd::SelectRemoteTasks(std::wstring_view group) const
{
	if (!m_remoteWindow || !m_remoteWindow->online || !m_remoteWindow->tasks) return {};
	return m_remoteWindow->tasks->Select(group);
}

workbench::commands::WorkbenchCommandExecutionResult CEditWnd::ExecuteRemoteTaskCommand(std::string_view id)
{
	using namespace workbench::commands;
	using Status = EWorkbenchCommandExecutionStatus;
	const auto window = m_remoteWindow;
	if (!window || !window->online || !window->tasks || !window->tasks->Ready()) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_TASK_REMOTE_UNAVAILABLE);
		return { Status::NotApplicable, "Linux tasks are unavailable" };
	}
	if (id == kTasksShowLogCommandId) return ExecuteTaskShowLogCommand();
	std::wstring group;
	if (id == kTasksBuildCommandId) group = L"build";
	else if (id == kTasksTestCommandId) group = L"test";
	else if (id != kTasksRunTaskCommandId) return { Status::NotApplicable, "unknown Linux task command" };
	if (window->tasks->Busy() || window->TaskSourceBusy(GetDocument()->m_cDocEditor.IsModified())) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_TASK_REMOTE_BUSY);
		return { Status::NotApplicable, "Linux task selection or file is busy" };
	}
	auto tasks = window->tasks;
	tasks->Load([this, owner = std::weak_ptr(window), source = std::weak_ptr(tasks), group](std::wstring_view error) {
		const auto active = owner.lock();
		if (!active || active != m_remoteWindow || !active->online || source.lock() != active->tasks) return;
		if (!error.empty()) {
			if (error != L"cancelled" && error != L"disconnected")
				ReportRemote(GetHwnd(), STR_WORKBENCH_TASK_REMOTE_UNAVAILABLE, error);
			return;
		}
		const auto result = ExecuteTaskRunTaskCommand(group);
		if (result.status == Status::NotApplicable) ReportRemote(GetHwnd(), STR_WORKBENCH_TASK_REMOTE_EMPTY);
		else if (result.status == Status::Failed) ReportRemote(GetHwnd(), STR_WORKBENCH_TASK_REMOTE_UNAVAILABLE);
	});
	return { Status::Succeeded, {} };
}

workbench::commands::WorkbenchCommandExecutionResult CEditWnd::ConfirmRemoteTask(
	const workbench::tasks::TaskConfigurationDefinition& definition)
{
	using Status = workbench::commands::EWorkbenchCommandExecutionStatus;
	const auto window = m_remoteWindow;
	auto operation = NextTaskExecutionOperationId();
	if (!window || !window->online || !window->tasks || !window->tasks->Ready() || !operation
		|| window->TaskSourceBusy(GetDocument()->m_cDocEditor.IsModified()) || !definition.SourceUri()) {
		return { Status::Failed, "Linux task selection expired" };
	}
	auto tasks = window->tasks;
	auto current = [this, owner = std::weak_ptr(window), source = std::weak_ptr(tasks)] {
		const auto active = owner.lock();
		return active && active == m_remoteWindow && active->online && active->tasks == source.lock()
			&& active->tasks->Ready();
	};
	tasks->Start(definition, std::move(*operation), [this, current](const auto& selected) {
		if (!current()) return false;
		auto prompt = RemoteText(STR_WORKBENCH_TASK_REMOTE_CONFIRM);
		prompt.append(L"\n\n").append(selected.SourceUri()->ToString()).append(L"\n\n").append(selected.Label());
		prompt.append(selected.ExecutionKind() == workbench::tasks::ETaskExecutionKind::Process ? L"\n[process] " : L"\n[bash] ");
		prompt.append(selected.Command());
		for (const auto& argument : selected.Arguments()) prompt.append(L"\n    ").append(argument);
		if (selected.WorkingDirectory()) prompt.append(L"\n\ncwd: ").append(*selected.WorkingDirectory());
		return ::MessageBoxW(GetHwnd(), prompt.c_str(), RemoteText(STR_WORKBENCH_TASK_REMOTE_TITLE).c_str(),
			MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES && current()
			&& !m_remoteWindow->TaskSourceBusy(GetDocument()->m_cDocEditor.IsModified());
	}, [this, current, definition](std::wstring_view error, const auto& result) {
		if (!current() || error == L"cancelled" || error == L"disconnected") return;
		if (error.empty() || error == L"launch_failed") {
			if (PresentTaskResult(definition, result).status == Status::Failed)
				ReportRemote(GetHwnd(), STR_WORKBENCH_TASK_REMOTE_LOG);
		} else if (error == L"conflict") ReportRemote(GetHwnd(), STR_WORKBENCH_TASK_REMOTE_CHANGED);
		else ReportRemote(GetHwnd(), STR_WORKBENCH_TASK_REMOTE_UNAVAILABLE, error);
	});
	return { Status::Succeeded, {} };
}

bool CEditWnd::PickRemoteFile()
{
	const auto window = m_remoteWindow;
	if (!window || m_remotePickerOpen) return false;
	if (!ConnectedRemote() || !window->session.IsConnected()) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_OPEN_FILE_OFFLINE);
		return false;
	}
	if (!AllowRemoteTransition()) return false;
	const auto& document = *GetDocument();
	if (window->reading || window->editor.Busy() || window->editor.OutcomeUnknown()
		|| document.m_cDocEditor.IsModified() || document.m_cDocFile.IsChgCodeSet()) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_BUSY);
		return false;
	}
	const auto ticket = window->request;
	const auto revision = document.m_cDocLineMgr.GetTextRevision();
	const auto source = std::wstring(window->editor.Uri());
	const auto input = m_presentedEditorInputId;
	auto selected = [&] {
		PickerScope picker(m_remotePickerOpen);
		const remote::window::RemoteFileDialog dialog{ GetHwnd(), window->session, window->files };
		return dialog.Open(window->editor.Path());
	}();
	if (!selected || window != m_remoteWindow || !::IsWindow(GetHwnd())) return false;
	if (!window->online || !selected->version.Matches(window->session.Snapshot(), selected->path)
		|| !window->MatchesRequest(ticket, source) || input != m_presentedEditorInputId
		|| revision != GetDocument()->m_cDocLineMgr.GetTextRevision()) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_OPEN_FILE_CHANGED);
		return false;
	}
	return OpenRemoteFile(selected->path, &selected->version);
}

bool CEditWnd::OpenRemoteFile(std::wstring path, const remote::RemoteVersion* pinned, std::int64_t line, int column,
	std::optional<ECodeType> searchEncoding)
{
	const auto window = m_remoteWindow;
	if (!window || !window->online || m_remotePickerOpen || !AllowRemoteTransition()) return false;
	if (window->editor.Busy() || GetDocument()->m_cDocEditor.IsModified()
		|| GetDocument()->m_cDocFile.IsChgCodeSet() || window->editor.OutcomeUnknown()) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_BUSY);
		return false;
	}
	auto uri = remote::RemoteFileUri(window->session.Snapshot().options, path);
	if (!uri) return false;
	const auto revision = GetDocument()->m_cDocLineMgr.GetTextRevision();
	const auto ticket = ++window->request;
	if (window->reading) (void)window->files.Cancel(window->reading);
	auto relative = path;
	window->reading = window->files.Read(std::move(relative),
		pinned ? std::optional(*pinned) : std::nullopt, remote::RemoteEditor::kMaximumBytes,
		std::bind_front([this, ticket, owner = std::weak_ptr(window), line, column, revision, searchEncoding,
			input = m_presentedEditorInputId](std::wstring& target, platform::uri::Uri& resource,
			remote::RemoteContent content) {
			auto active = owner.lock();
			if (!active || active != m_remoteWindow || ticket != active->request) return;
			active->reading = 0;
			if (input != m_presentedEditorInputId) return;
			if (revision != GetDocument()->m_cDocLineMgr.GetTextRevision() || content.errorCode == L"conflict") {
				ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_OPEN_FILE_CHANGED);
				return;
			}
			if (!content.Succeeded()) return FinishRemoteOperation(content);
			const auto result = active->editor.Open(std::move(target), std::move(resource), std::move(content),
				[this] { return AdoptLoadedLegacyFile(); }, searchEncoding);
			FinishRemoteOperation(result, RemoteInputChange::Opened);
			if (result.Succeeded() && line > 0 && line <= INT_MAX && column > 0) {
				MoveRemoteCaret(static_cast<std::uint32_t>(line - 1), static_cast<std::uint32_t>(column - 1));
			}
		}, std::move(path), std::move(*uri)));
	return window->reading != 0;
}

void CEditWnd::FinishRemoteOperation(const remote::RemoteFileResult& result, RemoteInputChange change)
{
	if (!m_remoteWindow) return;
	if (!result.Succeeded()) {
		UINT message = STR_WORKBENCH_REMOTE_FAILED;
		if (result.OutcomeUnknown()) message = STR_WORKBENCH_REMOTE_SAVE_UNKNOWN;
		else if (result.errorCode == L"no_space") message = STR_WORKBENCH_REMOTE_NO_SPACE;
		else if (result.errorCode == L"permission_denied") message = STR_WORKBENCH_REMOTE_ACCESS_DENIED;
		else if (result.errorCode == L"read_only") message = STR_WORKBENCH_REMOTE_READ_ONLY;
		ReportRemote(GetHwnd(), message, result.message.empty() ? result.errorCode : result.message);
		return;
	}
	// Re-resolve syntax from the adopted Linux name. OnChangeType also
	// runs user macros and may reset encoding on a pathless document.
	auto& type = GetDocument()->m_cDocType;
	if (!type.GetDocumentLockState() && type.GetDocumentType().GetIndex() != type.InferDocumentType().GetIndex()) {
		GetDocument()->OnChangeSetting(true, false);
	}
	if (change != RemoteInputChange::None) m_cDlgFuncList.ResetWorkbenchInput();
	if (change == RemoteInputChange::Opened) {
		if (m_bottomPanelTool) m_bottomPanelTool->SetProblemsActiveDocument(RemoteDocumentResourceUri());
		ClearViewCaretPosInfo();
		InitAllViews(true);
		Views_RedrawAll();
	} else {
		(void)SynchronizeLegacyDocumentState(GetDocument()->m_cDocEditor.IsModified(), false);
	}
	if (change != RemoteInputChange::None) {
		if (m_explorerTool) m_explorerTool->RevealRemoteFile(
			m_remoteWindow->session.Snapshot().epoch, m_remoteWindow->editor.Path());
		m_remoteWindow->markdownImages.Reset();
		ObserveMarkdownPreviewSource();
		if (IsOutlineViewExpanded()) ReloadWorkbenchOutlineAndRelayout();
	}
	m_cTabWnd.RefreshDocumentActionState();
	ApplyEditorCoreSnapshot(m_editorServiceAdapter->Snapshot());
	UpdateCaption();
}

bool CEditWnd::SaveRemoteAs()
{
	const auto window = m_remoteWindow;
	if (!window || m_remotePickerOpen || !window->online || !window->editor.IsOpen()
		|| window->editor.Busy() || window->reading || !AllowRemoteTransition()) return false;
	if (window->editor.OutcomeUnknown()) {
		ReconcileRemoteSave(true);
		return false;
	}
	const auto source = RemoteDocumentResourceUri();
	if (!RemoteInputMatches(source)) return false;
	const auto epoch = window->session.Snapshot().epoch;
	const auto revision = GetDocument()->m_cDocLineMgr.GetTextRevision();
	const auto file = GetDocument()->m_cDocFile.CaptureFileInfo();
	const auto eol = GetDocument()->m_cDocEditor.GetNewLineCode().GetType();
	auto selected = [&] {
		PickerScope picker(m_remotePickerOpen);
		const remote::window::RemoteFileDialog dialog{ GetHwnd(), window->session, window->files };
		return dialog.SaveAs(window->editor.Path());
	}();
	if (!selected || window != m_remoteWindow || !::IsWindow(GetHwnd())) return false;
	if (!window->online || window->session.Snapshot().epoch != epoch || window->editor.Uri() != source
		|| window->reading || window->editor.Busy() || !RemoteInputMatches(source)
		|| revision != GetDocument()->m_cDocLineMgr.GetTextRevision()
		|| !file.Matches(GetDocument()->m_cDocFile.CaptureFileInfo())
		|| eol != GetDocument()->m_cDocEditor.GetNewLineCode().GetType()) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_SAVE_AS_CHANGED);
		return false;
	}
	if (!AllowRemoteTransition()) return false;
	m_cStatusBar.SetStatusText(0, SBT_NOBORDERS, RemoteText(STR_WORKBENCH_REMOTE_SAVING).c_str());
	window->editor.SaveAs(std::move(selected->path), std::move(selected->expected), true,
		[this, source, owner = std::weak_ptr(window)] {
			return owner.lock() == m_remoteWindow && AdoptRemoteDestination(source);
		}, [this, owner = std::weak_ptr(window)](auto result) {
			if (const auto active = owner.lock(); active && active == m_remoteWindow) FinishRemoteSaveAs(result);
		});
	return true;
}

void CEditWnd::FinishRemoteSaveAs(const remote::RemoteFileResult& result)
{
	const auto window = m_remoteWindow;
	if (!window) return;
	m_cStatusBar.SetStatusText(0, SBT_NOBORDERS, RemoteText(result.Succeeded()
		? STR_WORKBENCH_REMOTE_SAVED : STR_WORKBENCH_REMOTE_FAILED).c_str());
	if (result.errorCode == L"published_not_adopted") {
		// The transaction rolled back the tentative URI. Restore the backend's
		// prepared input before publishing any further document state.
		if (m_legacyEditorBackend) (void)m_legacyEditorBackend->PrepareFileInput();
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_SAVE_AS_ADOPTION);
		return;
	}
	if (result.OutcomeUnknown() && !window->editor.PendingSaveAsPath().empty()) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_SAVE_AS_UNVERIFIED, window->editor.PendingSaveAsPath());
		return;
	}
	if (result.errorCode == L"conflict" || result.errorCode == L"exists") {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_SAVE_AS_CONFLICT);
		return;
	}
	if (result.Succeeded()) {
		if (m_bottomPanelTool) m_bottomPanelTool->SetProblemsActiveDocument(RemoteDocumentResourceUri());
		if (window->editor.Path() == L".vscode/settings.json") ReloadRemoteSettings();
		if (m_explorerTool) m_explorerTool->Refresh();
	}
	FinishRemoteOperation(result, RemoteInputChange::SavedAs);
}

void CEditWnd::ReconcileRemoteSave(bool explicitRequest)
{
	const auto window = m_remoteWindow;
	const auto source = RemoteDocumentResourceUri();
	const auto target = std::wstring(window->editor.PendingSaveAsPath());
	const auto owner = std::weak_ptr(window);
	window->editor.Rebind([this, owner, target, explicitRequest](auto result) {
		const auto active = owner.lock();
		if (!active || active != m_remoteWindow) return;
		if (target.empty()) {
			if (result.Succeeded() && explicitRequest)
				m_cStatusBar.SetStatusText(0, SBT_NOBORDERS, RemoteText(STR_WORKBENCH_REMOTE_RECONCILED).c_str());
			FinishRemoteOperation(result);
			return;
		}
		if (result.Succeeded() || result.errorCode == L"published_not_adopted") {
			FinishRemoteSaveAs(result);
			return;
		}
		if (!explicitRequest || !active->online || !active->session.IsConnected()) {
			ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_SAVE_AS_UNVERIFIED, target);
			return;
		}
		const auto epoch = active->session.Snapshot().epoch;
		const auto question = RemoteText(STR_WORKBENCH_REMOTE_SAVE_AS_KEEP) + L"\n\n" + target;
		if (::MessageBoxW(GetHwnd(), question.c_str(), GSTR_APPNAME, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2)
			!= IDYES || active != m_remoteWindow || active->session.Snapshot().epoch != epoch
			|| target != active->editor.PendingSaveAsPath()) return;
		active->editor.KeepOriginal(true, [this, owner](auto kept) {
			if (const auto current = owner.lock(); current && current == m_remoteWindow) {
				if (kept.Succeeded()) m_cStatusBar.SetStatusText(0, SBT_NOBORDERS,
					RemoteText(STR_WORKBENCH_REMOTE_SAVE_AS_SOURCE).c_str());
				FinishRemoteOperation(kept);
			}
		});
	}, [this, source, owner] { return owner.lock() == m_remoteWindow && AdoptRemoteDestination(source); });
}

bool CEditWnd::ConfirmRemoteClose()
{
	const auto window = m_remoteWindow;
	if (!window || m_remotePickerOpen || !window->editor.IsOpen() || window->editor.Busy()) return false;
	if (window->editor.OutcomeUnknown()) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_SAVE_UNKNOWN);
		return false;
	}
	const auto source = std::wstring(window->editor.Uri());
	const auto revision = GetDocument()->m_cDocLineMgr.GetTextRevision();
	const auto file = GetDocument()->m_cDocFile.CaptureFileInfo();
	const auto epoch = window->session.Snapshot().epoch;
	const auto target = m_closeTarget;
	const auto answer = [&] {
		PickerScope guard(m_remotePickerOpen);
		const auto prompt = source + L"\n\n" + RemoteText(STR_WORKBENCH_REMOTE_SAVE_CLOSE);
		return ::MessageBoxW(GetHwnd(), prompt.c_str(), GSTR_APPNAME, MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON3);
	}();
	if (window != m_remoteWindow || !::IsWindow(GetHwnd()) || window->editor.Uri() != source
		|| window->session.Snapshot().epoch != epoch || !RemoteInputMatches(source)
		|| revision != GetDocument()->m_cDocLineMgr.GetTextRevision()
		|| !file.Matches(GetDocument()->m_cDocFile.CaptureFileInfo())) return false;
	if (answer == IDNO) return true;
	if (answer == IDYES) (void)SaveRemote(target, true);
	// Veto this synchronous prepare. Only a successful acknowledgement
	// may initiate a new close transaction after the coordinator unwinds.
	return false;
}

bool CEditWnd::SaveRemote(CloseTarget target, bool confirmed)
{
	const auto window = m_remoteWindow;
	if (!window || m_remotePickerOpen || !window->editor.IsOpen()) return false;
	if (!window->online || !window->session.IsConnected()) {
		ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_SAVE_OFFLINE);
		return false;
	}
	if (window->editor.Busy() || window->reading || !AllowRemoteTransition()) return false;
	if (window->editor.OutcomeUnknown()) {
		ReconcileRemoteSave(true);
		return false;
	}
	const auto source = std::wstring(window->editor.Uri());
	const auto revision = GetDocument()->m_cDocLineMgr.GetTextRevision();
	const auto epoch = window->session.Snapshot().epoch;
	const auto ticket = window->request;
	if (target != CloseTarget::NoResume && !RemoteInputMatches(source)) return false;
	const auto queueClose = [this, target, source, revision, epoch, ticket](RemoteWindow& active) {
		if (target == CloseTarget::NoResume) return;
		active.QueueClose({ target, source, revision, epoch, ticket });
		if (!::PostMessageW(GetHwnd(), MYWM_WORKBENCH_RESUME_REMOTE_CLOSE, 0, 0)) {
			(void)active.TakeClose();
			ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_FAILED);
		}
	};
	if (!GetDocument()->m_cDocEditor.IsModified() && !GetDocument()->m_cDocFile.IsChgCodeSet()) {
		queueClose(*window);
		return true;
	}
	if (!confirmed) {
		PickerScope guard(m_remotePickerOpen);
		const auto file = GetDocument()->m_cDocFile.CaptureFileInfo();
		if (::MessageBoxW(GetHwnd(), RemoteText(STR_WORKBENCH_REMOTE_SAVE_CONFIRM).c_str(),
			GSTR_APPNAME, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES || window != m_remoteWindow
			|| !::IsWindow(GetHwnd()) || !window->online || window->session.Snapshot().epoch != epoch
			|| !window->MatchesRequest(ticket, source)
			|| revision != GetDocument()->m_cDocLineMgr.GetTextRevision()
			|| !file.Matches(GetDocument()->m_cDocFile.CaptureFileInfo()) || !AllowRemoteTransition()) return false;
	}
	m_cStatusBar.SetStatusText(0, SBT_NOBORDERS, RemoteText(STR_WORKBENCH_REMOTE_SAVING).c_str());
	window->editor.Save(true, [this, owner = std::weak_ptr(window), queueClose](auto result) {
		const auto active = owner.lock();
		if (!active || active != m_remoteWindow) return;
		if (result.Succeeded() && active->editor.Path() == L".vscode/settings.json") ReloadRemoteSettings();
		m_cStatusBar.SetStatusText(0, SBT_NOBORDERS,
			RemoteText(result.Succeeded() ? STR_WORKBENCH_REMOTE_SAVED : STR_WORKBENCH_REMOTE_FAILED).c_str());
		FinishRemoteOperation(result);
		if (result.Succeeded() && active == m_remoteWindow) queueClose(*active);
	});
	return true;
}

CEditWnd::CloseTarget CEditWnd::TakeRemoteCloseTarget()
{
	const auto window = m_remoteWindow;
	if (!window) return CloseTarget::NoResume;
	const auto close = window->TakeClose();
	if (!close || m_workingCopyBackendEffectInProgress || window->polling || !window->online
		|| m_remotePickerOpen || window->request != close->ticket || window->reading
		|| !window->editor.CanResumeClose(close->source, close->epoch, close->revision)
		|| !RemoteInputMatches(close->source)) return CloseTarget::NoResume;
	return close->target;
}

void CEditWnd::DiscardRemoteRecovery() noexcept
{
	if (m_remoteWindow) m_remoteWindow->editor.DiscardRecovery();
}

bool CEditWnd::ExecuteRemoteFileCommand(std::string_view id)
{
	using namespace workbench::editor;
	const auto window = m_remoteWindow;
	if (!window) return false;
	if (id == command_ids::OpenFolder) return ConnectRemoteFolder(nullptr, true);
	if (id == command_ids::OpenFile) return PickRemoteFile();
	if (id == command_ids::SaveAs) return SaveRemoteAs();
	if (id == command_ids::Save || id == command_ids::SaveAll) return SaveRemote(CloseTarget::NoResume, false);
	if (id == command_ids::Revert && window->online && window->editor.IsOpen()) {
		if (window->editor.OutcomeUnknown()) {
			ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_SAVE_UNKNOWN);
			return false;
		}
		const bool dirty = GetDocument()->m_cDocEditor.IsModified();
		if (dirty && (::MessageBoxW(GetHwnd(), RemoteText(STR_WORKBENCH_REMOTE_REVERT_CONFIRM).c_str(),
			GSTR_APPNAME, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES || window != m_remoteWindow)) return false;
		window->editor.Reload(dirty, [this] { return AdoptLoadedLegacyFile(); },
			[this](auto result) { FinishRemoteOperation(result, RemoteInputChange::Opened); });
		return true;
	}
	ReportRemote(GetHwnd(), STR_WORKBENCH_REMOTE_LOCAL_DISABLED);
	return false;
}
