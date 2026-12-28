/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include <sakura/foundation/CallbackBoundary.h>
#include "util/WindowTimer.h"
#include "terminal/presentation/CTerminalTool.h"
#include "CSelectLang.h"
#include "sakura_rc.h"

#include "remote/identity/RemoteIdentity.h"
#include "remote/terminal/RemoteTerminalBackend.h"
#include "remote/terminal/RemoteTransfer.h"
#include "terminal/DefaultTerminalLaunchProfileService.h"
#include "terminal/input/TerminalShortcutPreset.h"
#include "terminal/presentation/TerminalClipboardPaste.h"
#include "terminal/presentation/TerminalDragDrop.h"
#include "TerminalDropOverlay.h"
#include "terminal/presentation/TerminalGroupLayout.h"
#include "terminal/presentation/TerminalHeaderLayout.h"
#include "terminal/presentation/TerminalPaneLayout.h"
#include "terminal/presentation/TerminalTabPresentation.h"
#include "terminal/presentation/TerminalAgentPresence.h"
#include "terminal/presentation/CTerminalWnd.h"
#include "workbench/IconMetrics.h"
#include "workbench/icons/CCodiconFont.h"
#include "workbench/icons/LabelRunPainter.h"
#include "workbench/icons/ThemeIconResolver.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <numeric>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <imm.h>
#include <shellapi.h>
#include <windowsx.h>

namespace terminal {
namespace {

constexpr wchar_t kTerminalToolWindowClass[] = L"SakuraNativeTerminalTool";
constexpr unsigned int kDefaultDpi = 96;
constexpr int kTabHeightDip = 30;
constexpr int kTerminalTabsRowHeightDip = 24;
constexpr UINT kOutputAvailableMessage = WM_APP + 0x3a1;
constexpr UINT kStateChangedMessage = WM_APP + 0x3a2;
constexpr UINT kJobProcessMessage = WM_APP + 0x3a3;
constexpr UINT kTopologyChangedMessage = WM_APP + 0x3a4;
constexpr UINT_PTR kSynchronizedOutputTimer = 0x5344;
constexpr UINT_PTR kProtocolInputRetryTimer = 0x5346;
constexpr UINT kProtocolInputRetryMilliseconds = 30;
//! Drag and drop of terminals (#415 Phase 6): the list-row hover activation and
//! the list autoscroll while the pointer rests at the list's top or bottom edge.
constexpr UINT_PTR kTerminalDropHoverTimer = 0x5348;
constexpr UINT_PTR kTerminalDragAutoScrollTimer = 0x5349;
constexpr UINT_PTR kRemoteTransferTimer = 0x534a;
constexpr UINT kTerminalDragAutoScrollMilliseconds = 100;
//! The dragged pane is dimmed with the panel background at this alpha.
constexpr std::uint8_t kTerminalDragSourceDimAlpha = 0x80;
constexpr ULONGLONG kSynchronizedOutputMaximumMilliseconds = 100;
constexpr UINT kCommandNewTerminal = 1;
constexpr UINT kCommandRestartTerminal = 2;
constexpr UINT kCommandCloseTerminal = 3;
constexpr UINT kCommandRedetectPowerShell = 4;
constexpr UINT kCommandSplitTerminal = 5;
constexpr UINT kCommandCloseSplit = 6;
constexpr UINT kCommandSplitTerminalDown = 7;
constexpr UINT kCommandRunTask = 8;
constexpr UINT kCommandRunBuildTask = 9;
constexpr UINT kCommandUnsplitTerminal = 10;
constexpr UINT kCommandPastePaths = 11;
constexpr UINT kCommandCancelTransfer = 12;
constexpr UINT kCommandProfileFirst = 1000;
constexpr UINT kCommandTabFirst = 2000;
constexpr UINT kCommandShortcutPresetFirst = 3000;

//! Menu order of the multiplexer keybinding presets.
constexpr std::array<TerminalShortcutPreset, 3> kShortcutPresets{
	TerminalShortcutPreset::None,
	TerminalShortcutPreset::Tmux,
	TerminalShortcutPreset::Screen,
};

int ShortcutPresetLabelId( TerminalShortcutPreset preset ) noexcept
{
	switch( preset ) {
	case TerminalShortcutPreset::Tmux: return STR_TERMINAL_SHORTCUT_PRESET_TMUX;
	case TerminalShortcutPreset::Screen: return STR_TERMINAL_SHORTCUT_PRESET_SCREEN;
	case TerminalShortcutPreset::None: break;
	}
	return STR_TERMINAL_SHORTCUT_PRESET_NONE;
}

int ScaleDip( int value, unsigned int dpi ) noexcept
{
	return std::max(0, ::MulDiv(value, static_cast<int>(dpi == 0 ? kDefaultDpi : dpi), 96));
}

bool EnsureToolClass( HINSTANCE instance )
{
	WNDCLASSEXW windowClass{};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.style = CS_DBLCLKS;
	windowClass.lpfnWndProc = CTerminalTool::WindowProc;
	windowClass.hInstance = instance;
	windowClass.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
	windowClass.lpszClassName = kTerminalToolWindowClass;
	if( ::RegisterClassExW(&windowClass) != 0 ) return true;
	return ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

class NotificationGate {
	friend class ::terminal::CTerminalTool;
	friend bool IsAgentPresenceHint( const NotificationGate&, const TerminalTabEvent& );
	// Posting and detaching share the same fence. PostMessage never calls
	// the receiver synchronously, so a retiring window cannot be recycled
	// between selecting a wake destination and queueing its message.
	void PostEvent(UINT_PTR source, const TerminalTabEvent& event);

	[[nodiscard]] UINT_PTR CurrentAuthority()
	{
		const std::lock_guard lock(mutex);
		return authority;
	}

	[[nodiscard]] bool AcceptsCommandFrom(UINT_PTR source)
	{
		const std::lock_guard lock(mutex);
		return alive && authority == source;
	}

	void ClearWakes() noexcept
	{
		stateWakePending = false;
		topologyWakePending = false;
		outputWakePending.clear();
		jobWakePending.clear();
	}

	void Detach(cxx::WindowMessage::Handle retired)
	{
		const std::lock_guard lock(mutex);
		if (window != retired) return;
		window = nullptr;
		ClearWakes();
	}

	void Close()
	{
		const std::lock_guard lock(mutex);
		alive = false;
		window = nullptr;
		ClearWakes();
		agentProcessIds.clear();
	}

	std::mutex mutex;
	UINT_PTR authority{};
	cxx::WindowMessage::Handle window{};
	bool alive{ true };
	bool stateWakePending{};
	//! One coalesced wake for any number of runtime topology changes (#403).
	bool topologyWakePending{};
	std::unordered_set<std::uint64_t> outputWakePending;
	//! Job-membership hints (#402) that could change a tab's agent presence.
	std::unordered_set<std::uint64_t> jobWakePending;
	//! Agent processes per tab from the last UI-thread observation. Only their
	//! exit, or the start of an agent image, wakes the UI thread, so a build that
	//! spawns hundreds of compilers costs one image-name check per process here.
	std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> agentProcessIds;
};

using TransferPhase = remote::RemoteTransferPhase;

//! One capture or published batch at a time per remote panel. The status
//! object belongs to a single PTY lifetime, including across tab-id reuse.
class RemotePaste {
	friend class ::terminal::CTerminalTool;
	friend struct RemotePanel;
	std::shared_ptr<remote::RemoteTerminalStatus> source;
	std::uint64_t tabId{};
	std::uint64_t captureId{};
	std::uint64_t inputRevision{};
	remote::RemoteTransferStamp stamp;
	remote::RemoteTransferSnapshot snapshot;
	int notice{};
	bool confirming{};

	bool Pending() const noexcept { return snapshot.phase == TransferPhase::PastePending; }
	bool CanCancel() const noexcept
	{
		return captureId || snapshot.phase == TransferPhase::Transferring || Pending();
	}
	bool Active() const noexcept
	{
		return CanCancel() || snapshot.phase == TransferPhase::Submitting || snapshot.phase == TransferPhase::Cancelling;
	}

	std::wstring Label( std::optional<std::uint64_t> selected ) const
	{
		if( notice ) return LS(notice);
		if( captureId ) return LS(STR_TERMINAL_TRANSFER_CAPTURE);
		switch( snapshot.phase ) {
		case TransferPhase::Idle: return {};
		case TransferPhase::Transferring:
			return std::wstring(LS(STR_TERMINAL_TRANSFER_PROGRESS)) + L" " +
				std::to_wstring(snapshot.totalBytes ? 100ULL * snapshot.completedBytes / snapshot.totalBytes : 0) + L"%";
		case TransferPhase::PastePending:
			if( snapshot.errorCode == L"path_too_long" ) return LS(STR_TERMINAL_TRANSFER_PATH_LIMIT);
			return LS(selected == tabId && snapshot.errorCode.empty()
				? STR_TERMINAL_TRANSFER_PENDING : STR_TERMINAL_TRANSFER_FENCED);
		case TransferPhase::Submitting: return LS(STR_TERMINAL_TRANSFER_SUBMITTING);
		case TransferPhase::InputAccepted: return LS(STR_TERMINAL_TRANSFER_ACCEPTED);
		case TransferPhase::InputOutcomeUnknown: return LS(STR_TERMINAL_TRANSFER_UNKNOWN);
		case TransferPhase::TransferFailed:
			return LS(snapshot.errorCode == L"quota_exceeded" || snapshot.errorCode == L"quota"
				|| snapshot.errorCode == L"too_large"
				? STR_TERMINAL_TRANSFER_LIMIT : STR_TERMINAL_TRANSFER_FAILED);
		case TransferPhase::Cancelled: return LS(STR_TERMINAL_TRANSFER_CANCELLED);
		case TransferPhase::Expired: return LS(STR_TERMINAL_TRANSFER_EXPIRED);
		case TransferPhase::Cancelling: return LS(STR_TERMINAL_TRANSFER_CANCELLING);
		}
		return {};
	}
};

//! The Linux runtime is private to a single binding. Its instances cannot be
//! enumerated, addressed or injected into by the Windows Harness Bridge.
struct RemotePanel {
private:
	friend class ::terminal::CTerminalTool;
	remote::RemoteSessionSnapshot connection;
	std::optional<remote::RemoteProjectIdentity> identity;
	std::shared_ptr<CTerminalRuntimeService> runtime;
	// Interactive creation is synchronous from the panel. Tasks may start
	// concurrently and be attached later, in a different order. Only the
	// runtime's assigned instance ID associates a task with its PTY status.
	std::mutex launchMutex;
	bool retired{};
	std::shared_ptr<remote::RemoteTerminalStatus> starting;
	std::unordered_map<std::uint64_t, std::shared_ptr<remote::RemoteTerminalStatus>> taskSources;
	struct TaskTab {
		const TerminalInstanceId instanceId;
		const std::wstring label;
	};
	std::unordered_map<std::uint64_t, TaskTab> taskTabs;
	std::unordered_map<std::uint64_t, std::shared_ptr<remote::RemoteTerminalStatus>> tabs;
	RemotePaste paste;
	int notice{};

	void Retire() noexcept
	{
		{
			const std::lock_guard lock(launchMutex);
			retired = true;
			taskSources.clear();
			starting.reset();
		}
		if( auto service = std::exchange(runtime, {}) ) service->BeginClose();
	}

	void RemoveTab( std::uint64_t id )
	{
		tabs.erase(id);
		if( const auto task = taskTabs.find(id); task != taskTabs.end() ) {
			const std::lock_guard lock(launchMutex);
			taskSources.erase(task->second.instanceId.value);
			taskTabs.erase(task);
		}
	}

	[[nodiscard]] bool Matches( const remote::RemoteSessionSnapshot& other ) const
	{
		return identity && connection.epoch == other.epoch && connection.sessionId == other.sessionId
			&& remote::MatchesRemoteReconnect(*identity, other);
	}

	[[nodiscard]] bool CanWrite( std::uint64_t tabId ) const
	{
		const auto tab = tabs.find(tabId);
		return identity && tab != tabs.end() &&
			tab->second->phase.load() == remote::RemoteTerminalPhase::Running;
	}

	[[nodiscard]] std::wstring Label() const
	{
		if( !identity ) return LS(STR_TERMINAL_REMOTE_OFFLINE);
		return (connection.options.kind == remote::RemoteKind::Wsl ? L"WSL: " : L"SSH: ")
			+ connection.options.target;
	}

	[[nodiscard]] std::wstring Status( std::optional<std::uint64_t> active ) const
	{
		auto text = Label();
		if( const auto transfer = paste.Label(active); !transfer.empty() ) {
			// Keep the operation and percentage visible for a long SSH alias.
			text = transfer + L"   " + text;
			if( paste.tabId ) text += L"   #" + std::to_wstring(paste.tabId);
		}
		if( !identity ) {
			if( std::any_of(tabs.begin(), tabs.end(), [](const auto& tab) {
				return !tab.second->stopConfirmed.load();
			}) ) {
				text += L"   ";
				text += LS(STR_TERMINAL_REMOTE_UNCONFIRMED);
			}
			return text;
		}
		const auto entry = tabs.find(active.value_or(0));
		if( entry == tabs.end() ) return text;
		const auto& status = *entry->second;
		text += L"   ";
		switch( status.phase.load() ) {
		case remote::RemoteTerminalPhase::Starting: return text + LS(STR_TERMINAL_REMOTE_STARTING);
		case remote::RemoteTerminalPhase::Running:
			if( notice ) return text + LS(notice);
			if( const auto task = taskTabs.find(entry->first); task != taskTabs.end() ) return text + task->second.label;
			return paste.tabId ? text : text + L"/bin/bash";
		case remote::RemoteTerminalPhase::Closing:
		case remote::RemoteTerminalPhase::Failed:
		case remote::RemoteTerminalPhase::Exited:
			if( !status.stopConfirmed.load() ) return text + LS(STR_TERMINAL_REMOTE_UNCONFIRMED);
			text += LS(STR_TERMINAL_REMOTE_EXITED);
			if( const auto signal = status.signal.load() ) text += L" (SIG " + std::to_wstring(signal) + L")";
			break;
		}
		return text;
	}
};

//! Runs on the backend notification worker with the gate locked.
bool IsAgentPresenceHint( const NotificationGate& gate, const TerminalTabEvent& event )
{
	if( !event.jobProcess ) return false;
	if( event.jobProcess->kind == TerminalJobProcessEventKind::Started ) {
		return TerminalAgentKindFromImageFileName(event.jobProcess->imageFileName).has_value();
	}
	const auto tracked = gate.agentProcessIds.find(event.tabId);
	return tracked != gate.agentProcessIds.end()
		&& std::find(tracked->second.begin(), tracked->second.end(), event.jobProcess->processId)
			!= tracked->second.end();
}

void NotificationGate::PostEvent(UINT_PTR source, const TerminalTabEvent& event)
{
	const std::lock_guard lock(mutex);
	if (!alive || source != authority || !window) return;
	const auto post = [&](UINT message) {
		return ::PostMessageW(window, message, cxx::WindowMessage::ToWord(event.tabId),
			cxx::WindowMessage::ToLong(source)) != FALSE;
	};
	const auto postTab = [&](auto& pending, UINT message) {
		const auto [position, inserted] = pending.insert(event.tabId);
		if (inserted && !post(message)) pending.erase(position);
	};
	switch (event.kind) {
	case TerminalTabEventKind::OutputAvailable:
		postTab(outputWakePending, kOutputAvailableMessage);
		break;
	case TerminalTabEventKind::JobProcess:
		if (IsAgentPresenceHint(*this, event)) postTab(jobWakePending, kJobProcessMessage);
		break;
	case TerminalTabEventKind::TopologyChanged:
		if (!topologyWakePending) topologyWakePending = post(kTopologyChangedMessage);
		break;
	default:
		if (!stateWakePending) stateWakePending = post(kStateChangedMessage);
		break;
	}
}

std::wstring FormatProfileLabel( const TerminalProfile& profile )
{
	std::wstring label = L"PowerShell " + std::to_wstring(profile.Version().Major()) + L"."
		+ std::to_wstring(profile.Version().Minor()) + L"." + std::to_wstring(profile.Version().Patch());
	if( profile.Channel() == TerminalChannel::Preview ) {
		label += L" (";
		label += LS(STR_TERMINAL_PROFILE_PREVIEW);
		label += L")";
	} else if( profile.Channel() == TerminalChannel::Legacy ) {
		label += L" (";
		label += LS(STR_TERMINAL_PROFILE_LEGACY);
		label += L")";
	}
	label += L"  -  ";
	label += profile.Path();
	return label;
}

bool IsEmptyRect( const RECT& rect ) noexcept
{
	return rect.right <= rect.left || rect.bottom <= rect.top;
}

POINT CenterOf( const RECT& rect ) noexcept
{
	return { rect.left + (rect.right - rect.left) / 2, rect.top + (rect.bottom - rect.top) / 2 };
}

void FillSolidRect( HDC dc, const RECT& rect, COLORREF color )
{
	if( IsEmptyRect(rect) ) return;
	const HBRUSH brush = ::CreateSolidBrush(color);
	if( brush ) {
		::FillRect(dc, &rect, brush);
		::DeleteObject(brush);
	}
}

//! The default terminal icon is a real VS Code codicon projection. The
//! resolver supplies the embedded codicon glyph when available and its
//! existing vector fallback otherwise; the terminal row never fabricates a
//! text marker in the icon slot.
void DrawTerminalTabIcon( HDC dc, const RECT& bounds, COLORREF color )
{
	if( IsEmptyRect(bounds) ) return;
	const auto icon = workbench::icons::ResolveThemeIcon(
		L"terminal", workbench::icons::CCodiconFont::Instance().FaceName());
	const int side = std::max(1, std::min(static_cast<int>(bounds.right - bounds.left),
		static_cast<int>(bounds.bottom - bounds.top)));
	workbench::icons::PaintStandaloneIcon(dc, bounds, color, icon, side);
}

void DrawHeaderIcon( HDC dc, const RECT& bounds, TerminalHeaderTarget target, bool maximized,
	COLORREF color, unsigned int dpi )
{
	if( IsEmptyRect(bounds) ) return;
	const POINT center = CenterOf(bounds);
	const int stroke = workbench::icons::LineStrokePixels(dpi);
	const int half = std::max(3, ScaleDip(6, dpi));
	const HPEN pen = ::CreatePen(PS_SOLID, stroke, color);
	if( !pen ) return;
	const auto oldPen = ::SelectObject(dc, pen);
	const auto oldBrush = ::SelectObject(dc, ::GetStockObject(NULL_BRUSH));

	switch( target ) {
	case TerminalHeaderTarget::Profile: {
		const int left = center.x - half;
		const int top = center.y - std::max(3, ScaleDip(5, dpi));
		const int right = center.x + half;
		const int bottom = center.y + std::max(3, ScaleDip(5, dpi));
		::Rectangle(dc, left, top, right, bottom);
		::MoveToEx(dc, left + ScaleDip(3, dpi), top + ScaleDip(3, dpi), nullptr);
		::LineTo(dc, left + ScaleDip(6, dpi), center.y);
		::LineTo(dc, left + ScaleDip(3, dpi), bottom - ScaleDip(3, dpi));
		::MoveToEx(dc, left + ScaleDip(7, dpi), bottom - ScaleDip(3, dpi), nullptr);
		::LineTo(dc, right - ScaleDip(2, dpi), bottom - ScaleDip(3, dpi));
		break;
	}
	case TerminalHeaderTarget::New:
		::MoveToEx(dc, center.x - half / 2, center.y, nullptr);
		::LineTo(dc, center.x + half / 2 + 1, center.y);
		::MoveToEx(dc, center.x, center.y - half / 2, nullptr);
		::LineTo(dc, center.x, center.y + half / 2 + 1);
		break;
	case TerminalHeaderTarget::Dropdown:
		::MoveToEx(dc, center.x - ScaleDip(3, dpi), center.y - ScaleDip(1, dpi), nullptr);
		::LineTo(dc, center.x, center.y + ScaleDip(2, dpi));
		::LineTo(dc, center.x + ScaleDip(3, dpi), center.y - ScaleDip(1, dpi));
		break;
	case TerminalHeaderTarget::Split: {
		const int left = center.x - half;
		const int top = center.y - std::max(3, ScaleDip(5, dpi));
		const int right = center.x + half;
		const int bottom = center.y + std::max(3, ScaleDip(5, dpi));
		::Rectangle(dc, left, top, right, bottom);
		::MoveToEx(dc, center.x, top, nullptr);
		::LineTo(dc, center.x, bottom);
		break;
	}
	case TerminalHeaderTarget::SplitDown: {
		const int left = center.x - half;
		const int top = center.y - std::max(3, ScaleDip(5, dpi));
		const int right = center.x + half;
		const int bottom = center.y + std::max(3, ScaleDip(5, dpi));
		::Rectangle(dc, left, top, right, bottom);
		::MoveToEx(dc, left, center.y, nullptr);
		::LineTo(dc, right, center.y);
		break;
	}
	case TerminalHeaderTarget::Kill: {
		const int bodyHalf = std::max(3, ScaleDip(4, dpi));
		const int top = center.y - ScaleDip(4, dpi);
		const int bottom = center.y + ScaleDip(6, dpi);
		::Rectangle(dc, center.x - bodyHalf, top, center.x + bodyHalf, bottom);
		::MoveToEx(dc, center.x - bodyHalf - ScaleDip(2, dpi), top - ScaleDip(2, dpi), nullptr);
		::LineTo(dc, center.x + bodyHalf + ScaleDip(2, dpi), top - ScaleDip(2, dpi));
		::MoveToEx(dc, center.x - ScaleDip(2, dpi), top - ScaleDip(4, dpi), nullptr);
		::LineTo(dc, center.x + ScaleDip(2, dpi), top - ScaleDip(4, dpi));
		break;
	}
	case TerminalHeaderTarget::More: {
		const auto oldDotBrush = ::SelectObject(dc, ::CreateSolidBrush(color));
		const int radius = std::max(1, ScaleDip(1, dpi));
		for( int offset : { -ScaleDip(4, dpi), 0, ScaleDip(4, dpi) } ) {
			::Ellipse(dc, center.x + offset - radius, center.y - radius,
				center.x + offset + radius + 1, center.y + radius + 1);
		}
		const HGDIOBJ dotBrush = ::SelectObject(dc, oldDotBrush);
		if( dotBrush ) ::DeleteObject(dotBrush);
		break;
	}
	case TerminalHeaderTarget::Maximize: {
		const int left = center.x - half;
		const int top = center.y - std::max(3, ScaleDip(5, dpi));
		const int right = center.x + half;
		const int bottom = center.y + std::max(3, ScaleDip(5, dpi));
		if( maximized ) {
			::Rectangle(dc, left + ScaleDip(2, dpi), top, right, bottom - ScaleDip(2, dpi));
			::Rectangle(dc, left, top + ScaleDip(2, dpi), right - ScaleDip(2, dpi), bottom);
		} else {
			::Rectangle(dc, left, top, right, bottom);
		}
		break;
	}
	case TerminalHeaderTarget::Close:
		::MoveToEx(dc, center.x - ScaleDip(4, dpi), center.y - ScaleDip(4, dpi), nullptr);
		::LineTo(dc, center.x + ScaleDip(4, dpi) + 1, center.y + ScaleDip(4, dpi) + 1);
		::MoveToEx(dc, center.x + ScaleDip(4, dpi), center.y - ScaleDip(4, dpi), nullptr);
		::LineTo(dc, center.x - ScaleDip(4, dpi) - 1, center.y + ScaleDip(4, dpi) + 1);
		break;
	default:
		break;
	}

	::SelectObject(dc, oldBrush);
	::SelectObject(dc, oldPen);
	::DeleteObject(pen);
}

} // namespace

struct CTerminalTool::Impl {
	explicit Impl( TerminalTabManagerDependencies dependencies )
		: gate(std::make_shared<NotificationGate>())
		, profileService(dependencies.launchProfiles
			? dependencies.launchProfiles
			: std::make_shared<CDefaultTerminalLaunchProfileService>())
	{
		if( !dependencies.runtimeService && !dependencies.createSession ) {
			dependencies.createSession = [](TerminalSessionCallbacks callbacks) {
				return std::make_unique<CTerminalSession>(CreateConPtyTerminalBackend(), std::move(callbacks));
			};
		}
		if( !dependencies.runtimeService && !dependencies.resolveLaunch ) {
			const auto profiles = profileService;
			dependencies.resolveLaunch = [profiles](TerminalSize size, std::wstring_view workingDirectory) {
				return profiles->Resolve(size, workingDirectory);
			};
		}
		manager = MakeManager(std::move(dependencies), 0);
	}

