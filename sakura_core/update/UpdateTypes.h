/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "update/UpdateVersion.h"

//! In-session updating, modelled on VS Code's update service.
//!
//! The vocabulary here is upstream's, verbatim: the state names are the exact
//! strings `src/vs/platform/update/common/update.ts` publishes, because they are
//! the values of the `updateState` context key that every `when` clause in
//! `src/vs/workbench/contrib/update/browser/update.ts` compares against. A
//! renamed state would make those clauses — which are also copied verbatim —
//! silently never match.
namespace update {

//! Upstream `StateType`. Declaration order follows upstream's own.
enum class EUpdateStateType : std::uint8_t {
	Uninitialized,
	Disabled,
	Idle,
	CheckingForUpdates,
	AvailableForDownload,
	Downloading,
	Downloaded,
	Updating,
	Ready,
	Overwriting,
	Cancelling,
	Restarting,
};

//! The `updateState` context-key value. These carry upstream's spaces
//! (`"checking for updates"`); do not "normalize" them into identifiers.
[[nodiscard]] std::string_view UpdateStateTypeId(EUpdateStateType state) noexcept;
[[nodiscard]] std::optional<EUpdateStateType> ParseUpdateStateTypeId(std::string_view id) noexcept;

//! Upstream `UpdateType`, minus `Snap`, which is Linux-only and has no meaning
//! on this platform. `Setup` is a build running from a recorded installer
//! location and can update itself; `Archive` is any other build — a developer
//! tree, a ZIP extraction — and stops at `available for download`.
enum class EUpdateType : std::uint8_t {
	Setup,
	Archive,
};

//! `update.mode` from `update.config.contribution.ts`.
enum class EUpdateMode : std::uint8_t {
	None,
	Manual,
	Start,
	Default,
};

[[nodiscard]] std::string_view UpdateModeId(EUpdateMode mode) noexcept;
[[nodiscard]] std::optional<EUpdateMode> ParseUpdateModeId(std::string_view id) noexcept;

//! Upstream `IUpdate`, narrowed to what a GitHub Release actually carries.
//! Each candidate binds the complete product version, release tag, installer,
//! digest and release-page data. An absent GitHub digest remains observable so
//! the service can refuse to stage an unverified installer.
class Update final {
public:
	Update(UpdateVersion version, std::wstring tagName, std::wstring assetName, std::wstring downloadUrl,
		std::uint64_t sizeBytes, std::optional<std::wstring> sha256, std::wstring releaseUrl,
		std::wstring releaseNotes = {})
		: m_version(version), m_tagName(std::move(tagName)), m_assetName(std::move(assetName)),
		  m_downloadUrl(std::move(downloadUrl)), m_sizeBytes(sizeBytes), m_sha256(std::move(sha256)),
		  m_releaseUrl(std::move(releaseUrl)), m_releaseNotes(std::move(releaseNotes)) {}

	[[nodiscard]] UpdateVersion Version() const noexcept { return m_version; }
	[[nodiscard]] const std::wstring& TagName() const noexcept { return m_tagName; }
	[[nodiscard]] const std::wstring& AssetName() const noexcept { return m_assetName; }
	[[nodiscard]] const std::wstring& DownloadUrl() const noexcept { return m_downloadUrl; }
	[[nodiscard]] std::uint64_t SizeBytes() const noexcept { return m_sizeBytes; }
	[[nodiscard]] const std::optional<std::wstring>& Sha256() const noexcept { return m_sha256; }
	[[nodiscard]] const std::wstring& ReleaseUrl() const noexcept { return m_releaseUrl; }
	[[nodiscard]] const std::wstring& ReleaseNotes() const noexcept { return m_releaseNotes; }
	friend bool operator==(const Update&, const Update&) = default;

private:
	UpdateVersion m_version;
	std::wstring m_tagName;
	std::wstring m_assetName;
	std::wstring m_downloadUrl;
	std::uint64_t m_sizeBytes;
	std::optional<std::wstring> m_sha256;
	std::wstring m_releaseUrl;
	std::wstring m_releaseNotes;
};

//! One published observation. Candidate and target survive apply, cancellation
//! and restart transitions. Idle and disabled states carry a diagnostic when
//! the service cannot proceed.
class UpdateState final {
public:
	UpdateState(EUpdateStateType type = EUpdateStateType::Uninitialized,
		EUpdateType updateType = EUpdateType::Setup, std::optional<Update> update = {}, std::wstring reason = {})
		: m_type(type), m_updateType(updateType), m_update(std::move(update)), m_reason(std::move(reason)) {}

	[[nodiscard]] EUpdateStateType Type() const noexcept { return m_type; }
	[[nodiscard]] EUpdateType UpdateType() const noexcept { return m_updateType; }
	[[nodiscard]] const std::optional<Update>& Candidate() const noexcept { return m_update; }
	[[nodiscard]] const std::wstring& Reason() const noexcept { return m_reason; }

	//! Consume an owned snapshot after the service has checked admission.
	//! Starting a download retires any release-page guidance.
	[[nodiscard]] UpdateState TransitionTo(EUpdateStateType next) && noexcept
	{
		if (next == EUpdateStateType::Downloading) m_reason.clear();
		return { next, m_updateType, std::move(m_update), std::move(m_reason) };
	}

	friend bool operator==(const UpdateState&, const UpdateState&) = default;

private:
	EUpdateStateType m_type;
	EUpdateType m_updateType;
	std::optional<Update> m_update;
	std::wstring m_reason;
};

//! Upstream `ACTIONABLE_STATES` in `updateTitleBarEntry.ts`. The title-bar
//! Update button exists only in these three states.
[[nodiscard]] bool IsActionableUpdateState(EUpdateStateType state) noexcept;

//! What `workbench.actions.updateIndicator` dispatches to, per upstream's
//! switch over `ACTIONABLE_STATES`. Empty for a state with no action.
[[nodiscard]] std::string_view UpdateIndicatorCommandId(EUpdateStateType state) noexcept;

} // namespace update
