/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "theme/CThemeService.h"
#include "cxx/WindowMessage.hpp"
#include "workbench/IWorkbenchTool.h"
#include "workbench/ports/PortForwardingController.h"

#include <memory>

namespace workbench::ports {

class CPortsTool final : public IWorkbenchTool {
public:
	explicit CPortsTool(PortForwardingController::Factory factory = StartPortTunnel);
	~CPortsTool() override;
	bool Create(cxx::WindowMessage::Handle parent) override;
	void Layout(const RECT& contentRect, unsigned int dpi) override;
	void Activate() override;
	void Deactivate() override;
	bool PreTranslateMessage(MSG& message) override;
	void Close() override;
	void SetPalette(const theme::ThemePalette& palette);
	[[nodiscard]] cxx::WindowMessage::Handle GetHwnd() const noexcept;
	[[nodiscard]] bool SetConnection(PortConnection connection);
	void Disconnect();
	[[nodiscard]] bool IsConnected() const noexcept;
	//! Inspect only an explicitly forwarded TCP loopback port in the live connection.
	[[nodiscard]] std::optional<std::uint16_t> ForwardedLocalPort(std::uint16_t remote) const;
	void Poll();

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace workbench::ports
