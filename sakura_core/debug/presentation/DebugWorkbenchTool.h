/*! @file
 * @brief Run and Debug and Debug Console projections of the host's local DAP service.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "debug/launch/LaunchConfigurationCatalog.h"
#include "cxx/WindowMessage.hpp"
#include "theme/CThemeService.h"
#include "workbench/IWorkbenchTool.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace debug::runtime { class LocalDebugService; }

namespace debug::window {

enum class DebugSurface { RunAndDebug, Console };

//! Resolved by the window owner. The choice is scoped to a single workspace
//! folder. An unavailable source supplies a diagnostic and no configurations.
struct DebugLaunchContext {
	std::vector<launch::LaunchConfiguration> configurations{};
	std::wstring workspaceFolder{};
	std::wstring activeFile{};
	int line{};
	std::wstring diagnostic{};
};

//! Both tools borrow the same service. The host continues Poll while hidden,
//! calls Refresh on change, and outlives the native projections.
class DebugWorkbenchTool final : public workbench::IWorkbenchTool {
public:
	using LaunchSource = std::function<DebugLaunchContext()>;
	using OpenLocation = std::function<void(std::wstring_view, int)>;

	DebugWorkbenchTool(runtime::LocalDebugService& service, DebugSurface surface);
	~DebugWorkbenchTool() override;
	DebugWorkbenchTool(const DebugWorkbenchTool&) = delete;
	DebugWorkbenchTool& operator=(const DebugWorkbenchTool&) = delete;

	bool Create(cxx::WindowMessage::Handle parent) override;
	void Layout(const RECT& contentRect, unsigned int dpi) override;
	void Activate() override;
	void Deactivate() override;
	bool PreTranslateMessage(MSG& message) override;
	void Close() override;

	void SetPalette(const theme::ThemePalette& palette);
	void SetLaunchSource(LaunchSource source);
	void SetOpenLocation(OpenLocation open);
	void SetVisible(bool visible);
	void Refresh();
	void RefreshStrings();
	[[nodiscard]] bool StartSelected();
	[[nodiscard]] bool ToggleBreakpointAtCursor();
	[[nodiscard]] cxx::WindowMessage::Handle GetHwnd() const noexcept;
	[[nodiscard]] cxx::WindowMessage::Handle GetViewHwnd(std::string_view viewId) const noexcept;
	[[nodiscard]] bool OwnsFocus(cxx::WindowMessage::Handle focus) const noexcept;

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace debug::window
