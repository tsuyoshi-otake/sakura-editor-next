/*! @file
 * @brief Bounded JSON codec for stable-ID workbench layout mementos.
 */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/layout/WorkbenchLayoutStateTypes.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <string_view>

namespace workbench::layout {

//! Writers always emit v2. Readers retain v1 support so existing profile state
//! is upgraded without discarding the user's layout.
inline constexpr std::uint32_t kWorkbenchLayoutMementoLegacyFormatVersion = 1;
inline constexpr std::uint32_t kWorkbenchLayoutMementoFormatVersion = 2;
inline constexpr std::size_t kMaximumWorkbenchLayoutMementoDepth = 16;
inline constexpr std::size_t kMaximumWorkbenchLayoutMementoParts = 64;
inline constexpr std::size_t kMaximumWorkbenchLayoutMementoContainers = 1024;
inline constexpr std::size_t kMaximumWorkbenchLayoutMementoViews = 2048;
inline constexpr std::int32_t kMinimumWorkbenchLayoutMementoOrder = (-2'147'483'647 - 1);
inline constexpr std::int32_t kMaximumWorkbenchLayoutMementoOrder = 2'147'483'647;
inline constexpr std::uint32_t kMaximumWorkbenchLayoutMementoExtentDip =
	kMaximumWorkbenchLayoutCommittedExtentDip;

//! Encoding and decoding never expose a partially accepted document.
enum class EWorkbenchLayoutMementoCodecStatus : std::uint8_t {
	Succeeded,
	InvalidSnapshot,
	CorruptPayload,
	UnsupportedSchema,
	PayloadTooLarge,
};

class WorkbenchLayoutMementoEncodeResult final {
public:
	WorkbenchLayoutMementoEncodeResult(EWorkbenchLayoutMementoCodecStatus outcome,
		std::string value, std::string detail)
		: status(outcome), m_diagnostic(std::move(detail)), m_payload(std::move(value)) {}

	const EWorkbenchLayoutMementoCodecStatus status;
	[[nodiscard]] const std::string& Diagnostic() const & noexcept { return m_diagnostic; }
	[[nodiscard]] std::string Diagnostic() && noexcept { return std::move(m_diagnostic); }
	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EWorkbenchLayoutMementoCodecStatus::Succeeded;
	}
	[[nodiscard]] const std::string& Payload() const & noexcept { return m_payload; }
	[[nodiscard]] std::string Payload() && noexcept { return std::move(m_payload); }

private:
	std::string m_diagnostic;
	std::string m_payload;
};

class WorkbenchLayoutMementoDecodeResult final {
public:
	WorkbenchLayoutMementoDecodeResult(EWorkbenchLayoutMementoCodecStatus outcome,
		std::optional<WorkbenchLayoutStateSnapshot> value, std::string detail)
		: status(outcome), m_diagnostic(std::move(detail)), m_snapshot(std::move(value)) {}

	const EWorkbenchLayoutMementoCodecStatus status;
	[[nodiscard]] const std::string& Diagnostic() const & noexcept { return m_diagnostic; }
	[[nodiscard]] std::string Diagnostic() && noexcept { return std::move(m_diagnostic); }
	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EWorkbenchLayoutMementoCodecStatus::Succeeded && m_snapshot.has_value();
	}
	[[nodiscard]] const std::optional<WorkbenchLayoutStateSnapshot>& Snapshot() const & noexcept { return m_snapshot; }
	[[nodiscard]] std::optional<WorkbenchLayoutStateSnapshot> Snapshot() && noexcept { return std::move(m_snapshot); }

private:
	std::string m_diagnostic;
	std::optional<WorkbenchLayoutStateSnapshot> m_snapshot;
};

/*! 
	@brief Machine-owned memento format, separate from user-authored Settings JSONC.

	The payload deliberately omits model generation/revision and every HWND or
	interaction-transient value. Unknown but structurally valid stable IDs remain
	in the decoded snapshot so a later extension registration can consume them.
*/
class CWorkbenchLayoutMementoCodec final {
public:
	[[nodiscard]] static WorkbenchLayoutMementoEncodeResult Encode(
		const WorkbenchLayoutStateSnapshot& snapshot) noexcept;
	[[nodiscard]] static WorkbenchLayoutMementoDecodeResult Decode(
		std::string_view payload) noexcept;

private:
	struct Reader;
};

} // namespace workbench::layout
