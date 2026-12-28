/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/rendering/FrameCoordinatorModel.h"
#include "cxx/WindowMessage.hpp"

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace workbench::scm {

//! The physical target for one SCM native projection.
//!
//! The target HWND is borrowed. The adapter never posts to it, paints it, or
//! waits for it. A caller may leave it null while proving the CPU payload hook
//! in a fallback-only configuration.
struct ScmNativeSurfaceTarget final {
	const rendering::FrameSurfaceId surfaceId = 0;
	const std::uint64_t surfaceLifetimeEpoch = 0;
	const std::uint64_t deviceEpoch = 1;
	const std::uint64_t layoutEpoch = 1;
	const cxx::WindowMessage::Handle targetWindow = nullptr;
	const LONG x = 0;
	const LONG y = 0;
	const bool visible = false;
};

//! Registration sent to the asynchronous presentation boundary.
//!
//! Width and height describe the source surface. The frame payload may be a
//! compact dirty rectangle and therefore does not have to be surface-sized.
struct ScmNativeSurfaceRegistration final {
	const rendering::FrameSurfaceId surfaceId = 0;
	const std::uint64_t surfaceLifetimeEpoch = 0;
	const std::uint64_t deviceEpoch = 0;
	const std::uint64_t layoutEpoch = 0;
	const std::uint32_t width = 0;
	const std::uint32_t height = 0;
	const cxx::WindowMessage::Handle targetWindow = nullptr;
	const LONG x = 0;
	const LONG y = 0;
	const bool visible = false;

	[[nodiscard]] bool IsValid() const noexcept
	{
		return surfaceId != 0 && surfaceLifetimeEpoch != 0 && deviceEpoch != 0
			&& layoutEpoch != 0 && width != 0 && height != 0;
	}
};

//! Immutable compact BGRA payload for one visible SCM damage rectangle.
//!
//! `pixels` contains exactly `payloadPitch * payloadHeight` bytes (or more),
//! not a full-surface shadow. `dirtyRect` is in source-surface coordinates and
//! has the same width and height as the compact payload.
struct ScmNativeSurfaceFrame final {
	const rendering::FrameSurfaceId surfaceId = 0;
	const std::uint64_t surfaceLifetimeEpoch = 0;
	const std::uint64_t deviceEpoch = 0;
	const std::uint64_t layoutEpoch = 0;
	const std::uint64_t requestId = 0;
	const std::uint32_t width = 0;
	const std::uint32_t height = 0;
	const RECT dirtyRect{};
	const std::uint32_t payloadWidth = 0;
	const std::uint32_t payloadHeight = 0;
	const std::uint32_t payloadPitch = 0;
	const std::shared_ptr<const std::vector<std::uint8_t>> pixels;

	[[nodiscard]] bool IsValid() const noexcept;
};

//! The only side effect boundary used by CScmWorkbenchTool.
//!
//! Implementations should enqueue these operations and return immediately.
//! In particular, Submit must not make the UI thread wait for a compositor or
//! call a GPU API. Empty callbacks make the hook a safe no-op fallback.
struct ScmNativeSurfaceSink final {
	std::function<bool(const ScmNativeSurfaceRegistration&)> registerSurface;
	std::function<bool(const ScmNativeSurfaceRegistration&)> updateSurface;
	std::function<void(rendering::FrameSurfaceId, std::uint64_t)> closeSurface;
	std::function<bool(std::shared_ptr<const ScmNativeSurfaceFrame>)> submitFrame;

	[[nodiscard]] bool IsUsable() const noexcept
	{
		return static_cast<bool>(registerSurface)
			&& static_cast<bool>(updateSurface)
			&& static_cast<bool>(closeSurface)
			&& static_cast<bool>(submitFrame);
	}
};

//! Extracts only the dirty pixels from one retained SCM backbuffer.
//!
//! The adapter is UI-thread-owned. Its staging DIB is reused across frames and
//! is resized only when the source grows; each capture performs one BitBlt and
//! one row copy proportional to the requested dirty rectangle.
class ScmNativeSurfacePayloadAdapter final {
public:
	ScmNativeSurfacePayloadAdapter() = default;
	~ScmNativeSurfacePayloadAdapter() noexcept;
	ScmNativeSurfacePayloadAdapter(const ScmNativeSurfacePayloadAdapter&) = delete;
	ScmNativeSurfacePayloadAdapter& operator=(const ScmNativeSurfacePayloadAdapter&) = delete;

	void SetSink(ScmNativeSurfaceSink sink) noexcept;
	[[nodiscard]] bool SetTarget(const ScmNativeSurfaceTarget& target) noexcept;
	void ClearTarget() noexcept;
	//! Window capture uses live client dimensions and maps the source origin.
	void CaptureAndSubmit(cxx::WindowMessage::Handle sourceWindow, HDC sourceDc, const RECT& dirtyRect) noexcept;
	//! A stand-alone bitmap has explicit dimensions and no window translation.
	void CaptureBitmap(HDC sourceDc, const RECT& dirtyRect, std::uint32_t width, std::uint32_t height) noexcept;

	[[nodiscard]] bool HasTarget() const noexcept { return m_target.has_value(); }
	[[nodiscard]] bool IsRegistered() const noexcept { return m_registration.has_value(); }
	[[nodiscard]] std::uint64_t NextRequestId() const noexcept { return m_requestId + 1; }

private:
	using Sink = std::shared_ptr<const ScmNativeSurfaceSink>;
	void CloseRegistered(Sink sink) noexcept;
	void CloseSurface(const Sink& sink, const ScmNativeSurfaceRegistration& registration) noexcept;
	void ResetStaging() noexcept;
	[[nodiscard]] bool EnsureStaging(std::uint32_t width, std::uint32_t height) noexcept;
	struct CaptureSource;
	void Capture(const CaptureSource& source, const RECT& dirtyRect) noexcept;
	[[nodiscard]] bool ResolveDirtyRect(const RECT& requested, std::uint32_t width,
		std::uint32_t height, RECT& dirty) const noexcept;
	[[nodiscard]] ScmNativeSurfaceRegistration ResolveRegistration(const CaptureSource& source) noexcept;
	[[nodiscard]] bool EnsureRegistration(const ScmNativeSurfaceRegistration& registration) noexcept;
	void HideRegisteredTarget() noexcept;

	//! Pin the sink across an admission call. A callback can withdraw or replace
	//! it synchronously, but must not start another capture into our staging DIB.
	Sink m_sink;
	bool m_callingSink = false;
	std::optional<ScmNativeSurfaceTarget> m_target;
	std::optional<ScmNativeSurfaceRegistration> m_registration;
	std::uint64_t m_lastSurfaceId = 0;
	std::uint64_t m_lastLifetimeEpoch = 0;
	std::uint64_t m_layoutEpoch = 1;
	std::uint64_t m_requestId = 0;
	HDC m_stagingDc = nullptr;
	HBITMAP m_stagingBitmap = nullptr;
	HGDIOBJ m_stagingOriginalBitmap = nullptr;
	void* m_stagingBits = nullptr;
	std::uint32_t m_stagingWidth = 0;
	std::uint32_t m_stagingHeight = 0;
	std::uint32_t m_stagingPitch = 0;
};

} // namespace workbench::scm
