/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/editor/EditorCoreService.h"

#include "platform/foundation/ChangeNotifications.h"
#include "workbench/editor/DocumentRegistry.h"
#include "workbench/editor/EditorGroupModel.h"

#include <iterator>
#include <algorithm>
#include <deque>
#include <exception>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <string_view>
#include <utility>

namespace workbench::editor {
namespace {

void AppendField(std::string& output, std::string_view field)
{
	output.append(std::to_string(field.size()));
	output.push_back(':');
	output.append(field);
}

void AppendWideField(std::string& output, std::wstring_view field)
{
	AppendField(output, std::to_string(field.size()));
	for (const auto value : field) {
		AppendField(output, std::to_string(static_cast<unsigned int>(value)));
	}
}

void AppendIdentity(std::string& output, const EditorDocumentIdentity& identity)
{
	std::wstring comparisonKey;
	if (identity.TryComparisonKey(comparisonKey)) {
		AppendField(output, identity.Resource() ? "resource" : "opaque");
		AppendWideField(output, comparisonKey);
	} else {
		AppendField(output, "invalid");
	}
}

void AppendOperation(std::string& output, const EditorOperationMetadata& operation)
{
	if (operation.expectedModelRevision) {
		AppendField(output, "expected");
		AppendField(output, std::to_string(*operation.expectedModelRevision));
	} else {
		AppendField(output, "any-revision");
	}
}

bool HasBoundedResourceComponents(const platform::uri::Uri& uri) noexcept
{
	constexpr std::size_t kReservedKeyOverhead = 256;
	std::size_t total = 0;
	const auto append = [&total](std::size_t count) noexcept {
		if (count > kMaxEditorResourceComparisonKeyLength - kReservedKeyOverhead - total) return false;
		total += count;
		return true;
	};
	return append(uri.Scheme().size()) && append(uri.Authority().size()) && append(uri.Path().size())
		&& append(uri.Query() ? uri.Query()->size() : 0) && append(uri.Fragment() ? uri.Fragment()->size() : 0);
}

bool TryValidatedIdentityKey(const EditorDocumentIdentity& identity, std::wstring& key) noexcept
{
	return identity.IsValid() && identity.TryComparisonKey(key);
}

bool IsValidOperationId(const EditorOperationMetadata& operation) noexcept
{
	return IsValidEditorExternalId(operation.operationId, kMaxEditorOperationIdLength);
}

} // namespace

bool EditorDocumentIdentity::IsValid() const noexcept
{
	const auto& resource = Resource();
	const auto& opaqueId = OpaqueId();
	if (resource.has_value() == opaqueId.has_value()) return false;
	return resource ? HasBoundedResourceComponents(*resource)
		: IsValidEditorExternalId(*opaqueId, kMaxEditorOpaqueDocumentIdLength);
}

bool EditorDocumentIdentity::TryComparisonKey(std::wstring& key) const noexcept
{
	key.clear();
	if (!IsValid()) return false;
	try {
		// Build off to the side. An invalid URI or an allocation failure must never
		// leave a prefix that could be mistaken for a valid identity.
		std::wstring candidate;
		const auto& resource = Resource();
		const auto& opaqueId = OpaqueId();
		if (resource) {
			constexpr std::wstring_view prefix = L"resource:";
			// Remote targets and POSIX paths are exact, including a leading
			// "/A:" component. The generic key would fold it as a drive letter.
			auto resourceKey = resource->Scheme() == L"vscode-remote" ? resource->ToString()
				: platform::uri::UriIdentityService::MakeComparisonKey(*resource);
			if (resourceKey.size() > kMaxEditorResourceComparisonKeyLength - prefix.size()) return false;
			candidate.reserve(prefix.size() + resourceKey.size());
			candidate.assign(prefix);
			candidate.append(resourceKey);
		} else {
			constexpr std::wstring_view prefix = L"opaque:";
			candidate.reserve(prefix.size() + opaqueId->size());
			candidate.assign(prefix);
			std::ranges::transform(*opaqueId, std::back_inserter(candidate),
				[](unsigned char value) { return static_cast<wchar_t>(value); });
		}
		key.swap(candidate);
		return true;
	} catch (const std::bad_alloc&) {
		return false;
	} catch (const std::length_error&) {
		return false;
	}
}

bool EditorInputDescriptor::IsValid() const noexcept
{
	return IsValidEditorExternalId(inputId, kMaxEditorInputIdLength) && documentIdentity.IsValid();
}

bool ResolvedEditorDocument::IsValid() const noexcept
{
	return identity.IsValid();
}

// The group, reference graph, revision and replay results have one commit point.
// Only detached snapshots and post-commit batches leave the model lock.
class EditorCoreService::Model final {
	using Notifications = platform::foundation::ChangeNotifications<EditorCoreChangeBatch, IEditorCoreSubscription>;
	class CompletedOperation final {
	public:
		explicit CompletedOperation(std::string fingerprint) : m_fingerprint(std::move(fingerprint)) {}

