/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/files/RemoteFiles.h"
#include "remote/identity/RemoteIdentity.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>

namespace remote {

//! Plaintext snapshots exist in memory only. The edited text is UTF-16 so
//! edits not representable in the original encoding can still be recovered.
struct RemoteDraft {
	std::wstring path{};
	std::vector<std::uint8_t> original{};
	std::optional<std::vector<std::uint8_t>> submitted{};
	std::wstring edited{};
	int encoding{};
	bool bom{};
	unsigned int eol{};
	//! Only with submitted: its unconfirmed Save As destination, relative
	//! to the same Linux workspace. path and original still describe the
	//! old file. Recovery must reconcile the destination before adoption.
	std::optional<std::wstring> saveAsPath{};
};

//! Opaque per-record lease. Only the store can construct a physical path.
struct RemoteRecoverySlot;
using RecoveryLease = std::shared_ptr<RemoteRecoverySlot>;

struct RecoveryResult {
	RemoteFileResult status{};
	RecoveryLease lease{};
	std::optional<RemoteDraft> draft{};
};

//! Serialized Windows thread-pool I/O. Callbacks stay on the submitting UI
//! thread and run only from Poll. A rejected submission retains no callback
//! and leaves the caller's lease unchanged. Poll removes a completed entry
//! before delivery so the callback may reenter or release its owner.
class RemoteRecovery final {
public:
	using Completion = std::function<void(RecoveryResult)>;
	explicit RemoteRecovery(std::filesystem::path profileDirectory);
	~RemoteRecovery();
	RemoteRecovery(const RemoteRecovery&) = delete;
	RemoteRecovery& operator=(const RemoteRecovery&) = delete;

	[[nodiscard]] bool Busy() const noexcept;
	void Poll();
	[[nodiscard]] bool Write(const RemoteProjectIdentity& project, RecoveryLease& lease,
		RemoteDraft draft, Completion completion);
	[[nodiscard]] bool Remove(RecoveryLease lease, Completion completion);
	[[nodiscard]] bool Probe(const RemoteProjectIdentity& project, Completion completion);

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace remote
