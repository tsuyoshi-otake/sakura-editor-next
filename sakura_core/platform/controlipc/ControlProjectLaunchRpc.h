/*! @file @brief One-shot editor child handoff over an authenticated Control channel. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <sakura/controlipc/ControlIpcProtocol.h>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace platform::controlipc {

//! Selected profile is distinct from the Control authority pinned by Hello.
//! The child must revalidate the opaque UTF-8 record against that profile's
//! saved catalog entry. Decoding a record does not grant connection authority.
class ProjectLaunchTarget final {
public:
	ProjectLaunchTarget(std::wstring selectedProfileId, std::string identityJson)
		: m_selectedProfileId(std::move(selectedProfileId)), m_identityJson(std::move(identityJson)) {}

	[[nodiscard]] const std::wstring& SelectedProfileId() const noexcept { return m_selectedProfileId; }
	[[nodiscard]] const std::string& IdentityJson() const noexcept { return m_identityJson; }

private:
	std::wstring m_selectedProfileId;
	std::string m_identityJson;
};

enum class EProjectLaunchOperation : std::uint8_t {
	Publish = 1,
	Take = 2,
	Revoke = 3,
};

//! Publish and Revoke name a child for independent server-side verification.
//! Take never names a process. The server must use the authenticated peer.
class ProjectLaunchRequest final {
public:
	ProjectLaunchRequest(EProjectLaunchOperation op, std::uint32_t childPid = 0,
		std::uint64_t creationTicks = 0, std::optional<ProjectLaunchTarget> target = {})
		: m_operation(op), m_childPid(childPid), m_creationTicks(creationTicks), m_target(std::move(target)) {}

	[[nodiscard]] EProjectLaunchOperation Operation() const noexcept { return m_operation; }
	[[nodiscard]] std::uint32_t ChildPid() const noexcept { return m_childPid; }
	[[nodiscard]] std::uint64_t CreationTicks() const noexcept { return m_creationTicks; }
	[[nodiscard]] const std::optional<ProjectLaunchTarget>& Target() const noexcept { return m_target; }

private:
	EProjectLaunchOperation m_operation;
	std::uint32_t m_childPid;
	std::uint64_t m_creationTicks;
	std::optional<ProjectLaunchTarget> m_target;
};

//! The client must match request ID, generation and operation. A target is
//! required exactly for a successful Take. No failure carries target data.
class ProjectLaunchResponse final {
public:
	ProjectLaunchResponse(EControlIpcTerminalStatus status, std::optional<ProjectLaunchTarget> target = {})
		: m_status(status), m_target(std::move(target)) {}

	[[nodiscard]] EControlIpcTerminalStatus Status() const noexcept { return m_status; }
	[[nodiscard]] const std::optional<ProjectLaunchTarget>& Target() const noexcept { return m_target; }

private:
	EControlIpcTerminalStatus m_status;
	std::optional<ProjectLaunchTarget> m_target;
};

[[nodiscard]] std::optional<ControlIpcFrame> EncodeProjectLaunchRequest(
	const ProjectLaunchRequest& request, std::uint64_t requestId, std::uint64_t generation);
[[nodiscard]] std::optional<ProjectLaunchRequest> DecodeProjectLaunchRequest(const ControlIpcFrame& frame);
[[nodiscard]] std::optional<ControlIpcFrame> EncodeProjectLaunchResponse(
	const ProjectLaunchResponse& response, std::uint64_t requestId, std::uint64_t generation);
[[nodiscard]] std::optional<ProjectLaunchResponse> DecodeProjectLaunchResponse(const ControlIpcFrame& frame);

} // namespace platform::controlipc
