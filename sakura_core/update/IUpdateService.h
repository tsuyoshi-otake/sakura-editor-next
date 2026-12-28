/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "update/UpdateInstallerCommandLine.h"
#include "update/UpdateTypes.h"
#include "update/UpdateVersion.h"

//! The seams the update state machine is built on. Every side effect an update
//! has — network, disk, registry, process creation — enters through one of the
//! interfaces below, so the state machine itself can be exercised without any
//! of them.
namespace update {

//! What survives a restart. The staging directory holds one of these beside the
//! installer it describes, which is what lets a new process work out, from disk
//! alone, that an update is already downloaded, already staged, or was tried and
//! failed.
//! Staging captures the selected installation directory and release URL.
//! Restart changes only the pending action. The payload identity cannot be
//! edited independently of the build that was verified.
class UpdateManifest final {
public:
	UpdateManifest(UpdateVersion version, std::wstring tagName, std::wstring installerPath,
		std::wstring installDirectory, std::uint64_t sizeBytes, std::wstring sha256, std::wstring releaseUrl,
		bool applyOnExit = false, std::wstring lastFailure = {})
		: m_version(version), m_tagName(std::move(tagName)), m_installerPath(std::move(installerPath)),
		  m_installDirectory(std::move(installDirectory)), m_sizeBytes(sizeBytes), m_sha256(std::move(sha256)),
		  m_releaseUrl(std::move(releaseUrl)), m_applyOnExit(applyOnExit), m_lastFailure(std::move(lastFailure)) {}

	[[nodiscard]] UpdateVersion Version() const noexcept { return m_version; }
	[[nodiscard]] const std::wstring& TagName() const noexcept { return m_tagName; }
	[[nodiscard]] const std::wstring& InstallerPath() const noexcept { return m_installerPath; }
	[[nodiscard]] const std::wstring& InstallDirectory() const noexcept { return m_installDirectory; }
	[[nodiscard]] std::uint64_t SizeBytes() const noexcept { return m_sizeBytes; }
	[[nodiscard]] const std::wstring& Sha256() const noexcept { return m_sha256; }
	[[nodiscard]] const std::wstring& ReleaseUrl() const noexcept { return m_releaseUrl; }
	[[nodiscard]] bool ApplyOnExit() const noexcept { return m_applyOnExit; }
	[[nodiscard]] const std::wstring& LastFailure() const noexcept { return m_lastFailure; }

	[[nodiscard]] static UpdateManifest Staged(const Update& candidate, std::wstring installerPath,
		std::wstring installDirectory)
	{
		return { candidate.Version(), candidate.TagName(), std::move(installerPath), std::move(installDirectory),
			candidate.SizeBytes(), candidate.Sha256().value_or(std::wstring{}), candidate.ReleaseUrl() };
	}
	[[nodiscard]] Update Restore(std::wstring assetName) && noexcept
	{
		std::optional<std::wstring> digest;
		if (!m_sha256.empty()) digest.emplace(std::move(m_sha256));
		return { m_version, std::move(m_tagName), std::move(assetName), {}, m_sizeBytes, std::move(digest), std::move(m_releaseUrl) };
	}

	void ArmForExit() noexcept { m_applyOnExit = true; }
	void AbortRestart() noexcept { m_applyOnExit = false; }
	void RecordLaunchFailure(std::wstring reason) noexcept
	{
		m_applyOnExit = false;
		m_lastFailure = std::move(reason);
	}

	friend bool operator==(const UpdateManifest&, const UpdateManifest&) = default;

private:
	UpdateVersion m_version;
	std::wstring m_tagName;
	std::wstring m_installerPath;
	std::wstring m_installDirectory;
	std::uint64_t m_sizeBytes;
	std::wstring m_sha256;
	std::wstring m_releaseUrl;
	bool m_applyOnExit;
	std::wstring m_lastFailure;
};

//! Where downloads live and what is known about them. The Win32 implementation
//! roots everything at `%LOCALAPPDATA%\sakura-editor-next\update\<revision>\`.
class IUpdateStagingStore {
public:
	virtual ~IUpdateStagingStore() = default;

	[[nodiscard]] virtual std::optional<UpdateManifest> ReadManifest() = 0;
	[[nodiscard]] virtual bool WriteManifest(const UpdateManifest& manifest) = 0;
	virtual void ClearManifest() noexcept = 0;

	//! Writes the downloaded bytes and returns the resulting full path. Returns
	//! nothing on any I/O failure; a partially written installer must never be
	//! reported as stored.
	[[nodiscard]] virtual std::optional<std::wstring> StoreInstaller(
		const UpdateVersion& version,
		std::wstring_view assetName,
		const std::vector<std::uint8_t>& bytes) = 0;

	//! Whether the recorded installer is still on disk at exactly the recorded
	//! size. A manifest whose payload was cleaned up must not survive as `Ready`.
	[[nodiscard]] virtual bool InstallerMatches(std::wstring_view installerPath, std::uint64_t sizeBytes) = 0;

	//! Where Setup should write its own log for this build.
	[[nodiscard]] virtual std::wstring InstallLogPath(const UpdateVersion& version) = 0;

