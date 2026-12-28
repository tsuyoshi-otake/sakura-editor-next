/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"

#include "workbench/workspace/WorkspaceArtifactDocumentService.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

namespace workbench::workspace {
namespace {

using Status = EWorkspaceArtifactDocumentStatus;

constexpr std::size_t kMaximumTrackedDocuments = 2U * 257U;
constexpr std::size_t kMaximumBatchFolders = 64U;

const wchar_t* ArtifactMemberName(EWorkspaceArtifactDocumentKind kind) noexcept
{
	switch (kind) {
	case EWorkspaceArtifactDocumentKind::Tasks: return L"tasks";
	case EWorkspaceArtifactDocumentKind::Launch: return L"launch";
	}
	return L"";
}

WorkspaceArtifactDocumentResult Failure(EWorkspaceArtifactDocumentStatus status, std::string diagnostic)
{
	return { status, std::nullopt, std::move(diagnostic) };
}

WorkspaceArtifactDocumentResult JsoncFailure(const platform::serialization::JsoncDiagnostic& diagnostic)
{
	using EJsonc = platform::serialization::EJsoncDiagnosticCode;
	auto status = EWorkspaceArtifactDocumentStatus::JsoncParseFailed;
	if (diagnostic.code == EJsonc::InputTooLarge) status = EWorkspaceArtifactDocumentStatus::InputTooLarge;
	else if (diagnostic.code == EJsonc::InvalidUtf8) status = EWorkspaceArtifactDocumentStatus::InvalidUtf8;
	else if (diagnostic.code == EJsonc::DuplicateKey) status = EWorkspaceArtifactDocumentStatus::DuplicateKey;
	return { status, diagnostic, "workspace artifact JSONC document was rejected" };
}

bool IsArray(const platform::serialization::JsoncValue& value) noexcept
{
	return std::holds_alternative<platform::serialization::JsoncValue::Array>(value.Value());
}

bool IsString(const platform::serialization::JsoncValue& value) noexcept
{
	return std::holds_alternative<std::wstring>(value.Value());
}

} // namespace

std::optional<std::wstring> CWorkspaceArtifactDocumentService::MakeKey(
	EWorkspaceArtifactDocumentKind kind,
	EWorkspaceArtifactDocumentSource source,
	const std::optional<platform::uri::Uri>& folderUri)
{
	if (ArtifactMemberName(kind)[0] == L'\0') return std::nullopt;
	if (source == EWorkspaceArtifactDocumentSource::WorkspaceFile) {
		if (folderUri) return std::nullopt;
		return std::wstring(L"workspace/") + ArtifactMemberName(kind);
	}
	if (source != EWorkspaceArtifactDocumentSource::Folder || !folderUri) return std::nullopt;
	const auto identity = ResourceIdentity(*folderUri);
	if (identity.empty()) return std::nullopt;
	try {
		std::wstring key(L"folder/");
		key.reserve(key.size() + identity.size() + 16U);
		key += ArtifactMemberName(kind);
		key += L"/";
		key += identity;
		return key;
	}
	catch (const std::bad_alloc&) {
		return std::nullopt;
	}
	catch (const std::length_error&) {
		return std::nullopt;
	}
}

std::wstring CWorkspaceArtifactDocumentService::ResourceIdentity(const platform::uri::Uri& resource) noexcept
{
	if (resource.Scheme().empty() || resource.Path().empty() || resource.Query() || resource.Fragment()) return {};
	return platform::foundation::CallbackBoundary::Invoke([&] {
		return platform::uri::UriIdentityService::MakeComparisonKey(resource);
	}, []() noexcept { return std::wstring{}; });
}

bool CWorkspaceArtifactDocumentService::IsSchemaValid(
	EWorkspaceArtifactDocumentKind kind,
	const platform::serialization::JsoncValue::Object& artifact) noexcept
{
	auto optionalString = [&artifact](const wchar_t* key) {
		const auto found = artifact.find(key);
		return found == artifact.end() || IsString(found->second);
	};
	auto optionalArray = [&artifact](const wchar_t* key) {
		const auto found = artifact.find(key);
		return found == artifact.end() || IsArray(found->second);
	};
	switch (kind) {
	case EWorkspaceArtifactDocumentKind::Tasks:
		return optionalString(L"version") && optionalArray(L"tasks");
	case EWorkspaceArtifactDocumentKind::Launch:
		return optionalString(L"version") && optionalArray(L"configurations") && optionalArray(L"compounds");
	}
	return false;
}

WorkspaceArtifactDocumentResult CWorkspaceArtifactDocumentService::Apply(WorkspaceArtifactDocumentUpdate update)
{
	if (update.generation == 0 || update.revision == 0) {
		return Failure(EWorkspaceArtifactDocumentStatus::InvalidSource, "artifact generation and revision are required");
	}
	auto identity = ResourceIdentity(update.resource);
	if (identity.empty()) return Failure(Status::InvalidResource, "artifact resource is invalid");
	auto key = MakeKey(update.kind, update.source, update.folderUri);
	if (!key) return Failure(Status::InvalidSource, "artifact source shape is invalid");
	const auto current = Snapshot();
	if (current.stopped) return Failure(Status::Stopped, "workspace artifact service is stopped");
	if (update.generation < current.generation) {
		return Failure(Status::StaleGeneration, "artifact update belongs to an older generation");
	}

	const auto parsed = platform::serialization::CJsoncDocument::Parse(update.utf8);
	if (!parsed.Succeeded()) return JsoncFailure(*parsed.Diagnostic());
	const auto* root = std::get_if<platform::serialization::JsoncValue::Object>(&parsed.Document()->Value());
	if (!root) return Failure(EWorkspaceArtifactDocumentStatus::RootMustBeObject, "artifact document root must be an object");

	std::optional<platform::serialization::JsoncValue::Object> artifact;
	if (update.source == EWorkspaceArtifactDocumentSource::WorkspaceFile) {
		const auto member = root->find(ArtifactMemberName(update.kind));
		if (member != root->end()) {
			const auto* object = std::get_if<platform::serialization::JsoncValue::Object>(&member->second.Value());
			if (!object) return Failure(EWorkspaceArtifactDocumentStatus::ArtifactMustBeObject, "workspace artifact member must be an object");
			artifact = *object;
		}
	} else {
		artifact = *root;
	}
	if (artifact && !IsSchemaValid(update.kind, *artifact)) {
		return Failure(EWorkspaceArtifactDocumentStatus::InvalidSchema, "workspace artifact schema is invalid");
	}

	TrackedDocument tracked{ std::move(identity), update.revision };
	if (artifact) {
		tracked.document = std::make_shared<const WorkspaceArtifactDocument>(
			update.kind, update.source, std::move(update.folderUri), std::move(update.resource),
			update.generation, update.revision, std::move(update.utf8), *root, std::move(*artifact));
	}
	return Publish(Mutation::Update, update.generation, std::move(*key), std::move(tracked));
}

WorkspaceArtifactDocumentResult CWorkspaceArtifactDocumentService::Remove(WorkspaceArtifactDocumentRemoval removal)
{
	if (removal.generation == 0 || removal.revision == 0) {
		return Failure(Status::InvalidSource, "artifact generation and revision are required");
	}
	auto identity = ResourceIdentity(removal.resource);
	if (identity.empty()) return Failure(Status::InvalidResource, "artifact resource is invalid");
	auto key = MakeKey(removal.kind, removal.source, removal.folderUri);
	if (!key) return Failure(Status::InvalidSource, "artifact source shape is invalid");
	return Publish(Mutation::Removal, removal.generation, std::move(*key),
		{ std::move(identity), removal.revision });
}

WorkspaceArtifactDocumentResult CWorkspaceArtifactDocumentService::Publish(
	Mutation mutation, std::uint64_t generation, std::wstring key, TrackedDocument tracked)
{
	// Empty entries retain their revision. A stale update must not resurrect
	// a removed folder override or replace the current workspace fallback.
	const bool present = tracked.document != nullptr;
	std::optional<WorkspaceArtifactDocumentServiceSnapshot> notification;
	Documents retired;
	auto result = m_model.Write([&](Model& model) -> WorkspaceArtifactDocumentResult {
		if (model.stopped) return Failure(Status::Stopped, "workspace artifact service is stopped");
		if (generation < model.generation) {
			return Failure(Status::StaleGeneration, mutation == Mutation::Update
				? "artifact update belongs to an older generation" : "artifact removal belongs to an older generation");
		}
		bool wasPresent = false;
		if (generation > model.generation) {
			// Build the first node before replacing the old generation.
			retired.emplace(std::move(key), std::move(tracked));
			model.documents.swap(retired);
			model.generation = generation;
			model.acceptedDocuments = 0;
		} else if (const auto found = model.documents.find(key); found != model.documents.end()) {
			if (tracked.revision <= found->second.revision) {
				return Failure(Status::StaleRevision, mutation == Mutation::Update
					? "artifact update revision is not newer" : "artifact removal revision is not newer");
			}
			if (found->second.resourceIdentity != tracked.resourceIdentity) {
				return Failure(Status::DuplicateSource, "artifact source identity changed within one generation");
			}
			wasPresent = found->second.document != nullptr;
			std::swap(found->second, tracked);
		} else {
			if (model.documents.size() >= kMaximumTrackedDocuments) {
				return Failure(Status::MaximumDocumentsExceeded, "workspace artifact document limit exceeded");
			}
			model.documents.emplace(std::move(key), std::move(tracked));
		}
		if (present && !wasPresent) ++model.acceptedDocuments;
		if (!present && wasPresent) --model.acceptedDocuments;
		notification.emplace(model.Snapshot());
		return { present ? Status::Applied : Status::Cleared, std::nullopt,
			mutation == Mutation::Removal ? "workspace artifact resource is missing" : "" };
	});
	if (notification) Notify(*notification);
	return result;
}

WorkspaceArtifactDocumentResult CWorkspaceArtifactDocumentService::BeginGeneration(std::uint64_t generation) noexcept
{
	if (generation == 0) return Failure(Status::InvalidSource, "artifact generation is required");
	Documents retired;
	auto result = m_model.Write([&](Model& model) -> WorkspaceArtifactDocumentResult {
		if (model.stopped) return Failure(Status::Stopped, "workspace artifact service is stopped");
		if (generation < model.generation) return Failure(Status::StaleGeneration, "artifact generation is older");
		if (generation == model.generation) return { Status::Applied, std::nullopt, "workspace artifact generation is current" };
		model.documents.swap(retired);
		model.generation = generation;
		model.acceptedDocuments = 0;
		return { Status::Cleared, std::nullopt, "workspace artifact generation established" };
	});
	if (result.status == Status::Cleared) Notify({ generation, false, 0 });
	return result;
}

WorkspaceArtifactDocumentResult CWorkspaceArtifactDocumentService::Stop() noexcept
{
	// Listener destruction may call back into an already stopped service.
	Documents documents;
	std::shared_ptr<ListenerRegistry> listeners;
	return m_model.Write([&](Model& model) -> WorkspaceArtifactDocumentResult {
		if (model.stopped) return Failure(Status::Stopped, "workspace artifact service is stopped");
		model.stopped = true;
		model.acceptedDocuments = 0;
		model.documents.swap(documents);
		listeners = std::move(model.listeners);
		return { Status::Cleared, std::nullopt, "workspace artifact service stopped" };
	});
}

AcceptedArtifact CWorkspaceArtifactDocumentService::Resolve(
	const Documents& documents, EWorkspaceArtifactDocumentKind kind,
	const std::optional<platform::uri::Uri>& folderUri)
{
	if (folderUri) {
		if (const auto key = MakeKey(kind, EWorkspaceArtifactDocumentSource::Folder, folderUri)) {
			if (const auto found = documents.find(*key); found != documents.end() && found->second.document) {
				return found->second.document;
			}
		}
	}
	const auto key = MakeKey(kind, EWorkspaceArtifactDocumentSource::WorkspaceFile, std::nullopt);
	if (!key) return {};
	const auto found = documents.find(*key);
	if (found == documents.end()) return {};
	return found->second.document;
}

TasksDocumentSnapshot CWorkspaceArtifactDocumentService::Tasks(const std::optional<platform::uri::Uri>& folderUri) const
{
	return m_model.Read([&](const Model& model) {
		return TasksDocumentSnapshot{ Resolve(model.documents, EWorkspaceArtifactDocumentKind::Tasks, folderUri) };
	});
}

TasksDocumentBatchSnapshot CWorkspaceArtifactDocumentService::TasksForFolders(
	const std::vector<platform::uri::Uri>& folderUris) const
{
	return m_model.Read([&](const Model& model) -> TasksDocumentBatchSnapshot {
		const auto snapshot = model.Snapshot();
		if (folderUris.size() > kMaximumBatchFolders) {
			return { ETasksDocumentBatchStatus::TooManyFolders, snapshot, {} };
		}
		for (const auto& folderUri : folderUris) {
			if (ResourceIdentity(folderUri).empty()) {
				return { ETasksDocumentBatchStatus::InvalidFolder, snapshot, {} };
			}
		}
		if (snapshot.stopped) {
			return { ETasksDocumentBatchStatus::Stopped, snapshot,
				std::vector<TasksDocumentSnapshot>(folderUris.size()) };
		}
		std::vector<TasksDocumentSnapshot> selected;
		selected.reserve(folderUris.size());
		for (const auto& folderUri : folderUris) {
			selected.push_back({ Resolve(model.documents, EWorkspaceArtifactDocumentKind::Tasks, folderUri) });
		}
		return { ETasksDocumentBatchStatus::Applied, snapshot, std::move(selected) };
	});
}

LaunchDocumentSnapshot CWorkspaceArtifactDocumentService::Launch(const std::optional<platform::uri::Uri>& folderUri) const
{
	return m_model.Read([&](const Model& model) {
		return LaunchDocumentSnapshot{ Resolve(model.documents, EWorkspaceArtifactDocumentKind::Launch, folderUri) };
	});
}

WorkspaceArtifactDocumentServiceSnapshot CWorkspaceArtifactDocumentService::Snapshot() const
{
	return m_model.Read([](const Model& model) { return model.Snapshot(); });
}

CWorkspaceArtifactDocumentService::Observation CWorkspaceArtifactDocumentService::Observe(Listener listener)
{
	if (!listener) return {};
	auto target = std::make_shared<const Listener>(std::move(listener));
	return m_model.Write([&](Model& model) -> Observation {
		if (model.stopped || model.nextSubscriptionId == (std::numeric_limits<std::uint64_t>::max)()) return {};
		auto connection = ListenerRegistry::AttachPrepared(model.listeners, model.nextSubscriptionId,
			target, (std::numeric_limits<std::size_t>::max)());
		if (connection) ++model.nextSubscriptionId;
		return connection;
	});
}

void CWorkspaceArtifactDocumentService::Notify(const WorkspaceArtifactDocumentServiceSnapshot& snapshot)
{
	using Batch = std::vector<std::shared_ptr<const Listener>>;
	const auto batch = m_model.Read([](const Model& model) {
		return model.stopped ? Batch{} : model.listeners->Snapshot();
	});
	// Pin the full batch first. Copy each callback outside the model lock,
	// keeping per-delivery value semantics even if a capture re-enters the
	// service. A throwing copy cannot starve later listeners.
	std::vector<Listener> listeners;
	listeners.reserve(batch.size());
	for (const auto& target : batch) {
		(void)platform::foundation::CallbackBoundary::Try([&] { listeners.push_back(*target); });
	}
	for (const auto& listener : listeners) {
		(void)platform::foundation::CallbackBoundary::Try([&] { listener(snapshot); });
	}
}

} // namespace workbench::workspace
