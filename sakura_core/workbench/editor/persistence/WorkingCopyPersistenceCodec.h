/*! @file
 * @brief Bounded deterministic codecs for working-copy backups and editor sessions.
 */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/editor/persistence/WorkingCopyPersistenceTypes.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace workbench::editor::persistence {

enum class EWorkingCopyPersistenceCodecStatus : std::uint8_t {
	Succeeded,
	InvalidRecord,
	CorruptPayload,
	UnsupportedSchema,
	UnknownInputType,
	ChecksumMismatch,
	PayloadTooLarge,
};

struct WorkingCopyBackupEncodeResult final {
	WorkingCopyBackupEncodeResult() = default;
	WorkingCopyBackupEncodeResult(EWorkingCopyPersistenceCodecStatus outcome,
		std::string value, std::string detail) noexcept
		: status(outcome), m_payload(std::move(value)), m_diagnostic(std::move(detail)) {}

	const EWorkingCopyPersistenceCodecStatus status = EWorkingCopyPersistenceCodecStatus::InvalidRecord;
	[[nodiscard]] const std::string& Payload() const & noexcept { return m_payload; }
	[[nodiscard]] std::string Payload() && noexcept { return std::move(m_payload); }
	[[nodiscard]] const std::string& Diagnostic() const & noexcept { return m_diagnostic; }
	[[nodiscard]] std::string Diagnostic() && noexcept { return std::move(m_diagnostic); }

	[[nodiscard]] bool Succeeded() const noexcept { return status == EWorkingCopyPersistenceCodecStatus::Succeeded; }

private:
	std::string m_payload;
	std::string m_diagnostic;
};

struct WorkingCopyBackupDecodeResult final {
	WorkingCopyBackupDecodeResult() = default;
	WorkingCopyBackupDecodeResult(EWorkingCopyPersistenceCodecStatus outcome,
		std::shared_ptr<const WorkingCopyBackup> value, std::string detail) noexcept
		: status(outcome), backup(std::move(value)), m_diagnostic(std::move(detail)) {}

	const EWorkingCopyPersistenceCodecStatus status = EWorkingCopyPersistenceCodecStatus::CorruptPayload;
	const std::shared_ptr<const WorkingCopyBackup> backup;
	[[nodiscard]] const std::string& Diagnostic() const & noexcept { return m_diagnostic; }
	[[nodiscard]] std::string Diagnostic() && noexcept { return std::move(m_diagnostic); }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EWorkingCopyPersistenceCodecStatus::Succeeded && backup != nullptr;
	}

private:
	std::string m_diagnostic;
};

struct EditorSessionManifestEncodeResult final {
	EditorSessionManifestEncodeResult() = default;
	EditorSessionManifestEncodeResult(EWorkingCopyPersistenceCodecStatus outcome,
		std::string value, std::string detail) noexcept
		: status(outcome), m_payload(std::move(value)), m_diagnostic(std::move(detail)) {}

	const EWorkingCopyPersistenceCodecStatus status = EWorkingCopyPersistenceCodecStatus::InvalidRecord;
	[[nodiscard]] const std::string& Payload() const & noexcept { return m_payload; }
	[[nodiscard]] std::string Payload() && noexcept { return std::move(m_payload); }
	[[nodiscard]] const std::string& Diagnostic() const & noexcept { return m_diagnostic; }
	[[nodiscard]] std::string Diagnostic() && noexcept { return std::move(m_diagnostic); }

	[[nodiscard]] bool Succeeded() const noexcept { return status == EWorkingCopyPersistenceCodecStatus::Succeeded; }

private:
	std::string m_payload;
	std::string m_diagnostic;
};

struct EditorSessionManifestDecodeResult final {
	EditorSessionManifestDecodeResult() = default;
	EditorSessionManifestDecodeResult(EWorkingCopyPersistenceCodecStatus outcome,
		std::shared_ptr<const EditorSessionManifest> value, std::string detail) noexcept
		: status(outcome), manifest(std::move(value)), m_diagnostic(std::move(detail)) {}

	const EWorkingCopyPersistenceCodecStatus status = EWorkingCopyPersistenceCodecStatus::CorruptPayload;
	const std::shared_ptr<const EditorSessionManifest> manifest;
	[[nodiscard]] const std::string& Diagnostic() const & noexcept { return m_diagnostic; }
	[[nodiscard]] std::string Diagnostic() && noexcept { return std::move(m_diagnostic); }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EWorkingCopyPersistenceCodecStatus::Succeeded && manifest != nullptr;
	}

private:
	std::string m_diagnostic;
};

/*! 
	@brief JSON persistence codec with no storage, UI, or process dependency.

	V1 only accepts the registered text input type `workbench.editor.text`. Unknown input
	types are terminally rejected so callers cannot accidentally restore opaque extension
	state with the wrong owner. Future registries may add type-specific decoders without
	changing the persisted working-copy key or allowing a partial manifest.
*/
class CWorkingCopyPersistenceCodec final {
public:

	//! Deterministic non-cryptographic FNV-1a 64 checksum, serialized as 16 lower-case hex digits.
	[[nodiscard]] static std::string ComputeContentChecksum(std::string_view content) noexcept;
	[[nodiscard]] static WorkingCopyBackupEncodeResult EncodeBackup(const WorkingCopyBackup& backup) noexcept;
	[[nodiscard]] static WorkingCopyBackupDecodeResult DecodeBackup(std::string_view payload) noexcept;
	[[nodiscard]] static EditorSessionManifestEncodeResult EncodeSession(const EditorSessionManifest& manifest) noexcept;
	[[nodiscard]] static EditorSessionManifestDecodeResult DecodeSession(std::string_view payload) noexcept;
};

} // namespace workbench::editor::persistence