	//! Deletes staged builds other than `keep`, so an abandoned download cannot
	//! accumulate installers in the user's profile.
	virtual void RemoveOtherStagedBuilds(const UpdateVersion& keep) noexcept = 0;
};

//! Whether this installation can update itself, and where to.
//! An Archive has no installation directory. Setup captures the actual
//! installation selected by the process or the uninstall registry entry.
class UpdateInstallTarget final {
public:
	UpdateInstallTarget(EUpdateType type = EUpdateType::Archive, std::wstring installDirectory = {})
		: m_type(type), m_installDirectory(std::move(installDirectory)) {}

	[[nodiscard]] EUpdateType Type() const noexcept { return m_type; }
	[[nodiscard]] const std::wstring& InstallDirectory() const noexcept { return m_installDirectory; }
	friend bool operator==(const UpdateInstallTarget&, const UpdateInstallTarget&) = default;

private:
	EUpdateType m_type;
	std::wstring m_installDirectory;
};

//! Decides whether an update can be installed and where. `Setup` when the
//! running copy is an Inno installation, and also when it is not but a real
//! installation is recorded on this computer. `Archive` only when no install
//! directory can be determined at all.
class IUpdateInstallLocation {
public:
	virtual ~IUpdateInstallLocation() = default;
	[[nodiscard]] virtual UpdateInstallTarget Resolve() = 0;
};

//! The only component that starts processes.
class IUpdateLauncher {
public:
	virtual ~IUpdateLauncher() = default;

	//! Starts the staged installer detached. Called by the last process to exit.
	[[nodiscard]] virtual bool LaunchInstaller(const InstallerInvocation& invocation) = 0;

	//! Opens the release page in the user's browser. This is the whole of the
	//! `Archive` download path: with no installation anywhere to write to, the
	//! user is sent to the release rather than given a fake in-app install.
	[[nodiscard]] virtual bool OpenReleasePage(std::wstring_view url) = 0;
};

//! SHA-256 over the downloaded bytes, lowercase hex. Injected so the verifier
//! can be exercised with a known-wrong digest without touching BCrypt.
class IUpdateDigest {
public:
	virtual ~IUpdateDigest() = default;
	[[nodiscard]] virtual std::optional<std::wstring> ComputeSha256Hex(const std::vector<std::uint8_t>& bytes) = 0;
};

//! Runs one unit of update work off the caller's thread. The production
//! implementation is a single worker thread; tests supply an inline executor, so
//! every transition below is observable synchronously.
class IUpdateExecutor {
public:
	virtual ~IUpdateExecutor() = default;
	virtual void Post(std::function<void()> work) = 0;
};

//! Delayed work for the update service's own automatic-check timer. This is a
//! distinct seam from `IUpdateExecutor::Post`: that one runs a unit of work
//! right away, on the worker thread; this one is "not yet, later". It exists so
//! `update.mode`'s `start` (check once, shortly after startup) and `default`
//! (keep polling) are an observed side effect instead of two decision functions
//! (`AllowsAutomaticCheck`, `AllowsPeriodicCheck`) that nothing ever calls. A
//! test fakes this one seam to make that distinction observable without a real
//! clock; see `sakura_core/update/CLAUDE.md`.
class IUpdateScheduler {
public:
	virtual ~IUpdateScheduler() = default;

	//! Runs `work` once, after `delay`, unless a later call to `PostDelayed`
	//! replaces it first. There is only ever one pending item: the state machine
	//! never wants two automatic checks racing each other.
	virtual void PostDelayed(std::chrono::milliseconds delay, std::function<void()> work) = 0;
};

//! An observer can outlive the update service. Releasing its handle or
//! destroying the service cancels deliveries not yet acquired. Neither
//! waits for an already acquired callback, which may release its own handle.
class IUpdateSubscription {
public:
	virtual ~IUpdateSubscription() = default;
};

using UpdateSubscription = std::unique_ptr<IUpdateSubscription>;
using UpdateServiceListener = std::function<void(const UpdateState&)>;

//! Upstream `IUpdateService`, minus the members that only exist for providers
//! this platform does not have. Divergences are recorded in
//! `sakura_core/update/CLAUDE.md`.
class IUpdateService {
public:
	virtual ~IUpdateService() = default;

	[[nodiscard]] virtual UpdateState State() const = 0;

	//! `explicitRequest` distinguishes the user asking from the poll asking, and
	//! it is what lets `update.mode` = `manual` suppress the latter only.
	virtual void CheckForUpdates(bool explicitRequest) = 0;
	virtual void DownloadUpdate() = 0;
	virtual void ApplyUpdate() = 0;

	//! Arms the staged update and moves to `restarting`. The quit itself belongs
	//! to the workbench; if the user cancels it, `AbortQuitAndInstall` puts the
	//! service back where it was.
	virtual void QuitAndInstall() = 0;
	virtual void AbortQuitAndInstall() = 0;

	//! Only meaningful while `downloading`.
	virtual void CancelUpdate() = 0;

	//! Invokes observers in registration order, outside the state lock.
	//! Registrations made during delivery start with the next state change.
	//! An empty listener or a full subscription list returns an empty handle.
	[[nodiscard]] virtual UpdateSubscription Observe(UpdateServiceListener listener) = 0;
};

} // namespace update