	private:
		friend class Model;
		const std::string m_fingerprint;
		std::optional<EditorOperationResult> m_result;
	};
	using Replay = std::map<std::string, CompletedOperation>;

public:
	explicit Model(std::uint64_t generation, std::size_t maximum)
		: m_generation(generation == 0 ? 1 : generation)
		, m_maxCompletedOperations(std::max<std::size_t>(1, maximum)) {}

	[[nodiscard]] EditorCoreSnapshot Snapshot()
	{
		std::scoped_lock lock(m_mutex);
		return { .generation = m_generation, .revision = m_revision, .group = m_group.Snapshot(),
			.documents = m_documents.Snapshot() };
	}

	[[nodiscard]] std::unique_ptr<IEditorCoreSubscription> Observe(EditorCoreChangeCallback callback) noexcept
	{
		return m_notifications.Observe(std::move(callback));
	}

	// A request has already been validated and reserved in the replay table.
	// Only Publish can expose a successful revision to readers and listeners.
	class Change final {
	public:
		explicit Change(Model& model) noexcept : m_model(model) {}
		[[nodiscard]] const DocumentRegistry& Documents() const noexcept { return m_model.m_documents; }
		[[nodiscard]] const EditorGroupModel& Group() const noexcept { return m_model.m_group; }
		[[nodiscard]] bool ShouldDrain() const noexcept { return m_drain; }
		[[nodiscard]] EditorOperationResult Failed(EEditorOperationReason reason) const noexcept
		{
			return m_model.Failed(reason);
		}
		[[nodiscard]] EditorOperationResult NotApplicable(EEditorOperationReason reason) const noexcept
		{
			return { .status = EEditorOperationStatus::NotApplicable, .reason = reason, .revision = m_model.m_revision };
		}

		// Acquire only after validating the source. Until adoption, even a failed
		// batch copy must release this reference without allocating another snapshot.
		template<class Adopt>
		[[nodiscard]] EditorOperationResult WithInput(const std::wstring& key,
			const std::optional<ResolvedEditorDocument>& resolved, Adopt&& adopt)
		{
			auto& registry = m_model.m_documents;
			const auto acquired = resolved ? std::optional{ registry.AcquireInput(*resolved) } : registry.AcquireExistingInput(key);
			if (!acquired) return Failed(EEditorOperationReason::DocumentNotResolved);
			if (acquired->authoritativeStateConflict) return Failed(EEditorOperationReason::DocumentStateConflict);
			PendingInput pending(registry, key);
			auto result = adopt(*acquired);
			if (result.status == EEditorOperationStatus::Succeeded) pending.Accept();
			else if (!pending.Release()) return Failed(EEditorOperationReason::DocumentStateConflict);
			return result;
		}

		template<class Commit>
		[[nodiscard]] EditorOperationResult Publish(std::vector<EditorCoreChange> changes,
			EditorOperationResult rejected, Commit&& commit)
		{
			const auto nextRevision = m_model.m_revision + 1;
			EditorOperationResult result{
				.status = EEditorOperationStatus::Succeeded,
				.revision = nextRevision,
				.changeBatch = std::make_shared<const EditorCoreChangeBatch>(m_model.m_generation,
					m_model.m_revision, nextRevision, std::move(changes)),
			};
			// Prepare the notification before commit. The return value and replay
			// retain a single immutable batch without post-commit allocations.
			const auto outcome = m_model.m_notifications.TryEnqueue(*result.changeBatch, [&] {
				if (!commit(m_model.m_documents, m_model.m_group)) return false;
				m_model.m_revision = nextRevision;
				return true;
			});
			if (outcome == Notifications::EnqueueResult::Rejected) return rejected;
			m_drain = outcome == Notifications::EnqueueResult::Drain;
			return result;
		}

