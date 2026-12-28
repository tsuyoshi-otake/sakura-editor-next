/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <sakura/uri/UriIdentity.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

//! UI-independent editor input and resolved-document state for the workbench.
namespace workbench::editor {

//! Keep the default retention window aligned across Core and working-copy replay.
inline constexpr std::size_t kDefaultEditorReplayCapacity = 4096;

//! External identifiers are deliberately bounded before they become replay keys or registry identities.
inline constexpr std::size_t kMaxEditorOperationIdLength = 256;
inline constexpr std::size_t kMaxEditorInputIdLength = 256;
inline constexpr std::size_t kMaxEditorOpaqueDocumentIdLength = 512;
inline constexpr std::size_t kMaxEditorResourceComparisonKeyLength = 64 * 1024;

[[nodiscard]] constexpr bool IsValidEditorExternalId(std::string_view value, std::size_t maximumLength) noexcept
{
	return !value.empty() && value.size() <= maximumLength && value.find('\0') == std::string_view::npos;
}

//! The identity of a resolved document. A resource URI and an opaque identity are mutually exclusive.
class EditorDocumentIdentity final {
public:
	EditorDocumentIdentity() = default;
	[[nodiscard]] static EditorDocumentIdentity FromResource(platform::uri::Uri resource)
	{
		return EditorDocumentIdentity(std::move(resource), std::nullopt);
	}
	[[nodiscard]] static EditorDocumentIdentity FromOpaque(std::string id)
	{
		return EditorDocumentIdentity(std::nullopt, std::move(id));
	}
	[[nodiscard]] const auto& Resource() const noexcept { return m_resource; }
	[[nodiscard]] const auto& OpaqueId() const noexcept { return m_opaqueId; }
	[[nodiscard]] bool IsValid() const noexcept;
	//! Builds the canonical, bounded registry key. It catches allocation failures so request validation stays terminal.
	[[nodiscard]] bool TryComparisonKey(std::wstring& key) const noexcept;

private:
	EditorDocumentIdentity(std::optional<platform::uri::Uri> resource, std::optional<std::string> opaqueId)
		: m_resource(std::move(resource)), m_opaqueId(std::move(opaqueId)) {}

	std::optional<platform::uri::Uri> m_resource;
	std::optional<std::string> m_opaqueId;
};

//! A visible editor input. inputId is opaque and unique within the one current editor group.
struct EditorInputDescriptor {
	const std::string inputId;
	const EditorDocumentIdentity documentIdentity;

	[[nodiscard]] bool IsValid() const noexcept;
};

//! Resolver output accepted by the synchronous first slice. Open never creates a document before this exists.
struct ResolvedEditorDocument {
	const EditorDocumentIdentity identity;
	const std::uint64_t documentRevision = 0;
	const bool dirty = false;

	[[nodiscard]] bool IsValid() const noexcept;
};

//! Public snapshot of one shared document registry entry.
struct EditorDocumentSnapshot {
	const std::wstring documentKey;
	const EditorDocumentIdentity identity;
	const std::uint64_t documentRevision = 0;
	const bool dirty = false;
	const std::size_t inputReferenceCount = 0;
	const std::size_t resolverReferenceCount = 0;
};

//! Public snapshot of a visible input. It intentionally does not duplicate the resolved document state.
struct EditorInputSnapshot {
	const EditorInputDescriptor descriptor;
	const std::wstring documentKey;
};

struct EditorGroupSnapshot {
	const std::vector<EditorInputSnapshot> inputs;
	const std::optional<std::string> activeInputId;
};

struct EditorCoreSnapshot {
	const std::uint64_t generation = 0;
	const std::uint64_t revision = 0;
	const EditorGroupSnapshot group;
	const std::vector<EditorDocumentSnapshot> documents;
};

enum class EEditorOperationStatus : std::uint8_t {
	Succeeded,
	Cancelled,
	Failed,
	NotApplicable,
};

enum class EEditorOperationReason : std::uint8_t {
	None,
	InvalidOperationId,
	OperationIdConflict,
	RevisionConflict,
	InvalidInput,
	DocumentNotResolved,
	DocumentStateConflict,
	ResolverNotFound,
	InputAlreadyOpen,
	InputNotFound,
	AlreadyActive,
	DocumentNotFound,
	NoDocumentStateChange,
	LegacyBackendFailure,
};

struct EditorOperationMetadata {
	const std::string operationId;
	const std::optional<std::uint64_t> expectedModelRevision;
};

struct OpenResolvedInputRequest {
	const EditorOperationMetadata operation;
	const EditorInputDescriptor input;
	const std::optional<ResolvedEditorDocument> resolvedDocument;
	//! False adopts the input into its group without changing that group's active selection.
	const bool activate = true;
};

//! Equivalent to openTextDocument: retain a resolved model but do not make it visible or active.
struct ResolveDocumentRequest {
	const EditorOperationMetadata operation;
	const std::optional<ResolvedEditorDocument> resolvedDocument;
};

//! Releases one resolver-owned reference. A document is disposed only after this and all input references release.
struct ReleaseDocumentRequest {
	const EditorOperationMetadata operation;
	const EditorDocumentIdentity identity;
};

struct ShowInputRequest {
	const EditorOperationMetadata operation;
	const std::string inputId;
};

struct SetDocumentStateRequest {
	const EditorOperationMetadata operation;
	const std::string inputId;
	const bool dirty = false;
	const std::uint64_t documentRevision = 0;
};

struct CloseInputRequest {
	const EditorOperationMetadata operation;
	const std::string inputId;
};

//! Atomically retargets one visible input to another resolved working-copy document (for example Save As).
struct ReplaceInputDocumentRequest {
	const EditorOperationMetadata operation;
	const std::string inputId;
	const std::optional<ResolvedEditorDocument> resolvedDocument;
};

enum class EEditorCoreChangeKind : std::uint8_t {
	DocumentAdded,
	DocumentResolved,
	DocumentResolverReleased,
	InputOpened,
	ActiveInputChanged,
	DocumentStateChanged,
	//! The input remains in its group position and keeps active selection while its document identity changes.
	InputDocumentReplaced,
	InputClosed,
	DocumentReleased,
};

//! A compact, revisioned event. activeInputId is meaningful for ActiveInputChanged, including an absent value.
struct EditorCoreChange {
	const EEditorCoreChangeKind kind = EEditorCoreChangeKind::InputOpened;
	const std::optional<std::string> inputId;
	const std::optional<std::wstring> documentKey;
	const std::optional<std::string> activeInputId;
	const std::optional<std::uint64_t> documentRevision;
	const std::optional<bool> dirty;
};

struct EditorCoreChangeBatch {
	const std::uint64_t generation = 0;
	const std::uint64_t baseRevision = 0;
	const std::uint64_t revision = 0;
	const std::vector<EditorCoreChange> changes;
};

struct EditorOperationResult {
	const EEditorOperationStatus status = EEditorOperationStatus::Failed;
	const EEditorOperationReason reason = EEditorOperationReason::None;
	const std::uint64_t revision = 0;
	//! True only when a completed request result is returned from the bounded operation replay table.
	const bool replayed = false;
	//! A completed operation and every replay retain one immutable batch.
	const std::shared_ptr<const EditorCoreChangeBatch> changeBatch;
};

using EditorCoreChangeCallback = std::function<void(const EditorCoreChangeBatch&)>;

class IEditorCoreSubscription {
public:
	virtual ~IEditorCoreSubscription() = default;
	virtual void Unsubscribe() noexcept = 0;
	[[nodiscard]] virtual bool IsSubscribed() const noexcept = 0;
};

} // namespace workbench::editor
