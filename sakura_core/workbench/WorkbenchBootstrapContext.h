/*! @file
 * @brief Immutable process-to-workbench bootstrap value.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "config/WorkspaceContextTypes.h"
#include "platform/profiles/ProfileBootstrapSnapshot.h"
#include "platform/profiles/UserDataProfileBootstrap.h"
#include <sakura/uri/UriIdentity.h>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace workbench {

class WorkbenchBootstrapResult;

//! Only the two explicit workspace arguments can establish workspace identity.
//! Document and terminal URIs may accompany an empty workspace.
struct WorkbenchLaunchTargets final {
	const std::optional<platform::uri::Uri> explicitFolderUri{};
	const std::optional<platform::uri::Uri> explicitWorkspaceConfigUri{};
	const std::vector<config::WorkspaceFolderDescriptor> workspaceFolders{};
	const std::optional<platform::uri::Uri> initialDocumentUri{};
	const std::optional<platform::uri::Uri> terminalLaunchDirectoryUri{};
};

//! Pinned control authority, selected user-data profile and window identity
//! travel together. Resolution consumes them without copying profile roots.
class WorkbenchBootstrapRequest final {
public:
	WorkbenchBootstrapRequest(platform::profiles::ProfileBootstrapSnapshot control,
		platform::profiles::UserDataProfileBootstrapSnapshot selected, std::wstring window)
		: controlProfile(std::move(control)), userDataProfile(std::move(selected)),
		  windowInstanceIdentity(std::move(window)) {}

private:
	friend WorkbenchBootstrapResult ResolveWorkbenchBootstrapContext(
		WorkbenchBootstrapRequest request, const WorkbenchLaunchTargets& targets);
	//! Pinned control-process authority and its legacy control-owned resources.
	platform::profiles::ProfileBootstrapSnapshot controlProfile;
	//! Selected user-data profile and URI-only resources. This must be pinned to
	//! controlProfile's authority identity and generation.
	platform::profiles::UserDataProfileBootstrapSnapshot userDataProfile;
	std::wstring windowInstanceIdentity;
};

//! Every bootstrap resolution ends in one typed terminal state.
enum class EWorkbenchBootstrapStatus : std::uint8_t {
	Resolved,
	InvalidProfileSnapshot,
	InvalidUserDataProfileSnapshot,
	InvalidWindowInstanceIdentity,
	InvalidWorkspaceShape,
	InvalidFolderUri,
	InvalidWorkspaceConfigUri,
	InvalidFolderDisplayName,
	DuplicateWorkspaceFolderIdentity,
	InvalidInitialDocumentUri,
	InvalidTerminalLaunchDirectoryUri,
	ContextTaken,
};

//! The workbench's stable startup boundary. Workspace identity is determined
//! only by the explicit folder or workspace request. In particular, opening a
//! file never establishes a workspace and never authorizes .vscode discovery.
class WorkbenchBootstrapContext final {
public:
	[[nodiscard]] const platform::profiles::ProfileBootstrapSnapshot& ControlProfile() const noexcept { return m_controlProfile; }
	[[nodiscard]] const platform::profiles::UserDataProfileBootstrapSnapshot& UserDataProfile() const noexcept { return m_userDataProfile; }
	//! Transitional compatibility alias for ControlProfile() only.  New Settings,
	//! extensions, global-state, working-copy, and layout consumers must use
	//! UserDataProfile() explicitly rather than this accessor.
	[[nodiscard]] const platform::profiles::ProfileBootstrapSnapshot& Profile() const noexcept { return ControlProfile(); }
	[[nodiscard]] const std::wstring& WindowInstanceIdentity() const noexcept { return m_windowInstanceIdentity; }
	[[nodiscard]] const config::WorkspaceContextSnapshot& Workspace() const noexcept { return m_workspace; }
	[[nodiscard]] const std::optional<platform::uri::Uri>& InitialDocumentUri() const noexcept { return m_initialDocumentUri; }
	[[nodiscard]] const std::optional<platform::uri::Uri>& TerminalLaunchDirectoryUri() const noexcept { return m_terminalLaunchDirectoryUri; }

private:
	WorkbenchBootstrapContext(
		platform::profiles::ProfileBootstrapSnapshot controlProfile,
		platform::profiles::UserDataProfileBootstrapSnapshot userDataProfile,
		std::wstring windowInstanceIdentity,
		config::WorkspaceContextSnapshot workspace,
		std::optional<platform::uri::Uri> initialDocumentUri,
		std::optional<platform::uri::Uri> terminalLaunchDirectoryUri) noexcept;

	platform::profiles::ProfileBootstrapSnapshot m_controlProfile;
	platform::profiles::UserDataProfileBootstrapSnapshot m_userDataProfile;
	std::wstring m_windowInstanceIdentity;
	config::WorkspaceContextSnapshot m_workspace;
	std::optional<platform::uri::Uri> m_initialDocumentUri;
	std::optional<platform::uri::Uri> m_terminalLaunchDirectoryUri;

	friend WorkbenchBootstrapResult ResolveWorkbenchBootstrapContext(
		WorkbenchBootstrapRequest request, const WorkbenchLaunchTargets& targets);
};

class WorkbenchBootstrapResult final {
public:
	[[nodiscard]] EWorkbenchBootstrapStatus Status() const noexcept { return m_status; }
	[[nodiscard]] bool Resolved() const noexcept { return m_context.has_value(); }
	[[nodiscard]] const auto& Context() const & noexcept { return m_context; }
	[[nodiscard]] WorkbenchBootstrapContext TakeContext() &&
	{
		auto context = std::move(m_context).value();
		m_context.reset();
		m_status = EWorkbenchBootstrapStatus::ContextTaken;
		return context;
	}

private:
	friend WorkbenchBootstrapResult ResolveWorkbenchBootstrapContext(
		WorkbenchBootstrapRequest request, const WorkbenchLaunchTargets& targets);
	explicit WorkbenchBootstrapResult(EWorkbenchBootstrapStatus failure) : m_status(failure) {}
	explicit WorkbenchBootstrapResult(WorkbenchBootstrapContext resolved)
		: m_status(EWorkbenchBootstrapStatus::Resolved), m_context(std::move(resolved)) {}

	EWorkbenchBootstrapStatus m_status;
	std::optional<WorkbenchBootstrapContext> m_context;
};

//! Resolves a fully typed, immutable bootstrap context. No I/O, mutable
//! service, current directory, or active document participates in resolution.
[[nodiscard]] WorkbenchBootstrapResult ResolveWorkbenchBootstrapContext(
	WorkbenchBootstrapRequest request, const WorkbenchLaunchTargets& targets = {});

} // namespace workbench
