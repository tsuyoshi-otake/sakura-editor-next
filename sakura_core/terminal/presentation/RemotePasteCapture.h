/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "TerminalClipboardPaste.h"
#include "cxx/WindowMessage.hpp"

#include <functional>
#include <memory>
#include <shellapi.h>
#include <stop_token>

namespace terminal {

inline constexpr std::uint32_t kRemotePasteMaxDimension = 8192;
inline constexpr std::size_t kRemotePasteMaxDecodedBytes = 64u << 20;
inline constexpr std::size_t kRemotePasteMaxCaptures = 2;

enum class RemotePasteFormat { Files, Text, Png, DibV5, Dib };
struct RemotePasteReservation;

//! Only the capture worker sees Windows file names. No clipboard handles
//! escape the synchronous, single-open snapshot.
struct RemotePasteSnapshot {
	RemotePasteSnapshot() = default;
	RemotePasteSnapshot(RemotePasteSnapshot&&) noexcept = default;
	RemotePasteSnapshot& operator=(RemotePasteSnapshot&&) noexcept = default;
	RemotePasteFormat format{ RemotePasteFormat::Text };
	TerminalRemotePasteStatus status{ TerminalRemotePasteStatus::Failed };
	std::wstring text{};
	std::vector<std::wstring> paths{};
	std::vector<std::uint8_t> bytes{};
	std::shared_ptr<RemotePasteReservation> reservation{};
};

//! Data is borrowed only during this call. Tests can use scoped HGLOBALs
//! without acquiring or modifying the user's clipboard.
[[nodiscard]] RemotePasteSnapshot SnapshotRemoteFormats(
	const std::function<HGLOBAL(RemotePasteFormat)>& read);
[[nodiscard]] RemotePasteSnapshot SnapshotRemoteClipboard(cxx::WindowMessage::Handle owner);
[[nodiscard]] RemotePasteSnapshot SnapshotRemoteDrop(HDROP drop);
[[nodiscard]] TerminalRemotePaste PrepareRemotePaste(RemotePasteSnapshot snapshot, std::stop_token stop = {});

//! The UI polls only while a capture is active. Cancellation revokes delivery
//! immediately and the process retirement service owns the final join.
class RemotePasteCapture final {
public:
	[[nodiscard]] TerminalRemotePasteStatus Start(RemotePasteSnapshot snapshot) noexcept;
	[[nodiscard]] std::optional<TerminalRemotePaste> Take();
	void Cancel() noexcept;
private:
	struct Job;
	std::shared_ptr<Job> m_job;
};

} // namespace terminal
