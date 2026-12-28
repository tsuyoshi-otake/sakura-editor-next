/*! @file
 * @brief Explicit WSL or SSH connection and Linux folder selection.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/session/RemoteSession.h"
#include "cxx/WindowMessage.hpp"

#include <Windows.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace remote::window {

//! Only one bounded page is retained. The cursor and the absolute Linux
//! directory it belongs to always advance together.
class RemoteDirectoryPage final {
public:
	static constexpr std::size_t Limit = 128;
	[[nodiscard]] static std::optional<RemoteDirectoryPage> Decode(std::wstring folder, const RemoteObject& reply);
	[[nodiscard]] static std::optional<std::wstring> Parent(std::wstring_view folder);
	[[nodiscard]] const std::wstring& Folder() const noexcept { return m_folder; }
	[[nodiscard]] const std::vector<std::wstring>& Names() const noexcept { return m_names; }
	[[nodiscard]] const std::wstring& NextCursor() const noexcept { return m_cursor; }
	[[nodiscard]] bool HasUnsupportedNames() const noexcept { return m_unsupported; }
	[[nodiscard]] std::optional<std::wstring> Child(std::size_t index) const;

private:
	std::wstring m_folder;
	std::vector<std::wstring> m_names;
	std::wstring m_cursor;
	bool m_unsupported = false;
};

class RemoteConnectionDialog final {
public:
	//! Use a fresh candidate session, separate from the current workspace.
	//! While the dialog owns Poll the caller must not dispatch this session.
	//! Only explicit Open with a confirmed ready workspace returns true.
	[[nodiscard]] static bool DoModal(cxx::WindowMessage::Handle owner, RemoteSession& session,
		const RemoteConnectionOptions initial = {}, bool lockTarget = false);
};

} // namespace remote::window
