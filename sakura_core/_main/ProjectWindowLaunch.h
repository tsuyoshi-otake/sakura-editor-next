/*! @file
	@brief One pending Control registration for a suspended project window.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization
	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "platform/controlipc/ControlPlatformClient.h"
#include <Windows.h>
#include <utility>

namespace platform::controlipc {
class CEditorControlPlatformRuntime;
}

//! Owned by the synchronous launcher. The child consumes the registration
//! before selecting a profile. Cleanup also covers ambiguous publication.
class CProjectWindowLaunch final {
public:
	CProjectWindowLaunch(platform::controlipc::CEditorControlPlatformRuntime& runtime,
		platform::controlipc::ProjectLaunchTarget target) noexcept
		: m_runtime(runtime), m_target(std::move(target)) {}
	CProjectWindowLaunch(const CProjectWindowLaunch&) = delete;
	CProjectWindowLaunch& operator=(const CProjectWindowLaunch&) = delete;

	[[nodiscard]] bool Publish(const PROCESS_INFORMATION& child) noexcept;

private:
	platform::controlipc::CEditorControlPlatformRuntime& m_runtime;
	platform::controlipc::ProjectLaunchTarget m_target;
	platform::controlipc::ProjectLaunchPublication m_publication;
	bool m_attempted{};
};
