/*! @file
 * @brief Presentation-neutral backup and editor-session DTOs.
 */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace workbench::editor::persistence {

//! The persisted input kind is shared by capture, adoption and the V1 codec.
inline constexpr std::string_view kWorkingCopyTextInputTypeId = "workbench.editor.text";
inline constexpr std::uint32_t kWorkingCopyBackupFormatVersion = 1;
inline constexpr std::uint32_t kEditorSessionManifestFormatVersion = 1;
inline constexpr std::size_t kMaximumWorkingCopyPersistenceIdBytes = 512;
inline constexpr std::size_t kMaximumWorkingCopyPersistenceResourceBytes = 64 * 1024;
inline constexpr std::size_t kMaximumWorkingCopyPersistenceContentBytes = 512 * 1024;
inline constexpr std::size_t kMaximumEditorSessionInputs = 1024;
inline constexpr std::size_t kMaximumEditorSessionUntypedStateBytes = 16 * 1024;
//! Largest integer that remains exact in the JSON persistence representation.
inline constexpr std::uint64_t kMaximumWorkingCopyPersistenceGeneration = UINT64_C(9007199254740991);

//! Validates bounded UTF-8 independently from the smaller per-entry storage transport limit.
[[nodiscard]] bool IsValidWorkingCopyPersistenceUtf8(
	std::string_view value, bool allowEmpty, std::size_t maximumLength) noexcept;

//! Values become durable identity components and must remain bounded UTF-8 without NUL.
[[nodiscard]] constexpr bool IsValidWorkingCopyPersistenceId(
	std::string_view value, std::size_t maximumLength = kMaximumWorkingCopyPersistenceIdBytes) noexcept
{
	return !value.empty() && value.size() <= maximumLength && value.find('\0') == std::string_view::npos;
}

/*! 
	@brief Logical ownership boundary for backup and session records.

	Neither field identifies a process, HWND, display title, nor physical storage path.
	A missing workspaceId denotes the profile-wide logical workspace scope.
*/
class WorkingCopyPersistenceScope final {
public:
	WorkingCopyPersistenceScope() = default;
	explicit WorkingCopyPersistenceScope(std::string profile) noexcept
		: WorkingCopyPersistenceScope(std::move(profile), std::nullopt) {}
	WorkingCopyPersistenceScope(std::string profile, std::optional<std::string> workspace) noexcept
		: m_profile(std::move(profile)), m_workspace(std::move(workspace)) {}
	[[nodiscard]] const auto& ProfileId() const noexcept { return m_profile; }
	[[nodiscard]] const auto& WorkspaceId() const noexcept { return m_workspace; }
	[[nodiscard]] bool IsValid() const noexcept;
	[[nodiscard]] bool operator==(const WorkingCopyPersistenceScope& other) const noexcept
	{
		return m_profile == other.m_profile && m_workspace == other.m_workspace;
	}

private:
	std::string m_profile;
	std::optional<std::string> m_workspace;
};

/*! 
	@brief Stable working-copy key used by backups and session backup references.

	Exactly one of canonicalResource and opaqueId is present. canonicalResource is the
	canonical URI text supplied by a resource service; it is never a display label or
	filesystem path chosen by this layer.
*/
class WorkingCopyPersistenceIdentity final {
public:
	WorkingCopyPersistenceIdentity() = default;
	WorkingCopyPersistenceIdentity(std::string type, std::optional<std::string> resource,
		std::optional<std::string> opaque = {}) noexcept
		: m_type(std::move(type)), m_resource(std::move(resource)), m_opaque(std::move(opaque)) {}
	[[nodiscard]] const auto& TypeId() const noexcept { return m_type; }
	[[nodiscard]] const auto& CanonicalResource() const noexcept { return m_resource; }
	[[nodiscard]] const auto& OpaqueId() const noexcept { return m_opaque; }
	[[nodiscard]] bool IsValid() const noexcept;
	[[nodiscard]] bool operator==(const WorkingCopyPersistenceIdentity& other) const noexcept
	{
		return m_type == other.m_type && m_opaque == other.m_opaque
			&& m_resource == other.m_resource;
	}

private:
	std::string m_type;
	std::optional<std::string> m_resource;
	std::optional<std::string> m_opaque;
};

enum class EWorkingCopyTextEncoding : std::uint8_t {
	Utf8,
	Utf8WithBom,
	Utf16Le,
	Utf16Be,
	Windows1252,
	Unknown,
};

enum class EWorkingCopyEol : std::uint8_t {
	Lf,
	CrLf,
	Cr,
	Unknown,
};

/*! 
	@brief One complete dirty working-copy backup generation.

	checksum is the fixed-width lower-case hexadecimal FNV-1a 64 checksum of content.
	It is deliberately a deterministic corruption detector, not a cryptographic
	integrity or authentication mechanism.
*/
struct WorkingCopyBackup final {
	const WorkingCopyPersistenceScope scope;
	const WorkingCopyPersistenceIdentity identity;
	const std::uint64_t generation = 0;
	const std::uint64_t contentVersion = 0;
	const std::string checksum;
	const EWorkingCopyTextEncoding encoding = EWorkingCopyTextEncoding::Unknown;
	const EWorkingCopyEol eol = EWorkingCopyEol::Unknown;
	const bool dirty = false;
	const std::string content;

	[[nodiscard]] bool IsValid() const noexcept;
	//! Reject stale generations and metadata before comparing potentially large content.
	[[nodiscard]] bool operator==(const WorkingCopyBackup& other) const noexcept
	{
		return this == &other || (std::tie(generation, contentVersion) == std::tie(other.generation, other.contentVersion)
			&& encoding == other.encoding && eol == other.eol
			&& dirty == other.dirty && scope == other.scope
			&& identity == other.identity && checksum == other.checksum
			&& content == other.content);
	}
};

/*! 
	@brief Versioned, untyped editor input descriptor persisted in a session manifest.

	state is owned by the registered input type and intentionally remains opaque to the
	persistence layer. It must never contain document contents; content recovery is
	through the optional backupGeneration and the corresponding working-copy identity.
*/
struct EditorSessionInputDescriptor final {
	const std::string inputId;
	//! Registered editor-input type, independent from the working-copy model type.
	const std::string inputTypeId;
	const WorkingCopyPersistenceIdentity workingCopyIdentity;
	const std::uint32_t stateVersion = 1;
	const std::string state;
	const std::optional<std::uint64_t> backupGeneration;

	[[nodiscard]] bool IsValid() const noexcept;
	[[nodiscard]] bool operator==(const EditorSessionInputDescriptor& other) const noexcept
	{
		return backupGeneration == other.backupGeneration && stateVersion == other.stateVersion
			&& inputId == other.inputId && inputTypeId == other.inputTypeId
			&& workingCopyIdentity == other.workingCopyIdentity && state == other.state;
	}
};

/*! 
	@brief One logical editor-group manifest, separate from workbench layout persistence.

	The V1 format contains exactly one logical group ID. A manifest does not persist
	window geometry, focus coordinates, process identity, or any backup content bytes.
*/
struct EditorSessionManifest final {
	const WorkingCopyPersistenceScope scope;
	const std::uint64_t generation = 0;
	const std::string logicalGroupId;
	const std::optional<std::string> activeInputId;
	const std::vector<EditorSessionInputDescriptor> inputs;

	[[nodiscard]] bool IsValid() const noexcept;
};

} // namespace workbench::editor::persistence