	std::unique_ptr<TerminalTabManager> MakeManager(
		TerminalTabManagerDependencies dependencies, UINT_PTR authority )
	{
		const std::weak_ptr<NotificationGate> weakGate = gate;
		return std::make_unique<TerminalTabManager>(std::move(dependencies), [weakGate, authority](const TerminalTabEvent& event) {
			if (const auto gate = weakGate.lock()) gate->PostEvent(authority, event);
		});
	}

private:
	// The panel alone owns registrations and the corresponding drag/transfer state.
	friend class CTerminalTool;
	std::shared_ptr<NotificationGate> gate;
	std::shared_ptr<CDefaultTerminalLaunchProfileService> profileService;
	std::unique_ptr<TerminalTabManager> manager;
	std::shared_ptr<RemotePanel> remotePanel;
	TerminalRemotePortResolver remotePorts;
	cxx::WindowMessage::Handle pasteButton{};
	cxx::WindowMessage::Handle cancelTransferButton{};
	LONG transferButtonsWidth{};
	sakura::win32::WindowTimer transferTimer;
	sakura::win32::WindowTimer dropHoverTimer;
	sakura::win32::WindowTimer dragScrollTimer;
	std::wstring accessibleRemoteStatus;
	UINT_PTR nextAuthority{};
	std::unique_ptr<TerminalTabManager> suspendedLocal;
	TerminalGroupLayout localLayout;
	std::wstring localDirectory;
	std::size_t localFirstVisible{};
	TerminalNativeFrameBridgePtr nativeFrameBridge;
	std::uint64_t nativeDeviceEpoch = 1;
	//! Which tabs host an AI agent CLI (#402). Updated only by events: a title
	//! change re-resolves from cached state, and only an agent start/exit hint or
	//! a session/tab-set change re-observes a job. Nothing here polls.
	TerminalAgentPresenceTracker agentPresence;
	std::function<void()> agentPresenceSink;
	std::function<void()> taskFailureRevealSink;

	// A terminal session belongs to exactly one group; only the selected group
	// owns native viewport HWNDs at a time. The ordered groups and each group's
	// recursive split tree live in groupLayout, the HWND-free model.
	class TerminalPane final {
		friend struct Impl;
		friend class CTerminalTool;
	public:
		TerminalPane( std::uint64_t id, std::unique_ptr<CTerminalWnd> renderer )
			: tabId(id), window(std::move(renderer)), needsFullRepaint(true) {}

	private:
		std::uint64_t tabId{};
		// Outlive the window's borrowed pointers, including during a delayed
		// tmux close notification and across a replacement of the same tab.
		std::shared_ptr<TerminalInstance> projection;
		std::unique_ptr<CTerminalWnd> window;
		bool needsFullRepaint{};
		ULONGLONG synchronizedOutputSince{};

		void Bind( std::shared_ptr<TerminalInstance> next )
		{
			window->SetInputAdapter(next ? next->InputAdapter() : nullptr);
			window->SetModel(next ? next->Model() : nullptr);
			projection = std::move(next);
		}
	};

	class WorkspaceProjectionState final {
		friend struct Impl;
		friend class CTerminalTool;
		TerminalDetachedTabProjection tabs;
		TerminalGroupLayout groupLayout;
		std::wstring workingDirectory;
		bool terminalTabsFocused{};
		std::size_t terminalTabsFirstVisible{};
		bool renderersMaterialized{};
	};

	struct WorkspaceProjectionApplyResult final {
		bool succeeded{};
		bool startedSession{};
		std::size_t attachedTabCount{};
		std::uint32_t errorCode{};
		TerminalWorkspaceSwitchOutcome failureOutcome{ TerminalWorkspaceSwitchOutcome::AttachFailed };
	};

	TerminalGroupLayout groupLayout;
	std::vector<TerminalPane> panes;
	TerminalPaneLayoutResult paneLayout;
	bool destroyingPaneRenderers{};
	cxx::WindowMessage::Handle window{};
	HINSTANCE instance{};
	unsigned int dpi{ kDefaultDpi };
	RECT bounds{};
	cxx::WindowMessage::Handle headerHost{};
	RECT hostedHeaderBounds{};
	unsigned int hostedHeaderDpi{ kDefaultDpi };
	std::wstring workingDirectory;
	bool active{};
	bool closed{};
	sakura::win32::WindowTimer protocolInputRetryTimer;
	sakura::win32::WindowTimer synchronizedOutputTimer;
	std::optional<std::size_t> draggingPaneDivider;
	//! Where a dragged terminal would land (#415 Phase 6). Row and ListEnd are
	//! list drops (upstream moveGroup / moveGroupToEnd), Pane is a pane edge
	//! (upstream moveInstance).
	enum class TerminalDropKind : std::uint8_t { None, Pane, Row, ListEnd };
	struct TerminalDropState final {
		TerminalDropKind kind{ TerminalDropKind::None };
		std::optional<TerminalPaneDropTarget> pane{};
		std::uint64_t rowTabId{};
	};
	TerminalDragGesture terminalDrag;
	TerminalDropState terminalDrop;
	POINT terminalDragPoint{};
	std::uint64_t terminalDropHoverTabId{};
	int terminalDragAutoScroll{};
	//! A right press cancels a drag; its release must not open the context menu.
	bool suppressRightButtonUp{};
	TerminalDropOverlay dragSourceOverlay;
	TerminalDropOverlay dragTargetOverlay;
	bool terminalTabsFocused{};
	std::size_t terminalTabsFirstVisible{};
	//! terminal.integrated.tabs.* presentation contract. Defaults match VS Code;
	//! PR 1B pushes the configured snapshot in from CBottomPanelTool.
	TerminalTabPresentationSettings tabPresentationSettings;
	theme::ThemePalette palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	theme::CThemeFont chromeFont;
	TerminalPanelActions panelActions;
	TerminalHeaderTarget hotTarget{ TerminalHeaderTarget::None };
	TerminalHeaderTarget pressedTarget{ TerminalHeaderTarget::None };
	bool trackingMouseLeave{};
	std::vector<std::wstring> profileCommandPaths;
	std::vector<std::uint64_t> tabCommandIds;
	//! Multiplexer keybinding preset. GNU Screen is the owner-chosen default and
	//! matches the registered default of `sakura.terminal.shortcutPreset`, so a
	//! window with no configuration service behaves like one that read it.
	TerminalShortcutPreset shortcutPreset{ TerminalShortcutPreset::Screen };
	bool shortcutPrefixArmed{};
	std::function<void(TerminalShortcutPreset)> shortcutPresetSink;
	std::unordered_map<std::wstring, WorkspaceProjectionState> workspaceRegistry;
	std::wstring currentWorkspaceIdentityKey;

public:
	TerminalPane* FindPane( std::uint64_t tabId ) noexcept
	{
		const auto found = std::find_if(panes.begin(), panes.end(), [tabId](const TerminalPane& pane) {
			return pane.tabId == tabId;
		});
		return found == panes.end() ? nullptr : &*found;
	}

	const TerminalPane* FindPane( std::uint64_t tabId ) const noexcept
	{
		const auto found = std::find_if(panes.begin(), panes.end(), [tabId](const TerminalPane& pane) {
			return pane.tabId == tabId;
		});
		return found == panes.end() ? nullptr : &*found;
	}

	void DrainNativeFrames( const std::uint64_t tabId ) noexcept
	{
		if( closed || !nativeFrameBridge ) return;
		auto* pane = FindPane(tabId);
		if( pane == nullptr || !pane->window ) return;
		// The publisher is a latest-only mailbox. Drain exactly one immutable
		// frame per UI notification; if the worker publishes again while this
		// handler is running it posts another notification. An unbounded loop here
		// would let a continuously publishing worker monopolize the UI message
		// pump and would make terminal teardown depend on producer quiescence.
		if( auto frame = pane->window->TakeNativeFrame() ) {
			nativeFrameBridge->Submit(std::move(frame));
		}
	}

	void AttachNativeFrameBridge( TerminalPane& pane ) noexcept
	{
		if( !pane.window ) return;
		const auto tabId = pane.tabId;
		if( pane.window->FrameSurfaceSnapshot().deviceEpoch != nativeDeviceEpoch ) {
			(void)pane.window->NotifyFrameDeviceEpoch(nativeDeviceEpoch);
		}
		pane.window->SetNativeFrameBridge(nativeFrameBridge);
		if( !nativeFrameBridge ) {
			pane.window->SetNativeFrameReadySink({});
			return;
		}
		pane.window->SetNativeFrameReadySink([this, tabId] {
			DrainNativeFrames(tabId);
		});
		// A frame may have completed before the bridge was attached (for example
		// while the runtime was being initialized). Drain that mailbox now rather
		// than waiting for a message that was posted to the old sink state.
		DrainNativeFrames(tabId);
	}

	void SetNativeFrameRuntimeBridge( TerminalNativeFrameBridgePtr bridge ) noexcept
	{
		if( nativeFrameBridge && nativeFrameBridge != bridge ) DetachNativeFrameRuntime();
		nativeFrameBridge = std::move(bridge);
		for( auto& pane : panes ) AttachNativeFrameBridge(pane);
	}

	void DetachNativeFrameRuntime() noexcept
	{
		const auto bridge = std::exchange(nativeFrameBridge, {});
		for( auto& pane : panes ) {
			if( pane.window ) pane.window->SetNativeFrameReadySink({});
		}
		if( !bridge ) {
			for( auto& pane : panes ) {
				if( pane.window ) pane.window->SetNativeFrameBridge({});
			}
			return;
		}
		// CloseSurface is sent while the runtime is still accepting commands;
		// only after every stable identity is withdrawn do we atomically fence the
		// callbacks. No worker or presentation-owner wait occurs here.
		for( const auto& pane : panes ) {
			if( !pane.window ) continue;
			const auto snapshot = pane.window->FrameSurfaceSnapshot();
			bridge->CloseSurface(snapshot.surfaceId, snapshot.surfaceLifetimeEpoch);
		}
		bridge->Close();
		for( auto& pane : panes ) {
			if( pane.window ) pane.window->SetNativeFrameBridge({});
		}
	}

	void DestroyPaneRenderers( std::optional<std::uint64_t> onlyTab = std::nullopt ) noexcept
	{
		// Destroying the focused child transfers focus to this host synchronously.
		// Do not let the host's WM_SETFOCUS re-enter LayoutChildren against a child
		// that is midway through DestroyWindow.
		const bool wasDestroying = destroyingPaneRenderers;
		destroyingPaneRenderers = true;
		for( auto& pane : panes ) {
			if( !pane.window ) continue;
			const bool ownsTransfer = remotePanel && remotePanel->paste.tabId == pane.tabId;
			if( ownsTransfer ) FenceTransfer();
			if( onlyTab && pane.tabId != *onlyTab ) {
				// A modal confirmation or capture may span a split edit. Keep
				// the input fence and cancel capture without resetting the
				// surviving VT input, selection or presentation lifetime.
				if( ownsTransfer && remotePanel->paste.captureId ) pane.window->CancelRemoteFilePaste();
				continue;
			}
			pane.window->SetNativeFrameReadySink({});
			pane.window->SetFocusSink(nullptr);
			pane.window->SetPaneGrabHandler({});
			pane.Bind(nullptr);
			pane.window->Close();
		}
		if( onlyTab ) {
			std::erase_if(panes, [id = *onlyTab](const TerminalPane& pane) { return pane.tabId == id; });
		} else {
			panes.clear();
		}
		paneLayout = {};
		destroyingPaneRenderers = wasDestroying;
	}

	bool HasSynchronizedOutput() const noexcept
	{
		return std::any_of(panes.begin(), panes.end(), [](const TerminalPane& pane) {
			return pane.synchronizedOutputSince != 0;
		});
	}

	void InvalidateTerminalTabs()
	{
		if( !window ) return;
		const RECT content = ContentRect();
		if( !IsEmptyRect(content) ) ::InvalidateRect(window, &content, FALSE);
	}

	void SetTabPresentationSettings( TerminalTabPresentationSettings settings )
	{
		tabPresentationSettings = std::move(settings);
		// This is a presentation-only projection. The manager, sessions, models,
		// and PTY lifetimes are intentionally untouched.
		LayoutChildren();
		InvalidateTabs();
		InvalidateTerminalTabs();
	}

	void SetScrollbackLimit( std::size_t lines )
	{
		if( suspendedLocal ) static_cast<void>(suspendedLocal->SetScrollbackLimit(lines));
		for( const auto& mutation : manager->SetScrollbackLimit(lines) ) {
			if( auto* pane = FindPane(mutation.tabId); pane && pane->window ) {
				pane->window->ApplyScrollbackChange(mutation.change);
			}
		}
	}

	void OnPaneFocused( std::uint64_t tabId )
	{
		terminalTabsFocused = false;
		if( manager->ActiveTabId() != tabId ) FenceTransfer();
		if( manager->SelectTab(tabId) ) {
			InvalidateRemoteStatus();
			EnsureTerminalTabVisible(tabId);
			InvalidateTabs();
			InvalidateTerminalTabs();
		}
	}

