/*! @file */
/*
Copyright (C) 2026, Sakura Editor Organization

SPDX-License-Identifier: Zlib
*/
#pragma once

#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include "theme/CThemeService.h"
#include "workbench/IWorkbenchTool.h"
#include "workbench/controls/COverlayScrollbar.h"
#include "workbench/rendering/CGdiBackBuffer.h"

#include <shellapi.h>

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace senp {
class ISenpManagementService;
class ExtensionDescriptor;
class ManagementSnapshot;
}

namespace workbench {
struct SenpWindowExtensionExclusion;
}

namespace workbench::extensions {

//! Native projection of the first-party SENP extensions View. Package validation and
//! activation remain in SENP services; this class owns only cxx::WindowMessage::Handle state.
class CExtensionsWorkbenchTool final : public IWorkbenchTool {
public:
	CExtensionsWorkbenchTool() = default;
	~CExtensionsWorkbenchTool() override;
	CExtensionsWorkbenchTool(const CExtensionsWorkbenchTool&) = delete;
	CExtensionsWorkbenchTool& operator=(const CExtensionsWorkbenchTool&) = delete;

	bool Create(cxx::WindowMessage::Handle parent) override;
	void Layout(const RECT& contentRect, unsigned int dpi) override;
	void Activate() override;
	void Deactivate() override;
	bool PreTranslateMessage(MSG& message) override;
	void Close() override;
	void SetVisible(bool visible) noexcept;
	bool Reparent(cxx::WindowMessage::Handle parent) noexcept;
	void SetPalette(const theme::ThemePalette& palette);
	void SetManagementService(senp::ISenpManagementService* service) noexcept;
	//! Test seam replacing MessageBoxW: hooks can answer programmatically and
	//! simulate a Close() mid-modal to prove post-modal re-validation. An empty
	//! hook keeps the real modal.
	void SetMessageBoxHook(
		std::function<int(cxx::WindowMessage::Handle, const std::wstring&, const std::wstring&, UINT)> hook) noexcept
	{
		m_messageBox = std::move(hook);
	}
	//! Every modal call goes through this so the hook can replace MessageBoxW
	//! and so post-modal re-validation has one choke point.
	int ShowModalMessageBox(const std::wstring& message, const std::wstring& title, UINT flags);
	//! The window's package composition reports which snapshot packages it
	//! excluded and why; the row paints that reason instead of a bare state.
	void SetExtensionExclusionQuery(
		std::function<std::optional<workbench::SenpWindowExtensionExclusion>(std::wstring_view)> query);
	//! The window's extension-host runtime reports its own diagnostic (a
	//! repeatedly crashed, retired identity). It joins the management
	//! diagnostic on the same banner the View already paints.
	void SetRuntimeDiagnosticQuery(std::function<std::wstring()> query);
	//! The status a row shows: the invalid-listing marker, then this window's
	//! exclusion, then an incompatible runtime, then the install/enable state.
	[[nodiscard]] static std::wstring ComposeExtensionRowStatus(
		const senp::ExtensionDescriptor& extension,
		const workbench::SenpWindowExtensionExclusion* exclusion);
	//! Notifies the owning editor after a successful package-state transition so
	//! its asynchronous decoration cache is requested again on the next paint.
	void SetExtensionsChangedCallback(std::function<void()> callback);
	void Refresh();
	void RefreshStrings();
	//! Invokes the package-install command contributed to the Extensions
	//! ViewContainer title. The list surface never owns this action's placement.
	void InstallDeveloperPackage();
	[[nodiscard]] bool CanInstallDeveloperPackage() const noexcept { return m_service != nullptr; }

	[[nodiscard]] cxx::WindowMessage::Handle GetHwnd() const noexcept { return m_window.get(); }

	//! Row-action kinds: Install/Uninstall on built-ins; Enable/Disable plus
	//! Uninstall on installed non-built-ins; Uninstall only on invalid rows.
	enum class ERowAction {
		Install,
		Uninstall,
		Enable,
		Disable,
	};
	//! Which service operation a row action invokes: built-ins keep the
	//! tombstone flow, packages use the plain state removal, invalid rows are
	//! removed by their state file name.
	enum class ERowTarget {
		BuiltIn,
		Package,
		Invalid,
	};

private:
	class ExtensionRow final {
		friend class CExtensionsWorkbenchTool;
	public:
		ExtensionRow(std::wstring title, std::wstring detail, std::wstring author,
			std::wstring statusText, bool disabled)
			: name(std::move(title)), description(std::move(detail)), publisher(std::move(author)),
			  status(std::move(statusText)), deEmphasized(disabled) {}
	private:
		std::wstring name{};
		std::wstring description{};
		std::wstring publisher{};
		std::wstring status{};
		bool deEmphasized{};
	};
	// A modal or a service callback may rebuild the rows or close the view.
	// The request owns the identity and never retains the button's window.
	struct RowCommand final {
		const std::wstring extensionId;
		const std::wstring stateName;
		const ERowAction action;
		const ERowTarget target;

