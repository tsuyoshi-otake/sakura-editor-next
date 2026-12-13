/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "config/IConfigurationService.h"
#include "remote/files/RemoteFiles.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace remote {

//! Owner-thread, read-only overlay for one confirmed Linux workspace.
//! The session, files and application configuration outlive this adapter.
class RemoteSettings final {
public:
	RemoteSettings(RemoteSession& session, RemoteFiles& files, const config::IConfigurationService& profiles);
	~RemoteSettings();
	RemoteSettings(const RemoteSettings&) = delete;
	RemoteSettings& operator=(const RemoteSettings&) = delete;

	//! Starts one asynchronous load. False means no confirmed binding.
	//! Notifications cover a new snapshot or a changed, path-free diagnostic.
	bool Bind(std::wstring profileId, std::function<void()> changed);
	void Reload();
	//! Detaches the listener before cancellation. Retains only the profile id.
	void Reset() noexcept;

	//! Never use this target to query a shared service. Authority case may
	//! be folded there. Use ReadSnapshot to read the reviewed options.
	[[nodiscard]] const config::ConfigurationTarget* Target() const noexcept;
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept;
	//! A pending, invalid or detached folder source cannot authorize a pull.
	[[nodiscard]] std::optional<bool> GitAutoStash() const;
	[[nodiscard]] config::ConfigurationReadSnapshotResult ReadSnapshot(const std::vector<std::string>& keys) const;

private:
	struct Binding;
	RemoteSession& m_session;
	RemoteFiles& m_files;
	const config::IConfigurationService& m_profiles;
	std::wstring m_profileId;
	std::shared_ptr<Binding> m_binding;
};

} // namespace remote