	private:
		class PendingInput final {
		public:
			PendingInput(DocumentRegistry& registry, const std::wstring& key) noexcept : m_registry(&registry), m_key(key) {}
			PendingInput(const PendingInput&) = delete;
			PendingInput& operator=(const PendingInput&) = delete;
			~PendingInput() { (void)Release(); }
			void Accept() noexcept { m_registry = nullptr; }
			[[nodiscard]] bool Release() noexcept
			{
				auto* registry = std::exchange(m_registry, nullptr);
				return !registry || registry->ReleaseInput(m_key);
			}
		private:
			DocumentRegistry* m_registry;
			const std::wstring& m_key;
		};

		Model& m_model;
		bool m_drain = false;
	};

	template<class Request, class Validate, class Apply>
	[[nodiscard]] EditorOperationResult Execute(const Request& request, Validate&& validate, Apply&& apply)
	{
		static_assert(std::is_nothrow_move_constructible_v<EditorOperationResult>);
		static_assert(std::is_nothrow_copy_constructible_v<EditorOperationResult>);
		const auto& operation = request.operation;
		std::unique_lock lock(m_mutex);
		if (!IsValidOperationId(operation)) return Failed(EEditorOperationReason::InvalidOperationId);
		const auto invalid = validate();
		if (invalid != EEditorOperationReason::None) return Failed(invalid);

		auto fingerprint = Fingerprint(request);
		const auto found = m_completed.find(operation.operationId);
		if (found != m_completed.end()) {
			if (found->second.m_fingerprint != fingerprint) return Failed(EEditorOperationReason::OperationIdConflict);
			const auto& result = *found->second.m_result;
			return { result.status, result.reason, result.revision, true, result.changeBatch };
		}

		// Reserve replay storage before applying effects. No model writer can
		// observe the reserved slot until the terminal result has been installed.
		const auto entry = m_completed.try_emplace(operation.operationId, std::move(fingerprint)).first;
		try {
			m_order.push_back(entry);
		} catch (const std::exception&) {
			m_completed.erase(entry);
			throw;
		}
		Change change(*this);
		const auto result = [&]() -> EditorOperationResult {
			if ((operation.expectedModelRevision && *operation.expectedModelRevision != m_revision)
				|| m_revision == std::numeric_limits<std::uint64_t>::max()) {
				return Failed(EEditorOperationReason::RevisionConflict);
			}
			try {
				return apply(change);
			} catch (const std::exception&) {
				// PendingInput has already returned any reference acquired during preparation.
				return Failed(EEditorOperationReason::InvalidInput);
			}
		}();
		entry->second.m_result.emplace(result);
		if (m_order.size() > m_maxCompletedOperations) {
			m_completed.erase(m_order.front());
			m_order.pop_front();
		}
		lock.unlock();
		if (change.ShouldDrain()) m_notifications.Drain();
		return result;
	}