		RowCommand(const std::wstring& id, const std::wstring& stateFile,
			ERowAction requestedAction, ERowTarget requestedTarget)
			: extensionId(id), stateName(stateFile), action(requestedAction), target(requestedTarget) {}
	};
	class ActionButtonState final {
		friend class CExtensionsWorkbenchTool;
		[[nodiscard]] RowCommand Command() const { return { extensionId, stateName, action, target }; }
		cxx::WindowMessage::Handle window = nullptr;
		std::wstring extensionId;
		//! The `profiles/` state file name for Invalid targets (`<id>.json` is
		//! derived for Package targets).
		std::wstring stateName;
		std::wstring label{};
		RECT bounds{};
		int preferredWidth{};
		std::size_t rowIndex = 0;
		ERowAction action = ERowAction::Install;
		ERowTarget target = ERowTarget::BuiltIn;
		bool visible{};
		bool hovered = false;
		bool trackingMouse = false;
	};
	enum class EDeveloperPackageInstallResult {
		Succeeded,
		Cancelled,
		Failed,
	};
	static LRESULT CALLBACK WindowProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);
	static LRESULT CALLBACK ActionButtonSubclassProc(cxx::WindowMessage::Handle window, UINT message, cxx::WindowMessage::Word wParam,
		cxx::WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR data);
	LRESULT HandleMessage(const MSG& event);
	void ApplyLayout();
	void RecreateDerivedFonts();
	void ReleaseDerivedFonts() noexcept;
	void Paint(HDC dc, bool screen);
	void ComposeViewport(HDC dc, const RECT& client) const;
	void PaintExtensionRow(HDC dc, const RECT& bounds,
		const ExtensionRow& row, LONG metadataRight) const;
	void PaintActionButton(HDC dc, const ActionButtonState& button) const;
	void SyncActionButtons(const senp::ManagementSnapshot& snapshot);
	void MeasureActionButtons();
	void LayoutActionButtons();
	void DestroyActionButtons() noexcept;
	void InstallBuiltIn(std::wstring_view extensionId);
	void UninstallBuiltIn(std::wstring_view extensionId);
	void SetPackageEnabled(std::wstring_view extensionId, bool enabled);
	void UninstallPackage(const RowCommand& row);
	//! The service/window pair a modal may have torn down while pumping
	//! messages. Any path that continues after a ShowModalMessageBox return
	//! checks it again before touching the service.
	[[nodiscard]] bool IsUsable() const noexcept
	{
		return m_service != nullptr && m_window != nullptr && ::IsWindow(m_window) != FALSE;
	}
	//! The row actions a descriptor gets (VS Code parity): built-ins keep
	//! Install/Uninstall; installed non-built-ins get Enable/Disable plus
	//! Uninstall; invalid rows get only Uninstall by state name, and nothing
	//! when they name no state file.
	[[nodiscard]] static std::vector<std::pair<ERowAction, ERowTarget>> RowActions(
		const senp::ExtensionDescriptor& extension);
	[[nodiscard]] EDeveloperPackageInstallResult InstallDeveloperPackagePath(
		std::wstring_view packagePath);
	void HandleDroppedFiles(HDROP drop) noexcept;
	[[nodiscard]] ActionButtonState* FindActionButton(cxx::WindowMessage::Handle window) noexcept;
	//! The banner's text: the management diagnostic first, then the runtime
	//! one; the single strip clips whatever will not fit.
	[[nodiscard]] std::wstring ComposeDiagnosticText(const std::wstring& management) const;
	void ScrollTo(int offset);
	void UpdateScrollBar(int viewportHeight);
	void UpdateContentMetrics();
	[[nodiscard]] int DiagnosticHeight() const noexcept;

	cxx::ResourceHolder<&::DestroyWindow> m_window;
	RECT m_bounds{};
	unsigned int m_dpi = 96;
	theme::ThemePalette m_palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	theme::CThemeFont m_font;
	theme::CThemeFont m_footerFont;
	HFONT m_extensionIconFont = nullptr;
	controls::COverlayScrollbar m_scrollbar;
	rendering::CGdiBackBuffer m_viewportBuffer;
	std::wstring m_diagnostic;
	std::wstring m_emptyMessage;
	std::vector<ExtensionRow> m_rows;
	std::vector<ActionButtonState> m_actionButtons;
	senp::ISenpManagementService* m_service = nullptr;
	std::function<std::optional<workbench::SenpWindowExtensionExclusion>(std::wstring_view)> m_exclusionQuery;
	std::function<std::wstring()> m_runtimeDiagnosticQuery;
	std::function<void()> m_extensionsChanged;
	std::function<int(cxx::WindowMessage::Handle, const std::wstring&, const std::wstring&, UINT)> m_messageBox;
	int m_scrollOffset = 0;
	int m_contentHeight = 0;
	bool m_active = false;
	bool m_visible = true;
};

} // namespace workbench::extensions
