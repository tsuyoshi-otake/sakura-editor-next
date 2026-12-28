/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "debug/launch/LaunchConfigurationCatalog.h"

#include <optional>
#include <string>
#include <string_view>

namespace debug::runtime {

struct LocalDebugLaunch {
	std::wstring name{};
	std::string arguments{};
};

//! A failed resolution must never start a process in the editor's directory.
[[nodiscard]] std::optional<LocalDebugLaunch> ResolveLocalDebugLaunch(
	const launch::LaunchConfiguration& input, const std::wstring& folder,
	const std::wstring& file, std::wstring& error);

[[nodiscard]] std::string QuoteDapString(std::wstring_view value);
[[nodiscard]] bool IsLocalSourcePath(std::wstring_view path) noexcept;

} // namespace debug::runtime