	template<class Request, class Apply>
	[[nodiscard]] EditorOperationResult Execute(const Request& request, Apply&& apply)
	{
		return Execute(request, [&] {
			return IsValidEditorExternalId(request.inputId, kMaxEditorInputIdLength)
				? EEditorOperationReason::None : EEditorOperationReason::InvalidInput;
		}, std::forward<Apply>(apply));
	}

private:
	[[nodiscard]] EditorOperationResult Failed(EEditorOperationReason reason) const noexcept
	{
		return { .status = EEditorOperationStatus::Failed, .reason = reason, .revision = m_revision };
	}
	const std::uint64_t m_generation;
	const std::size_t m_maxCompletedOperations;
	std::mutex m_mutex;
	std::uint64_t m_revision = 0;
	DocumentRegistry m_documents;
	EditorGroupModel m_group;
	Replay m_completed;
	std::deque<Replay::iterator> m_order;
	Notifications m_notifications;
};

EditorCoreService::EditorCoreService(std::uint64_t generation, std::size_t maxCompletedOperations)
	: m_model(std::make_unique<Model>(generation, maxCompletedOperations))
{
}

EditorCoreService::~EditorCoreService() = default;

EditorCoreSnapshot EditorCoreService::Snapshot() const
{
	return m_model->Snapshot();
}

EditorOperationResult EditorCoreService::ResolveDocument(const ResolveDocumentRequest& request)
{
	std::wstring key;
	return m_model->Execute(request, [&] {
		return request.resolvedDocument && TryValidatedIdentityKey(request.resolvedDocument->identity, key)
			? EEditorOperationReason::None : EEditorOperationReason::DocumentNotResolved;
	}, [&](Model::Change& change) {
		const auto& document = *request.resolvedDocument;
		std::vector<EditorCoreChange> changes;
		if (!change.Documents().Find(key)) {
			changes.push_back({ .kind = EEditorCoreChangeKind::DocumentAdded, .documentKey = key,
				.documentRevision = document.documentRevision, .dirty = document.dirty });
		}
		changes.push_back({ .kind = EEditorCoreChangeKind::DocumentResolved, .documentKey = key,
			.documentRevision = document.documentRevision, .dirty = document.dirty });
		return change.Publish(std::move(changes), change.Failed(EEditorOperationReason::DocumentStateConflict),
			[&](DocumentRegistry& registry, EditorGroupModel&) {
				return !registry.AcquireResolver(document).authoritativeStateConflict;
			});
	});
}

EditorOperationResult EditorCoreService::ReleaseDocument(const ReleaseDocumentRequest& request)
{
	std::wstring key;
	return m_model->Execute(request, [&] {
		return TryValidatedIdentityKey(request.identity, key) ? EEditorOperationReason::None : EEditorOperationReason::InvalidInput;
	}, [&](Model::Change& change) {
		const auto document = change.Documents().Find(key);
		if (!document || !document->resolverReferenceCount) return change.NotApplicable(EEditorOperationReason::ResolverNotFound);
		std::vector<EditorCoreChange> changes;
		changes.push_back({ .kind = EEditorCoreChangeKind::DocumentResolverReleased, .documentKey = key,
			.documentRevision = document->documentRevision, .dirty = document->dirty });
		if (document->resolverReferenceCount == 1 && !document->inputReferenceCount) {
			changes.push_back({ .kind = EEditorCoreChangeKind::DocumentReleased, .documentKey = key,
				.documentRevision = document->documentRevision, .dirty = document->dirty });
		}
		return change.Publish(std::move(changes), change.NotApplicable(EEditorOperationReason::ResolverNotFound),
			[&](DocumentRegistry& registry, EditorGroupModel&) { return registry.ReleaseResolver(key); });
	});
}

EditorOperationResult EditorCoreService::OpenResolvedInput(const OpenResolvedInputRequest& request)
{
	std::wstring key;
	return m_model->Execute(request, [&] {
		if (!request.input.IsValid() || !TryValidatedIdentityKey(request.input.documentIdentity, key)) {
			return EEditorOperationReason::InvalidInput;
		}
		if (request.resolvedDocument) {
			std::wstring resolved;
			if (!TryValidatedIdentityKey(request.resolvedDocument->identity, resolved) || key != resolved) {
				return EEditorOperationReason::DocumentNotResolved;
			}
		}
		return EEditorOperationReason::None;
	}, [&](Model::Change& change) {
		if (change.Group().Contains(request.input.inputId)) return change.NotApplicable(EEditorOperationReason::InputAlreadyOpen);
		return change.WithInput(key, request.resolvedDocument, [&](const DocumentRegistry::AcquireResult& acquired) {
			std::vector<EditorCoreChange> changes;
			if (acquired.added) changes.push_back({ .kind = EEditorCoreChangeKind::DocumentAdded,
				.documentKey = key, .documentRevision = acquired.documentRevision, .dirty = acquired.dirty });
			changes.push_back({ .kind = EEditorCoreChangeKind::InputOpened, .inputId = request.input.inputId, .documentKey = key });
			// The input ID was proven absent. An inactive open never changes the selection.
			if (request.activate) changes.push_back({ .kind = EEditorCoreChangeKind::ActiveInputChanged,
				.activeInputId = request.input.inputId });
			return change.Publish(std::move(changes), change.Failed(EEditorOperationReason::InvalidInput),
				[&](DocumentRegistry&, EditorGroupModel& group) { return group.Open(request.input, key, request.activate); });
		});
	});
}

EditorOperationResult EditorCoreService::ShowInput(const ShowInputRequest& request)
{
	return m_model->Execute(request, [&](Model::Change& change) {
		if (!change.Group().Contains(request.inputId)) return change.NotApplicable(EEditorOperationReason::InputNotFound);
		return change.Publish({ { .kind = EEditorCoreChangeKind::ActiveInputChanged, .activeInputId = request.inputId } },
			change.NotApplicable(EEditorOperationReason::AlreadyActive),
			[&](DocumentRegistry&, EditorGroupModel& group) { return group.Show(request.inputId); });
	});
}

EditorOperationResult EditorCoreService::SetDocumentState(const SetDocumentStateRequest& request)
{
	return m_model->Execute(request, [&](Model::Change& change) {
		const auto key = change.Group().DocumentKeyFor(request.inputId);
		if (!key) return change.NotApplicable(EEditorOperationReason::InputNotFound);
		if (!change.Documents().Find(*key)) return change.Failed(EEditorOperationReason::DocumentNotFound);
		return change.Publish({ { .kind = EEditorCoreChangeKind::DocumentStateChanged, .inputId = request.inputId,
			.documentKey = *key, .documentRevision = request.documentRevision, .dirty = request.dirty } },
			change.NotApplicable(EEditorOperationReason::NoDocumentStateChange),
			[&](DocumentRegistry& registry, EditorGroupModel&) {
				return registry.SetState(*key, request.dirty, request.documentRevision);
			});
	});
}

EditorOperationResult EditorCoreService::ReplaceInputDocument(const ReplaceInputDocumentRequest& request)
{
	std::wstring targetKey;
	return m_model->Execute(request, [&] {
		return IsValidEditorExternalId(request.inputId, kMaxEditorInputIdLength) && request.resolvedDocument
			&& TryValidatedIdentityKey(request.resolvedDocument->identity, targetKey)
			? EEditorOperationReason::None : EEditorOperationReason::InvalidInput;
	}, [&](Model::Change& change) {
		const auto sourceKey = change.Group().DocumentKeyFor(request.inputId);
		if (!sourceKey) return change.NotApplicable(EEditorOperationReason::InputNotFound);
		const auto source = change.Documents().Find(*sourceKey);
		// A visible input without an owned reference cannot safely be transferred.
		if (!source || !source->inputReferenceCount) return change.Failed(EEditorOperationReason::DocumentNotFound);
		if (*sourceKey == targetKey) {
			if (source->documentRevision != request.resolvedDocument->documentRevision
				|| source->dirty != request.resolvedDocument->dirty) return change.Failed(EEditorOperationReason::DocumentStateConflict);
			return change.NotApplicable(EEditorOperationReason::NoDocumentStateChange);
		}
		return change.WithInput(targetKey, request.resolvedDocument, [&](const DocumentRegistry::AcquireResult& acquired) {
			std::vector<EditorCoreChange> changes;
			if (acquired.added) changes.push_back({ .kind = EEditorCoreChangeKind::DocumentAdded,
				.documentKey = targetKey, .documentRevision = acquired.documentRevision, .dirty = acquired.dirty });
			changes.push_back({ .kind = EEditorCoreChangeKind::InputDocumentReplaced, .inputId = request.inputId,
				.documentKey = targetKey });
			if (source->inputReferenceCount == 1 && !source->resolverReferenceCount) {
				changes.push_back({ .kind = EEditorCoreChangeKind::DocumentReleased, .documentKey = *sourceKey,
					.documentRevision = source->documentRevision, .dirty = source->dirty });
			}
			return change.Publish(std::move(changes), change.Failed(EEditorOperationReason::InvalidInput),
				[&](DocumentRegistry& registry, EditorGroupModel& group) {
					if (!group.ReplaceDocument(request.inputId, request.resolvedDocument->identity, targetKey)) return false;
					// The source reference was validated under the same lock. No further allocation or rejection follows.
					(void)registry.ReleaseInput(*sourceKey);
					return true;
				});
		});
	});
}

EditorOperationResult EditorCoreService::CloseInput(const CloseInputRequest& request)
{
	return m_model->Execute(request, [&](Model::Change& change) {
		// Compute the active-neighbor policy once on a detached group. All dependent
		// notification values and the registry release are ready before publishing it.
		auto remaining = change.Group();
		const auto closed = remaining.Close(request.inputId);
		if (!closed) return change.NotApplicable(EEditorOperationReason::InputNotFound);
		const auto document = change.Documents().Find(closed->documentKey);
		if (!document || !document->inputReferenceCount) return change.Failed(EEditorOperationReason::DocumentNotFound);
		const auto& before = change.Group().ActiveInputId();
		const auto& after = remaining.ActiveInputId();
		std::vector<EditorCoreChange> changes;
		if (before != after) changes.push_back({ .kind = EEditorCoreChangeKind::ActiveInputChanged, .activeInputId = after });
		changes.push_back({ .kind = EEditorCoreChangeKind::InputClosed, .inputId = closed->descriptor.inputId,
			.documentKey = closed->documentKey });
		if (document->inputReferenceCount == 1 && !document->resolverReferenceCount) {
			changes.push_back({ .kind = EEditorCoreChangeKind::DocumentReleased, .documentKey = closed->documentKey,
				.documentRevision = document->documentRevision, .dirty = document->dirty });
		}
		return change.Publish(std::move(changes), change.Failed(EEditorOperationReason::DocumentNotFound),
			[&](DocumentRegistry& registry, EditorGroupModel& group) noexcept {
				static_assert(std::is_nothrow_move_assignable_v<EditorGroupModel>);
				if (!registry.ReleaseInput(closed->documentKey)) return false;
				group = std::move(remaining);
				return true;
			});
	});
}

std::unique_ptr<IEditorCoreSubscription> EditorCoreService::Observe(EditorCoreChangeCallback callback) noexcept
{
	return m_model->Observe(std::move(callback));
}

std::string EditorCoreService::Fingerprint(const OpenResolvedInputRequest& request)
{
	std::string result = "open|";
	AppendOperation(result, request.operation);
	AppendField(result, request.input.inputId);
	AppendIdentity(result, request.input.documentIdentity);
	AppendField(result, request.activate ? "activate" : "inactive");
	if (request.resolvedDocument) {
		AppendField(result, "resolved");
		AppendIdentity(result, request.resolvedDocument->identity);
		AppendField(result, std::to_string(request.resolvedDocument->documentRevision));
		AppendField(result, request.resolvedDocument->dirty ? "dirty" : "clean");
	} else {
		AppendField(result, "not-resolved");
	}
	return result;
}

std::string EditorCoreService::Fingerprint(const ResolveDocumentRequest& request)
{
	std::string result = "resolve|";
	AppendOperation(result, request.operation);
	if (request.resolvedDocument) {
		AppendField(result, "resolved");
		AppendIdentity(result, request.resolvedDocument->identity);
		AppendField(result, std::to_string(request.resolvedDocument->documentRevision));
		AppendField(result, request.resolvedDocument->dirty ? "dirty" : "clean");
	} else {
		AppendField(result, "not-resolved");
	}
	return result;
}

std::string EditorCoreService::Fingerprint(const ReleaseDocumentRequest& request)
{
	std::string result = "release-document|";
	AppendOperation(result, request.operation);
	AppendIdentity(result, request.identity);
	return result;
}

std::string EditorCoreService::Fingerprint(const ShowInputRequest& request)
{
	std::string result = "show|";
	AppendOperation(result, request.operation);
	AppendField(result, request.inputId);
	return result;
}

std::string EditorCoreService::Fingerprint(const SetDocumentStateRequest& request)
{
	std::string result = "state|";
	AppendOperation(result, request.operation);
	AppendField(result, request.inputId);
	AppendField(result, request.dirty ? "dirty" : "clean");
	AppendField(result, std::to_string(request.documentRevision));
	return result;
}

std::string EditorCoreService::Fingerprint(const ReplaceInputDocumentRequest& request)
{
	std::string result = "replace-input-document|";
	AppendOperation(result, request.operation);
	AppendField(result, request.inputId);
	if (request.resolvedDocument) {
		AppendField(result, "resolved");
		AppendIdentity(result, request.resolvedDocument->identity);
		AppendField(result, std::to_string(request.resolvedDocument->documentRevision));
		AppendField(result, request.resolvedDocument->dirty ? "dirty" : "clean");
	} else {
		AppendField(result, "not-resolved");
	}
	return result;
}

std::string EditorCoreService::Fingerprint(const CloseInputRequest& request)
{
	std::string result = "close|";
	AppendOperation(result, request.operation);
	AppendField(result, request.inputId);
	return result;
}

} // namespace workbench::editor
