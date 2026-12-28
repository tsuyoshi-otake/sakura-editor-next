/*! @file
 * @brief Open File and Save As within the active Linux workspace.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/files/RemoteFiles.h"
#include "cxx/WindowMessage.hpp"

#include <Windows.h>
#include <optional>
#include <string>
#include <string_view>

namespace remote::window {

//! An Open selection always pins an existing regular file. A missing
//! version must never turn into an unguarded read or a creation request.
struct RemoteOpenFileTarget {
	const std::wstring path;
	const RemoteVersion version;
};

struct RemoteSaveAsTarget {
	std::wstring path{}; // Decoded workspace-relative POSIX path.
	std::optional<RemoteVersion> expected{}; // Empty means create exclusively.
};

//! Both operations must use the same host and its live Linux provider. The
//! caller retains the services and dispatches the session timer while modal.
//! Neither picker performs a write. Recheck the document and binding on return.
struct RemoteFileDialog final {
	const cxx::WindowMessage::Handle owner;
	RemoteSession& session;
	RemoteFiles& files;

	//! Start beside the current file, or at the root. Use the returned version
	//! for the read so a changed file cannot silently replace the selection.
	[[nodiscard]] std::optional<RemoteOpenFileTarget> Open(std::wstring_view currentPath) const;
	[[nodiscard]] std::optional<RemoteSaveAsTarget> SaveAs(std::wstring_view currentPath) const;
};

} // namespace remote::window
