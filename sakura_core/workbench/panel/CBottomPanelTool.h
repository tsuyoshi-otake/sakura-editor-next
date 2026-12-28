/*! @file
	@brief Bottom panel view containers and native page projections
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "cxx/WindowMessage.hpp"
#include "terminal/presentation/CTerminalTool.h"
#include "theme/CThemeService.h"
#include "workbench/IWorkbenchTool.h"
#include "workbench/layout/WorkbenchIds.h"
#include "workbench/win32/ProblemsOutputPanelProjection.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace debug::window { class DebugWorkbenchTool; }
namespace workbench::ports { class CPortsTool; }
namespace workbench::viewcontainer {
class IViewContainerPageHostService;
}

namespace workbench::panel {

//! Non-owning shorthand for the repository's single canonical VS Code
//! ViewContainer-ID authority. In particular, upstream Terminal is `terminal`;
//! the Panel must not invent a physical-Part-qualified replacement ID.
namespace containerIds = layout::ids::viewContainer;

enum class EBottomPanelContainerSupport : std::uint8_t {
	Supported,
	Unsupported,
	Invalid,
};

//! Optional pages require their native projection and, for Ports, a live
//! remote authority. Unknown IDs must not be treated as Terminal.
[[nodiscard]] constexpr EBottomPanelContainerSupport ClassifyBottomPanelContainer(
	const std::string_view containerId, bool hasConsole = false, bool hasPorts = false) noexcept
{
	if (containerId == containerIds::Problems || containerId == containerIds::Output
		|| containerId == containerIds::Terminal || (hasConsole && containerId == containerIds::DebugConsole)
		|| (hasPorts && containerId == containerIds::Ports)) {
		return EBottomPanelContainerSupport::Supported;
	}
	if (containerId == containerIds::Ports || containerId == containerIds::DebugConsole) {
		return EBottomPanelContainerSupport::Unsupported;
	}
	return EBottomPanelContainerSupport::Invalid;
}

//! Compatibility values are independent of visual order.
enum class BottomPanelTab { Problems, Output, Terminal, DebugConsole, Ports };

//! Typed I06 seam for moving the selected page into or out of the physical
//! Panel host. Neither transition owns the page model or TerminalInstance.
enum class EBottomPanelPageAttachStatus : std::uint8_t {
	Attached,
	AlreadyAttached,
	Failed,
	Closed,
};

enum class EBottomPanelPageDetachStatus : std::uint8_t {
	Detached,
	AlreadyDetached,
	Failed,
	Closed,
};

struct BottomPanelVerticalLayout final {
	const int headerHeight = 0;
	const int contentTop = 0;
	const int contentHeight = 0;
	const int outputSelectorHeight = 0;
};

struct BottomPanelPageLayout final {
	//! Wrapper coordinates are relative to the physical Panel host.
	const RECT wrapperBounds{};
	//! Page-content coordinates are relative to the reparented wrapper.
	const RECT contentBounds{};
};

//! Normalizes the panel's vertical geometry before it reaches child HWNDs.
//! During live resize the Panel can be shorter than its preferred header; no
//! child may receive an inverted rectangle or start below the client bottom.
[[nodiscard]] constexpr BottomPanelVerticalLayout CalculateBottomPanelVerticalLayout(
	int availableHeight, int preferredHeaderHeight, int preferredOutputSelectorHeight) noexcept
{
	availableHeight = (std::max)(0, availableHeight);
	preferredHeaderHeight = (std::max)(0, preferredHeaderHeight);
	preferredOutputSelectorHeight = (std::max)(0, preferredOutputSelectorHeight);
	const int headerHeight = (std::min)(availableHeight, preferredHeaderHeight);
	const int contentHeight = availableHeight - headerHeight;
	return {
		headerHeight,
		headerHeight,
		contentHeight,
		(std::min)(contentHeight, preferredOutputSelectorHeight),
	};
}

[[nodiscard]] constexpr BottomPanelPageLayout CalculateBottomPanelPageLayout(
	int availableWidth, const BottomPanelVerticalLayout& vertical) noexcept
{
	availableWidth = (std::max)(0, availableWidth);
	return {
		.wrapperBounds = { 0, vertical.contentTop, availableWidth,
			vertical.contentTop + vertical.contentHeight },
		.contentBounds = { 0, 0, availableWidth, vertical.contentHeight },
	};
}

//! Device-pixel metrics of the Output view title (#422). Upstream sizes the
//! title filter with `.panel > .title .viewpane-filter-container`: 150-200px,
//! 400px while focused, `margin-right: 10px`.
struct OutputViewTitleMetrics final {
	const int actionWidth = 0;
	const int actionCount = 0;
	const int selectorWidth = 0;
	const int selectorGap = 0;
	const int filterMinimumWidth = 0;
	const int filterMaximumWidth = 0;
	const int filterMargin = 0;
};

//! Horizontal placement inside the view-title region; a zero width hides the
//! control.
struct OutputViewTitleLayout final {
	const int filterLeft = 0;
	const int filterWidth = 0;
	const int selectorLeft = 0;
	const int selectorWidth = 0;
	const int actionsLeft = 0;
};

//! The width the title needs for every control at its preferred size.
[[nodiscard]] constexpr int OutputViewTitlePreferredWidth(const OutputViewTitleMetrics& metrics, bool filterInHeader) noexcept
{
	return metrics.actionWidth * metrics.actionCount + metrics.selectorGap + metrics.selectorWidth
		+ (filterInHeader ? metrics.filterMargin + metrics.filterMaximumWidth : 0);
}

//! Right-aligned in upstream's ViewTitle order: the filter widget first
//! (FilterViewPane unshifts it before the menu actions), then Switch Output
//! (order 1), then the actions. The selector keeps at most half of what the
//! actions leave when sharing the title, or up to its full width when the
//! filter moves to the body. Zero filter width signals the need for a body row.
[[nodiscard]] constexpr OutputViewTitleLayout CalculateOutputViewTitleLayout(
	int left, int right, const OutputViewTitleMetrics& metrics, bool filterInHeader) noexcept
{
	right = (std::max)(left, right);
	const int actionsLeft = (std::max)(left, right - metrics.actionWidth * metrics.actionCount);
	const int selectorRight = (std::max)(left, actionsLeft - metrics.selectorGap);
	const int selectorWidth = (std::max)(0, (std::min)(metrics.selectorWidth,
		(selectorRight - left) / (filterInHeader ? 2 : 1)));
	const int selectorLeft = selectorRight - selectorWidth;
	if (filterInHeader) {
		const int filterRight = selectorLeft - metrics.filterMargin;
		const int available = filterRight - left;
		if (available >= metrics.filterMinimumWidth && available > 0) {
			const int width = (std::min)(available, metrics.filterMaximumWidth);
			return { filterRight - width, width, selectorLeft, selectorWidth, actionsLeft };
		}
	}
	return { 0, 0, selectorLeft, selectorWidth, actionsLeft };
}

class CBottomPanelTool final : public IWorkbenchTool {
public:
	using ProblemActivationCallback = std::function<void(const win32::ProblemsPanelEntry&)>;
	//! Commits a user-originated Output channel selection to the owning model.
	using OutputChannelSelectionCallback = std::function<bool(const std::string& channelId)>;
	//! Routes a user-originated Output view-title action to the stable command
	//! owner. The callback executes the registered command and reports its
	//! terminal success; the view never executes service mutations itself.
	using OutputViewCommandCallback = std::function<bool(std::string_view commandId)>;
	//! Commits a user-originated ViewContainer selection to the owning model.
	//! The callback receives one canonical ID and is never called by Apply.
	using ContainerSelectionCallback = std::function<bool(std::string_view containerId)>;
	//! I06 compatibility conversion for the current CEditWnd composition. New
	//! callers use ContainerSelectionCallback and stable IDs.
	using TabSelectionCallback = std::function<bool(BottomPanelTab tab)>;

	//! Common actions owned by the physical VS Code Panel Part, not by a panel view.
	struct PanelActions {
		std::function<void()> closePanel;
		std::function<void()> toggleMaximize;
		std::function<bool()> isMaximized;
	};

	//! Standalone panels own just their terminal. Workbench composition supplies
	//! the retained page host explicitly for cross-container attachment.
	explicit CBottomPanelTool(terminal::TerminalTabManagerDependencies terminalDependencies = {});
	CBottomPanelTool(terminal::TerminalTabManagerDependencies terminalDependencies,
		std::shared_ptr<viewcontainer::IViewContainerPageHostService> sharedPages);
	~CBottomPanelTool() override;
	CBottomPanelTool(const CBottomPanelTool&) = delete;
	CBottomPanelTool& operator=(const CBottomPanelTool&) = delete;

	bool Create(cxx::WindowMessage::Handle parent) override;
	void Layout(const RECT& contentRect, unsigned int dpi) override;
	void Activate() override;
	void Deactivate() override;
	bool PreTranslateMessage(MSG& message) override;
	void Close() override;

	[[nodiscard]] terminal::CTerminalTool* Terminal() noexcept;
	//! Borrowed until Close. Set before Create. The caller retains each
	//! service and pumps it independently of the selected or visible page.
	void SetAuxiliaryTools(debug::window::DebugWorkbenchTool* console, ports::CPortsTool* portsTool);
	//! The layout owner commits any replacement selection on disconnect.
	void SetPortsAvailable(bool available);
	void SetPalette(const theme::ThemePalette& palette);
	//! Applies an already-committed value projection without querying any producer or callback.
	void SetProblemsSnapshot(win32::ProblemsPanelSnapshot snapshot);
	//! The canonical URI of the active editor's document, used by `problems.autoReveal`
	//! and the Show Active File Only filter. Empty means no file-backed editor.
	void SetProblemsActiveDocument(std::optional<std::wstring> resourceUri);
	//! `problems.autoReveal`. Applied to later reveals; true reveals the resource row.
	void SetProblemsAutoReveal(bool enabled);
	//! Runs one registered Problems-view command (`problems.action.*` or the
	//! `workbench.actions.*.workbench.panel.markers.view.*` actions). False marks
	//! a command whose upstream service does not exist in this fork.
	[[nodiscard]] bool ExecuteProblemsViewCommand(std::string_view commandId) noexcept;
	//! Applies an already-committed value projection without querying any producer or callback.
	void SetOutputSnapshot(win32::OutputPanelSnapshot snapshot);
	//! Runs one registered Output-view command (`workbench.output.action.*`,
	//! `workbench.actions.*.workbench.panel.output.*`). Commands the Output
	//! service or file routes own (clear, open-in-editor, save-as, channel pick)
	//! return false here so the host executor answers its own typed terminal.
	[[nodiscard]] bool ExecuteOutputViewCommand(std::string_view commandId) noexcept;
	//! `output.smartScroll.enabled` (upstream default true). Clicking a non-last
	//! line locks auto-scrolling only while this is set.
	void SetOutputSmartScroll(bool enabled);
	void SetProblemActivationCallback(ProblemActivationCallback callback);
	void SetOutputChannelSelectionCallback(OutputChannelSelectionCallback callback);
	void SetOutputViewCommandCallback(OutputViewCommandCallback callback);
	void SetContainerSelectionCallback(ContainerSelectionCallback callback);
	void SetTabSelectionCallback(TabSelectionCallback callback);
	//! Sets the common Panel Part chrome actions. The callbacks are invoked only for
	//! user input; committed visibility/extent state still arrives through the model.
	void SetPanelActions(PanelActions actions);
	void Refresh();
	//! Refreshes localized panel chrome without replacing committed snapshots.
	void RefreshStrings();
	//! Applies already-committed model state. This never calls the selection callback.
	[[nodiscard]] bool ApplyActiveContainer(std::string_view containerId);
	//! Capability is derived from either a specialized Panel adapter or a registered
	//! retained page descriptor that explicitly includes the Panel location.
	[[nodiscard]] bool SupportsContainer(std::string_view containerId) const noexcept;
	//! Sends one user request to the stable-ID owner. Apply, attachment, activation,
	//! and focus remain separate even when the callback accepts the request.
	[[nodiscard]] bool RequestContainerSelection(std::string_view containerId) noexcept;
	[[nodiscard]] std::string_view ActiveContainerId() const noexcept;
	//! Attaches/detaches only the selected page projection. These operations never
	//! stop a service, close a terminal session, or change selection/focus.
	[[nodiscard]] EBottomPanelPageAttachStatus AttachActivePage() noexcept;
	[[nodiscard]] EBottomPanelPageDetachStatus DetachActivePage() noexcept;
	[[nodiscard]] std::optional<std::string_view> AttachedContainerId() const noexcept;
	//! Compatibility conversions retained until CEditWnd migrates in I06.
	void SetActiveTab(BottomPanelTab tab);
	//! Sends a user request to the owner. With a callback installed, native state is
	//! changed only when the next committed model snapshot is projected back.
	[[nodiscard]] bool RequestTabSelection(BottomPanelTab tab) noexcept;
	void ShowProblems();
	void ShowOutput();
	[[nodiscard]] BottomPanelTab ActiveTab() const noexcept;
	//! Sends a user selection request to the owner. With a callback installed, the
	//! cached/native channel selection waits for the committed output snapshot.
	[[nodiscard]] bool RequestOutputChannelSelection(const std::string& channelId) noexcept;
	//! The panel's cached selection; it follows an accepted activeChannelId when available.
	[[nodiscard]] std::optional<std::string> SelectedOutputChannelId() const;

	static LRESULT CALLBACK WindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace workbench::panel
