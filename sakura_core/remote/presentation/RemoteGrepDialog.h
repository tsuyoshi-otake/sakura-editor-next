/*! @file
 * @brief Grep conditions for one explicitly connected Linux workspace.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "charset/charset.h"
#include "cxx/WindowMessage.hpp"
#include "remote/session/RemoteSession.h"
#include "workbench/search/SearchModel.h"

#include <optional>
#include <string>
#include <string_view>

namespace remote::window {

//! Borrow the dialog fields only until Query has copied them. Linux scope is
//! independent of Win32 paths, current directory, and Grep / replace history.
struct RemoteGrepInput final {
	const std::wstring_view text{};
	const std::wstring_view replacement{};
	const std::wstring_view folder{};
	const std::wstring_view files{};
	const std::wstring_view excludeFiles{};
	const std::wstring_view excludeFolders{};
	const ECodeType encoding = CODE_AUTODETECT;
	const bool recursive = true;
	const bool matchCase = false;
	const bool wholeWord = false;
	const bool regex = false;

	[[nodiscard]] std::optional<workbench::search::SearchQuery> Query(
		const RemoteConnectionOptions& connection) const;
};

//! The modal loop may invalidate the connection. The frame must recheck its
//! owner and epoch before submitting the returned query to Search. No writes.
[[nodiscard]] std::optional<workbench::search::SearchQuery> PromptRemoteGrep(
	cxx::WindowMessage::Handle owner, RemoteConnectionOptions connection,
	std::wstring hostLabel, std::wstring initialText, bool replace);

} // namespace remote::window