	bool CreatePaneRenderer( std::uint64_t tabId )
	{
		// A visible, not-yet-activated terminal panel still owns one native
		// viewport.  That lets the first session inherit the real grid size while
		// preserving the no-session-until-activation contract.  tabId == 0 is that
		// intentionally unbound viewport and is never a TerminalTabManager id.
		const bool unboundViewport = tabId == 0;
		if( !window || !instance || closed ) return false;
		auto projection = unboundViewport ? nullptr : manager->AcquireProjection(tabId);
		if( !unboundViewport && !projection ) return false;
		auto candidate = std::make_unique<CTerminalWnd>(TerminalSurfaceIdForTab(tabId));
		if( !candidate->Create(window, instance) ) return false;
		if( remotePanel ) {
			candidate->SetRemoteFilePasteSink([this, tabId, renderer = candidate.get()](TerminalRemotePaste captured) {
				return HandleRemoteCapture(tabId, renderer, std::move(captured));
			});
			candidate->SetRemoteInputFence([this, tabId] {
				if( remotePanel && remotePanel->paste.tabId == tabId ) FenceTransfer();
			});
			candidate->SetLinkOpener([this, tabId](std::wstring_view uri) {
				if( !remotePanel || !remotePanel->identity || !remotePanel->tabs.contains(tabId) ) return false;
				const auto target = ResolveRemoteTerminalWebLink(uri, remotePorts);
				remotePanel->notice = target ? 0 : STR_TERMINAL_REMOTE_FORWARD;
				InvalidateRemoteStatus();
				return target && reinterpret_cast<INT_PTR>(::ShellExecuteW(window, L"open",
					target->c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
			});
		}
		candidate->SetInputSink([this, tabId](std::span<const std::uint8_t> bytes) {
			if( remotePanel ) {
				if( !remotePanel->CanWrite(tabId) ) return TerminalQueueInputResult::NotRunning;
				if( remotePanel->paste.tabId == tabId ) FenceTransfer();
				if( std::exchange(remotePanel->notice, 0) ) InvalidateRemoteStatus();
			}
			return tabId == 0 ? TerminalQueueInputResult::NotRunning : manager->QueueInput(tabId, bytes);
		});
		// Focus reports reach ConPTY, never the prompt: a shell that was only
		// focused is still at its first prompt (#415).
		candidate->SetReportSink([this, tabId](std::span<const std::uint8_t> bytes) {
			if( remotePanel && !remotePanel->CanWrite(tabId) ) return TerminalQueueInputResult::NotRunning;
			return tabId == 0 ? TerminalQueueInputResult::NotRunning
				: manager->QueueInput(tabId, bytes, TerminalInputSource::Protocol);
		});
		auto* const renderer = candidate.get();
		candidate->SetResizeSink([this, tabId, renderer](TerminalSize size) {
			if( tabId == 0 || !manager->ResizeTab(tabId, size) ) return;
			if( auto* model = manager->Model(tabId) ) {
				renderer->ApplyScrollbackChange(model->ConsumeScrollbackChange());
			}
		});
		candidate->SetFocusSink([this, tabId] {
			if( tabId != 0 ) OnPaneFocused(tabId);
		});
		if( !unboundViewport ) {
			candidate->SetPaneGrabHandler({
				[this] { return CanDragTerminals(); },
				[this, tabId](POINT screenPoint) { GrabTerminalPane(tabId, screenPoint); } });
		}
		candidate->SetPalette(palette);
		TerminalPane pane{ tabId, std::move(candidate) };
		pane.Bind(std::move(projection));
		panes.push_back(std::move(pane));
		AttachNativeFrameBridge(panes.back());
		return true;
	}

	bool RebuildPaneRenderers()
	{
		DestroyPaneRenderers();
		if( !groupLayout.ActiveGroup() ) return true;
		if( !groupLayout.VisitActivePanes([this](auto tabId) { return CreatePaneRenderer(tabId); }) ) {
			DestroyPaneRenderers();
			return false;
		}
		for( const auto& tab : manager->Snapshot() ) HandleOutput(tab.Id());
		return true;
	}

	bool EnsureTerminalWindow()
	{
		if( !window || !instance || closed ) return false;
		if( !groupLayout.ActiveGroup() ) {
			if( const auto activeId = manager->ActiveTabId() ) groupLayout.EnsureGroupForTab(*activeId);
		}
		const auto* group = groupLayout.ActiveGroup();
		if( !group ) {
			if( !HasVisibleContentBounds() ) return true;
			if( panes.size() == 1 && panes.front().tabId == 0 && panes.front().window ) return true;
			DestroyPaneRenderers();
			return CreatePaneRenderer(0);
		}
		if( panes.size() == group->tabIds.size()
			&& std::equal(panes.begin(), panes.end(), group->tabIds.begin(), [](const TerminalPane& pane, std::uint64_t tabId) {
				return pane.tabId == tabId && pane.window != nullptr;
			}) ) {
			return true;
		}
		return RebuildPaneRenderers();
	}

	bool HasVisibleContentBounds() const noexcept
	{
		return bounds.right > bounds.left && bounds.bottom > bounds.top;
	}

	void PrepareProjectionDetach() noexcept
	{
		static_cast<void>(CancelTerminalDrag());
		synchronizedOutputTimer.Stop();
		protocolInputRetryTimer.Stop();
		for( auto& pane : panes ) {
			if( pane.window ) pane.window->ResetSessionInputState();
		}
		DestroyPaneRenderers();
		terminalTabsFocused = false;
		draggingPaneDivider.reset();
	}

	void SwitchAuthority( UINT_PTR authority )
	{
		EndRemoteTransfer();
		PrepareProjectionDetach();
		shortcutPrefixArmed = false;
		profileCommandPaths.clear();
		tabCommandIds.clear();
		const std::lock_guard lock(gate->mutex);
		gate->authority = authority;
		gate->ClearWakes();
		gate->agentProcessIds.clear();
	}

	void RefreshAuthority()
	{
		if( window ) {
			if( HasVisibleContentBounds() ) static_cast<void>(EnsureTerminalWindow());
			LayoutChildren();
			InvalidateRemoteStatus();
			::InvalidateRect(window, nullptr, FALSE);
		}
		InvalidateTabs();
		InvalidateTerminalTabs();
		if( ReconcileAgentPresence(true) ) NotifyAgentPresence();
	}

	bool BindRemoteWorkspace( const remote::RemoteSessionSnapshot& connected, RemoteBackendFactory factory,
		RemoteBackendFactory taskFactory = {} )
	{
		if( closed ) return false;
		if( remotePanel && remotePanel->Matches(connected) ) return true;
		auto binding = std::make_shared<RemotePanel>();
		if( connected.epoch && !connected.sessionId.empty() ) {
			binding->identity = remote::BuildRemoteProjectIdentity(connected);
		}
		if( binding->identity ) binding->connection = connected;
		// Resolve only the negotiated Linux profile. Never inherit the local
		// executable, directory, child environment or Harness launch decorator.
		auto boundResolveLaunch = [](TerminalSize size, std::wstring_view) {
			return std::optional<TerminalLaunchOptions>(TerminalLaunchOptions{ L"/bin/bash", {}, {}, size });
		};
		const auto authority = ++nextAuthority;
		const std::weak_ptr<NotificationGate> weakGate = gate;
		const auto create = [weak = std::weak_ptr(binding), weakGate, authority](
			TerminalInstanceId task, TerminalSessionCallbacks callbacks, const RemoteBackendFactory& backendFactory )
			-> std::unique_ptr<CTerminalSession> {
			const auto owner = weak.lock();
			if( !owner || !owner->connection.epoch ) return {};
			{
				const std::lock_guard lock(owner->launchMutex);
				if( owner->retired ) return {};
			}
			auto status = std::make_shared<remote::RemoteTerminalStatus>();
			// Session::Start hands control back before the Linux exec completes.
			// Refresh the banner on confirmation without an idle poll timer.
			status->onReady = [weakGate, authority] {
				const auto gate = weakGate.lock();
				if( !gate ) return;
				const std::lock_guard lock(gate->mutex);
				if( gate->alive && gate->authority == authority && gate->window && !gate->stateWakePending ) {
					gate->stateWakePending = ::PostMessageW(gate->window, kStateChangedMessage,
						0, cxx::WindowMessage::ToLong(authority)) != FALSE;
				}
			};
			auto backend = backendFactory ? backendFactory(owner->connection, status)
				: task ? remote::CreateRemoteTaskBackend(owner->connection, status)
				: remote::CreateRemoteTerminalBackend(owner->connection, status);
			if( !backend ) {
				status->phase.store(remote::RemoteTerminalPhase::Failed);
				return {};
			}
			auto session = std::make_unique<CTerminalSession>(std::move(backend), std::move(callbacks));
			const std::lock_guard lock(owner->launchMutex);
			if( owner->retired ) return {};
			if( task ) owner->taskSources.emplace(task.value, std::move(status));
			else owner->starting = std::move(status);
			return session;
		};
		auto boundCreateSession = [create, factory = std::move(factory)](TerminalSessionCallbacks callbacks) {
			return create({}, std::move(callbacks), factory);
		};
		auto boundCreateTaskSession = [create, factory = std::move(taskFactory)](
			TerminalInstanceId task, TerminalSessionCallbacks callbacks) {
			return task ? create(task, std::move(callbacks), factory) : nullptr;
		};
		TerminalRuntimeServiceDependencies runtimeDependencies{
			std::move(boundCreateSession), std::move(boundResolveLaunch), {},
			std::move(boundCreateTaskSession), {}, {}, { 80, 24 } };
		binding->runtime = std::make_shared<CTerminalRuntimeService>(
			std::move(runtimeDependencies), TerminalRuntimeGeneration{ authority });
		auto replacement = MakeManager({ binding->runtime, {} }, authority);
		replacement->ContinueTabIdsAfter(*manager);
		static_cast<void>(replacement->SetScrollbackLimit(
			suspendedLocal ? suspendedLocal->ScrollbackLimit() : manager->ScrollbackLimit()));
		SwitchAuthority(authority);
		if( !suspendedLocal ) {
			suspendedLocal = std::move(manager);
			localLayout = std::move(groupLayout);
			localDirectory = std::move(workingDirectory);
			localFirstVisible = terminalTabsFirstVisible;
		} else {
			manager->Close();
			remotePanel->Retire();
		}
		groupLayout.Clear();
		terminalTabsFirstVisible = 0;
		workingDirectory.clear();
		manager = std::move(replacement);
		remotePanel = std::move(binding);
		RefreshAuthority();
		if( !remotePanel->identity ) return false;
		if( active ) static_cast<void>(EnsureSessionStarted());
		return true;
	}

	void DisconnectRemoteWorkspace()
	{
		if( closed ) return;
		if( !remotePanel ) {
			// A restored but offline workspace may have no previous Ready epoch.
			static_cast<void>(BindRemoteWorkspace({}, {}));
			return;
		}
		if( !remotePanel->identity ) return;
		remotePanel->identity.reset();
		SwitchAuthority(++nextAuthority);
		manager->Close();
		remotePanel->Retire();
		// Keep only bounded status records until the next binding. Asynchronous
		// local cleanup cannot prove an exit of the Linux shell.
		groupLayout.Clear();
		terminalTabsFirstVisible = 0;
		RefreshAuthority();
	}

	void ReturnToLocalWorkspace( bool render )
	{
		if( !suspendedLocal ) return;
		SwitchAuthority(0);
		suspendedLocal->ContinueTabIdsAfter(*manager);
		manager->Close();
		remotePanel->Retire();
		manager = std::move(suspendedLocal);
		remotePanel.reset();
		groupLayout = std::move(localLayout);
		workingDirectory = std::move(localDirectory);
		terminalTabsFirstVisible = localFirstVisible;
		if( !render ) return;
		ReconcileTopology();
		ApplyTaskCompletions();
		RefreshAuthority();
	}

	void TrackRemoteStart( std::optional<std::uint64_t> id )
	{
		if( !remotePanel ) return;
		std::shared_ptr<remote::RemoteTerminalStatus> status;
		{
			const std::lock_guard lock(remotePanel->launchMutex);
			status = std::move(remotePanel->starting);
		}
		if( !id || !status ) return;
		remotePanel->tabs[*id] = std::move(status);
		remotePanel->notice = 0;
		InvalidateRemoteStatus();
	}

	bool CanLaunch() const noexcept { return !remotePanel || remotePanel->identity.has_value(); }

	WorkspaceProjectionState DetachCurrentProjection() noexcept
	{
		WorkspaceProjectionState state;
		state.groupLayout = std::move(groupLayout);
		state.workingDirectory = workingDirectory;
		state.terminalTabsFocused = terminalTabsFocused;
		state.terminalTabsFirstVisible = terminalTabsFirstVisible;
		state.renderersMaterialized = !panes.empty();
		PrepareProjectionDetach();
		state.tabs = manager->DetachTabs();
		groupLayout.Clear();
		terminalTabsFirstVisible = 0;
		return state;
	}

	[[nodiscard]] WorkspaceProjectionApplyResult ApplyWorkspaceProjection(
		WorkspaceProjectionState state,
		std::wstring nextWorkingDirectory,
		bool renderProjection,
		bool startWhenEmpty )
	{
		WorkspaceProjectionApplyResult result;
		PrepareProjectionDetach();
		groupLayout.Clear();
		terminalTabsFirstVisible = 0;
		workingDirectory = nextWorkingDirectory.empty() ? std::move(state.workingDirectory)
			: std::move(nextWorkingDirectory);
		const auto attach = manager->AttachTabs(std::move(state.tabs));
		if( !attach.Succeeded() ) {
			result.errorCode = attach.errorCode;
			result.failureOutcome = TerminalWorkspaceSwitchOutcome::AttachFailed;
			return result;
		}
		result.attachedTabCount = attach.attachedTabCount;
		groupLayout = std::move(state.groupLayout);
		terminalTabsFocused = state.terminalTabsFocused;
		terminalTabsFirstVisible = state.terminalTabsFirstVisible;

		if( startWhenEmpty && manager->TabCount() == 0 ) {
			const auto id = EnsureSessionStarted();
			if( !id ) {
				result.errorCode = ERROR_NOT_ENOUGH_MEMORY;
				result.failureOutcome = TerminalWorkspaceSwitchOutcome::StartFailed;
				return result;
			}
			const auto tabs = manager->Snapshot();
			const auto found = std::ranges::find(tabs, *id, &TerminalTabSnapshot::Id);
			if( found == tabs.end() || found->State() == TerminalSessionState::Failed ) {
				result.errorCode = found == tabs.end() ? ERROR_GEN_FAILURE : found->ErrorCode();
				result.failureOutcome = TerminalWorkspaceSwitchOutcome::StartFailed;
				return result;
			}
			result.startedSession = true;
		} else if( renderProjection && window ) {
			if( !EnsureTerminalWindow() ) {
				result.errorCode = ERROR_NOT_ENOUGH_MEMORY;
				result.failureOutcome = TerminalWorkspaceSwitchOutcome::AttachFailed;
				return result;
			}
			LayoutChildren();
		}

		InvalidateTabs();
		InvalidateTerminalTabs();
		result.succeeded = true;
		return result;
	}

	void StoreWorkspaceProjection( const std::wstring& key, WorkspaceProjectionState state )
	{
		if( key.empty() ) return;
		workspaceRegistry[key] = std::move(state);
	}

	TerminalSize CurrentSize() const noexcept
	{
		if( const auto focused = FocusedTabId() ) {
			if( const auto* pane = FindPane(*focused); pane && pane->window ) return pane->window->GetTerminalSize();
		}
		const auto visible = std::ranges::find_if(panes, [](const auto& pane) { return pane.window != nullptr; });
		return visible != panes.end() ? visible->window->GetTerminalSize() : TerminalSize{ 120, 30 };
	}

	TerminalSize SizeForTab( std::uint64_t tabId ) const noexcept
	{
		if( const auto* pane = FindPane(tabId); pane && pane->window ) return pane->window->GetTerminalSize();
		return CurrentSize();
	}

	//! VS Code drops the active-terminal entry and the Split/Kill title actions
	//! once the tab list takes over (for example a second terminal group), so
	//! every header layout, paint and hit test uses this one projection.
	TerminalHeaderActionVisibility HeaderActionVisibility() const noexcept
	{
		const auto groupCount = groupLayout.GroupCount();
		const bool tabsNarrow = IsTerminalTabsNarrow();
		return TerminalHeaderActionVisibility{
			ShouldShowTerminalHeaderActiveTerminal(tabPresentationSettings, groupCount, tabsNarrow, HasTerminalSplit()),
			ShouldShowTerminalHeaderInlineActions(tabPresentationSettings, groupCount, tabsNarrow),
		};
	}

	TerminalHeaderLayout HeaderLayout() const noexcept
	{
		RECT client{};
		if( window ) ::GetClientRect(window, &client);
		return CalculateTerminalHeaderLayout(client, dpi, panelActions.renderPanelActions,
			panelActions.renderHeader ? 30 : 0, HeaderActionVisibility());
	}

	void InvalidateTabs()
	{
		if( headerHost && hostedHeaderBounds.right > hostedHeaderBounds.left
			&& hostedHeaderBounds.bottom > hostedHeaderBounds.top ) {
			// The host also owns the active Panel tab label. Title or selection
			// changes therefore invalidate the complete shared header row, not only
			// the terminal action sub-range.
			RECT header{};
			if( ::GetClientRect(headerHost, &header) ) {
				header.bottom = std::min(header.bottom, hostedHeaderBounds.bottom);
				::InvalidateRect(headerHost, &header, FALSE);
			} else {
				::InvalidateRect(headerHost, &hostedHeaderBounds, FALSE);
			}
		} else if( window && panelActions.renderHeader ) {
			const RECT header = HeaderLayout().header;
			::InvalidateRect(window, &header, FALSE);
		}
	}

	std::optional<std::uint64_t> FocusedTabId() const noexcept
	{
		const cxx::WindowMessage::Handle focused = ::GetFocus();
		for( const auto& pane : panes ) {
			if( !pane.window ) continue;
			const cxx::WindowMessage::Handle paneWindow = pane.window->GetHwnd();
			if( pane.tabId != 0 && (focused == paneWindow || (paneWindow && focused && ::IsChild(paneWindow, focused)) ) ) return pane.tabId;
		}
		if( const auto activeId = manager->ActiveTabId(); activeId
			&& groupLayout.FindGroup(*activeId) == groupLayout.ActiveGroupIndex() ) return activeId;
		if( const auto* group = groupLayout.ActiveGroup(); group && !group->tabIds.empty() ) return group->tabIds.front();
		return manager->ActiveTabId();
	}

	bool IsTerminalTabsNarrow() const noexcept
	{
		if( IsEmptyRect(paneLayout.TabsBounds()) ) return false;
		return paneLayout.TabsBounds().right - paneLayout.TabsBounds().left <= ScaleDip(80, dpi);
	}

	static TerminalTabPresentationSnapshot PresentationSnapshot( const TerminalTabSnapshot& tab )
	{
		std::wstring status;
		if( tab.TaskOutcome() ) {
			if( tab.TaskOutcome()->Kind() == TerminalInstanceOutcomeKind::Exited && tab.TaskOutcome()->ProcessExitCode() ) {
				status = L" [" + std::to_wstring(*tab.TaskOutcome()->ProcessExitCode()) + L"]";
			} else {
				status = tab.Failed() ? L" [!]" : L" [\u00D7]";
			}
		}
		return TerminalTabPresentationSnapshot(
			tab.ProcessName(),
			tab.ProfileLabel(),
			tab.SequenceTitle(),
			tab.InitialWorkingDirectory(),
			tab.TaskLabel(),
			std::move(status));
	}

	//! Both native consumers project the same raw snapshot through the typed
	//! presentation seam; only the final surface operation differs.
	ResolvedTerminalTabPresentation TabPresentation( const TerminalTabSnapshot& tab ) const
	{
		return ResolveTerminalTabListPresentation(tabPresentationSettings, PresentationSnapshot(tab));
	}

	std::wstring TabTitle( const TerminalTabSnapshot& tab ) const
	{
		auto title = ResolveTerminalTabDropdownPresentation(
			tabPresentationSettings, PresentationSnapshot(tab)).title;
		if( title.empty() ) title = tab.ProfileLabel();
		return title;
	}

	//! The terminal list's row order (#415 Phase 4): groups in order with each
	//! group's leaf order (upstream terminalTabsList.ts' `instances`). A tab
	//! not yet installed in a group (transient between AddTab and its group
	//! install) keeps its creation-order place after the grouped ones.
	[[nodiscard]] std::vector<TerminalTabSnapshot> OrderedListTabs() const
	{
		const auto tabs = manager->Snapshot();
		std::unordered_map<std::uint64_t, std::size_t> indexById;
		indexById.reserve(tabs.size());
		for( std::size_t index = 0; index < tabs.size(); ++index ) {
			indexById.emplace(tabs[index].Id(), index);
		}
		std::vector<TerminalTabSnapshot> ordered;
		ordered.reserve(tabs.size());
		std::vector<bool> placed(tabs.size(), false);
		for( const auto tabId : groupLayout.InstancesInOrder() ) {
			const auto found = indexById.find(tabId);
			if( found == indexById.end() || placed[found->second] ) continue;
			placed[found->second] = true;
			ordered.push_back(tabs[found->second]);
		}
		for( std::size_t index = 0; index < tabs.size(); ++index ) {
			if( !placed[index] ) ordered.push_back(tabs[index]);
		}
		return ordered;
	}

	//! OrderedListTabs decorated for painting and observation: each row's
	//! `label` carries the tree-glyph prefix VS Code composes inside the
	//! label, so measurement and ellipsizing account for it automatically.
	[[nodiscard]] std::vector<TerminalListRow> TerminalListRows() const
	{
		const auto tabs = OrderedListTabs();
		std::vector<TerminalListRow> rows;
		rows.reserve(tabs.size());
		for( const auto& tab : tabs ) {
			TerminalListRow row;
			row.splitPosition = groupLayout.SplitPositionOf(tab.Id());
			const auto presentation = TabPresentation(tab);
			auto title = presentation.title;
			if( title.empty() ) title = tab.ProfileLabel();
			if( title.empty() ) title = LS(STR_TERMINAL_FALLBACK_LABEL);
			row.label = std::wstring(TerminalSplitPrefix(row.splitPosition)) + title;
			row.description = presentation.description;
			row.tab = tab;
			rows.push_back(std::move(row));
		}
		return rows;
	}

	std::wstring ActiveTerminalTitle() const
	{
		const auto focused = FocusedTabId();
		if( !focused ) return {};
		const auto tabs = manager->Snapshot();
		const auto found = std::find_if(tabs.begin(), tabs.end(), [focused](const auto& tab) {
			return tab.Id() == *focused;
		});
		return found == tabs.end() ? std::wstring{} : TabTitle(*found);
	}

	std::wstring HeaderProfileLabel()
	{
		if( remotePanel ) return remotePanel->Label();
		const auto tabs = manager->Snapshot();
		const auto focused = FocusedTabId();
		const auto found = std::find_if(tabs.begin(), tabs.end(), [focused](const auto& tab) {
			return focused && tab.Id() == *focused;
		});
		if( found != tabs.end() ) {
			// Keep the compact header in sync with the tab list. In particular, a
			// recognized Agent CLI title must remain visible when the tab list is
			// hidden by the single-terminal policy.
			if( auto title = TabTitle(*found); !title.empty() ) return title;
			if( !found->ProfileLabel().empty() ) return found->ProfileLabel();
		}
		if( profileService ) {
			if( const auto selected = profileService->SelectedProfile() ) {
				const auto stem = std::filesystem::path(selected->Path()).stem().wstring();
				if( !stem.empty() ) return stem;
			}
		}
		return L"pwsh";
	}

	bool IsHeaderTargetEnabled( TerminalHeaderTarget target ) const noexcept
	{
		if( !CanLaunch() && target != TerminalHeaderTarget::Maximize &&
			target != TerminalHeaderTarget::Close && target != TerminalHeaderTarget::More ) return false;
		// A hidden action is absent, never a disabled placeholder. More stays: VS
		// Code always keeps the view-title overflow menu.
		const auto visibility = HeaderActionVisibility();
		switch( target ) {
		case TerminalHeaderTarget::Profile:
			return visibility.activeTerminal;
		case TerminalHeaderTarget::Split:
		case TerminalHeaderTarget::SplitDown:
			return visibility.inlineActions;
		case TerminalHeaderTarget::Kill:
			return visibility.inlineActions && FocusedTabId().has_value();
		case TerminalHeaderTarget::Maximize:
			return panelActions.renderPanelActions && static_cast<bool>(panelActions.toggleMaximize);
		case TerminalHeaderTarget::Close:
			return panelActions.renderPanelActions && static_cast<bool>(panelActions.closePanel);
		default:
			return target != TerminalHeaderTarget::None && target != TerminalHeaderTarget::Count;
		}
	}

	void UpdateHotTarget( TerminalHeaderTarget target )
	{
		if( target == hotTarget ) return;
		hotTarget = target;
		InvalidateTabs();
	}

	RECT RemoteStatusRect() const noexcept
	{
		RECT status{};
		if( !window || !remotePanel ) return status;
		::GetClientRect(window, &status);
		if( panelActions.renderHeader ) status.top = HeaderLayout().header.bottom;
		status.bottom = std::min(status.bottom, status.top + ScaleDip(22, dpi));
		return status;
	}

	void FenceTransfer() noexcept
	{
		if( remotePanel && remotePanel->paste.source ) remotePanel->paste.source->transfer.FenceInput();
	}

	bool TransferReady( std::uint64_t tabId, const CTerminalWnd* renderer ) const noexcept
	{
		const auto* pane = FindPane(tabId);
		return active && !closed && remotePanel && remotePanel->CanWrite(tabId)
			&& !remotePanel->taskTabs.contains(tabId)
			&& FocusedTabId() == tabId && manager->ActiveTabId() == tabId
			&& pane && pane->window && pane->window.get() == renderer && pane->projection
			&& pane->projection->SessionState() == TerminalSessionState::Running
			&& !shortcutPrefixArmed && !destroyingPaneRenderers
			&& renderer->CanPasteRemoteFiles() && !pane->projection->HasQueuedInput();
	}

	void RefreshTransfer()
	{
		if( !remotePanel ) return;
		auto& paste = remotePanel->paste;
		if( !paste.source || paste.captureId ) return;
		auto snapshot = paste.source->transfer.Snapshot();
		const bool changed = snapshot.phase != paste.snapshot.phase || snapshot.transferId != paste.snapshot.transferId
			|| snapshot.errorCode != paste.snapshot.errorCode || snapshot.completedBytes != paste.snapshot.completedBytes;
		paste.snapshot = std::move(snapshot);
		if( !paste.Active() ) {
			transferTimer.Stop();
			paste.source.reset();
		} else {
			// No idle polling. A published batch needs only a lease-expiry check.
			const UINT interval = paste.Pending() ? 1000 : 120;
			if( interval != transferTimer.Interval() ) {
				// A failed interval update leaves the previous poll registered.
				(void)transferTimer.Arm(window, kRemoteTransferTimer, interval);
			}
		}
		if( changed ) {
			paste.notice = 0;
			remotePanel->notice = 0;
			InvalidateRemoteStatus();
		}
	}

	bool HandleRemoteCapture( std::uint64_t tabId, const CTerminalWnd* renderer, TerminalRemotePaste captured )
	{
		if( !remotePanel || !window || closed ) return false;
		const auto* pane = FindPane(tabId);
		if( !pane || pane->window.get() != renderer ) return false;
		auto& paste = remotePanel->paste;
		using Capture = TerminalRemotePasteStatus;
		const auto reject = [&](int notice) {
			if( paste.Active() ) remotePanel->notice = STR_TERMINAL_TRANSFER_BUSY;
			else {
				paste = {};
				paste.notice = notice;
				paste.tabId = tabId;
				remotePanel->notice = 0;
			}
			InvalidateRemoteStatus();
			return false;
		};
		if( captured.status == Capture::Capturing ) {
			if( paste.Active() || !captured.captureId || !TransferReady(tabId, renderer) )
				return reject(STR_TERMINAL_TRANSFER_NOT_READY);
			const auto& source = remotePanel->tabs.at(tabId);
			const auto stamp = source->transfer.Capture();
			if( !stamp.Available() || stamp.epoch != remotePanel->connection.epoch )
				return reject(STR_TERMINAL_TRANSFER_NOT_READY);
			paste = {};
			paste.source = source;
			paste.stamp = stamp;
			paste.tabId = tabId;
			paste.captureId = captured.captureId;
			paste.inputRevision = captured.inputRevision;
			remotePanel->notice = 0;
			InvalidateRemoteStatus();
			return true;
		}
		if( !paste.captureId || captured.captureId != paste.captureId || tabId != paste.tabId ) {
			if( captured.status == Capture::Busy ) return reject(STR_TERMINAL_TRANSFER_BUSY);
			if( !captured.captureId && (captured.status == Capture::TooLarge || captured.status == Capture::Failed) )
				return reject(captured.status == Capture::TooLarge ? STR_TERMINAL_TRANSFER_LIMIT : STR_TERMINAL_TRANSFER_CAPTURE_FAILED);
			return false;
		}
		paste.captureId = 0;
		if( captured.status == Capture::Busy ) return reject(STR_TERMINAL_TRANSFER_BUSY);
		if( captured.status == Capture::Cancelled ) return reject(STR_TERMINAL_TRANSFER_CANCELLED);
		if( captured.status == Capture::TooLarge ) return reject(STR_TERMINAL_TRANSFER_LIMIT);
		if( captured.status != Capture::Ready ) return reject(STR_TERMINAL_TRANSFER_CAPTURE_FAILED);
		if( !TransferReady(tabId, renderer) || paste.source != remotePanel->tabs.at(tabId)
			|| paste.inputRevision != renderer->RemoteInputRevision()
			|| paste.stamp.epoch != remotePanel->connection.epoch )
			return reject(STR_TERMINAL_TRANSFER_NOT_READY);
		if( !transferTimer.Arm(window, kRemoteTransferTimer, 120) ) return reject(STR_TERMINAL_TRANSFER_FAILED);
		bool began = false;
		/* No admission. Never reread or resubmit a clipboard payload. */
		(void)platform::foundation::CallbackBoundary::Try([&] { began = paste.source->transfer.Begin(paste.stamp, std::move(captured.request)); });
		if( !began ) {
			transferTimer.Stop();
			return reject(STR_TERMINAL_TRANSFER_FAILED);
		}
		RefreshTransfer();
		return true;
	}

	void CancelTransfer()
	{
		if( !remotePanel ) return;
		auto& paste = remotePanel->paste;
		if( !paste.source || !paste.CanCancel() ) return;
		if( paste.captureId ) {
			if( auto* pane = FindPane(paste.tabId); pane && pane->window ) pane->window->CancelRemoteFilePaste();
			return;
		}
		(void)paste.source->transfer.Cancel(paste.snapshot.transferId);
		RefreshTransfer();
	}

	void EndRemoteTransfer()
	{
		transferTimer.Stop();
		if( !remotePanel || !remotePanel->paste.source ) return;
		auto& paste = remotePanel->paste;
		FenceTransfer();
		if( paste.captureId ) {
			CancelTransfer();
			return;
		}
		const auto snapshot = paste.source->transfer.Snapshot();
		if( paste.CanCancel() ) (void)paste.source->transfer.Cancel(snapshot.transferId);
		paste.snapshot = snapshot;
		// The old PTY is being retired. Never present a possibly dispatched
		// input as cancelled or allow the replacement to replay its paths.
		if( paste.snapshot.phase == TransferPhase::Submitting ) paste.snapshot.phase = TransferPhase::InputOutcomeUnknown;
		else if( paste.Active() ) paste.snapshot.phase = TransferPhase::TransferFailed;
		paste.source.reset();
		paste.notice = 0;
		paste.confirming = false;
		InvalidateRemoteStatus();
	}

	void ConfirmTransfer()
	{
		RefreshTransfer();
		const auto panel = remotePanel;
		if( !panel || !panel->paste.Pending() || panel->paste.confirming ) return;
		auto& paste = panel->paste;
		const auto source = paste.source;
		const auto tabId = paste.tabId;
		const auto transferId = paste.snapshot.transferId;
		const auto* pane = FindPane(tabId);
		const auto* renderer = pane ? pane->window.get() : nullptr;
		const auto ready = [&] {
			return remotePanel == panel && paste.source == source && paste.tabId == tabId
				&& paste.Pending() && paste.snapshot.transferId == transferId
				&& TransferReady(tabId, renderer) && panel->tabs.at(tabId) == source;
		};
		const auto refused = [&] {
			if( remotePanel == panel && paste.source == source && paste.Pending() ) {
				paste.notice = STR_TERMINAL_TRANSFER_FENCED;
				InvalidateRemoteStatus();
			}
		};
		if( !source || !ready() ) return refused();
		const auto stamp = source->transfer.Capture();
		if( !stamp.Available() || stamp.epoch != panel->connection.epoch || stamp.receiver != paste.stamp.receiver )
			return refused();
		const auto revision = renderer->RemoteInputRevision();
		auto text = panel->Label() + L"   #" + std::to_wstring(tabId) + L"\n\n" + LS(STR_TERMINAL_TRANSFER_CONFIRM);
		text = std::accumulate(paste.snapshot.paths.begin(), paste.snapshot.paths.end(), std::move(text),
			[](std::wstring message, const auto& path) {
				message.push_back(L'\n');
				message.append(path);
				return message;
			});
		paste.confirming = true;
		bool accepted = false;
		/* A failed prompt never grants consent. */
		(void)platform::foundation::CallbackBoundary::Try([&] {
			const auto confirm = panelActions.confirmRemotePaste;
			accepted = confirm ? confirm(text) : ::MessageBoxW(window, text.c_str(), LS(STR_TERMINAL_TRANSFER_PASTE),
				MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
		});
		paste.confirming = false;
		// The modal loop can pump timer, focus, process-exit and workspace
		// changes. The fresh stamp and ID are checked atomically by the PTY.
		if( !accepted ) return;
		if( !ready() || revision != renderer->RemoteInputRevision()
			|| !source->transfer.ConfirmPaste(stamp, transferId) ) return refused();
		RefreshTransfer();
	}

	void LayoutTransferButtons()
	{
		transferButtonsWidth = 0;
		const auto area = RemoteStatusRect();
		const auto id = FocusedTabId();
		const auto place = [&](cxx::WindowMessage::Handle& button, UINT command, int label, int dip, bool show) {
			if( !show || area.bottom <= area.top ) {
				if( button && (::GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE) ) ::ShowWindow(button, SW_HIDE);
				return;
			}
			if( !button ) {
				button = ::CreateWindowExW(0, L"BUTTON", LS(label), WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
					0, 0, 0, 0, window, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(command)), instance, nullptr);
			}
			if( !button ) return;
			cxx::WindowMessage::Send<void>(button, WM_SETFONT, chromeFont.Get(), FALSE);
			const auto width = std::min<LONG>(ScaleDip(dip, dpi), std::max<LONG>(0, area.right - transferButtonsWidth));
			transferButtonsWidth += width;
			::SetWindowPos(button, nullptr, area.right - transferButtonsWidth, area.top, width,
				area.bottom - area.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		};
		place(cancelTransferButton, kCommandCancelTransfer, STR_TERMINAL_TRANSFER_CANCEL, 88,
			remotePanel && remotePanel->paste.CanCancel());
		place(pasteButton, kCommandPastePaths, STR_TERMINAL_TRANSFER_PASTE, 126,
			remotePanel && remotePanel->paste.Pending() && id == remotePanel->paste.tabId);
	}

	void InvalidateRemoteStatus()
	{
		if( !window ) return;
		LayoutTransferButtons();
		const auto label = remotePanel ? remotePanel->Status(FocusedTabId()) : std::wstring{};
		if( label != accessibleRemoteStatus ) {
			accessibleRemoteStatus = label;
			::SetWindowTextW(window, label.c_str());
			::NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, window, OBJID_CLIENT, CHILDID_SELF);
		}
		if( !remotePanel ) return;
		const RECT statusBounds = RemoteStatusRect();
		::InvalidateRect(window, &statusBounds, FALSE);
	}

	RECT ContentRect() const noexcept
	{
		RECT content{};
		if( window ) ::GetClientRect(window, &content);
		content.top = panelActions.renderHeader ? HeaderLayout().header.bottom : content.top;
		if( remotePanel ) content.top = RemoteStatusRect().bottom;
		return content;
	}

	std::optional<std::size_t> HitTestPaneDivider( int x, int y ) const noexcept
	{
		const POINT point{ x, y };
		for( std::size_t index = 0; index < paneLayout.PaneDividers().size(); ++index ) {
			if( ::PtInRect(&paneLayout.PaneDividers()[index].bounds, point) != FALSE ) return index;
		}
		return std::nullopt;
	}

	void SetPaneDividerFromMouse( std::size_t dividerIndex, int x, int y )
	{
		const auto groupIndex = groupLayout.ActiveGroupIndex();
		const auto* target = paneLayout.DragTarget(dividerIndex);
		if( !groupIndex || !target ) return;
		const auto nodeIndex = target->nodeIndex;
		const auto childPosition = target->childPosition;
		const auto orientation = groupLayout.NodeOrientation(*groupIndex, nodeIndex);
		if( !orientation ) return;
		const RECT& firstPane = target->firstPane;
		const RECT& secondPane = target->secondPane;
		const bool vertical = *orientation == TerminalPaneOrientation::Vertical;
		const LONG combined = vertical
			? std::max<LONG>(1, secondPane.bottom - firstPane.top - (secondPane.top - firstPane.bottom))
			: std::max<LONG>(1, secondPane.right - firstPane.left - (secondPane.left - firstPane.right));
		const LONG minimum = std::min<LONG>(ScaleDip(80, dpi), combined / 2);
		const LONG firstExtent = vertical
			? std::clamp<LONG>(y - firstPane.top, minimum, combined - minimum)
			: std::clamp<LONG>(x - firstPane.left, minimum, combined - minimum);
		if( !groupLayout.ApplyDividerResize(*groupIndex, nodeIndex, childPosition,
			static_cast<int>(firstExtent), static_cast<int>(combined)) ) return;
		LayoutChildren();
	}

	void LayoutChildren()
	{
		if( !window ) return;
		LayoutTransferButtons();
		paneLayout = {};
		if( !EnsureTerminalWindow() ) return;
		const auto groupIndex = groupLayout.ActiveGroupIndex();
		const auto* group = groupLayout.ActiveGroup();
		const RECT content = ContentRect();
		if( !group ) {
			if( panes.size() == 1 && panes.front().window ) {
				paneLayout = CalculateTerminalPaneLayout({ content, dpi, 1, {}, false });
				panes.front().window->Layout(paneLayout.Panes().front(), dpi);
			}
			return;
		}
		if( panes.empty() ) return;
		groupLayout.NormalizeGroup(*groupIndex);
		const bool showTabs = ShouldShowTerminalTabs(tabPresentationSettings,
			manager->TabCount(), groupLayout.GroupCount());
		paneLayout = CalculateTerminalPaneTreeLayout({ content, dpi,
			std::span<const TerminalPaneLayoutTreeNode>(group->nodes), group->root, showTabs,
			tabPresentationSettings.location });
		ClampTerminalTabsFirstVisible();
		const auto count = std::min(panes.size(), paneLayout.Panes().size());
		for( std::size_t index = 0; index < count; ++index ) {
			if( panes[index].window ) panes[index].window->Layout(paneLayout.Panes()[index], dpi);
		}
		if( terminalDrag.Phase() == TerminalDragPhase::Dragging ) {
			// Hover activation or a runtime topology change moved the panes under
			// the pointer; the feedback follows what is now there.
			UpdateTerminalDrag(terminalDragPoint);
		}
	}

	void PaintHeaderTo( HDC dc, const RECT& paintBounds, unsigned int paintDpi,
		bool includePanelActions, bool drawTitle, int headerHeightDip )
	{
		if( !dc ) return;
		const unsigned int effectiveDpi = paintDpi == 0 ? kDefaultDpi : paintDpi;
		const auto layout = CalculateTerminalHeaderLayout(paintBounds, effectiveDpi,
			includePanelActions, headerHeightDip, HeaderActionVisibility());
		const int width = layout.header.right - layout.header.left;
		const int height = layout.header.bottom - layout.header.top;
		if( width <= 0 || height <= 0 ) return;
		const HDC memory = ::CreateCompatibleDC(dc);
		const HBITMAP bitmap = memory ? ::CreateCompatibleBitmap(dc, width, height) : nullptr;
		if( !memory || !bitmap ) {
			if( bitmap ) ::DeleteObject(bitmap);
			if( memory ) ::DeleteDC(memory);
			return;
		}
		const auto previousBitmap = ::SelectObject(memory, bitmap);
		RECT localHeader{ 0, 0, width, height };
		FillSolidRect(memory, localHeader, (drawTitle ? palette.Color(theme::ColorRole::Canvas) : palette.Color(theme::ColorRole::BottomPanel)).ToColorRef());
		::SetBkMode(memory, TRANSPARENT);
		::SetTextColor(memory, palette.Color(theme::ColorRole::PrimaryText).ToColorRef());

		if( chromeFont.Get() == nullptr || chromeFont.Dpi() != effectiveDpi ) {
			static_cast<void>(chromeFont.Recreate(theme::ThemeFontKind::Chrome, effectiveDpi));
		}
		const auto previousFont = chromeFont.Get() ? ::SelectObject(memory, chromeFont.Get()) : nullptr;

		if( drawTitle ) {
			RECT title = layout.title;
			::OffsetRect(&title, -layout.header.left, -layout.header.top);
			::DrawTextW(memory, LS(STR_TERMINAL_TITLE), -1, &title,
				DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
			RECT underline = layout.underline;
			::OffsetRect(&underline, -layout.header.left, -layout.header.top);
			FillSolidRect(memory, underline, palette.Color(theme::ColorRole::Accent).ToColorRef());
		}

		constexpr std::array actionTargets{
			TerminalHeaderTarget::Profile,
			TerminalHeaderTarget::New,
			TerminalHeaderTarget::Dropdown,
			TerminalHeaderTarget::Split,
			TerminalHeaderTarget::SplitDown,
			TerminalHeaderTarget::Kill,
			TerminalHeaderTarget::More,
			TerminalHeaderTarget::Maximize,
			TerminalHeaderTarget::Close,
		};
		const bool maximized = panelActions.isMaximized && panelActions.isMaximized();
		for( const auto target : actionTargets ) {
			RECT targetRect = layout.RectFor(target);
			::OffsetRect(&targetRect, -layout.header.left, -layout.header.top);
			if( IsEmptyRect(targetRect) ) continue;
			const bool enabled = IsHeaderTargetEnabled(target);
			const bool highlighted = enabled && (target == hotTarget || target == pressedTarget);
			if( highlighted ) FillSolidRect(memory, targetRect, palette.Color(theme::ColorRole::Raised).ToColorRef());

			COLORREF iconColor = enabled ? palette.Color(theme::ColorRole::SecondaryText).ToColorRef() : palette.Color(theme::ColorRole::Border).ToColorRef();
			if( highlighted ) {
				iconColor = target == TerminalHeaderTarget::Kill
					? palette.Color(theme::ColorRole::Danger).ToColorRef()
					: palette.Color(theme::ColorRole::PrimaryText).ToColorRef();
			}
			if( target == TerminalHeaderTarget::Profile ) {
				RECT iconRect = targetRect;
				iconRect.right = std::min(iconRect.right, iconRect.left + ScaleDip(23, effectiveDpi));
				DrawHeaderIcon(memory, iconRect, target, maximized, iconColor, effectiveDpi);
				RECT labelRect = targetRect;
				labelRect.left = iconRect.right + ScaleDip(2, effectiveDpi);
				labelRect.right -= ScaleDip(2, effectiveDpi);
				::SetTextColor(memory, enabled ? palette.Color(theme::ColorRole::PrimaryText).ToColorRef() : palette.Color(theme::ColorRole::SecondaryText).ToColorRef());
				const auto label = HeaderProfileLabel();
				::DrawTextW(memory, label.c_str(), -1, &labelRect,
					DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
			} else {
				DrawHeaderIcon(memory, targetRect, target, maximized, iconColor, effectiveDpi);
			}
		}

		if( previousFont ) ::SelectObject(memory, previousFont);
		::BitBlt(dc, layout.header.left, layout.header.top, width, height, memory, 0, 0, SRCCOPY);
		::SelectObject(memory, previousBitmap);
		::DeleteObject(bitmap);
		::DeleteDC(memory);
	}

	void Paint()
	{
		PAINTSTRUCT paint{};
		const HDC dc = ::BeginPaint(window, &paint);
		if( !dc ) return;
		RECT client{};
		::GetClientRect(window, &client);
		FillSolidRect(dc, paint.rcPaint, palette.Color(theme::ColorRole::Canvas).ToColorRef());
		if( panelActions.renderHeader ) {
			PaintHeaderTo(dc, client, dpi, panelActions.renderPanelActions, true, 30);
		}
		if( remotePanel ) {
			auto rect = RemoteStatusRect();
			rect.left += ScaleDip(8, dpi);
			rect.right = std::max(rect.left, rect.right - transferButtonsWidth);
			const auto previous = ::SelectObject(dc, chromeFont.Get());
			::SetTextColor(dc, palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
			::SetBkMode(dc, TRANSPARENT);
			const auto label = remotePanel->Status(FocusedTabId());
			::DrawTextW(dc, label.c_str(), -1, &rect,
				DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
			if( previous ) ::SelectObject(dc, previous);
		}
		for( const auto& divider : paneLayout.PaneDividers() ) {
			FillSolidRect(dc, divider.bounds, palette.Color(theme::ColorRole::Border).ToColorRef());
		}
		if( !IsEmptyRect(paneLayout.TabsDivider()) ) FillSolidRect(dc, paneLayout.TabsDivider(), palette.Color(theme::ColorRole::Border).ToColorRef());
		PaintTerminalTabs(dc);
		::EndPaint(window, &paint);
	}

	std::size_t TerminalTabCapacity() const noexcept
	{
		if( IsEmptyRect(paneLayout.TabsBounds()) ) return 0;
		const LONG rowHeight = std::max(1, ScaleDip(kTerminalTabsRowHeightDip, dpi));
		return static_cast<std::size_t>(std::max<LONG>(0,
			(paneLayout.TabsBounds().bottom - paneLayout.TabsBounds().top) / rowHeight));
	}

	void ClampTerminalTabsFirstVisible() noexcept
	{
		const auto count = manager->TabCount();
		const auto capacity = TerminalTabCapacity();
		if( count == 0 || capacity == 0 ) {
			terminalTabsFirstVisible = 0;
			return;
		}
		terminalTabsFirstVisible = std::min(terminalTabsFirstVisible, count - std::min(count, capacity));
	}

	void EnsureTerminalTabVisible( std::uint64_t tabId ) noexcept
	{
		const auto tabs = OrderedListTabs();
		const auto found = std::find_if(tabs.begin(), tabs.end(), [tabId](const TerminalTabSnapshot& tab) {
			return tab.Id() == tabId;
		});
		const auto capacity = TerminalTabCapacity();
		if( found == tabs.end() || capacity == 0 ) {
			ClampTerminalTabsFirstVisible();
			return;
		}
		const auto index = static_cast<std::size_t>(found - tabs.begin());
		if( index < terminalTabsFirstVisible ) {
			terminalTabsFirstVisible = index;
		} else if( index >= terminalTabsFirstVisible + capacity ) {
			terminalTabsFirstVisible = index + 1 - capacity;
		}
		ClampTerminalTabsFirstVisible();
	}

	void ScrollTerminalTabs( int wheelDelta )
	{
		const auto capacity = TerminalTabCapacity();
		const auto count = manager->TabCount();
		if( capacity == 0 || count <= capacity || wheelDelta == 0 ) return;
		const int rows = wheelDelta / WHEEL_DELTA;
		if( rows == 0 ) return;
		const auto maximum = count - capacity;
		const auto next = static_cast<long long>(terminalTabsFirstVisible) - rows;
		terminalTabsFirstVisible = static_cast<std::size_t>(std::clamp<long long>(next, 0,
			static_cast<long long>(maximum)));
		InvalidateTerminalTabs();
	}

	RECT TerminalTabRow( std::size_t index ) const noexcept
	{
		RECT row = paneLayout.TabsBounds();
		if( IsEmptyRect(row) || index < terminalTabsFirstVisible ) return {};
		const LONG rowHeight = std::max(1, ScaleDip(kTerminalTabsRowHeightDip, dpi));
		const auto top = static_cast<long long>(row.top)
			+ static_cast<long long>(index - terminalTabsFirstVisible) * rowHeight;
		if( top >= row.bottom ) return {};
		row.top = static_cast<LONG>(top);
		row.bottom = std::min<LONG>(row.bottom, row.top + rowHeight);
		return row;
	}

	std::optional<std::uint64_t> TerminalTabAtPoint( const POINT& point ) const
	{
		if( ::PtInRect(&paneLayout.TabsBounds(), point) == FALSE ) return std::nullopt;
		const auto tabs = OrderedListTabs();
		for( std::size_t index = 0; index < tabs.size(); ++index ) {
			const RECT row = TerminalTabRow(index);
			if( ::PtInRect(&row, point) != FALSE ) return tabs[index].Id();
		}
		return std::nullopt;
	}

	void PaintTerminalTabs( HDC dc )
	{
		if( !dc || IsEmptyRect(paneLayout.TabsBounds()) ) return;
		// upstream list.dropBackground: the whole list when the drop would move
		// the group to the end, else the row the pointer is over.
		FillSolidRect(dc, paneLayout.TabsBounds(), (terminalDrop.kind == TerminalDropKind::ListEnd
			? palette.Color(theme::ColorRole::ListDropBackground) : palette.Color(theme::ColorRole::BottomPanel)).ToColorRef());
		if( chromeFont.Get() == nullptr || chromeFont.Dpi() != dpi ) {
			static_cast<void>(chromeFont.Recreate(theme::ThemeFontKind::Chrome, dpi));
		}
		const auto previousFont = chromeFont.Get() ? ::SelectObject(dc, chromeFont.Get()) : nullptr;
		::SetBkMode(dc, TRANSPARENT);
		const auto rows = TerminalListRows();
		const auto first = std::min(terminalTabsFirstVisible, rows.size());
		const auto focused = FocusedTabId();
		const int markerWidth = std::max(2, ScaleDip(3, dpi));
		const int horizontalPadding = ScaleDip(8, dpi);
		for( std::size_t index = first; index < rows.size(); ++index ) {
			const auto& row = rows[index];
			const RECT rowRect = TerminalTabRow(index);
			if( IsEmptyRect(rowRect) ) break;
			const bool selected = focused && row.tab.Id() == *focused;
			if( terminalDrop.kind == TerminalDropKind::Row && row.tab.Id() == terminalDrop.rowTabId ) {
				FillSolidRect(dc, rowRect, palette.Color(theme::ColorRole::ListDropBackground).ToColorRef());
			} else if( selected ) {
				FillSolidRect(dc, rowRect, palette.Color(theme::ColorRole::Raised).ToColorRef());
			}

			RECT marker = rowRect;
			marker.right = std::min<LONG>(rowRect.right, marker.left + markerWidth);
			const bool split = row.splitPosition != TerminalSplitPosition::None;
			FillSolidRect(dc, marker, (selected ? palette.Color(theme::ColorRole::Accent) : (split ? palette.Color(theme::ColorRole::SecondaryText) : palette.Color(theme::ColorRole::Border))).ToColorRef());

			RECT label = rowRect;
			label.left = std::min<LONG>(label.right, label.left + horizontalPadding);
			label.right = std::max<LONG>(label.left, label.right - horizontalPadding);
			const TerminalTabRowLayoutInput geometryInput {
				{ static_cast<int>(label.left), static_cast<int>(label.top),
					static_cast<int>(label.right), static_cast<int>(label.bottom) }, dpi, split, true,
				!row.description.empty(), row.tab.Failed() };
			const auto geometry = CalculateTerminalTabRowLayout(geometryInput);
			const auto toNativeRect = [](const TerminalTabPresentationRect& rect) {
				return RECT { rect.left, rect.top, rect.right, rect.bottom };
			};
			if( geometry.Icon().Width() > 0 ) {
				DrawTerminalTabIcon(dc, toNativeRect(geometry.Icon()),
					(selected ? palette.Color(theme::ColorRole::PrimaryText) : palette.Color(theme::ColorRole::SecondaryText)).ToColorRef());
			}
			if( geometry.Title().Width() > 0 ) {
				RECT titleRect = toNativeRect(geometry.Title());
				::SetTextColor(dc, row.tab.Failed()
					? palette.Color(theme::ColorRole::Danger).ToColorRef()
					: (selected ? palette.Color(theme::ColorRole::PrimaryText) : palette.Color(theme::ColorRole::SecondaryText)).ToColorRef());
				::DrawTextW(dc, row.label.c_str(), -1, &titleRect,
					DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
			}
			if( geometry.Description().Width() > 0 && !row.description.empty() ) {
				RECT descriptionRect = toNativeRect(geometry.Description());
				::SetTextColor(dc, palette.Color(theme::ColorRole::DescriptionText).ToColorRef());
				::DrawTextW(dc, row.description.c_str(), -1, &descriptionRect,
					DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
			}
			if( geometry.Status().Width() > 0 && row.tab.Failed() ) {
				RECT statusRect = toNativeRect(geometry.Status());
				::SetTextColor(dc, palette.Color(theme::ColorRole::Danger).ToColorRef());
				::DrawTextW(dc, L"!", 1, &statusRect,
					DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
			}
		}
		if( previousFont ) ::SelectObject(dc, previousFont);
	}

	void PaintTerminalOutput( CTerminalWnd& renderer, const TerminalModel* model, const TerminalDrainResult& result,
		bool& needsFullRepaint, ULONGLONG& synchronizedSince )
	{
		const bool synchronized = model && model->Modes().synchronizedOutput;
		renderer.ApplyScrollbackChange(result.output.ScrollbackChange(),
			!synchronized || result.output.SynchronizedOutputCommitted());
		// DrainOutput has already consumed one bounded model publication. Keep
		// terminal bytes and dirty-row damage in their existing paths; only the
		// frame projection is latest-only until the enclosing post-paint boundary.
		static_cast<void>(renderer.NotifyFrameContent());
		if( result.output.SynchronizedOutputCommitted() ) {
			// A single drain may close one synchronized frame and immediately open
			// another. Paint the completed boundary even though the final mode is on.
			renderer.InvalidateAll();
			needsFullRepaint = false;
			if( synchronized ) synchronizedSince = ::GetTickCount64();
		}
		if( synchronized ) {
			if( synchronizedSince == 0 ) synchronizedSince = ::GetTickCount64();
			// All panes share the periodic preview. A second pane or a new frame
			// must not reset the deadline of an already waiting pane.
			if( !synchronizedOutputTimer.Matches(kSynchronizedOutputTimer)
				&& !synchronizedOutputTimer.Arm(window, kSynchronizedOutputTimer,
					static_cast<UINT>(kSynchronizedOutputMaximumMilliseconds)) ) {
				renderer.InvalidateAll();
				needsFullRepaint = false;
			}
			return;
		}
		if( synchronizedSince != 0 ) {
			synchronizedSince = 0;
			renderer.InvalidateAll();
			needsFullRepaint = false;
			if( !HasSynchronizedOutput() ) {
				synchronizedOutputTimer.Stop();
			}
			return;
		}
		if( result.output.SynchronizedOutputCommitted() ) return;
		if( needsFullRepaint ) {
			renderer.InvalidateAll();
			needsFullRepaint = false;
		} else {
			renderer.InvalidateDirtyRows(result.output.DirtyRows());
		}
	}

	void HandleOutput( std::uint64_t tabId )
	{
		const auto result = manager->DrainOutput(tabId);
		if( !result.found ) return;
		if( result.output.ProtocolInputPending() ) ScheduleProtocolInputRetry();
		if( result.output.SequenceChanged() ) {
			InvalidateTabs();
			InvalidateTerminalTabs();
			OnAgentTitleChanged(tabId);
		}
		// OSC 52 write from the application (for example a TUI's own selection
		// copy). Best effort: a busy clipboard drops it, as in xterm.js.
		if( result.output.ClipboardWrite() ) WriteTerminalClipboardText(window, *result.output.ClipboardWrite());
		if( auto* pane = FindPane(tabId); pane && pane->window ) {
			PaintTerminalOutput(*pane->window, manager->Model(tabId), result,
				pane->needsFullRepaint, pane->synchronizedOutputSince);
			manager->RecordViewportDiagnostic(tabId, pane->window->GetViewportDiagnostic());
		}
	}

	void ScheduleProtocolInputRetry()
	{
		if( protocolInputRetryTimer.Matches(kProtocolInputRetryTimer) || !window ) return;
		if( !protocolInputRetryTimer.Arm(window, kProtocolInputRetryTimer, kProtocolInputRetryMilliseconds) ) {
			// Give the manager a chance to flush now. It retains any remaining
			// bytes and reports them on subsequent output drains.
			RetryPendingProtocolInput();
		}
	}

	void RetryPendingProtocolInput()
	{
		bool pending = false;
		for( const auto& tab : manager->Snapshot() ) {
			if( !manager->HasPendingProtocolInput(tab.Id()) ) continue;
			const auto result = manager->FlushPendingProtocolInput(tab.Id());
			pending = pending || result == TerminalQueueInputResult::QueueFull || manager->HasPendingProtocolInput(tab.Id());
		}
		if( !pending ) protocolInputRetryTimer.Stop();
	}

	void ScheduleOutputFrame( std::uint64_t tabId )
	{
		if( window == nullptr ) return;
		// NotificationGate keeps at most one queued wake per tab. Consume that wake
		// before entering here, drain the latest available state once, and let output
		// arriving during the drain post the next wake. This is event driven and does
		// not impose a 16 ms application timer or hold a short echo for a later tick.
		HandleOutput(tabId);
	}

	void ConsumeJobWake( std::uint64_t tabId )
	{
		const std::lock_guard lock(gate->mutex);
		gate->jobWakePending.erase(tabId);
	}

	void NotifyAgentPresence() noexcept
	{
		if( !agentPresenceSink ) return;
		// The Projects projection is advisory; it must not unwind the panel.
		(void)platform::foundation::CallbackBoundary::Try([&] {
			const auto sink = agentPresenceSink;
			sink();
		});
	}

	//! Hands the observed agent PIDs to the worker-side hint filter.
	void PublishAgentProcessIds( std::uint64_t tabId )
	{
		auto ids = agentPresence.AgentProcessIds(tabId);
		const std::lock_guard lock(gate->mutex);
		if( ids.empty() ) gate->agentProcessIds.erase(tabId);
		else gate->agentProcessIds[tabId] = std::move(ids);
	}

	bool ObserveAgentProcesses( std::uint64_t tabId )
	{
		const bool changed = agentPresence.ApplyJobObservation(tabId, manager->ObserveJobProcesses(tabId));
		PublishAgentProcessIds(tabId);
		return changed;
	}

	//! Brings presence in line with the current tab set. `observe` re-reads every
	//! job; it is used for session and tab-set changes and explicit refreshes,
	//! each bounded by the tab count, never on a timer.
	bool ReconcileAgentPresence( bool observe )
	{
		if( remotePanel ) return agentPresence.Retain({});
		const auto tabs = manager->Snapshot();
		std::vector<std::uint64_t> live;
		live.reserve(tabs.size());
		std::ranges::transform(tabs, std::back_inserter(live), &TerminalTabSnapshot::Id);
		bool changed = agentPresence.Retain(live);
		{
			const std::lock_guard lock(gate->mutex);
			std::erase_if(gate->agentProcessIds, [&live](const auto& entry) {
				return std::find(live.begin(), live.end(), entry.first) == live.end();
			});
		}
		for( const auto& tab : tabs ) {
			if( agentPresence.ApplyTitle(tab.Id(), tab.SequenceTitle()) ) changed = true;
			if( observe && ObserveAgentProcesses(tab.Id()) ) changed = true;
		}
		return changed;
	}

	void OnAgentTitleChanged( std::uint64_t tabId )
	{
		if( remotePanel ) return;
		const auto tabs = manager->Snapshot();
		const auto found = std::find_if(tabs.begin(), tabs.end(), [tabId](const TerminalTabSnapshot& tab) { return tab.Id() == tabId; });
		if( found != tabs.end() && agentPresence.ApplyTitle(tabId, found->SequenceTitle()) ) NotifyAgentPresence();
	}

	void ConsumeOutputWake( std::uint64_t tabId )
	{
		const std::lock_guard lock(gate->mutex);
		gate->outputWakePending.erase(tabId);
	}

	void ConsumeStateWake()
	{
		const std::lock_guard lock(gate->mutex);
		gate->stateWakePending = false;
	}

	void ConsumeTopologyWake()
	{
		const std::lock_guard lock(gate->mutex);
		gate->topologyWakePending = false;
	}

	bool PaneHasKeyboardFocus() const noexcept
	{
		const auto focused = ::GetFocus();
		if( !focused ) return false;
		return std::any_of(panes.begin(), panes.end(), [focused](const TerminalPane& pane) {
			const auto paneWindow = pane.window ? pane.window->GetHwnd() : nullptr;
			return paneWindow && (focused == paneWindow || ::IsChild(paneWindow, focused));
		});
	}

	//! Applies runtime topology changes made outside this panel (#403). A tmux
	//! window is a terminal group here (the preset digit chords already say so),
	//! so `new-window` opens a group and `split-window` splits the pane it came
	//! from, on the runtime split's axis. `kill-pane`/`kill-window` drop their
	//! tabs; `select-window`/`select-pane` and a non-detached create move the
	//! selection. Keyboard focus follows only when it is already in a pane,
	//! so an agent working in the background never takes it from the editor.
	void ReconcileTopology()
	{
		if( closed ) return;
		const auto activeBefore = manager->ActiveTabId();
		std::vector<std::uint64_t> remainingInGroup;
		std::size_t removedIndex = 0;
		if( activeBefore ) {
			if( const auto owner = groupLayout.FindGroup(*activeBefore) ) {
				remainingInGroup = groupLayout.GroupAt(*owner)->tabIds;
				const auto found = std::find(remainingInGroup.begin(), remainingInGroup.end(), *activeBefore);
				removedIndex = static_cast<std::size_t>(found - remainingInGroup.begin());
			}
		}
		const auto change = manager->ReconcileTopology();
		if( !change.Changed() ) return;
		const bool hadFocus = PaneHasKeyboardFocus();
		DestroyPaneRenderers();
		for( const auto tabId : change.removed ) static_cast<void>(groupLayout.RemoveTab(tabId));
		for( const auto& adoption : change.adopted ) {
			if( adoption.splitOf ) {
				if( const auto group = groupLayout.FindGroup(*adoption.splitOf);
					group && groupLayout.InsertPaneSplit(*group, *adoption.splitOf, adoption.tabId, adoption.orientation) ) {
					continue;
				}
			}
			groupLayout.AppendGroup(adoption.tabId);
		}

		// Same successor rule as DeleteTerminal (VS Code TerminalGroup): the
		// instance now at the removed one's index in its group, else the group
		// TerminalGroupLayout::RemoveTab activated.
		std::optional<std::uint64_t> target = change.selected;
		const bool activeRemoved = activeBefore
			&& std::find(change.removed.begin(), change.removed.end(), *activeBefore) != change.removed.end();
		if( !target && activeRemoved ) {
			std::erase_if(remainingInGroup, [&change](const std::uint64_t id) {
				return std::find(change.removed.begin(), change.removed.end(), id) != change.removed.end();
			});
			if( !remainingInGroup.empty() ) {
				target = remainingInGroup[(std::min)(removedIndex, remainingInGroup.size() - 1)];
			} else if( const auto* activeGroup = groupLayout.ActiveGroup();
				activeGroup && !activeGroup->tabIds.empty() ) {
				target = activeGroup->tabIds.front();
			}
		}
		if( target && groupLayout.FindGroup(*target) ) static_cast<void>(manager->SelectTab(*target));
		if( const auto activeId = manager->ActiveTabId() ) {
			if( const auto group = groupLayout.FindGroup(*activeId) ) groupLayout.SetActiveGroup(group);
		}
		groupLayout.NormalizeActiveGroup();
		if( window ) {
			static_cast<void>(RebuildPaneRenderers());
			LayoutChildren();
		}
		if( const auto activeId = manager->ActiveTabId() ) {
			EnsureTerminalTabVisible(*activeId);
			if( hadFocus ) {
				terminalTabsFocused = false;
				if( auto* pane = FindPane(*activeId); pane && pane->window ) pane->window->Focus();
			}
		}
		for( const auto& adoption : change.adopted ) HandleOutput(adoption.tabId);
		InvalidateTabs();
		InvalidateTerminalTabs();
		if( ReconcileAgentPresence(false) ) NotifyAgentPresence();
	}

	void ShowContextMenu( int x, int y, cxx::WindowMessage::Handle owner = nullptr, bool terminalContext = true )
	{
		const HMENU menu = ::CreatePopupMenu();
		if( !menu ) return;
		const cxx::WindowMessage::Handle menuOwner = owner ? owner : window;
		const auto focusedId = FocusedTabId();
		POINT clientPoint{ x, y };
		if( window ) ::ScreenToClient(window, &clientPoint);
		const auto rowId = window ? TerminalTabAtPoint(clientPoint) : std::nullopt;
		const auto contextId = rowId ? rowId : focusedId;
		const bool transferMenu = remotePanel && remotePanel->paste.CanCancel()
			&& contextId && contextId == focusedId && remotePanel->paste.tabId == *contextId;
		const auto transferSource = transferMenu ? remotePanel->paste.source : nullptr;
		const auto transferId = transferMenu ? remotePanel->paste.snapshot.transferId : std::string{};
		const auto captureId = transferMenu ? remotePanel->paste.captureId : 0;
		if( transferMenu ) {
			if( remotePanel->paste.Pending() )
				::AppendMenuW(menu, MF_STRING, kCommandPastePaths, LS(STR_TERMINAL_TRANSFER_PASTE));
			::AppendMenuW(menu, MF_STRING, kCommandCancelTransfer, LS(STR_TERMINAL_TRANSFER_CANCEL));
			::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
		}
		const auto tabs = OrderedListTabs();
		const HMENU sessionsMenu = ::CreatePopupMenu();
		tabCommandIds.clear();
		if( sessionsMenu ) {
			for( const auto& tab : tabs ) {
				const UINT command = kCommandTabFirst + static_cast<UINT>(tabCommandIds.size());
				UINT flags = MF_STRING;
				if( focusedId && tab.Id() == *focusedId ) flags |= MF_CHECKED;
				std::wstring label = TabTitle(tab);
				if( label.empty() ) label = LS(STR_TERMINAL_FALLBACK_LABEL);
				::AppendMenuW(sessionsMenu, flags, command, label.c_str());
				tabCommandIds.push_back(tab.Id());
			}
			if( tabCommandIds.empty() ) {
				::AppendMenuW(sessionsMenu, MF_STRING | MF_GRAYED, kCommandTabFirst, LS(STR_TERMINAL_NO_SESSIONS));
			}
			::AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sessionsMenu), LS(STR_TERMINAL_SESSIONS));
			::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
		}
		::AppendMenuW(menu, MF_STRING | (CanLaunch() ? 0 : MF_GRAYED), kCommandNewTerminal, LS(STR_TERMINAL_NEW));
		if( panelActions.runCommand && CanLaunch() ) {
			::AppendMenuW(menu, MF_STRING, kCommandRunTask, LS(STR_TERMINAL_RUN_TASK));
			::AppendMenuW(menu, MF_STRING, kCommandRunBuildTask, LS(STR_TERMINAL_RUN_BUILD_TASK));
		}
		::AppendMenuW(menu, MF_STRING | (focusedId ? 0 : MF_GRAYED), kCommandRestartTerminal, LS(STR_TERMINAL_RESTART));
		::AppendMenuW(menu, MF_STRING | (focusedId ? 0 : MF_GRAYED), kCommandCloseTerminal, LS(STR_TERMINAL_CLOSE));
		::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
		::AppendMenuW(menu, MF_STRING | (focusedId ? 0 : MF_GRAYED), kCommandSplitTerminal, LS(STR_TERMINAL_SPLIT));
		::AppendMenuW(menu, MF_STRING | (focusedId ? 0 : MF_GRAYED), kCommandSplitTerminalDown, LS(STR_TERMINAL_SPLIT_DOWN));
		::AppendMenuW(menu, MF_STRING | (HasTerminalSplit() ? 0 : MF_GRAYED), kCommandCloseSplit, LS(STR_TERMINAL_CLOSE_SPLIT));
		if( terminalContext && contextId && groupLayout.SplitPositionOf(*contextId) != TerminalSplitPosition::None ) {
			::AppendMenuW(menu, MF_STRING, kCommandUnsplitTerminal, LS(STR_TERMINAL_UNSPLIT));
		}
		if( const HMENU shortcutsMenu = ::CreatePopupMenu() ) {
			for( std::size_t index = 0; index < kShortcutPresets.size(); ++index ) {
				const auto preset = kShortcutPresets[index];
				const UINT flags = MF_STRING | (preset == shortcutPreset ? MF_CHECKED : 0);
				::AppendMenuW(shortcutsMenu, flags,
					kCommandShortcutPresetFirst + static_cast<UINT>(index),
					LS(ShortcutPresetLabelId(preset)));
			}
			::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
			::AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(shortcutsMenu), LS(STR_TERMINAL_SHORTCUTS));
		}
		if( profileService && !remotePanel ) {
			const HMENU profilesMenu = ::CreatePopupMenu();
			if( profilesMenu ) {
				profileCommandPaths.clear();
				const auto selected = profileService->SelectedProfile();
				for( const auto& profile : profileService->Profiles() ) {
					const UINT command = kCommandProfileFirst + static_cast<UINT>(profileCommandPaths.size());
					const bool checked = selected && _wcsicmp(selected->Path().c_str(), profile.Path().c_str()) == 0;
					::AppendMenuW(profilesMenu, MF_STRING | (checked ? MF_CHECKED : 0), command,
						FormatProfileLabel(profile).c_str());
					profileCommandPaths.push_back(profile.Path());
				}
				if( profileCommandPaths.empty() ) {
					::AppendMenuW(profilesMenu, MF_STRING | MF_GRAYED, kCommandProfileFirst, LS(STR_TERMINAL_NO_POWERSHELL_PROFILE));
				}
				::AppendMenuW(profilesMenu, MF_SEPARATOR, 0, nullptr);
				::AppendMenuW(profilesMenu, MF_STRING, kCommandRedetectPowerShell, LS(STR_TERMINAL_REDETECT_POWERSHELL));
				::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
				::AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(profilesMenu), LS(STR_TERMINAL_POWERSHELL_PROFILE));
			}
		}
		// The owner may be the Panel's header host rather than this tool window, and
		// that window's WM_COMMAND handler does not know these IDs. Take the chosen
		// ID back synchronously and dispatch it here so every owner reaches the same
		// terminal commands.
		// TrackPopupMenu runs a nested message loop. Keep the original gate
		// alive even if a close or authority switch happens during the menu.
		const auto menuGate = gate;
		const auto authority = menuGate->CurrentAuthority();
		const UINT command = static_cast<UINT>(::TrackPopupMenu(menu,
			TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, x, y, 0, menuOwner, nullptr));
		::DestroyMenu(menu);
		if( !command || !menuGate->AcceptsCommandFrom(authority) ) return;
		if( command == kCommandPastePaths || command == kCommandCancelTransfer ) {
			if( !transferSource || !remotePanel
				|| remotePanel->paste.source != transferSource || remotePanel->paste.snapshot.transferId != transferId
				|| remotePanel->paste.captureId != captureId ) return;
			if( command == kCommandPastePaths ) ConfirmTransfer();
			else CancelTransfer();
			return;
		}
		ExecuteContextMenuCommand(command, contextId);
	}

	void ExecuteContextMenuCommand( UINT command, std::optional<std::uint64_t> contextId )
	{
		if( closed ) return;
		if( (command == kCommandRunTask || command == kCommandRunBuildTask) && !CanLaunch() ) return;
		if( remotePanel && (command == kCommandRedetectPowerShell ||
			(command >= kCommandProfileFirst && command < kCommandTabFirst)) ) return;
		if( command >= kCommandProfileFirst && command < kCommandProfileFirst + profileCommandPaths.size() ) {
			if( profileService ) {
				const auto index = static_cast<std::size_t>(command - kCommandProfileFirst);
				(void)profileService->SelectProfile(profileCommandPaths[index]);
			}
			return;
		}
		if( command >= kCommandShortcutPresetFirst
			&& command < kCommandShortcutPresetFirst + kShortcutPresets.size() ) {
			const auto index = static_cast<std::size_t>(command - kCommandShortcutPresetFirst);
			ApplyShortcutPreset(kShortcutPresets[index], true);
			return;
		}
		if( command >= kCommandTabFirst && command < kCommandTabFirst + tabCommandIds.size() ) {
			const auto index = static_cast<std::size_t>(command - kCommandTabFirst);
			static_cast<void>(SelectTerminal(tabCommandIds[index]));
			return;
		}
		switch( command ) {
		case kCommandNewTerminal: static_cast<void>(AddTerminal()); break;
		case kCommandRunTask: if( panelActions.runCommand ) panelActions.runCommand("workbench.action.tasks.runTask"); break;
		case kCommandRunBuildTask: if( panelActions.runCommand ) panelActions.runCommand("workbench.action.tasks.build"); break;
		case kCommandRestartTerminal: if( const auto id = FocusedTabId() ) RestartTerminal(*id); break;
		case kCommandCloseTerminal: if( const auto id = FocusedTabId() ) DeleteTerminal(*id); break;
		case kCommandRedetectPowerShell: if( profileService ) profileService->Redetect(); break;
		case kCommandSplitTerminal: static_cast<void>(SplitTerminalRight()); break;
		case kCommandSplitTerminalDown: static_cast<void>(SplitTerminalDown()); break;
		case kCommandCloseSplit: CloseTerminalSplit(); break;
		case kCommandUnsplitTerminal: if( contextId ) static_cast<void>(UnsplitTerminal(contextId)); break;
		default: break;
		}
	}

	void ShowHeaderMenu( TerminalHeaderTarget target, cxx::WindowMessage::Handle owner = nullptr,
		const RECT* externalBounds = nullptr, unsigned int externalDpi = 0 )
	{
		const cxx::WindowMessage::Handle source = owner ? owner : window;
		if( !source ) return;
		const TerminalHeaderLayout layout = externalBounds
			? CalculateTerminalHeaderLayout(*externalBounds, externalDpi, false, 34, HeaderActionVisibility())
			: HeaderLayout();
		const RECT action = layout.RectFor(target);
		POINT point{ action.left, action.bottom };
		::ClientToScreen(source, &point);
		ShowContextMenu(point.x, point.y, source, false);
	}

	void ExecuteHeaderTarget( TerminalHeaderTarget target, cxx::WindowMessage::Handle owner = nullptr,
		const RECT* externalBounds = nullptr, unsigned int externalDpi = 0 )
	{
		if( !IsHeaderTargetEnabled(target) ) return;
		switch( target ) {
		case TerminalHeaderTarget::Profile:
		case TerminalHeaderTarget::Dropdown:
		case TerminalHeaderTarget::More:
			ShowHeaderMenu(target, owner, externalBounds, externalDpi);
			break;
		case TerminalHeaderTarget::New:
			static_cast<void>(AddTerminal());
			break;
		case TerminalHeaderTarget::Split:
			// Match the editor Split action: Alt chooses the orthogonal orientation.
			if( (::GetKeyState(VK_MENU) & 0x8000) != 0 ) static_cast<void>(SplitTerminalDown());
			else static_cast<void>(SplitTerminalRight());
			break;
		case TerminalHeaderTarget::SplitDown:
			// Fork extension: a visible stacked split. Alt mirrors Split's
			// orthogonal choice.
			if( (::GetKeyState(VK_MENU) & 0x8000) != 0 ) static_cast<void>(SplitTerminalRight());
			else static_cast<void>(SplitTerminalDown());
			break;
		case TerminalHeaderTarget::Kill:
			if( const auto id = FocusedTabId() ) static_cast<void>(DeleteTerminal(*id));
			break;
		case TerminalHeaderTarget::Maximize:
			panelActions.toggleMaximize();
			InvalidateTabs();
			break;
		case TerminalHeaderTarget::Close:
			panelActions.closePanel();
			break;
		default:
			break;
		}
	}

	bool HandleHostedHeaderMessage( UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam,
		const RECT& headerBounds, unsigned int headerDpi )
	{
		static_cast<void>(wParam);
		if( !headerHost || headerBounds.right <= headerBounds.left || headerBounds.bottom <= headerBounds.top ) return false;
		hostedHeaderBounds = headerBounds;
		hostedHeaderDpi = headerDpi == 0 ? kDefaultDpi : headerDpi;
		const auto layout = CalculateTerminalHeaderLayout(headerBounds, hostedHeaderDpi, false, 34,
			HeaderActionVisibility());
		const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		const bool inHeader = ::PtInRect(&layout.header, point) != FALSE;

		switch( message ) {
		case WM_LBUTTONDOWN: {
			if( !inHeader ) return false;
			const auto target = layout.HitTest(point);
			if( IsHeaderTargetEnabled(target) ) {
				pressedTarget = target;
				UpdateHotTarget(target);
				::SetCapture(headerHost);
				InvalidateTabs();
			} else if( const auto id = FocusedTabId() ) {
				static_cast<void>(SelectTerminal(*id, true));
			}
			return true;
		}
		case WM_MOUSEMOVE: {
			if( !inHeader && pressedTarget == TerminalHeaderTarget::None ) return false;
			auto target = layout.HitTest(point);
			if( !IsHeaderTargetEnabled(target) ) target = TerminalHeaderTarget::None;
			UpdateHotTarget(target);
			if( inHeader && !trackingMouseLeave ) {
				TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE, headerHost, 0 };
				trackingMouseLeave = ::TrackMouseEvent(&tracking) != FALSE;
			}
			return true;
		}
		case WM_LBUTTONUP:
			if( pressedTarget != TerminalHeaderTarget::None ) {
				const auto pressed = pressedTarget;
				pressedTarget = TerminalHeaderTarget::None;
				const auto released = layout.HitTest(point);
				if( ::GetCapture() == headerHost ) ::ReleaseCapture();
				if( released == pressed ) ExecuteHeaderTarget(pressed, headerHost, &headerBounds, hostedHeaderDpi);
				InvalidateTabs();
				return true;
			}
			return inHeader;
		case WM_MOUSELEAVE:
			trackingMouseLeave = false;
			UpdateHotTarget(TerminalHeaderTarget::None);
			return true;
		case WM_CAPTURECHANGED:
			if( pressedTarget != TerminalHeaderTarget::None ) {
				pressedTarget = TerminalHeaderTarget::None;
				InvalidateTabs();
				return true;
			}
			return false;
		case WM_SETCURSOR: {
			POINT cursor{};
			::GetCursorPos(&cursor);
			::ScreenToClient(headerHost, &cursor);
			if( ::PtInRect(&layout.header, cursor)
				&& IsHeaderTargetEnabled(layout.HitTest(cursor)) ) {
				::SetCursor(::LoadCursor(nullptr, IDC_ARROW));
				return true;
			}
			return false;
		}
		case WM_RBUTTONUP:
			if( !inHeader ) return false;
			{
				POINT screenPoint = point;
				::ClientToScreen(headerHost, &screenPoint);
				ShowContextMenu(screenPoint.x, screenPoint.y, headerHost, false);
			}
			return true;
		default:
			return false;
		}
	}

	LRESULT HandleMessage( UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam )
	{
		if( message >= kOutputAvailableMessage && message <= kTopologyChangedMessage
			&& static_cast<UINT_PTR>(lParam) != gate->authority ) return 0;
		switch( message ) {
		case WM_ERASEBKGND:
			return 1;
		case WM_PAINT:
			Paint();
			return 0;
		case WM_COMMAND:
			if( HIWORD(wParam) == BN_CLICKED && lParam ) {
				const auto source = cxx::WindowMessage::Sender(lParam);
				if( source == pasteButton && LOWORD(wParam) == kCommandPastePaths ) {
					ConfirmTransfer();
					return 0;
				}
				if( source == cancelTransferButton && LOWORD(wParam) == kCommandCancelTransfer ) {
					CancelTransfer();
					return 0;
				}
			}
			break;
		case WM_SIZE:
			LayoutChildren();
			return 0;
		case WM_SETFOCUS:
			if( !terminalTabsFocused && !destroyingPaneRenderers ) {
				if( const auto id = FocusedTabId() ) static_cast<void>(SelectTerminal(*id, true));
			}
			return 0;
		case WM_LBUTTONDOWN: {
			const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			static_cast<void>(CancelTerminalDrag());
			if( const auto tabId = TerminalTabAtPoint(point) ) {
				terminalTabsFocused = true;
				static_cast<void>(SelectTerminal(*tabId, false));
				::SetFocus(window);
				PressTerminalListRow(*tabId, point);
				return 0;
			}
			if( const auto divider = HitTestPaneDivider(point.x, point.y) ) {
				draggingPaneDivider = divider;
				::SetCapture(window);
				return 0;
			}
			const auto layout = HeaderLayout();
			if( point.y >= layout.header.top && point.y < layout.header.bottom ) {
				const auto target = layout.HitTest(point);
				if( IsHeaderTargetEnabled(target) ) {
					pressedTarget = target;
					UpdateHotTarget(target);
					::SetCapture(window);
					InvalidateTabs();
				} else if( const auto id = FocusedTabId() ) {
					static_cast<void>(SelectTerminal(*id, true));
				}
			}
			return 0;
		}
		case WM_LBUTTONDBLCLK: {
			const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			if( const auto tabId = TerminalTabAtPoint(point) ) {
				terminalTabsFocused = false;
				static_cast<void>(SelectTerminal(*tabId, true));
				return 0;
			}
			break;
		}
		case WM_MOUSEMOVE: {
			if( terminalDrag.Phase() != TerminalDragPhase::Idle ) {
				MoveTerminalDrag({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) }, (wParam & MK_LBUTTON) != 0);
				return 0;
			}
			if( draggingPaneDivider ) {
				SetPaneDividerFromMouse(*draggingPaneDivider, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
				return 0;
			}
			const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			const auto layout = HeaderLayout();
			auto target = layout.HitTest(point);
			if( !IsHeaderTargetEnabled(target) ) target = TerminalHeaderTarget::None;
			UpdateHotTarget(target);
			if( !trackingMouseLeave ) {
				TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE, window, 0 };
				trackingMouseLeave = ::TrackMouseEvent(&tracking) != FALSE;
			}
			return 0;
		}
		case WM_LBUTTONUP: {
			if( terminalDrag.Phase() != TerminalDragPhase::Idle ) {
				ReleaseTerminalDrag({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) });
				return 0;
			}
			if( draggingPaneDivider ) {
				const auto divider = *draggingPaneDivider;
				draggingPaneDivider.reset();
				if( ::GetCapture() == window ) ::ReleaseCapture();
				SetPaneDividerFromMouse(divider, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
				return 0;
			}
			if( pressedTarget != TerminalHeaderTarget::None ) {
				const auto pressed = pressedTarget;
				pressedTarget = TerminalHeaderTarget::None;
				const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
				const auto released = HeaderLayout().HitTest(point);
				if( ::GetCapture() == window ) ::ReleaseCapture();
				if( released == pressed ) ExecuteHeaderTarget(pressed);
				if( window && ::IsWindow(window) ) InvalidateTabs();
				return 0;
			}
			break;
		}
		case WM_MOUSELEAVE:
			trackingMouseLeave = false;
			UpdateHotTarget(TerminalHeaderTarget::None);
			return 0;
		case WM_CAPTURECHANGED:
			draggingPaneDivider.reset();
			if( cxx::WindowMessage::Sender(lParam) != window ) static_cast<void>(CancelTerminalDrag());
			if( pressedTarget != TerminalHeaderTarget::None ) {
				pressedTarget = TerminalHeaderTarget::None;
				InvalidateTabs();
			}
			return 0;
		case WM_CANCELMODE:
			static_cast<void>(CancelTerminalDrag());
			return ::DefWindowProcW(window, message, wParam, lParam);
		case WM_RBUTTONDOWN:
			if( CancelTerminalDrag() ) {
				suppressRightButtonUp = true;
				return 0;
			}
			break;
		case WM_SETCURSOR: {
			POINT point{};
			::GetCursorPos(&point);
			::ScreenToClient(window, &point);
			if( const auto divider = HitTestPaneDivider(point.x, point.y) ) {
				bool vertical = false;
				if( const auto* target = paneLayout.DragTarget(*divider) ) {
					const auto activeIndex = groupLayout.ActiveGroupIndex();
					const auto orientation = activeIndex
						? groupLayout.NodeOrientation(*activeIndex, target->nodeIndex)
						: std::nullopt;
					if( orientation ) vertical = *orientation == TerminalPaneOrientation::Vertical;
				}
				::SetCursor(::LoadCursor(nullptr, vertical ? IDC_SIZENS : IDC_SIZEWE));
				return TRUE;
			}
			break;
		}
		case WM_KEYDOWN:
			if( wParam == VK_ESCAPE && CancelTerminalDrag() ) return 0;
			if( terminalTabsFocused && (wParam == VK_UP || wParam == VK_DOWN || wParam == VK_RETURN) ) {
				const auto tabs = OrderedListTabs();
				if( tabs.empty() ) return 0;
				const auto focused = FocusedTabId();
				auto index = std::find_if(tabs.begin(), tabs.end(), [focused](const TerminalTabSnapshot& tab) {
					return focused && tab.Id() == *focused;
				});
				const auto current = index == tabs.end() ? std::size_t{} : static_cast<std::size_t>(index - tabs.begin());
				if( wParam == VK_RETURN ) {
					terminalTabsFocused = false;
					static_cast<void>(SelectTerminal(tabs[current].Id(), true));
				} else {
					const auto direction = wParam == VK_UP ? tabs.size() - 1 : 1u;
					const auto next = (current + direction) % tabs.size();
					static_cast<void>(SelectTerminal(tabs[next].Id(), false));
				}
				return 0;
			}
			break;
		case WM_MOUSEWHEEL: {
			POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			::ScreenToClient(window, &point);
			if( ::PtInRect(&paneLayout.TabsBounds(), point) != FALSE ) {
				ScrollTerminalTabs(GET_WHEEL_DELTA_WPARAM(wParam));
				return 0;
			}
			break;
		}
		case WM_RBUTTONUP: {
			if( std::exchange(suppressRightButtonUp, false) ) return 0;
			POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			::ClientToScreen(window, &point);
			ShowContextMenu(point.x, point.y);
			return 0;
		}
		case kOutputAvailableMessage:
			ConsumeOutputWake(static_cast<std::uint64_t>(wParam));
			ScheduleOutputFrame(static_cast<std::uint64_t>(wParam));
			return 0;
		case WM_TIMER:
			if( wParam == kRemoteTransferTimer ) {
				if( transferTimer.Matches(wParam) ) RefreshTransfer();
				return 0;
			}
			if( synchronizedOutputTimer.Matches(wParam) ) {
				if( !HasSynchronizedOutput() ) synchronizedOutputTimer.Stop();
				// Broken or very long synchronized updates still present a bounded-rate
				// preview instead of freezing indefinitely.
				for( auto& pane : panes ) {
					if( pane.synchronizedOutputSince == 0 || !pane.window ) continue;
					pane.window->InvalidateAll();
					pane.needsFullRepaint = false;
					pane.synchronizedOutputSince = ::GetTickCount64();
				}
				return 0;
			}
			if( protocolInputRetryTimer.Matches(wParam) ) {
				RetryPendingProtocolInput();
				return 0;
			}
			if( wParam == kTerminalDropHoverTimer ) {
				ActivateHoveredDropRow();
				return 0;
			}
			if( wParam == kTerminalDragAutoScrollTimer ) {
				AutoScrollTerminalDrag();
				return 0;
			}
			return ::DefWindowProcW(window, message, wParam, lParam);
		case kStateChangedMessage:
			ConsumeStateWake();
			RefreshTransfer();
			InvalidateRemoteStatus();
			ApplyTaskCompletions();
			InvalidateTabs();
			InvalidateTerminalTabs();
			if( ReconcileAgentPresence(true) ) NotifyAgentPresence();
			return 0;
		case kJobProcessMessage:
			ConsumeJobWake(static_cast<std::uint64_t>(wParam));
			if( ObserveAgentProcesses(static_cast<std::uint64_t>(wParam)) ) NotifyAgentPresence();
			return 0;
		case kTopologyChangedMessage:
			ConsumeTopologyWake();
			ReconcileTopology();
			return 0;
		default:
			return ::DefWindowProcW(window, message, wParam, lParam);
		}
		return ::DefWindowProcW(window, message, wParam, lParam);
	}

	std::optional<std::uint64_t> ProjectTask( TerminalInstanceId instanceId, std::wstring_view label,
		bool reveal, bool closeOnExit, bool revealOnFailure )
	{
		std::shared_ptr<remote::RemoteTerminalStatus> source;
		if( remotePanel ) {
			const std::lock_guard lock(remotePanel->launchMutex);
			const auto found = remotePanel->taskSources.find(instanceId.value);
			if( remotePanel->retired || found == remotePanel->taskSources.end() ) return std::nullopt;
			source = found->second;
		}
		const auto id = manager->AttachTaskTab(instanceId, label, reveal, closeOnExit, revealOnFailure);
		if( !id ) return std::nullopt;
		if( remotePanel ) {
			remotePanel->tabs[*id] = std::move(source);
			remotePanel->taskTabs.try_emplace(*id, RemotePanel::TaskTab{ instanceId, std::wstring(label) });
		}
		auto group = groupLayout.FindGroup(*id);
		if( !group ) group = groupLayout.AppendGroup(*id);
		if( manager->ActiveTabId() == id ) {
			groupLayout.SetActiveGroup(group);
			if( window && HasVisibleContentBounds() ) {
				if( !EnsureTerminalWindow() ) return std::nullopt;
				LayoutChildren();
			}
			EnsureTerminalTabVisible(*id);
			InvalidateRemoteStatus();
		}
		HandleOutput(*id);
		InvalidateTabs();
		InvalidateTerminalTabs();
		return id;
	}

	void ApplyTaskCompletions()
	{
		// A coalesced wake can cover multiple terminal exits. Prefer the last
		// failed silent task and invoke the host outside the projection loop.
		std::optional<std::uint64_t> reveal;
		for( const auto& snapshot : manager->Snapshot() ) {
			if( !snapshot.TaskOutcome() ) continue;
			switch( manager->TakeTaskCompletionAction(snapshot) ) {
			case TerminalTabManager::TaskCompletionAction::Close:
				static_cast<void>(DeleteTerminal(snapshot.Id()));
				break;
			case TerminalTabManager::TaskCompletionAction::Reveal:
				reveal = snapshot.Id();
				break;
			case TerminalTabManager::TaskCompletionAction::None:
				break;
			}
		}
		if( reveal && SelectTerminal(*reveal, false) && taskFailureRevealSink ) {
			const auto sink = taskFailureRevealSink;
			sink();
		}
	}

	std::optional<std::uint64_t> AddTerminal( std::wstring_view directory = {} )
	{
		if( !CanLaunch() || (remotePanel && !directory.empty()) ) return std::nullopt;
		// New Terminal creates a separate terminal group.  A group is the unit
		// shown in the workbench panel; only Split Terminal adds another pane to
		// the currently active group.  Keeping this distinction also means that
		// the right-hand terminal list can flatten all groups without making a
		// newly-created terminal unexpectedly resize the active pane.
		const auto id = manager->AddTab(CurrentSize(),
			directory.empty() ? std::wstring_view(workingDirectory) : directory);
		TrackRemoteStart(id);
		if( !id ) return std::nullopt;
		const auto group = groupLayout.AppendGroup(*id);
		groupLayout.SetActiveGroup(group);
		if( window ) {
			static_cast<void>(RebuildPaneRenderers());
			LayoutChildren();
		}
		HandleOutput(*id);
		InvalidateTabs();
		InvalidateTerminalTabs();
		if( active ) static_cast<void>(SelectTerminal(*id, true));
		return id;
	}

	std::optional<std::uint64_t> EnsureSessionStarted()
	{
		if( !CanLaunch() ) return std::nullopt;
		const auto id = manager->Activate(CurrentSize(), workingDirectory);
		TrackRemoteStart(id);
		if( !id ) return std::nullopt;
		const auto group = groupLayout.EnsureGroupForTab(*id);
		groupLayout.SetActiveGroup(group);
		if( window ) {
			static_cast<void>(EnsureTerminalWindow());
			LayoutChildren();
		}
		HandleOutput(*id);
		InvalidateTabs();
		InvalidateTerminalTabs();
		return id;
	}

	bool SelectTerminal( std::uint64_t tabId, bool focus = true )
	{
		const auto group = groupLayout.FindGroup(tabId);
		if( !group ) return false;
		if( manager->ActiveTabId() != tabId ) FenceTransfer();
		if( !manager->SelectTab(tabId) ) return false;
		InvalidateRemoteStatus();
		const bool groupChanged = groupLayout.ActiveGroupIndex() != group;
		groupLayout.SetActiveGroup(group);
		if( window ) {
			const bool rendered = groupChanged ? RebuildPaneRenderers() : EnsureTerminalWindow();
			if( !rendered ) return false;
			LayoutChildren();
		}
		EnsureTerminalTabVisible(tabId);
		InvalidateTabs();
		InvalidateTerminalTabs();
		if( focus ) {
			terminalTabsFocused = false;
			if( auto* pane = FindPane(tabId); pane && pane->window ) pane->window->Focus();
		}
		return true;
	}

	bool RestartTerminal( std::uint64_t tabId )
	{
		if( !CanLaunch() ) return false;
		if( remotePanel ) {
			if( remotePanel->taskTabs.contains(tabId) ) return false;
			if( remotePanel->paste.tabId == tabId ) EndRemoteTransfer();
			shortcutPrefixArmed = false;
			if( auto* pane = FindPane(tabId); pane && pane->window ) pane->window->ResetSessionInputState();
		}
		const bool restarted = manager->RestartTab(tabId, SizeForTab(tabId), workingDirectory);
		TrackRemoteStart(restarted ? std::optional(tabId) : std::nullopt);
		if( auto* pane = FindPane(tabId); pane && pane->window ) {
			pane->Bind(manager->AcquireProjection(tabId));
			// RestartTab may retain the model object while replacing its semantic
			// generation. Fence that replacement even when the pointer is unchanged.
			static_cast<void>(pane->window->NotifyFrameContent());
			pane->needsFullRepaint = true;
		}
		HandleOutput(tabId);
		InvalidateTabs();
		InvalidateTerminalTabs();
		return restarted;
	}

	// A tab ID alone cannot validate a borrowed model. Validate every
	// surviving binding after the manager and the group have chosen their
	// successor, before draining any output into the retained viewports.
	bool RemainingPaneBindingsMatch( const std::vector<std::uint64_t>& expected ) const noexcept
	{
		const auto* group = groupLayout.ActiveGroup();
		if( !active || closed || !HasVisibleContentBounds() || !group ||
			group->tabIds != expected || panes.size() != expected.size() ) return false;
		return std::equal(panes.begin(), panes.end(), expected.begin(), [this](const TerminalPane& pane, std::uint64_t id) {
			if( pane.tabId != id || !pane.window || !pane.projection ) return false;
			const auto viewport = pane.window->GetHwnd();
			return viewport && ::GetParent(viewport) == window && (::GetWindowLongPtrW(viewport, GWL_STYLE) & WS_VISIBLE)
				&& pane.projection == manager->AcquireProjection(id)
				&& pane.window->Model() == pane.projection->Model();
		});
	}

	bool DeleteTerminal( std::uint64_t tabId )
	{
		const auto tabs = manager->Snapshot();
		if( std::none_of(tabs.begin(), tabs.end(), [tabId](const TerminalTabSnapshot& tab) { return tab.Id() == tabId; }) ) return false;
		const bool wasActive = manager->ActiveTabId() == tabId;
		std::vector<std::uint64_t> remainingInGroup;
		std::size_t removedIndex = 0;
		const auto owner = groupLayout.FindGroup(tabId);
		if( owner ) {
			remainingInGroup = groupLayout.GroupAt(*owner)->tabIds;
			const auto found = std::find(remainingInGroup.begin(), remainingInGroup.end(), tabId);
			removedIndex = static_cast<std::size_t>(found - remainingInGroup.begin());
			if( found != remainingInGroup.end() ) remainingInGroup.erase(found);
		}
		if( remotePanel && remotePanel->paste.tabId == tabId ) EndRemoteTransfer();
		const bool closingSibling = window && active && !closed && !destroyingPaneRenderers
			&& HasVisibleContentBounds() && owner && owner == groupLayout.ActiveGroupIndex()
			&& !remainingInGroup.empty() && panes.size() == remainingInGroup.size() + 1
			&& removedIndex < panes.size() && panes[removedIndex].tabId == tabId;
		const bool removedFocus = closingSibling && PaneHasKeyboardFocus() && FocusedTabId() == tabId;
		if( closingSibling ) DestroyPaneRenderers(tabId);
		else DestroyPaneRenderers();
		if( !manager->DeleteTab(tabId) ) {
			if( window ) static_cast<void>(RebuildPaneRenderers());
			return false;
		}
		if( remotePanel ) remotePanel->RemoveTab(tabId);
		InvalidateRemoteStatus();
		static_cast<void>(groupLayout.RemoveTab(tabId));
		// VS Code TerminalGroup: removing the active instance activates the one now
		// at the same index in that group, or the last one when it was last. Only
		// an emptied group hands selection to the group RemoveTab chose.
		// The manager's successor follows global creation order and can belong to
		// another group, so it is used only when no group-local choice exists.
		std::optional<std::uint64_t> successor;
		if( wasActive && !remainingInGroup.empty() ) {
			successor = remainingInGroup[(std::min)(removedIndex, remainingInGroup.size() - 1)];
		} else if( wasActive ) {
			if( const auto* activeGroup = groupLayout.ActiveGroup();
				activeGroup && !activeGroup->tabIds.empty() ) {
				successor = activeGroup->tabIds.front();
			}
		}
		if( successor ) static_cast<void>(manager->SelectTab(*successor));
		if( const auto activeId = manager->ActiveTabId() ) groupLayout.SetActiveGroup(groupLayout.FindGroup(*activeId));
		if( window ) {
			const bool retained = closingSibling && owner == groupLayout.ActiveGroupIndex()
				&& RemainingPaneBindingsMatch(remainingInGroup);
			if( retained ) {
				// Match the normal rebuild drain, retaining each pane's own
				// synchronized-output clock and pending input retry.
				for( const auto& tab : manager->Snapshot() ) HandleOutput(tab.Id());
			} else {
				static_cast<void>(RebuildPaneRenderers());
			}
			LayoutChildren();
			// DestroyWindow can return keyboard focus to the tool. Restore it
			// only from this host, never from another pane or the editor.
			if( retained && removedFocus && active && !terminalTabsFocused && ::GetFocus() == window ) {
				if( const auto id = manager->ActiveTabId() ) {
					if( auto* pane = FindPane(*id); pane && pane->window ) pane->window->Focus();
				}
			}
		}
		InvalidateTabs();
		InvalidateTerminalTabs();
		if( ReconcileAgentPresence(false) ) NotifyAgentPresence();
		return true;
	}

	//! The current projection's groups as plain data for the recorder
	//! (#415 Phase 3). The focused pane names the active leaf, falling back to
	//! the manager's active tab; a tab that belongs to no group is never
	//! reported.
	[[nodiscard]] TerminalGroupLayoutSnapshot GroupLayoutSnapshot() const
	{
		TerminalGroupLayoutSnapshot snapshot;
		snapshot.groups = groupLayout.Groups();
		if( const auto focused = FocusedTabId(); focused && groupLayout.FindGroup(*focused) ) {
			snapshot.activeTabId = *focused;
		}
		return snapshot;
	}

	//! Installs the planned restore groups as one transaction (#415 Phase 3):
	//! every leaf gets a terminal first (the leaf marked `reuseFirstPrompt`
	//! may take a shell still at its first prompt, which leaves its old group
	//! for its place in the restored tree), each surviving tree is appended
	//! through TerminalGroupLayout::InstallGroup, and the renderers are
	//! rebuilt once. A leaf whose terminal fails collapses out of its tree;
	//! the rest still installs.
	[[nodiscard]] TerminalRestoreResult RestoreTerminalGroupLayout(
		std::span<const TerminalRestoreGroup> groups,
		std::optional<std::pair<std::size_t, std::size_t>> activeLeaf )
	{
		TerminalRestoreResult result;
		result.leafTabIds.resize(groups.size());
		for( std::size_t groupIndex = 0; groupIndex < groups.size(); ++groupIndex ) {
			result.leafTabIds[groupIndex].resize(groups[groupIndex].leaves.size());
		}
		if( closed || groups.empty() ) return result;
		// The first-prompt eligibility check needs fresh job data; like
		// AgentPresence(true) the caller is not notified of what it finds.
		static_cast<void>(ReconcileAgentPresence(true));

		// Pass 1: one terminal per leaf. Only the first leaf marked
		// `reuseFirstPrompt` may consume an existing first-prompt shell.
		std::optional<std::uint64_t> reusedTabId;
		for( std::size_t groupIndex = 0; groupIndex < groups.size(); ++groupIndex ) {
			const auto& spec = groups[groupIndex];
			for( std::size_t leafIndex = 0; leafIndex < spec.leaves.size(); ++leafIndex ) {
				const auto& leaf = spec.leaves[leafIndex];
				if( leaf.drop ) continue;
				const auto bytes = std::span(
					reinterpret_cast<const std::uint8_t*>(leaf.input.data()), leaf.input.size());
				std::optional<std::uint64_t> placed;
				if( leaf.reuseFirstPrompt && !leaf.input.empty() && !reusedTabId ) {
					auto tabs = OrderedListTabs();
					std::stable_partition(tabs.begin(), tabs.end(),
						[](const TerminalTabSnapshot& tab) { return tab.Active(); });
					for( const auto& tab : tabs ) {
						if( !IsTerminalAtFirstPrompt(tab, leaf.workingDirectory)
							|| agentPresence.Presence(tab.Id()) ) continue;
						if( manager->QueueInput(tab.Id(), bytes) != TerminalQueueInputResult::Accepted ) {
							continue;
						}
						// The reused shell leaves its own group for the
						// restored tree; an emptied group is erased, so no
						// stray single-pane group is left behind.
						static_cast<void>(groupLayout.RemoveTab(tab.Id()));
						reusedTabId = tab.Id();
						placed = tab.Id();
						break;
					}
				}
				if( !placed ) {
					const auto id = manager->AddTab(CurrentSize(), leaf.workingDirectory);
					if( !id ) continue;
					if( !leaf.input.empty()
						&& manager->QueueInput(*id, bytes) != TerminalQueueInputResult::Accepted ) {
						// The typed-ahead shell could not take the command: the
						// terminal is deleted rather than left ungrouped.
						static_cast<void>(manager->DeleteTab(*id));
						continue;
					}
					placed = id;
				}
				result.leafTabIds[groupIndex][leafIndex] = *placed;
			}
		}

		// Pass 2: emit each tree minus its unplaced leaves and install it.
		// A split left with one child collapses and the surviving neighbours
		// keep their weights.
		for( std::size_t groupIndex = 0; groupIndex < groups.size(); ++groupIndex ) {
			const auto& spec = groups[groupIndex];
			TerminalPaneGroup group;
			std::unordered_set<std::size_t> visited;
			const std::function<std::optional<std::size_t>(std::size_t)> emit =
				[&](const std::size_t nodeIndex) -> std::optional<std::size_t> {
				if( nodeIndex >= spec.nodes.size() || !visited.insert(nodeIndex).second ) {
					return std::nullopt;
				}
				const auto& node = spec.nodes[nodeIndex];
				if( node.leaf ) {
					if( !node.children.empty() || *node.leaf >= result.leafTabIds[groupIndex].size()
						|| !result.leafTabIds[groupIndex][*node.leaf] ) return std::nullopt;
					const auto tabId = *result.leafTabIds[groupIndex][*node.leaf];
					group.tabIds.push_back(tabId);
					group.nodes.push_back(TerminalPaneLayoutTreeNode::Leaf(tabId));
					return group.nodes.size() - 1;
				}
				std::vector<std::size_t> children;
				std::vector<int> weights;
				for( std::size_t childIndex = 0; childIndex < node.children.size(); ++childIndex ) {
					const auto emitted = emit(node.children[childIndex]);
					if( !emitted ) continue;
					children.push_back(*emitted);
					weights.push_back(childIndex < node.weights.size() && node.weights[childIndex] > 0
						? node.weights[childIndex] : 1000);
				}
				if( children.empty() ) return std::nullopt;
				if( children.size() == 1 ) return children.front();
				group.nodes.push_back(TerminalPaneLayoutTreeNode::Split(
					node.orientation, std::move(children), std::move(weights)));
				return group.nodes.size() - 1;
			};
			const auto root = spec.root < spec.nodes.size() ? emit(spec.root) : std::nullopt;
			if( !root ) continue;	// every leaf failed or was dropped: nothing to install
			group.root = *root;
			if( groupLayout.InstallGroup(std::move(group)) ) continue;
			// The model rejected the tree: roll its terminals back so no
			// half-built state remains. The reused shell returns to a group
			// of its own; created terminals are deleted.
			for( std::size_t leafIndex = 0; leafIndex < result.leafTabIds[groupIndex].size();
				++leafIndex ) {
				auto& placed = result.leafTabIds[groupIndex][leafIndex];
				if( !placed ) continue;
				if( *placed == reusedTabId ) {
					groupLayout.AppendGroup(*placed);
				} else {
					static_cast<void>(manager->DeleteTab(*placed));
					placed.reset();
				}
			}
		}

		// Pass 3: select the planned active leaf (or the first placed one)
		// and rebuild the renderers once for the new active group.
		std::optional<std::uint64_t> target;
		if( activeLeaf && activeLeaf->first < result.leafTabIds.size()
			&& activeLeaf->second < result.leafTabIds[activeLeaf->first].size() ) {
			target = result.leafTabIds[activeLeaf->first][activeLeaf->second];
		}
		if( !target ) {
			for( const auto& leafIds : result.leafTabIds ) {
				const auto first = std::ranges::find_if(leafIds, [](const auto& id) { return id.has_value(); });
				if( first != leafIds.end() ) {
					target = **first;
					break;
				}
			}
		}
		if( target ) {
			static_cast<void>(SelectTerminal(*target, active));
		} else if( reusedTabId && window ) {
			// Nothing installed, but a shell moved out of its group: rebuild
			// the stale renderers of whatever group stays active.
			static_cast<void>(RebuildPaneRenderers());
			LayoutChildren();
		}
		InvalidateTabs();
		InvalidateTerminalTabs();
		if( ReconcileAgentPresence(false) ) NotifyAgentPresence();
		return result;
	}

	TerminalWorkspaceSwitchResult SwitchWorkspace( TerminalWorkspaceSwitchRequest request )
	{
		TerminalWorkspaceSwitchResult result;
		if( closed ) return result;
		const auto oldKey = request.oldWorkspaceIdentityKey.empty()
			? currentWorkspaceIdentityKey : request.oldWorkspaceIdentityKey;
		if( currentWorkspaceIdentityKey.empty() ) currentWorkspaceIdentityKey = oldKey;

		if( oldKey == request.newWorkspaceIdentityKey ) {
			currentWorkspaceIdentityKey = request.newWorkspaceIdentityKey;
			workingDirectory = std::move(request.newWorkingDirectory);
			if( request.terminalVisible && manager->TabCount() == 0 ) {
				const auto id = EnsureSessionStarted();
				if( !id ) {
					result.outcome = TerminalWorkspaceSwitchOutcome::StartFailed;
					result.errorCode = ERROR_NOT_ENOUGH_MEMORY;
					return result;
				}
				const auto tabs = manager->Snapshot();
				const auto found = std::ranges::find(tabs, *id, &TerminalTabSnapshot::Id);
				if( found == tabs.end() || found->State() == TerminalSessionState::Failed ) {
					result.outcome = TerminalWorkspaceSwitchOutcome::StartFailed;
					result.errorCode = found == tabs.end() ? ERROR_GEN_FAILURE : found->ErrorCode();
					return result;
				}
				result.outcome = TerminalWorkspaceSwitchOutcome::Created;
				result.startedTabCount = 1;
				return result;
			}
			InvalidateTabs();
			InvalidateTerminalTabs();
			result.outcome = TerminalWorkspaceSwitchOutcome::Unchanged;
			result.restoredTabCount = manager->TabCount();
			return result;
		}

		auto oldState = DetachCurrentProjection();
		result.savedTabCount = oldState.tabs.Tabs().size();
		WorkspaceProjectionState targetState;
		std::wstring targetWorkingDirectory = request.newWorkingDirectory;
		if( const auto found = workspaceRegistry.find(request.newWorkspaceIdentityKey);
			found != workspaceRegistry.end() ) {
			targetState = found->second;
			targetWorkingDirectory = targetState.workingDirectory;
		}
		if( targetWorkingDirectory.empty() ) targetWorkingDirectory = request.newWorkingDirectory;

		const auto applied = ApplyWorkspaceProjection(
			std::move(targetState), std::move(targetWorkingDirectory),
			request.terminalVisible, request.terminalVisible);
		if( applied.succeeded ) {
			StoreWorkspaceProjection(oldKey, std::move(oldState));
			workspaceRegistry.erase(request.newWorkspaceIdentityKey);
			currentWorkspaceIdentityKey = std::move(request.newWorkspaceIdentityKey);
			result.restoredTabCount = applied.attachedTabCount;
			result.startedTabCount = applied.startedSession ? 1 : 0;
			if( applied.startedSession ) result.outcome = TerminalWorkspaceSwitchOutcome::Created;
			else if( applied.attachedTabCount != 0 ) result.outcome = TerminalWorkspaceSwitchOutcome::Attached;
			else result.outcome = TerminalWorkspaceSwitchOutcome::Detached;
			return result;
		}

		auto failedTarget = DetachCurrentProjection();
		if( !failedTarget.tabs.Tabs().empty() || failedTarget.groupLayout.GroupCount() != 0 ) {
			StoreWorkspaceProjection(request.newWorkspaceIdentityKey, std::move(failedTarget));
		}
		const bool restoreRenderers = oldState.renderersMaterialized;
		const auto restored = ApplyWorkspaceProjection(
			std::move(oldState), std::wstring{}, restoreRenderers, false);
		result.outcome = restored.succeeded
			? applied.failureOutcome : TerminalWorkspaceSwitchOutcome::RestoreFailed;
		result.oldProjectionRestored = restored.succeeded;
		result.restoredTabCount = restored.attachedTabCount;
		result.errorCode = restored.succeeded ? applied.errorCode : restored.errorCode;
		return result;
	}

	TerminalWorkspaceResetResult ResetForWorkspace( std::wstring nextWorkingDirectory, bool recreateSession )
	{
		TerminalWorkspaceResetResult result;
		if( closed ) return result;
		workingDirectory = std::move(nextWorkingDirectory);

		PrepareProjectionDetach();
		groupLayout.Clear();
		terminalTabsFocused = false;

		const auto deadline = std::chrono::steady_clock::now()
			+ CTerminalSession::kGracefulCloseTimeout + CTerminalSession::kForcedCloseTimeout;
		const auto cleared = manager->ClearTabs(deadline);
		result.clearedTabCount = cleared.clearedTabCount;
		result.closeDeadlineExceeded = cleared.status == TerminalTabClearStatus::DeadlineExceeded;
		if( cleared.status == TerminalTabClearStatus::Unavailable ) return result;
		if( cleared.status == TerminalTabClearStatus::InProgress ) {
			result.outcome = TerminalWorkspaceResetOutcome::Busy;
			return result;
		}

		LayoutChildren();
		InvalidateTabs();
		InvalidateTerminalTabs();
		if( !recreateSession ) {
			result.outcome = TerminalWorkspaceResetOutcome::Cleared;
			return result;
		}

		const auto replacementId = EnsureSessionStarted();
		if( !replacementId ) {
			result.outcome = TerminalWorkspaceResetOutcome::RestartFailed;
			result.errorCode = ERROR_NOT_ENOUGH_MEMORY;
			return result;
		}
		const auto tabs = manager->Snapshot();
		const auto replacement = std::ranges::find(tabs, *replacementId, &TerminalTabSnapshot::Id);
		if( replacement == tabs.end() || replacement->State() == TerminalSessionState::Failed ) {
			result.outcome = TerminalWorkspaceResetOutcome::RestartFailed;
			result.errorCode = replacement == tabs.end() ? ERROR_GEN_FAILURE : replacement->ErrorCode();
			return result;
		}
		result.outcome = TerminalWorkspaceResetOutcome::Restarted;
		return result;
	}

	void CloseAllWorkspaceProjections() noexcept
	{
		const auto deadline = std::chrono::steady_clock::now()
			+ CTerminalSession::kGracefulCloseTimeout + CTerminalSession::kForcedCloseTimeout;
		auto activeProjection = manager->DetachTabs();
		for( auto& entry : workspaceRegistry ) {
			const auto attached = manager->AttachTabs(std::move(entry.second.tabs));
			if( attached.Succeeded() ) static_cast<void>(manager->ClearTabs(deadline));
		}
		workspaceRegistry.clear();
		const auto activeAttached = manager->AttachTabs(std::move(activeProjection));
		if( activeAttached.Succeeded() ) static_cast<void>(manager->ClearTabs(deadline));
	}

	bool SplitTerminal( TerminalPaneOrientation orientation )
	{
		if( closed || !CanLaunch() ) return false;
		auto primaryId = FocusedTabId();
		if( !primaryId ) {
			primaryId = manager->Activate(CurrentSize(), workingDirectory);
			TrackRemoteStart(primaryId);
			if( !primaryId ) return false;
		}
		const auto groupIndex = groupLayout.EnsureGroupForTab(*primaryId);
		groupLayout.SetActiveGroup(groupIndex);
		const auto originalActiveGroup = groupLayout.ActiveGroupIndex();
		const auto originalActiveTab = manager->ActiveTabId();
		const auto* group = groupLayout.ActiveGroup();
		if( !group ) return false;
		groupLayout.NormalizeGroup(groupIndex);
		const auto originalGroup = *group;
		const auto newId = manager->AddTab(SizeForTab(*primaryId), workingDirectory);
		TrackRemoteStart(newId);
		if( !newId ) return false;
		if( !groupLayout.ActiveGroup() ) {
			static_cast<void>(manager->DeleteTab(*newId));
			if( remotePanel ) remotePanel->tabs.erase(*newId);
			return false;
		}
		if( !groupLayout.InsertPaneSplit(groupIndex, *primaryId, *newId, orientation) ) {
			static_cast<void>(manager->DeleteTab(*newId));
			if( remotePanel ) remotePanel->tabs.erase(*newId);
			return false;
		}
		if( window ) {
			if( !RebuildPaneRenderers() ) {
				// The renderer rebuild can fail after the manager has created a live
				// session.  Restore the group before returning so a failed UI operation
				// never leaves an unowned terminal or a phantom split in the model.
				if( manager->DeleteTab(*newId) ) {
					if( remotePanel ) remotePanel->tabs.erase(*newId);
					groupLayout.ReplaceGroup(groupIndex, originalGroup);
					groupLayout.SetActiveGroup(originalActiveGroup);
					if( originalActiveTab ) static_cast<void>(manager->SelectTab(*originalActiveTab));
					static_cast<void>(RebuildPaneRenderers());
					LayoutChildren();
				}
				return false;
			}
			LayoutChildren();
		}
		InvalidateTabs();
		InvalidateTerminalTabs();
		if( active ) static_cast<void>(SelectTerminal(*newId, true));
		else static_cast<void>(manager->SelectTab(*newId));
		return true;
	}

	bool SplitTerminalRight()
	{
		return SplitTerminal(TerminalPaneOrientation::Horizontal);
	}

	bool SplitTerminalDown()
	{
		return SplitTerminal(TerminalPaneOrientation::Vertical);
	}

	bool HasTerminalSplit() const noexcept
	{
		const auto* group = groupLayout.ActiveGroup();
		return group && group->tabIds.size() > 1;
	}

	bool CloseTerminalSplit()
	{
		const auto focused = FocusedTabId();
		return HasTerminalSplit() && focused && DeleteTerminal(*focused);
	}

	//! Commits one layout transaction (#415 Phase 5): selects `selectId` when
	//! given, installs `updated` and rebuilds the renderers once. A renderer
	//! rebuild that fails restores the previous layout and selection, as
	//! SplitTerminal does, so a failed UI step never leaves a layout without its
	//! panes. Keyboard focus follows only when it was already in a pane.
	//! Drag and drop of terminals (#415 Phase 6). A list row drags after the
	//! system drag threshold (upstream terminalTabsList); a pane body drags after
	//! the long press CTerminalWnd reports (fork extension). The tool window holds
	//! capture for the whole drag, so every pointer message of the drag arrives
	//! here in tool-client coordinates.
	[[nodiscard]] bool CanDragTerminals() const noexcept
	{
		if( closed || !window || manager->TabCount() < 2 ) return false;
		// Something must be able to receive the drop: the list, or another pane.
		const auto boundPanes = std::count_if(panes.begin(), panes.end(), [](const TerminalPane& pane) {
			return pane.tabId != 0 && pane.window;
		});
		return !IsEmptyRect(paneLayout.TabsBounds()) || boundPanes >= 2;
	}

	[[nodiscard]] static SIZE TerminalDragThreshold() noexcept
	{
		return { std::max(1, ::GetSystemMetrics(SM_CXDRAG)), std::max(1, ::GetSystemMetrics(SM_CYDRAG)) };
	}

	void PressTerminalListRow( std::uint64_t tabId, POINT point )
	{
		if( !CanDragTerminals() ) return;
		terminalDrag.Press(TerminalDragSourceKind::ListRow, tabId, point, TerminalDragThreshold());
		::SetCapture(window);
	}

	void GrabTerminalPane( std::uint64_t tabId, POINT screenPoint )
	{
		static_cast<void>(CancelTerminalDrag());
		if( !CanDragTerminals() || !manager->Model(tabId) ) return;
		POINT point = screenPoint;
		::ScreenToClient(window, &point);
		terminalDrag.Press(TerminalDragSourceKind::PaneBody, tabId, point, TerminalDragThreshold());
		static_cast<void>(terminalDrag.LongPressElapsed());
		::SetCapture(window);
		UpdateTerminalDrag(point);
	}

	void MoveTerminalDrag( POINT point, bool leftButtonDown )
	{
		if( !leftButtonDown ) {
			// The release was lost (another window took the pointer first).
			static_cast<void>(CancelTerminalDrag());
			return;
		}
		if( terminalDrag.Phase() == TerminalDragPhase::Armed ) {
			if( terminalDrag.Move(point) != TerminalDragTransition::StartedDragging ) return;
		}
		UpdateTerminalDrag(point);
	}

	void ReleaseTerminalDrag( POINT point )
	{
		const bool dragging = terminalDrag.Phase() == TerminalDragPhase::Dragging;
		if( dragging ) UpdateTerminalDrag(point);
		const auto kind = terminalDrag.SourceKind();
		const auto source = terminalDrag.SourceId();
		const auto drop = terminalDrop;
		static_cast<void>(CancelTerminalDrag());
		if( dragging ) static_cast<void>(ApplyTerminalDrop(kind, source, drop));
	}

	//! Ends any drag or armed list press without applying it. True when one was
	//! in progress. Idempotent: the capture release re-enters it through
	//! WM_CAPTURECHANGED and finds nothing left to do.
	bool CancelTerminalDrag() noexcept
	{
		const bool wasActive = terminalDrag.Cancel();
		const bool hadFeedback = terminalDrop.kind != TerminalDropKind::None;
		terminalDrop = {};
		terminalDropHoverTabId = 0;
		terminalDragAutoScroll = 0;
		dropHoverTimer.Stop();
		dragScrollTimer.Stop();
		dragSourceOverlay.Hide();
		dragTargetOverlay.Hide();
		if( wasActive && window && ::GetCapture() == window ) ::ReleaseCapture();
		if( hadFeedback ) InvalidateTerminalTabs();
		return wasActive;
	}

	[[nodiscard]] std::vector<TerminalPaneBounds> PaneDropBounds() const
	{
		std::vector<TerminalPaneBounds> result;
		const auto count = std::min(panes.size(), paneLayout.Panes().size());
		result.reserve(count);
		for( std::size_t index = 0; index < count; ++index ) {
			if( panes[index].tabId != 0 && panes[index].window ) result.push_back({ panes[index].tabId, paneLayout.Panes()[index] });
		}
		return result;
	}

	[[nodiscard]] RECT ClientToScreenRect( RECT rect ) const noexcept
	{
		::MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&rect), 2);
		return rect;
	}

	//! Resolves what is under `point` and shows it: the target pane half in
	//! terminal.dropBackground, the target row or the whole list in
	//! list.dropBackground, the dragged pane dimmed, and a no-drop cursor where
	//! nothing would happen.
	void UpdateTerminalDrag( POINT point )
	{
		if( terminalDrag.Phase() != TerminalDragPhase::Dragging ) return;
		terminalDragPoint = point;
		const auto source = terminalDrag.SourceId();
		if( !manager->Model(source) || !groupLayout.FindGroup(source) ) {
			// The runtime closed the dragged terminal under the pointer.
			static_cast<void>(CancelTerminalDrag());
			return;
		}
		TerminalDropState next;
		std::optional<std::uint64_t> rowUnderPoint;
		if( ::PtInRect(&paneLayout.TabsBounds(), point) != FALSE ) {
			rowUnderPoint = TerminalTabAtPoint(point);
			if( !rowUnderPoint ) {
				next.kind = TerminalDropKind::ListEnd;
			} else if( *rowUnderPoint != source ) {
				next.kind = TerminalDropKind::Row;
				next.rowTabId = *rowUnderPoint;
			}
		} else {
			const auto paneBounds = PaneDropBounds();
			if( const auto target = HitTestPaneDropTarget(paneBounds, source, point) ) {
				next.kind = TerminalDropKind::Pane;
				next.pane = target;
			}
		}
		const bool listFeedbackChanged = next.kind != terminalDrop.kind
			|| next.rowTabId != terminalDrop.rowTabId;
		terminalDrop = next;

		if( next.kind == TerminalDropKind::Pane ) {
			if( !dragTargetOverlay.Show(window, instance, ClientToScreenRect(next.pane->overlay), palette.Color(theme::ColorRole::TerminalDropBackground)) ) {
				dragTargetOverlay.Hide();
			}
		} else {
			dragTargetOverlay.Hide();
		}
		const auto* sourcePane = FindPane(source);
		const auto sourceIndex = sourcePane ? static_cast<std::size_t>(sourcePane - panes.data()) : panes.size();
		if( sourceIndex < paneLayout.Panes().size() ) {
			const auto dim = palette.Color(theme::ColorRole::BottomPanel).WithAlpha(kTerminalDragSourceDimAlpha);
			if( !dragSourceOverlay.Show(window, instance, ClientToScreenRect(paneLayout.Panes()[sourceIndex]), dim) ) {
				dragSourceOverlay.Hide();
			}
		} else {
			dragSourceOverlay.Hide();
		}
		if( listFeedbackChanged ) InvalidateTerminalTabs();

		// upstream: resting on a row for 500 ms activates that terminal, so its
		// group's panes can take the drop.
		const std::uint64_t hover = rowUnderPoint ? *rowUnderPoint : 0;
		if( hover != terminalDropHoverTabId ) {
			dropHoverTimer.Stop();
			terminalDropHoverTabId = 0;
			if( hover != 0 && manager->ActiveTabId() != hover
				&& dropHoverTimer.Arm(window, kTerminalDropHoverTimer, kTerminalDropHoverActivateMilliseconds) ) {
				terminalDropHoverTabId = hover;
			}
		}

		int scroll = 0;
		if( rowUnderPoint || next.kind == TerminalDropKind::ListEnd ) {
			const LONG band = std::max(1, ScaleDip(kTerminalTabsRowHeightDip, dpi) / 2);
			if( point.y < paneLayout.TabsBounds().top + band ) scroll = -1;
			else if( point.y >= paneLayout.TabsBounds().bottom - band ) scroll = 1;
		}
		if( scroll != terminalDragAutoScroll ) {
			dragScrollTimer.Stop();
			terminalDragAutoScroll = scroll != 0
				&& dragScrollTimer.Arm(window, kTerminalDragAutoScrollTimer, kTerminalDragAutoScrollMilliseconds)
				? scroll : 0;
		}

		::SetCursor(::LoadCursor(nullptr, next.kind == TerminalDropKind::None ? IDC_NO : IDC_SIZEALL));
	}

	void ActivateHoveredDropRow()
	{
		if( !dropHoverTimer.Matches(kTerminalDropHoverTimer) ) return;
		dropHoverTimer.Stop();
		if( terminalDrag.Phase() != TerminalDragPhase::Dragging || terminalDropHoverTabId == 0 ) return;
		// SelectTerminal rebuilds the panes when the group changes; LayoutChildren
		// then re-resolves the drop under the unchanged pointer.
		static_cast<void>(SelectTerminal(terminalDropHoverTabId, false));
	}

	void AutoScrollTerminalDrag()
	{
		if( terminalDrag.Phase() != TerminalDragPhase::Dragging || terminalDragAutoScroll == 0 ) {
			dragScrollTimer.Stop();
			return;
		}
		const auto capacity = TerminalTabCapacity();
		const auto count = manager->TabCount();
		if( capacity == 0 || count <= capacity ) return;
		const auto before = terminalTabsFirstVisible;
		if( terminalDragAutoScroll < 0 && terminalTabsFirstVisible > 0 ) --terminalTabsFirstVisible;
		if( terminalDragAutoScroll > 0 && terminalTabsFirstVisible + capacity < count ) ++terminalTabsFirstVisible;
		if( terminalTabsFirstVisible == before ) return;
		InvalidateTerminalTabs();
		UpdateTerminalDrag(terminalDragPoint);
	}

	//! Applies a finished drag through the group layout model. The moved
	//! terminal is selected; a grabbed pane also takes keyboard focus, while a
	//! row dragged in the list leaves the focus in the list.
	bool ApplyTerminalDrop( TerminalDragSourceKind kind, std::uint64_t source, const TerminalDropState& drop )
	{
		if( !manager->Model(source) ) return false;
		auto updated = groupLayout;
		auto edit = TerminalLayoutEdit::Unchanged;
		switch( drop.kind ) {
		case TerminalDropKind::Pane:
			edit = updated.MoveInstance(source, drop.pane->targetId, drop.pane->Orientation(), drop.pane->Side());
			break;
		case TerminalDropKind::Row:
			edit = updated.MoveGroup(source, drop.rowTabId);
			break;
		case TerminalDropKind::ListEnd:
			edit = updated.MoveGroupToEnd(source);
			break;
		case TerminalDropKind::None:
			return false;
		}
		if( edit != TerminalLayoutEdit::Changed ) return false;
		updated.SetActiveGroup(updated.FindGroup(source));
		if( !CommitLayoutEdit(std::move(updated), source) ) return false;
		if( kind == TerminalDragSourceKind::PaneBody ) {
			terminalTabsFocused = false;
			if( auto* pane = FindPane(source); pane && pane->window ) pane->window->Focus();
		}
		return true;
	}

	bool CommitLayoutEdit( TerminalGroupLayout updated, std::optional<std::uint64_t> selectId )
	{
		const bool hadFocus = PaneHasKeyboardFocus();
		const auto previousActive = manager->ActiveTabId();
		if( selectId && selectId != previousActive && !manager->SelectTab(*selectId) ) return false;
		auto previous = std::exchange(groupLayout, std::move(updated));
		if( window ) {
			if( !RebuildPaneRenderers() ) {
				groupLayout = std::move(previous);
				if( previousActive && manager->ActiveTabId() != previousActive ) {
					static_cast<void>(manager->SelectTab(*previousActive));
				}
				static_cast<void>(RebuildPaneRenderers());
				LayoutChildren();
				return false;
			}
			LayoutChildren();
		}
		if( const auto id = manager->ActiveTabId() ) {
			EnsureTerminalTabVisible(*id);
			if( hadFocus ) {
				terminalTabsFocused = false;
				if( auto* pane = FindPane(*id); pane && pane->window ) pane->window->Focus();
			}
		}
		InvalidateTabs();
		InvalidateTerminalTabs();
		NotifyAgentPresence();
		return true;
	}

	//! VS Code unsplit keeps the old group; tmux break selects the moved pane.
	bool UnsplitTerminal( std::optional<std::uint64_t> tabId, bool selectMoved = false )
	{
		const auto id = tabId ? tabId : manager->ActiveTabId();
		if( !id ) return false;
		const auto group = groupLayout.FindGroup(*id);
		if( !group || groupLayout.GroupAt(*group)->tabIds.size() < 2 ) return false;
		auto remaining = groupLayout.GroupAt(*group)->tabIds;
		const auto found = std::find(remaining.begin(), remaining.end(), *id);
		const auto index = static_cast<std::size_t>(found - remaining.begin());
		remaining.erase(found);
		const bool wasActive = manager->ActiveTabId() == id;
		auto updated = groupLayout;
		if( updated.Unsplit(*id) != TerminalLayoutEdit::Changed ) return false;
		std::optional<std::uint64_t> select;
		if( selectMoved ) {
			select = *id;
		} else if( wasActive ) {
			select = remaining[(std::min)(index, remaining.size() - 1)];
		}
		if( select ) updated.SetActiveGroup(updated.FindGroup(*select));
		return CommitLayoutEdit(std::move(updated), select);
	}

	[[nodiscard]] std::vector<std::uint64_t> JoinCandidates() const
	{
		std::vector<std::uint64_t> result;
		const auto activeId = manager->ActiveTabId();
		for( const auto& tab : OrderedListTabs() ) {
			const auto group = groupLayout.FindGroup(tab.Id());
			if( tab.Id() != activeId && group && groupLayout.GroupAt(*group)->tabIds.size() == 1 ) {
				result.push_back(tab.Id());
			}
		}
		return result;
	}

	bool JoinTerminals( std::uint64_t pickedTabId )
	{
		const auto activeId = manager->ActiveTabId();
		const auto candidates = JoinCandidates();
		if( !activeId || std::find(candidates.begin(), candidates.end(), pickedTabId) == candidates.end() ) return false;
		auto updated = groupLayout;
		if( updated.Join({ pickedTabId, *activeId }) != TerminalLayoutEdit::Changed ) return false;
		return CommitLayoutEdit(std::move(updated), pickedTabId);
	}

	//! tmux swap-pane moves identities, not screen-position weights.
	bool SwapPane( int direction )
	{
		const auto id = manager->ActiveTabId();
		if( !id ) return false;
		const auto other = groupLayout.RelativeLeaf(*id, direction);
		if( !other ) return false;
		auto updated = groupLayout;
		if( updated.Swap(*id, *other) != TerminalLayoutEdit::Changed ) return false;
		return CommitLayoutEdit(std::move(updated), std::nullopt);
	}

	bool FocusRelativePane( int direction )
	{
		const auto* group = groupLayout.ActiveGroup();
		if( !group || group->tabIds.empty() ) return false;
		const auto focused = FocusedTabId();
		auto found = std::find(group->tabIds.begin(), group->tabIds.end(), focused.value_or(group->tabIds.front()));
		const auto current = found == group->tabIds.end() ? std::size_t{} : static_cast<std::size_t>(found - group->tabIds.begin());
		const auto count = group->tabIds.size();
		const auto next = direction < 0 ? (current + count - 1) % count : (current + 1) % count;
		return SelectTerminal(group->tabIds[next], true);
	}

	bool FocusRelativeGroup( int direction )
	{
		const auto next = groupLayout.RelativeGroupIndex(direction);
		if( !next ) return false;
		const auto* group = groupLayout.GroupAt(*next);
		return group && !group->tabIds.empty() && SelectTerminal(group->tabIds.front(), true);
	}

	//! tmux windows and Screen windows are terminal groups here, not panes, so a
	//! digit chord selects the group's first pane exactly as its list order shows.
	bool SelectTerminalGroup( std::size_t index )
	{
		const auto* group = groupLayout.GroupAt(index);
		return group && !group->tabIds.empty() && SelectTerminal(group->tabIds.front(), true);
	}

	void ApplyShortcutPreset( TerminalShortcutPreset preset, bool persist )
	{
		if( preset == shortcutPreset ) return;
		shortcutPreset = preset;
		shortcutPrefixArmed = false;
		if( persist && shortcutPresetSink ) shortcutPresetSink(preset);
	}

	bool RunShortcutPresetAction( const TerminalPresetResolution& resolution )
	{
		switch( resolution.action ) {
		case TerminalPresetAction::NewTerminal: return AddTerminal().has_value();
		case TerminalPresetAction::SplitRight: return SplitTerminalRight();
		case TerminalPresetAction::SplitDown: return SplitTerminalDown();
		case TerminalPresetAction::ClosePane: {
			// tmux kill-pane / Screen remove: the last pane of a group closes
			// its terminal, so a lone pane is not a no-op (#403).
			const auto id = FocusedTabId();
			return id && DeleteTerminal(*id);
		}
		case TerminalPresetAction::CloseTerminal: {
			const auto id = FocusedTabId();
			return id && DeleteTerminal(*id);
		}
		case TerminalPresetAction::NextPane: return FocusRelativePane(1);
		case TerminalPresetAction::PreviousPane: return FocusRelativePane(-1);
		case TerminalPresetAction::SwapPanePrevious: return SwapPane(-1);
		case TerminalPresetAction::SwapPaneNext: return SwapPane(1);
		case TerminalPresetAction::BreakPane: return UnsplitTerminal(manager->ActiveTabId(), true);
		case TerminalPresetAction::NextTerminal: return FocusRelativeGroup(1);
		case TerminalPresetAction::PreviousTerminal: return FocusRelativeGroup(-1);
		case TerminalPresetAction::SelectTerminal: return SelectTerminalGroup(resolution.terminalIndex);
		case TerminalPresetAction::FocusTerminalList: return FocusTerminalTabs();
		case TerminalPresetAction::None: break;
		}
		return false;
	}

	//! Returns true when the preset owns the key. The key is then never forwarded
	//! to the shell, even if the resolved action could not run: swallowing a
	//! chord is the multiplexer behaviour, while leaking `%` into the shell is not.
	bool DispatchShortcutPresetKey( const TerminalPresetKey& key )
	{
		if( shortcutPreset == TerminalShortcutPreset::None ) return false;
		const auto resolution = ResolveTerminalPresetKey(shortcutPreset, shortcutPrefixArmed, key);
		shortcutPrefixArmed = resolution.prefixArmed;
		if( !resolution.consumed ) return false;
		static_cast<void>(RunShortcutPresetAction(resolution));
		return true;
	}

	bool HandleShortcutPresetKey( const MSG& message )
	{
		if( shortcutPreset == TerminalShortcutPreset::None ) return false;
		if( message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN ) return false;
		if( !IsTerminalUiMessage(message) ) return false;
		TerminalPresetKey key;
		key.virtualKey = static_cast<std::uint32_t>(message.wParam);
		// An active IME can replace a printable key message with VK_PROCESSKEY.
		// The multiplexer prefix is a physical-key chord, so recover the original
		// virtual key before passing the message to the pure shortcut resolver.
		if( key.virtualKey == VK_PROCESSKEY ) {
			const UINT imeVirtualKey = ::ImmGetVirtualKey(message.hwnd);
			if( imeVirtualKey != VK_PROCESSKEY ) key.virtualKey = imeVirtualKey;
		}
		key.shift = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
		key.control = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
		key.alt = (static_cast<ULONG_PTR>(message.lParam) & (1ULL << 29)) != 0;
		return DispatchShortcutPresetKey(key);
	}

	bool FocusTerminalTabs()
	{
		if( IsEmptyRect(paneLayout.TabsBounds()) || !window ) return false;
		terminalTabsFocused = true;
		::SetFocus(window);
		InvalidateTerminalTabs();
		return true;
	}

	bool IsPaneMessage( const MSG& message ) const noexcept
	{
		return std::any_of(panes.begin(), panes.end(), [&message](const TerminalPane& pane) {
			const cxx::WindowMessage::Handle paneWindow = pane.window ? pane.window->GetHwnd() : nullptr;
			return paneWindow && (message.hwnd == paneWindow || ::IsChild(paneWindow, message.hwnd));
		});
	}

	bool IsTerminalUiMessage( const MSG& message ) const noexcept
	{
		return message.hwnd == window || IsPaneMessage(message);
	}

	bool HandleWorkbenchTerminalKeybinding( const MSG& message )
	{
		if( !IsTerminalUiMessage(message)
			|| (message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN) ) return false;
		const bool control = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
		const bool shift = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
		const bool alt = (static_cast<ULONG_PTR>(message.lParam) & (1ULL << 29)) != 0;
		if( remotePanel && remotePanel->paste.CanCancel() && FocusedTabId() == remotePanel->paste.tabId
			&& !control && !alt && (message.wParam == VK_APPS || (shift && message.wParam == VK_F10)) ) {
			const auto statusBounds = RemoteStatusRect();
			POINT origin{ statusBounds.left, statusBounds.bottom };
			::ClientToScreen(window, &origin);
			ShowContextMenu(origin.x, origin.y, window, false);
			return true;
		}
		// Stable VS Code terminal command IDs: workbench.action.terminal.split,
		// focusPreviousPane, focusNextPane, focusTabs, focusPrevious, and focusNext.
		// Ctrl+Alt+5 is Sakura's orthogonal (vertical) split; upstream Panel stays
		// single-axis, so this keybinding is an intentional extension.
		if( control && shift && !alt && message.wParam == '5' ) return SplitTerminalRight();
		if( control && alt && !shift && message.wParam == '5' ) return SplitTerminalDown();
		if( alt && message.wParam == VK_LEFT ) return FocusRelativePane(-1);
		if( alt && message.wParam == VK_RIGHT ) return FocusRelativePane(1);
		if( alt && message.wParam == VK_UP ) return FocusRelativePane(-1);
		if( alt && message.wParam == VK_DOWN ) return FocusRelativePane(1);
		if( control && shift && message.wParam == VK_OEM_5 ) return FocusTerminalTabs();
		if( control && message.wParam == VK_PRIOR ) return FocusRelativeGroup(-1);
		if( control && message.wParam == VK_NEXT ) return FocusRelativeGroup(1);
		return false;
	}
};

CTerminalTool::CTerminalTool( TerminalTabManagerDependencies dependencies )
	: m_impl(std::make_unique<Impl>(std::move(dependencies)))
{
}

CTerminalTool::~CTerminalTool()
{
	Close();
}

bool CTerminalTool::Create( cxx::WindowMessage::Handle parent )
{
	if( m_impl->closed || m_impl->window || parent == nullptr ) return false;
	m_impl->instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(parent, GWLP_HINSTANCE));
	if( !m_impl->instance ) m_impl->instance = ::GetModuleHandleW(nullptr);
	if( !EnsureToolClass(m_impl->instance) ) return false;
	m_impl->window = ::CreateWindowExW(0, kTerminalToolWindowClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
		0, 0, 0, 0, parent, nullptr, m_impl->instance, m_impl.get());
	if( !m_impl->window ) return false;
	{
		const std::lock_guard lock(m_impl->gate->mutex);
		m_impl->gate->window = m_impl->window;
	}
	// The host is intentionally lightweight.  A hidden bottom panel must not
	// create the renderer (and its font/scrollbar resources) just by starting
	// Sakura.  The first visible Layout, Activate or explicit AddTerminal owns
	// that materialization.
	return true;
}

void CTerminalTool::Layout( const RECT& contentRect, unsigned int dpi )
{
	if( m_impl->closed || !m_impl->window ) return;
	m_impl->bounds = contentRect;
	m_impl->dpi = dpi == 0 ? kDefaultDpi : dpi;
	if( m_impl->chromeFont.Get() == nullptr || m_impl->chromeFont.Dpi() != m_impl->dpi ) {
		static_cast<void>(m_impl->chromeFont.Recreate(theme::ThemeFontKind::Chrome, m_impl->dpi));
	}
	::SetWindowPos(m_impl->window, nullptr, contentRect.left, contentRect.top, std::max(0L, contentRect.right - contentRect.left),
		std::max(0L, contentRect.bottom - contentRect.top), SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
	if( m_impl->HasVisibleContentBounds() ) static_cast<void>(m_impl->EnsureTerminalWindow());
	m_impl->LayoutChildren();
	m_impl->InvalidateTabs();
	m_impl->InvalidateTerminalTabs();
}

void CTerminalTool::Activate()
{
	if( m_impl->closed ) return;
	m_impl->active = true;
	static_cast<void>(m_impl->EnsureSessionStarted());
	if( const auto id = m_impl->FocusedTabId() ) static_cast<void>(m_impl->SelectTerminal(*id, true));
}

void CTerminalTool::Deactivate()
{
	// Deliberately preserve every tab, session, pipe and parser while hidden.
	m_impl->active = false;
	m_impl->FenceTransfer();
	static_cast<void>(m_impl->CancelTerminalDrag());
}

void CTerminalTool::CommitGdiFrames() noexcept
{
	if( !m_impl || m_impl->closed ) return;
	for( auto& pane : m_impl->panes ) {
		if( pane.window ) static_cast<void>(pane.window->CommitGdiFrame());
	}
}

void CTerminalTool::NotifyFrameDeviceEpoch(const std::uint64_t epoch) noexcept
{
	if( !m_impl || m_impl->closed || epoch == 0 ) return;
	m_impl->nativeDeviceEpoch = epoch;
	for( auto& pane : m_impl->panes ) {
		if( !pane.window ) continue;
		const auto before = pane.window->FrameSurfaceSnapshot();
		if( before.deviceEpoch == epoch ) continue;
		const auto result = pane.window->NotifyFrameDeviceEpoch(epoch);
		if( result.Accepted() && pane.window->GetHwnd() != nullptr ) {
			::InvalidateRect(pane.window->GetHwnd(), nullptr, FALSE);
		}
	}
}

void CTerminalTool::SetNativeFrameRuntimeBridge(
	TerminalNativeFrameBridgePtr bridge ) noexcept
{
	if( !m_impl || m_impl->closed ) return;
	m_impl->SetNativeFrameRuntimeBridge(std::move(bridge));
}

void CTerminalTool::DetachNativeFrameRuntime() noexcept
{
	if( !m_impl ) return;
	m_impl->DetachNativeFrameRuntime();
}

bool CTerminalTool::PreTranslateMessage( MSG& message )
{
	if( m_impl->closed ) return false;
	// Esc ends a terminal drag wherever the keyboard focus is (a grabbed pane
	// keeps it), and never reaches the shell.
	if( message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE && m_impl->CancelTerminalDrag() ) return true;
	// The preset prefix runs first. Once it is armed the second key belongs to the
	// preset, not to a workbench keybinding that happens to use the same key.
	if( m_impl->HandleShortcutPresetKey(message) ) return true;
	if( m_impl->HandleWorkbenchTerminalKeybinding(message) ) return true;
	for( auto& pane : m_impl->panes ) {
		if( pane.window && pane.window->PreTranslateMessage(message) ) return true;
	}
	return false;
}

void CTerminalTool::Close()
{
	if( !m_impl || m_impl->closed ) return;
	m_impl->gate->Close();
	m_impl->agentPresenceSink = {};
	m_impl->taskFailureRevealSink = {};
	m_impl->ReturnToLocalWorkspace(false);
	static_cast<void>(m_impl->CancelTerminalDrag());
	m_impl->dragSourceOverlay.Destroy();
	m_impl->dragTargetOverlay.Destroy();
	m_impl->synchronizedOutputTimer.Stop();
	m_impl->protocolInputRetryTimer.Stop();
	m_impl->DetachNativeFrameRuntime();
	m_impl->DestroyPaneRenderers();
	m_impl->groupLayout.Clear();
	m_impl->CloseAllWorkspaceProjections();
	m_impl->manager->Close();
	m_impl->closed = true;
	if( m_impl->headerHost && ::GetCapture() == m_impl->headerHost ) ::ReleaseCapture();
	m_impl->headerHost = nullptr;
	m_impl->hostedHeaderBounds = {};
	if( m_impl->window ) ::DestroyWindow(m_impl->window);
	m_impl->window = nullptr;
}

void CTerminalTool::SetWorkingDirectory( std::wstring workingDirectory )
{
	if( m_impl->remotePanel ) return;
	// Existing sessions keep their original CWD. This value is used only by a
	// subsequently created or explicitly restarted tab.
	m_impl->workingDirectory = std::move(workingDirectory);
}

bool CTerminalTool::BindRemoteWorkspace( const remote::RemoteSessionSnapshot& connected,
	RemoteBackendFactory factory, RemoteBackendFactory taskFactory )
{
	return m_impl->BindRemoteWorkspace(connected, std::move(factory), std::move(taskFactory));
}

std::shared_ptr<CTerminalRuntimeService> CTerminalTool::RemoteTaskRuntime( std::uint64_t epoch ) const
{
	const auto& panel = m_impl->remotePanel;
	if( m_impl->closed || !epoch || !panel || !panel->identity || panel->connection.epoch != epoch ) return {};
	return panel->runtime;
}

std::optional<std::uint64_t> CTerminalTool::AttachRemoteTaskTerminal( std::uint64_t epoch,
	TerminalInstanceId instanceId, std::wstring_view label, bool reveal, bool closeOnExit, bool revealOnFailure )
{
	if( !RemoteTaskRuntime(epoch) ) return std::nullopt;
	return m_impl->ProjectTask(instanceId, label, reveal, closeOnExit, revealOnFailure);
}

void CTerminalTool::DisconnectRemoteWorkspace()
{
	m_impl->DisconnectRemoteWorkspace();
}

void CTerminalTool::ReturnToLocalWorkspace()
{
	if( !m_impl->closed ) m_impl->ReturnToLocalWorkspace(true);
}

void CTerminalTool::SetRemotePortResolver( TerminalRemotePortResolver resolve )
{
	m_impl->remotePorts = std::move(resolve);
}

TerminalWorkspaceSwitchResult CTerminalTool::SwitchWorkspace(
	TerminalWorkspaceSwitchRequest request )
{
	if( m_impl->remotePanel ) return {};
	auto result = m_impl->SwitchWorkspace(std::move(request));
	// The visible tab set is now another workspace's projection; agents of the
	// detached one are no longer this window's current project's agents.
	if( !m_impl->closed && m_impl->ReconcileAgentPresence(true) ) m_impl->NotifyAgentPresence();
	return result;
}

TerminalWorkspaceResetResult CTerminalTool::ResetForWorkspace(
	std::wstring workingDirectory, bool recreateSession )
{
	if( m_impl->remotePanel ) return {};
	auto result = m_impl->ResetForWorkspace(std::move(workingDirectory), recreateSession);
	if( !m_impl->closed && m_impl->ReconcileAgentPresence(true) ) m_impl->NotifyAgentPresence();
	return result;
}

void CTerminalTool::SetPalette( const theme::ThemePalette& palette )
{
	m_impl->palette = palette;
	for( auto& pane : m_impl->panes ) {
		if( pane.window ) pane.window->SetPalette(palette);
	}
	if( m_impl->window ) ::InvalidateRect(m_impl->window, nullptr, FALSE);
}

void CTerminalTool::SetPanelActions( TerminalPanelActions actions )
{
	m_impl->panelActions = std::move(actions);
	m_impl->LayoutChildren();
	m_impl->InvalidateTabs();
}

void CTerminalTool::SetPanelHeaderHost( cxx::WindowMessage::Handle host )
{
	if( m_impl->headerHost && ::GetCapture() == m_impl->headerHost && m_impl->headerHost != host ) {
		::ReleaseCapture();
	}
	m_impl->headerHost = host;
	if( !host ) m_impl->hostedHeaderBounds = {};
	m_impl->InvalidateTabs();
}

void CTerminalTool::PaintPanelHeader( HDC dc, const RECT& bounds, unsigned int dpi )
{
	if( m_impl->closed || !dc ) return;
	m_impl->hostedHeaderBounds = bounds;
	m_impl->hostedHeaderDpi = dpi == 0 ? kDefaultDpi : dpi;
	m_impl->PaintHeaderTo(dc, bounds, m_impl->hostedHeaderDpi, false, false, 34);
}

bool CTerminalTool::HandlePanelHeaderMessage( UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam,
	const RECT& bounds, unsigned int dpi )
{
	if( m_impl->closed ) return false;
	return m_impl->HandleHostedHeaderMessage(message, wParam, lParam, bounds, dpi);
}

bool CTerminalTool::EnsureSessionStarted()
{
	if( m_impl->closed ) return false;
	const auto id = m_impl->EnsureSessionStarted();
	if( !id ) return false;
	// An exited task still has a real presentation, including its diagnostics
	// and exit code. Input remains gated on the backend's Running state.
	if( m_impl->remotePanel && !m_impl->remotePanel->taskTabs.contains(*id)
		&& !m_impl->remotePanel->CanWrite(*id) ) return false;
	// AddTab deliberately retains a Failed tab so the user can see/restart it.
	// Do not mistake that visible tab identifier for a successful first launch.
	const auto tabs = m_impl->manager->Snapshot();
	const auto found = std::find_if(tabs.begin(), tabs.end(), [id](const auto& tab) { return tab.Id() == *id; });
	return found != tabs.end() && (found->State() == TerminalSessionState::Running || found->TaskOutcome());
}

std::optional<std::uint64_t> CTerminalTool::AddTerminal()
{
	return m_impl->closed ? std::nullopt : m_impl->AddTerminal();
}

std::optional<std::uint64_t> CTerminalTool::AttachTaskTerminal( TerminalInstanceId instanceId,
	std::wstring_view label, bool reveal, bool closeOnExit, bool revealOnFailure )
{
	if( m_impl->closed || m_impl->remotePanel ) return std::nullopt;
	return m_impl->ProjectTask(instanceId, label, reveal, closeOnExit, revealOnFailure);
}

void CTerminalTool::SetTaskFailureRevealSink( std::function<void()> sink )
{
	if( !m_impl->closed ) m_impl->taskFailureRevealSink = std::move(sink);
}

std::optional<std::uint64_t> CTerminalTool::AddTerminalWithInput(
	std::wstring_view workingDirectory, std::string_view input )
{
	if( m_impl->closed || m_impl->remotePanel ) return std::nullopt;
	const auto id = m_impl->AddTerminal(workingDirectory);
	if( !id ) return std::nullopt;
	// The session is Running once AddTab returns a started tab, and ConPTY
	// keeps typed-ahead input until the shell reads it.
	const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(input.data()), input.size());
	if( m_impl->manager->QueueInput(*id, bytes) != TerminalQueueInputResult::Accepted ) return std::nullopt;
	return id;
}

std::optional<TerminalInputTarget> CTerminalTool::RunInFirstPromptTerminalOrAdd(
	std::wstring_view workingDirectory, std::string_view input )
{
	if( m_impl->closed || m_impl->remotePanel ) return std::nullopt;
	const std::wstring directory = workingDirectory.empty()
		? m_impl->workingDirectory : std::wstring(workingDirectory);
	// A job observation is bounded by the tab count. Like AgentPresence(true),
	// the caller is not notified of what the refresh finds.
	static_cast<void>(m_impl->ReconcileAgentPresence(true));
	auto tabs = m_impl->OrderedListTabs();
	std::stable_partition(tabs.begin(), tabs.end(), [](const TerminalTabSnapshot& tab) { return tab.Active(); });
	const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(input.data()), input.size());
	for( const auto& tab : tabs ) {
		if( !IsTerminalAtFirstPrompt(tab, directory) || m_impl->agentPresence.Presence(tab.Id()) ) continue;
		if( m_impl->manager->QueueInput(tab.Id(), bytes) == TerminalQueueInputResult::Accepted ) {
			return TerminalInputTarget{ tab.Id(), true };
		}
	}
	const auto id = AddTerminalWithInput(directory, input);
	if( !id ) return std::nullopt;
	return TerminalInputTarget{ *id, false };
}

TerminalGroupLayoutSnapshot CTerminalTool::GroupLayoutSnapshot() const
{
	if( m_impl->remotePanel ) return {};
	return m_impl->GroupLayoutSnapshot();
}

TerminalRestoreResult CTerminalTool::RestoreTerminalGroupLayout(
	std::vector<TerminalRestoreGroup> groups,
	std::optional<std::pair<std::size_t, std::size_t>> activeLeaf )
{
	if( m_impl->remotePanel ) return {};
	// Keep an immutable, owned snapshot across callbacks during restoration.
	const auto snapshot = std::move(groups);
	return m_impl->RestoreTerminalGroupLayout(snapshot, activeLeaf);
}

void CTerminalTool::SetShortcutPreset( TerminalShortcutPreset preset )
{
	m_impl->ApplyShortcutPreset(preset, false);
}

void CTerminalTool::SetTabPresentationSettings( TerminalTabPresentationSettings settings )
{
	if( m_impl->closed ) return;
	m_impl->SetTabPresentationSettings(std::move(settings));
}

void CTerminalTool::SetScrollbackLimit( std::size_t lines )
{
	if( m_impl->closed ) return;
	m_impl->SetScrollbackLimit(lines);
}

std::size_t CTerminalTool::ScrollbackLimit() const noexcept
{
	return m_impl && !m_impl->closed ? m_impl->manager->ScrollbackLimit() : 0;
}

TerminalShortcutPreset CTerminalTool::ShortcutPreset() const noexcept
{
	return m_impl->shortcutPreset;
}

void CTerminalTool::SetShortcutPresetSink( std::function<void(TerminalShortcutPreset)> sink )
{
	m_impl->shortcutPresetSink = std::move(sink);
}

bool CTerminalTool::DispatchShortcutPresetKey( const TerminalPresetKey& key )
{
	if( m_impl->closed ) return false;
	return m_impl->DispatchShortcutPresetKey(key);
}

void CTerminalTool::RedetectPowerShell()
{
	if( !m_impl->closed && !m_impl->remotePanel && m_impl->profileService ) {
		m_impl->profileService->Redetect();
	}
}

bool CTerminalTool::SelectTerminal( std::uint64_t tabId )
{
	return !m_impl->closed && m_impl->SelectTerminal(tabId);
}

bool CTerminalTool::RestartTerminal( std::uint64_t tabId )
{
	return !m_impl->closed && m_impl->RestartTerminal(tabId);
}

bool CTerminalTool::DeleteTerminal( std::uint64_t tabId )
{
	return !m_impl->closed && m_impl->DeleteTerminal(tabId);
}

bool CTerminalTool::SplitTerminalRight()
{
	return !m_impl->closed && m_impl->SplitTerminalRight();
}

bool CTerminalTool::SplitTerminalDown()
{
	return !m_impl->closed && m_impl->SplitTerminalDown();
}

bool CTerminalTool::CloseTerminalSplit()
{
	return !m_impl->closed && m_impl->CloseTerminalSplit();
}

bool CTerminalTool::UnsplitTerminal( std::optional<std::uint64_t> tabId )
{
	return !m_impl->closed && m_impl->UnsplitTerminal(tabId);
}

std::vector<std::uint64_t> CTerminalTool::JoinCandidates() const
{
	return m_impl->closed ? std::vector<std::uint64_t>{} : m_impl->JoinCandidates();
}

bool CTerminalTool::JoinTerminals( std::uint64_t pickedTabId )
{
	return !m_impl->closed && m_impl->JoinTerminals(pickedTabId);
}

bool CTerminalTool::HasTerminalSplit() const noexcept
{
	return !m_impl->closed && m_impl->HasTerminalSplit();
}

TerminalPaneOrientation CTerminalTool::ActivePaneOrientation() const noexcept
{
	if( m_impl->closed ) return TerminalPaneOrientation::Horizontal;
	const auto* group = m_impl->groupLayout.ActiveGroup();
	if( !group ) return TerminalPaneOrientation::Horizontal;
	return m_impl->groupLayout.PaneOrientationForTab(*m_impl->groupLayout.ActiveGroupIndex(),
		m_impl->manager->ActiveTabId().value_or(group->tabIds.empty() ? 0 : group->tabIds.front()));
}

std::vector<TerminalTabSnapshot> CTerminalTool::Tabs() const
{
	return m_impl->manager->Snapshot();
}

std::vector<TerminalListRow> CTerminalTool::TerminalListRows() const
{
	return m_impl->closed ? std::vector<TerminalListRow>{} : m_impl->TerminalListRows();
}

std::vector<TerminalAgentPresenceRecord> CTerminalTool::AgentPresence( bool refresh )
{
	std::vector<TerminalAgentPresenceRecord> result;
	if( m_impl->closed ) return result;
	// The caller asked for current data and receives it, so a refresh-driven
	// change is not echoed back through the sink.
	if( refresh ) static_cast<void>(m_impl->ReconcileAgentPresence(true));
	const auto tabs = m_impl->OrderedListTabs();
	const auto projection = m_impl->manager->ProjectionSnapshot();
	for( const auto& tab : tabs ) {
		const auto kind = m_impl->agentPresence.Presence(tab.Id());
		if( !kind ) continue;
		const auto record = std::find_if(projection.begin(), projection.end(),
			[&tab](const TerminalTabProjectionRecord& value) { return value.TabId() == tab.Id(); });
		if( record == projection.end() ) continue;
		result.push_back({ tab.Id(), record->InstanceId(), *kind,
			m_impl->agentPresence.SessionTitle(tab.Id()),
			m_impl->agentPresence.StartedUnixSeconds(tab.Id()).value_or(0) });
	}
	return result;
}

std::vector<TerminalBackendJobProcess> CTerminalTool::AgentProcesses( std::uint64_t tabId ) const
{
	return m_impl->closed ? std::vector<TerminalBackendJobProcess>{} : m_impl->agentPresence.AgentProcesses(tabId);
}

void CTerminalTool::SetAgentPresenceSink( std::function<void()> sink )
{
	if( m_impl->closed ) return;
	m_impl->agentPresenceSink = std::move(sink);
}

std::optional<std::uint64_t> CTerminalTool::ActiveTerminalId() const noexcept
{
	return m_impl->manager->ActiveTabId();
}

std::wstring CTerminalTool::ActiveTerminalTitle() const
{
	return m_impl->closed ? std::wstring{} : m_impl->ActiveTerminalTitle();
}

std::size_t CTerminalTool::TabCount() const noexcept
{
	return m_impl->manager->TabCount();
}

std::size_t CTerminalTool::VisiblePaneCount() const noexcept
{
	return m_impl->closed ? 0 : m_impl->panes.size();
}

CTerminalWnd* CTerminalTool::RendererForTab( std::uint64_t tabId ) const noexcept
{
	if( m_impl->closed ) return nullptr;
	const auto* pane = m_impl->FindPane(tabId);
	return pane ? pane->window.get() : nullptr;
}

bool CTerminalTool::HasTerminalTabsList() const noexcept
{
	return !m_impl->closed && !IsEmptyRect(m_impl->paneLayout.TabsBounds());
}

RECT CTerminalTool::TerminalTabsBounds() const noexcept
{
	return m_impl->closed ? RECT{} : m_impl->paneLayout.TabsBounds();
}

bool CTerminalTool::HasStartedAnySession() const noexcept
{
	return m_impl->manager->HasStartedAnySession();
}

bool CTerminalTool::HasCreatedRenderer() const noexcept
{
	return !m_impl->panes.empty();
}

std::vector<TerminalTabProjectionRecord> CTerminalTool::TerminalProjectionSnapshot() const
{
	if( m_impl->remotePanel ) return {};
	return m_impl->manager->ProjectionSnapshot();
}

std::size_t CTerminalTool::WorkspaceRegistryEntryCount() const noexcept
{
	return m_impl && !m_impl->closed ? m_impl->workspaceRegistry.size() : 0;
}

bool CTerminalTool::HasWorkspaceProjection( std::wstring_view workspaceIdentityKey ) const noexcept
{
	if( !m_impl || m_impl->closed ) return false;
	return std::any_of(m_impl->workspaceRegistry.begin(), m_impl->workspaceRegistry.end(),
		[workspaceIdentityKey](const auto& entry) {
			return std::wstring_view(entry.first) == workspaceIdentityKey;
		});
}

void CTerminalTool::DiscardWorkspaceProjection( std::wstring_view workspaceIdentityKey ) noexcept
{
	if( !m_impl || m_impl->closed || workspaceIdentityKey.empty()
		|| workspaceIdentityKey == m_impl->currentWorkspaceIdentityKey ) return;
	const auto found = m_impl->workspaceRegistry.find(std::wstring(workspaceIdentityKey));
	if( found == m_impl->workspaceRegistry.end()
		|| !found->second.tabs.Tabs().empty() || found->second.groupLayout.GroupCount() != 0 ) return;
	m_impl->workspaceRegistry.erase(found);
}

cxx::WindowMessage::Handle CTerminalTool::GetHwnd() const noexcept
{
	return m_impl->window;
}

bool CTerminalTool::IsTerminalInstanceMessage( const MSG& message ) const noexcept
{
	return m_impl && m_impl->IsPaneMessage(message);
}

LRESULT CALLBACK CTerminalTool::WindowProc( cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam )
{
	if( message == WM_NCCREATE ) {
		const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
		auto* impl = static_cast<Impl*>(create->lpCreateParams);
		if( impl ) {
			impl->window = window;
			::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(impl));
		}
	}
	auto* impl = reinterpret_cast<Impl*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
	if( impl ) {
		if( message == WM_NCDESTROY ) {
			impl->gate->Detach(window);
			impl->transferTimer.Stop();
			impl->dropHoverTimer.Stop();
			impl->dragScrollTimer.Stop();
			impl->window = nullptr;
			::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
			return ::DefWindowProcW(window, message, wParam, lParam);
		}
		return impl->HandleMessage(message, wParam, lParam);
	}
	return ::DefWindowProcW(window, message, wParam, lParam);
}

} // namespace terminal
