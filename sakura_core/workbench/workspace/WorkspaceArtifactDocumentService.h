/*! @file
 * @brief Pure routing and retention for workspace task/debug/recommendation documents.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "platform/foundation/ListenerRegistry.h"
#include "platform/foundation/LockedModel.h"
#include <sakura/serialization/JsoncDocument.h>
#include <sakura/uri/UriIdentity.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace workbench::workspace {

//! These documents belong to their eventual task and debug owners. They are
//! intentionally not configuration sources.
enum class EWorkspaceArtifactDocumentKind : std::uint8_t {
	Tasks,
	Launch,
};

//! A workspace-file member is the fallback for a folder-specific `.vscode`
//! document. A folder document wins only for its matching canonical folder URI.
enum class EWorkspaceArtifactDocumentSource : std::uint8_t {
	WorkspaceFile,
	Folder,
};

enum class EWorkspaceArtifactDocumentStatus : std::uint8_t {
	Applied,
	Cleared,
	StaleGeneration,
	StaleRevision,
	Stopped,
	InvalidSource,
	InvalidResource,
	InputTooLarge,
	InvalidUtf8,
	JsoncParseFailed,
	DuplicateKey,
	RootMustBeObject,
	ArtifactMustBeObject,
	InvalidSchema,
	DuplicateSource,
	MaximumDocumentsExceeded,
};

//! Input is supplied by a filesystem/watch adapter. The service owns neither
//! I/O nor watch handles, and does not expose Win32 concepts.
class WorkspaceArtifactDocumentUpdate final {
	friend class CWorkspaceArtifactDocumentService;
public:
	WorkspaceArtifactDocumentUpdate(EWorkspaceArtifactDocumentKind kindValue,
		EWorkspaceArtifactDocumentSource sourceValue, std::optional<platform::uri::Uri> folder,
		platform::uri::Uri uri, std::uint64_t generationValue, std::uint64_t revisionValue, std::string text)
		: kind(kindValue), source(sourceValue), folderUri(std::move(folder)), resource(std::move(uri)),
		  generation(generationValue), revision(revisionValue), utf8(std::move(text)) {}

private:
	EWorkspaceArtifactDocumentKind kind;
	EWorkspaceArtifactDocumentSource source;
	std::optional<platform::uri::Uri> folderUri;
	platform::uri::Uri resource;
	std::uint64_t generation;
	std::uint64_t revision;
	std::string utf8;
};

//! A confirmed missing resource is distinct from corrupt content: it removes
//! only that source contribution so normal workspace-file fallback can resume.
struct WorkspaceArtifactDocumentRemoval final {
	const EWorkspaceArtifactDocumentKind kind = EWorkspaceArtifactDocumentKind::Tasks;
	const EWorkspaceArtifactDocumentSource source = EWorkspaceArtifactDocumentSource::WorkspaceFile;
	const std::optional<platform::uri::Uri> folderUri;
	const platform::uri::Uri resource;
	const std::uint64_t generation = 0;
	const std::uint64_t revision = 0;
};

//! Retains the complete JSONC source and root object. `artifact` is either the
//! whole folder document or the corresponding `.code-workspace` section;
//! unrelated workspace-file fields are therefore preserved in `root`.
struct WorkspaceArtifactDocument final {
	const EWorkspaceArtifactDocumentKind kind = EWorkspaceArtifactDocumentKind::Tasks;
	const EWorkspaceArtifactDocumentSource source = EWorkspaceArtifactDocumentSource::WorkspaceFile;
	const std::optional<platform::uri::Uri> folderUri;
	const platform::uri::Uri resource;
	const std::uint64_t generation = 0;
	const std::uint64_t revision = 0;
	const std::string rawJsonc;
	const platform::serialization::JsoncValue::Object root;
	const platform::serialization::JsoncValue::Object artifact;
};

//! Pin one immutable accepted revision. Multiple folders can select the
//! same workspace fallback without copying a JSON tree for every selection.
using AcceptedArtifact = std::shared_ptr<const WorkspaceArtifactDocument>;
struct TasksDocumentSnapshot final { const AcceptedArtifact document{}; };
struct LaunchDocumentSnapshot final { const AcceptedArtifact document{}; };

struct WorkspaceArtifactDocumentServiceSnapshot final {
	const std::uint64_t generation = 0;
	const bool stopped = false;
	const std::size_t acceptedDocuments = 0;
};

//! A bounded, order-preserving Tasks selection pinned under one service lock.
//! `documents[index]` belongs only to `folderUris[index]`; no caller can infer
//! a default folder from the batch.  A stopped service still returns an empty
//! entry for each requested folder so positional correspondence is explicit.
enum class ETasksDocumentBatchStatus : std::uint8_t {
	Applied,
	Stopped,
	TooManyFolders,
	InvalidFolder,
};

struct TasksDocumentBatchSnapshot final {
	const ETasksDocumentBatchStatus status = ETasksDocumentBatchStatus::InvalidFolder;
	const WorkspaceArtifactDocumentServiceSnapshot service;
	const std::vector<TasksDocumentSnapshot> documents;

	[[nodiscard]] bool Succeeded() const noexcept { return status == ETasksDocumentBatchStatus::Applied; }
};

struct WorkspaceArtifactDocumentResult final {
	WorkspaceArtifactDocumentResult() = default;
	WorkspaceArtifactDocumentResult(EWorkspaceArtifactDocumentStatus outcome,
		std::optional<platform::serialization::JsoncDiagnostic> parseError, std::string detail) noexcept
		: status(outcome), m_jsoncDiagnostic(std::move(parseError)), m_diagnostic(std::move(detail)) {}

	const EWorkspaceArtifactDocumentStatus status = EWorkspaceArtifactDocumentStatus::InvalidSource;
	[[nodiscard]] const auto& JsoncDiagnostic() const noexcept { return m_jsoncDiagnostic; }
	[[nodiscard]] const std::string& Diagnostic() const noexcept { return m_diagnostic; }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EWorkspaceArtifactDocumentStatus::Applied
			|| status == EWorkspaceArtifactDocumentStatus::Cleared;
	}

private:
	std::optional<platform::serialization::JsoncDiagnostic> m_jsoncDiagnostic;
	std::string m_diagnostic;
};

//! A pure, revisioned router. Folder documents have explicit higher precedence
//! than workspace-file members for their folder only. Invalid incoming data never
//! replaces a last accepted document. There is deliberately no Task/DAP execution
//! adapter here.
class CWorkspaceArtifactDocumentService final {
public:
	using Listener = std::function<void(const WorkspaceArtifactDocumentServiceSnapshot&)>;
	class IObservation {
	public:
		virtual ~IObservation() = default;
	};
	using Observation = std::unique_ptr<IObservation>;

	[[nodiscard]] WorkspaceArtifactDocumentResult Apply(WorkspaceArtifactDocumentUpdate update);
	[[nodiscard]] WorkspaceArtifactDocumentResult Remove(WorkspaceArtifactDocumentRemoval removal);
	//! Establishes an empty newer workspace generation before any documents exist.
	[[nodiscard]] WorkspaceArtifactDocumentResult BeginGeneration(std::uint64_t generation) noexcept;
	[[nodiscard]] WorkspaceArtifactDocumentResult Stop() noexcept;
	[[nodiscard]] WorkspaceArtifactDocumentResult Dispose() noexcept { return Stop(); }

	[[nodiscard]] TasksDocumentSnapshot Tasks(const std::optional<platform::uri::Uri>& folderUri = std::nullopt) const;
	//! Resolves at most 64 explicit folder URIs with the corresponding service
	//! generation/stopped state under one mutex acquisition.  The legacy Tasks()
	//! API remains available for single-source consumers.
	[[nodiscard]] TasksDocumentBatchSnapshot TasksForFolders(const std::vector<platform::uri::Uri>& folderUris) const;
	[[nodiscard]] LaunchDocumentSnapshot Launch(const std::optional<platform::uri::Uri>& folderUri = std::nullopt) const;
	[[nodiscard]] WorkspaceArtifactDocumentServiceSnapshot Snapshot() const;

	//! Listener delivery is model-only. Filesystem watchers remain external and
	//! call Apply themselves. Stop clears subscribers before future updates.
	//! An empty observation means rejection. Release detaches future batches.
	//! Acquired callbacks may finish and must own the state they access.
	[[nodiscard]] Observation Observe(Listener listener);

private:
	class TrackedDocument final {
		friend class CWorkspaceArtifactDocumentService;
	public:
		TrackedDocument(std::wstring identity, std::uint64_t sourceRevision)
			: resourceIdentity(std::move(identity)), revision(sourceRevision) {}

	private:
		std::wstring resourceIdentity;
		std::uint64_t revision;
		AcceptedArtifact document;
	};

	[[nodiscard]] static std::optional<std::wstring> MakeKey(
		EWorkspaceArtifactDocumentKind kind,
		EWorkspaceArtifactDocumentSource source,
		const std::optional<platform::uri::Uri>& folderUri);
	[[nodiscard]] static std::wstring ResourceIdentity(const platform::uri::Uri& resource) noexcept;
	[[nodiscard]] static bool IsSchemaValid(
		EWorkspaceArtifactDocumentKind kind,
		const platform::serialization::JsoncValue::Object& artifact) noexcept;
	using Documents = std::map<std::wstring, TrackedDocument, std::less<>>;
	using ListenerRegistry = platform::foundation::ListenerRegistry<std::uint64_t, Listener, IObservation>;
	enum class Mutation { Update, Removal };
	[[nodiscard]] WorkspaceArtifactDocumentResult Publish(
		Mutation mutation, std::uint64_t generation, std::wstring key, TrackedDocument tracked);
	[[nodiscard]] static AcceptedArtifact Resolve(
		const Documents& documents, EWorkspaceArtifactDocumentKind kind,
		const std::optional<platform::uri::Uri>& folderUri);
	void Notify(const WorkspaceArtifactDocumentServiceSnapshot& snapshot);

	class Model final {
		friend class CWorkspaceArtifactDocumentService;
		[[nodiscard]] WorkspaceArtifactDocumentServiceSnapshot Snapshot() const noexcept
		{
			return { generation, stopped, acceptedDocuments };
		}
		std::uint64_t generation = 0;
		bool stopped = false;
		std::size_t acceptedDocuments = 0;
		Documents documents;
		std::shared_ptr<ListenerRegistry> listeners = std::make_shared<ListenerRegistry>();
		std::uint64_t nextSubscriptionId = 1;
	};
	platform::foundation::LockedModel<Model> m_model;
};

} // namespace workbench::workspace
