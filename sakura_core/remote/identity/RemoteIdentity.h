/*! @file
 * @brief Logical Linux resource names and explicit project reconnect checks.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/session/RemoteSession.h"
#include <sakura/uri/UriIdentity.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace remote {

//! The same target grammar is used for bootstrap arguments and URI authority.
[[nodiscard]] bool IsValidRemoteTarget(RemoteKind kind, std::wstring_view target) noexcept;

//! Takes decoded POSIX names. Empty selects the workspace itself. No I/O.
//! Use ToString() for exact spelling; generic URI comparison folds authority
//! and drive-like prefixes. A URI alone proves neither identity nor access.
[[nodiscard]] std::optional<platform::uri::Uri> RemoteFileUri(
	const RemoteConnectionOptions& options, std::wstring_view workspaceRelativePath = {});

//! Reverse a canonical RemoteFileUri for a child of this exact workspace.
//! Returns a decoded POSIX path. The caller still owns session and access checks.
[[nodiscard]] std::optional<std::wstring> RemoteWorkspaceRelativePath(
	const RemoteConnectionOptions& options, std::wstring_view resourceUri);

//! Durable binding evidence only. Never persist version tokens or session IDs.
struct RemoteProjectIdentity {
	RemoteConnectionOptions options{};
	std::wstring uri{};
	std::wstring user{};
	std::uint32_t uid{};
	std::wstring machineId{};
	std::uint64_t device{};
	std::uint64_t inode{};

};

[[nodiscard]] bool operator==(const RemoteProjectIdentity& left, const RemoteProjectIdentity& right) noexcept;

//! No identity until Ready with stable machine, account and root evidence.
[[nodiscard]] std::optional<RemoteProjectIdentity> BuildRemoteProjectIdentity(
	const RemoteSessionSnapshot& snapshot);

//! Validate persisted evidence without opening a session. Only a successful
//! MatchesRemoteReconnect can confirm that it still identifies the target.
[[nodiscard]] std::optional<RemoteProjectIdentity> RestoreRemoteProjectIdentity(
	const platform::uri::Uri& uri, const RemoteObject& binding);
[[nodiscard]] bool IsValidRemoteProjectIdentity(const RemoteProjectIdentity& identity);

//! Compare after an explicit connect. Does not open a connection, confer
//! trust, resume a process or authorize saving an old version.
[[nodiscard]] bool MatchesRemoteReconnect(
	const RemoteProjectIdentity& saved, const RemoteSessionSnapshot& current);

} // namespace remote
