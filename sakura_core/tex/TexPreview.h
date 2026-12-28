/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <windows.h>
#include "cxx/WindowMessage.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tex {

class PreviewWindow;
enum class PreviewResult { Started, Busy, Failed };

//! One modeless preview per editor. The worker has no reference to the
//! editor, its HWND, a remote session or its source buffer.
[[nodiscard]] PreviewResult PreviewLocal(std::shared_ptr<PreviewWindow>& window,
	cxx::WindowMessage::Handle parent, std::wstring source, bool build);
[[nodiscard]] PreviewResult PreviewRemote(std::shared_ptr<PreviewWindow>& window,
	cxx::WindowMessage::Handle parent, const std::wstring& resourceUri, std::vector<std::uint8_t> bytes);

} // namespace tex
