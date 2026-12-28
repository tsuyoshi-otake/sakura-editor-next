/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/editor/EditorWorkingCopyCoordinator.h"

#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <deque>
#include <exception>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>

namespace workbench::editor {

struct EditorWorkingCopyCoordinator::LocatedInput {
	LocatedInput(const std::string& id, const EditorDocumentSnapshot& snapshot, std::uint64_t revision)
		: inputId(id), document(snapshot), coreRevision(revision) {}

	// Only the input ID and the canonical document are needed to fence a
	// completion. Never retain two independent copies of the same identity.
	const std::string inputId;
	const EditorDocumentSnapshot document;
	const std::uint64_t coreRevision;
};

using platform::foundation::CallbackBoundary;

namespace {

using Result = EditorWorkingCopyOperationResult;
using Status = EEditorWorkingCopyOperationStatus;
using Reason = EEditorWorkingCopyOperationReason;

Result CoreResult(const EditorOperationResult& result)
{
	if (result.status == EEditorOperationStatus::Succeeded) {
		return { .status = Status::Succeeded, .coreRevision = result.revision };
	}
	if (result.status == EEditorOperationStatus::NotApplicable) {
		return { .status = Status::NotApplicable,
			.reason = result.reason == EEditorOperationReason::InputNotFound ? Reason::InputNotFound : Reason::CoreRejected,
			.coreRevision = result.revision };
	}
	if (result.reason == EEditorOperationReason::RevisionConflict) {
		return { Status::Conflict, Reason::RevisionConflict, result.revision };
	}
	if (result.reason == EEditorOperationReason::DocumentStateConflict) {
		return { Status::Conflict, Reason::DocumentStateConflict, result.revision };
	}
	return { Status::Failed, Reason::CoreRejected, result.revision };
}

} // namespace

// Only operation state is protected here. No call into Core or the backend may hold this lock.
// Snapshot readers project pending/error state onto a detached Core snapshot under one lock.
class EditorWorkingCopyCoordinator::OperationState final {
public:
	explicit OperationState(std::size_t maximum) : m_maxCompletedOperations(std::max<std::size_t>(1, maximum)) {}

	[[nodiscard]] std::string NextCoreOperationId();
	void Set(const std::wstring& documentKey, EEditorWorkingCopyState state);
	void Clear(const std::wstring& documentKey)
	{
		std::scoped_lock lock(m_mutex);
		m_transientStates.erase(documentKey);
	}
	void Project(std::vector<EEditorWorkingCopyState>& states,
		const std::unordered_map<std::wstring_view, std::size_t>& byKey)
	{
		std::scoped_lock lock(m_mutex);
		for (const auto& [key, state] : m_transientStates) {
			if (const auto found = byKey.find(key); found != byKey.end()) states[found->second] = state;
		}
	}
	[[nodiscard]] EEditorWorkingCopyState StateFor(const EditorDocumentSnapshot& document)
	{
		std::scoped_lock lock(m_mutex);
		const auto found = m_transientStates.find(document.documentKey);
		if (found != m_transientStates.end()) return found->second;
		return document.dirty ? EEditorWorkingCopyState::Dirty : EEditorWorkingCopyState::Saved;
	}

private:
	friend class InFlightOperation;
	struct CompletedOperation {
		const std::string fingerprint;
		const EditorWorkingCopyOperationResult result;
	};
	void RememberCompleted(const std::string& operationId, std::string fingerprint,
		const EditorWorkingCopyOperationResult& result);

	const std::size_t m_maxCompletedOperations;
	std::mutex m_mutex;
	std::uint64_t m_nextCoreOperation = 1;
	std::map<std::string, CompletedOperation> m_completedOperations;
	std::deque<std::string> m_completedOperationOrder;
	std::map<std::wstring, EEditorWorkingCopyState> m_transientStates;
	std::set<std::wstring> m_inFlightDocumentOperations;
	std::set<std::string> m_inFlightOperationIds;
};

// Core listeners can reenter before a mutation returns. Own the replay ID across
// every callback, but exclude other operations on the document only for backend effects.
// A distinct edit must remain possible while a save is pending.
class EditorWorkingCopyCoordinator::InFlightOperation final {
public:
	InFlightOperation(EditorWorkingCopyCoordinator& owner, const EditorWorkingCopyOperationMetadata& operation,
		std::string fingerprint)
		: m_owner(owner), m_state(*owner.m_operations), m_operation(operation), m_fingerprint(std::move(fingerprint)) {}
	InFlightOperation(const InFlightOperation&) = delete;
	InFlightOperation& operator=(const InFlightOperation&) = delete;
	~InFlightOperation()
	{
		if (!m_id) return;
		std::scoped_lock lock(m_state.m_mutex);
		if (m_document) {
			// A failure while validating a completed write must never leave a pending marker behind.
			const auto state = m_state.m_transientStates.find(**m_document);
			if (state != m_state.m_transientStates.end() && state->second == EEditorWorkingCopyState::PendingSave) {
				state->second = EEditorWorkingCopyState::Error;
			}
			m_state.m_inFlightDocumentOperations.erase(*m_document);
		}
		m_state.m_inFlightOperationIds.erase(*m_id);
	}

	using Start = std::variant<Result, LocatedInput>;
	[[nodiscard]] Start Begin(const std::string& inputId);
	[[nodiscard]] std::optional<Result> BeginEffect(const LocatedInput& located);
	[[nodiscard]] EditorWorkingCopyOperationResult BackendFailure(const EditorWorkingCopyBackendResult& result,
		std::uint64_t coreRevision)
	{
		if (result.status == EEditorWorkingCopyBackendStatus::Cancelled) {
			m_state.Clear(**m_document);
			return { .status = EEditorWorkingCopyOperationStatus::Cancelled,
				.reason = EEditorWorkingCopyOperationReason::BackendCancelled, .coreRevision = coreRevision };
		}
		m_state.Set(**m_document, EEditorWorkingCopyState::Error);
		if (result.status == EEditorWorkingCopyBackendStatus::Unsupported) {
			return { .status = EEditorWorkingCopyOperationStatus::Unsupported,
				.reason = EEditorWorkingCopyOperationReason::BackendUnsupported, .coreRevision = coreRevision };
		}
		return { .status = EEditorWorkingCopyOperationStatus::Failed,
			.reason = EEditorWorkingCopyOperationReason::BackendFailed, .coreRevision = coreRevision };
	}

	template<class WriteFile>
	[[nodiscard]] EditorWorkingCopyOperationResult Write(const LocatedInput& located,
		const std::optional<EditorDocumentIdentity>& requiredIdentity, WriteFile&& writeFile)
	{
		m_state.Set(**m_document, EEditorWorkingCopyState::PendingSave);
		const auto backend = CallbackBoundary::Invoke(writeFile, []() noexcept { return EditorWorkingCopyBackendResult{}; });
		if (backend.status != EEditorWorkingCopyBackendStatus::Succeeded) return BackendFailure(backend, located.coreRevision);
		return m_owner.CommitSuccessfulSave(located, located.inputId, backend, requiredIdentity);
	}

	[[nodiscard]] EditorWorkingCopyOperationResult Complete(const EditorWorkingCopyOperationResult& result)
	{
		std::scoped_lock lock(m_state.m_mutex);
		m_state.RememberCompleted(**m_id, std::move(m_fingerprint), result);
		return result;
	}

private:
	EditorWorkingCopyCoordinator& m_owner;
	OperationState& m_state;
	const EditorWorkingCopyOperationMetadata& m_operation;
	std::string m_fingerprint;
	std::optional<std::set<std::string>::iterator> m_id;
	std::optional<std::set<std::wstring>::iterator> m_document;
};

EditorWorkingCopyCoordinator::PreparedRevert::PreparedRevert(IEditorWorkingCopyBackend& backend,
	EditorWorkingCopyRevertTransaction transaction) noexcept
	: m_backend(&backend)
	, m_transaction(transaction)
{
}

EditorWorkingCopyCoordinator::PreparedRevert::~PreparedRevert()
{
	Rollback();
}

void EditorWorkingCopyCoordinator::PreparedRevert::Finalize() noexcept
{
	if (auto* backend = std::exchange(m_backend, nullptr)) backend->FinalizePreparedRevert(m_transaction);
}

void EditorWorkingCopyCoordinator::PreparedRevert::Rollback() noexcept
{
	if (auto* backend = std::exchange(m_backend, nullptr)) backend->RollbackPreparedRevert(m_transaction);
}

EditorWorkingCopyCoordinator::EditorWorkingCopyCoordinator(EditorCoreService& core, IEditorWorkingCopyBackend& backend)
	: EditorWorkingCopyCoordinator(core, backend, kDefaultEditorReplayCapacity) {}

EditorWorkingCopyCoordinator::EditorWorkingCopyCoordinator(EditorCoreService& core, IEditorWorkingCopyBackend& backend,
	std::size_t maxCompletedOperations)
	: m_core(core)
	, m_backend(backend)
	, m_operations(std::make_unique<OperationState>(maxCompletedOperations))
{
}

EditorWorkingCopyCoordinator::~EditorWorkingCopyCoordinator() = default;

EditorWorkingCopyCoordinatorSnapshot EditorWorkingCopyCoordinator::Snapshot() const
{
	const auto coreSnapshot = m_core.Snapshot();
	// Resolve input IDs by document once. Only detached construction buffers are
	// mutable, never the authoritative state or a previously returned snapshot.
	const auto& documents = coreSnapshot.documents;
	std::unordered_map<std::wstring_view, std::size_t> byKey;
	byKey.reserve(documents.size());
	std::vector<std::vector<std::string>> inputs(documents.size());
	std::vector<const EditorInputSnapshot*> orphans;
	std::vector<EEditorWorkingCopyState> states;
	states.reserve(documents.size());
	for (const auto& document : documents) {
		byKey.emplace(document.documentKey, states.size());
		states.push_back(document.dirty ? EEditorWorkingCopyState::Dirty : EEditorWorkingCopyState::Saved);
	}
	for (const auto& input : coreSnapshot.group.inputs) {
		if (const auto found = byKey.find(input.documentKey); found != byKey.end()) {
			inputs[found->second].push_back(input.descriptor.inputId);
		} else {
			orphans.push_back(&input);
		}
	}
	m_operations->Project(states, byKey);
	std::vector<EditorWorkingCopySnapshot> copies;
	copies.reserve(documents.size() + orphans.size());
	for (std::size_t i = 0; i < documents.size(); ++i) {
		copies.emplace_back(documents[i].identity, documents[i].documentRevision, states[i], std::move(inputs[i]));
	}
	for (const auto* orphan : orphans) {
		copies.emplace_back(orphan->descriptor.documentIdentity, std::uint64_t{}, EEditorWorkingCopyState::Orphaned,
			std::vector<std::string>{ orphan->descriptor.inputId });
	}
	return { .coreRevision = coreSnapshot.revision, .workingCopies = std::move(copies) };
}

EditorWorkingCopyOperationResult EditorWorkingCopyCoordinator::SetDirty(const SetWorkingCopyDirtyRequest& request)
{
	auto fingerprint = Fingerprint("dirty", request.operation, request.inputId) + std::to_string(request.version);
	InFlightOperation pending(*this, request.operation, std::move(fingerprint));
	const auto start = pending.Begin(request.inputId);
	const auto* located = std::get_if<LocatedInput>(&start);
	if (!located) return std::get<Result>(start);

	const auto coreResult = m_core.SetDirty({ .operation = { .operationId = m_operations->NextCoreOperationId(),
		.expectedModelRevision = located->coreRevision }, .inputId = request.inputId, .dirty = true, .documentRevision = request.version });
	const auto result = CoreResult(coreResult);
	if (result.status != Status::Succeeded) return pending.Complete(result);
	m_operations->Clear(located->document.documentKey);
	return pending.Complete(WithUpdatedSnapshot(result, request.inputId));
}

EditorWorkingCopyOperationResult EditorWorkingCopyCoordinator::SaveAs(const SaveWorkingCopyAsRequest& request)
{
	auto fingerprint = Fingerprint("save-as", request.operation, request.inputId);
	AppendSaveOptionsFingerprint(fingerprint, request.options);
	std::wstring targetKey;
	if (!request.targetIdentity) {
		fingerprint.append("|select-target");
	} else if (request.targetIdentity->TryComparisonKey(targetKey)) {
		fingerprint.append("|target:");
		for (const auto character : targetKey) {
			fingerprint.append(std::to_string(static_cast<std::uint32_t>(character)));
			fingerprint.push_back(',');
		}
	} else {
		fingerprint.append("invalid-target");
	}
	if (!IsValidSaveOptions(request.options)) {
		return { .status = EEditorWorkingCopyOperationStatus::Failed,
			.reason = EEditorWorkingCopyOperationReason::InvalidInput, .coreRevision = m_core.Snapshot().revision };
	}
	InFlightOperation pending(*this, request.operation, std::move(fingerprint));
	const auto start = pending.Begin(request.inputId);
	const auto* located = std::get_if<LocatedInput>(&start);
	if (!located) return std::get<Result>(start);
	if (const auto rejected = pending.BeginEffect(*located)) return *rejected;
	if (request.targetIdentity && !request.targetIdentity->IsValid()) {
		return pending.Complete({ Status::Failed, Reason::InvalidInput, located->coreRevision });
	}
	return pending.Complete(pending.Write(*located, request.targetIdentity, [&] {
		return m_backend.SaveAs({
			.source = { .identity = located->document.identity, .version = located->document.documentRevision,
				.dirty = located->document.dirty, .saveOptions = request.options },
			.targetIdentity = request.targetIdentity,
		});
	}));
}

EditorWorkingCopyOperationResult EditorWorkingCopyCoordinator::Close(const CloseWorkingCopyRequest& request)
{
	auto fingerprint = Fingerprint("close", request.operation, request.inputId)
		+ (request.suppressConfirmation ? "|suppress-confirmation" : "|confirm")
		+ (request.disposition == EEditorWorkingCopyCloseDisposition::DisposeWindow ? "|dispose-window" : "|initialize-empty-document");
	InFlightOperation pending(*this, request.operation, std::move(fingerprint));
	const auto start = pending.Begin(request.inputId);
	const auto* located = std::get_if<LocatedInput>(&start);
	if (!located) return std::get<Result>(start);
	if (const auto rejected = pending.BeginEffect(*located)) return *rejected;
	const EditorWorkingCopyBackendRequest backendRequest{ .identity = located->document.identity,
		.version = located->document.documentRevision, .dirty = located->document.dirty,
		.suppressCloseConfirmation = request.suppressConfirmation, .closeDisposition = request.disposition };

	const auto backendResult = CallbackBoundary::Invoke([&] { return m_backend.PrepareClose(backendRequest); },
		[]() noexcept { return EditorWorkingCopyBackendResult{}; });
	if (backendResult.status != EEditorWorkingCopyBackendStatus::Succeeded) {
		return pending.Complete(pending.BackendFailure(backendResult, located->coreRevision));
	}
	const auto currentSnapshot = m_core.Snapshot();
	const auto current = Locate(currentSnapshot, request.inputId);
	if (!current || !SameDocumentState(*located, *current)) {
		m_operations->Set(located->document.documentKey, EEditorWorkingCopyState::Conflict);
		return pending.Complete({ Status::Conflict, Reason::DocumentStateConflict, currentSnapshot.revision });
	}
	const auto result = CoreResult(m_core.CloseInput({ .operation = { .operationId = m_operations->NextCoreOperationId(),
		.expectedModelRevision = current->coreRevision }, .inputId = request.inputId }));
	if (result.status == Status::Succeeded) {
		m_backend.CommitClose(backendRequest);
		m_operations->Clear(located->document.documentKey);
	} else if (result.status == Status::Conflict) {
		m_operations->Set(located->document.documentKey, EEditorWorkingCopyState::Conflict);
	}
	return pending.Complete(result);
}

EditorWorkingCopyOperationResult EditorWorkingCopyCoordinator::Save(const SaveWorkingCopyRequest& request)
{
	const auto& operation = request.operation;
	const auto& inputId = request.inputId;
	const auto& saveOptions = request.options;
	auto fingerprint = Fingerprint("save", operation, inputId);
	AppendSaveOptionsFingerprint(fingerprint, saveOptions);
	if (!IsValidSaveOptions(saveOptions)) {
		return { .status = EEditorWorkingCopyOperationStatus::Failed,
			.reason = EEditorWorkingCopyOperationReason::InvalidInput, .coreRevision = m_core.Snapshot().revision };
	}
	InFlightOperation pending(*this, operation, std::move(fingerprint));
	const auto start = pending.Begin(inputId);
	const auto* located = std::get_if<LocatedInput>(&start);
	if (!located) return std::get<Result>(start);
	if ((saveOptions.targetPolicy == EEditorWorkingCopySaveTargetPolicy::ExistingOnly && !located->document.identity.Resource())
		|| (!located->document.dirty && !saveOptions.forceWrite)) {
		return pending.Complete({ .status = EEditorWorkingCopyOperationStatus::NotApplicable,
			.reason = EEditorWorkingCopyOperationReason::NoWorkingCopyStateChange,
			.coreRevision = located->coreRevision,
			.workingCopy = ToWorkingCopySnapshot(located->document, m_core.Snapshot()) });
	}
	if (const auto rejected = pending.BeginEffect(*located)) return *rejected;
	const EditorWorkingCopyBackendRequest backendRequest{ .identity = located->document.identity,
		.version = located->document.documentRevision, .dirty = located->document.dirty,
		.saveOptions = saveOptions };
	return pending.Complete(pending.Write(*located, std::nullopt, [&] { return m_backend.Save(backendRequest); }));
}

EditorWorkingCopyOperationResult EditorWorkingCopyCoordinator::Revert(const RevertWorkingCopyRequest& request)
{
	const auto& operation = request.operation;
	const auto& inputId = request.inputId;
	auto fingerprint = Fingerprint("revert", operation, inputId);
	if (request.encodingId) fingerprint += "|encoding=" + *request.encodingId;
	InFlightOperation pending(*this, operation, std::move(fingerprint));
	const auto start = pending.Begin(inputId);
	const auto* located = std::get_if<LocatedInput>(&start);
	if (!located) return std::get<Result>(start);
	if (const auto rejected = pending.BeginEffect(*located)) return *rejected;

	const EditorWorkingCopyBackendRequest backendRequest{
		.identity = located->document.identity,
		.version = located->document.documentRevision,
		.dirty = located->document.dirty,
		.revertEncodingId = request.encodingId,
	};
	const auto prepared = CallbackBoundary::Invoke([&] { return m_backend.PrepareRevert(backendRequest); },
		[]() noexcept { return EditorWorkingCopyBackendRevertPrepareResult{}; });

	if (prepared.Result().status != EEditorWorkingCopyBackendStatus::Succeeded) {
		// Failed preparations normally have no token. Discard a stage returned in violation of that contract too.
		if (prepared.Transaction().IsValid()) m_backend.RollbackPreparedRevert(prepared.Transaction());
		return pending.Complete(pending.BackendFailure(prepared.Result(), located->coreRevision));
	}
	if (!prepared.Transaction().IsValid()) {
		m_operations->Set(located->document.documentKey, EEditorWorkingCopyState::Error);
		return pending.Complete({ Status::Failed, Reason::BackendApplyFailed, located->coreRevision });
	}

	// A valid token must be finalized or rolled back before publishing its result
	// for replay. Every early return from this scope releases the native stage.
	const auto commit = [&]() -> Result {
		PreparedRevert transaction(m_backend, prepared.Transaction());
		const auto reject = [&](Reason reason, std::uint64_t revision) {
			m_operations->Set(located->document.documentKey, EEditorWorkingCopyState::Conflict);
			return Result{ Status::Conflict, reason, revision };
		};
		if (prepared.Result().ResultingIdentity() && !SameIdentity(*prepared.Result().ResultingIdentity(), located->document.identity)) {
			return reject(Reason::BackendIdentityMismatch, located->coreRevision);
		}
		// External text requires a strictly newer generation, independent of timestamps.
		if (prepared.Result().successfulVersion <= located->document.documentRevision) {
			return reject(Reason::BackendVersionMismatch, located->coreRevision);
		}
		const auto currentSnapshot = m_core.Snapshot();
		const auto current = Locate(currentSnapshot, inputId);
		if (!current || !SameDocumentState(*located, *current)) {
			return reject(Reason::DocumentStateConflict, currentSnapshot.revision);
		}

		// Prepare every request-owned string before swapping live native state.
		const auto rejected = [&]() noexcept {
			return Result{ Status::Failed, Reason::CoreRejected, currentSnapshot.revision };
		};
		std::optional<SetDocumentStateRequest> update;
		if (!CallbackBoundary::Try([&] {
			update.emplace(EditorOperationMetadata{ m_operations->NextCoreOperationId(), current->coreRevision },
				inputId, false, prepared.Result().successfulVersion);
		})) {
			m_operations->Set(located->document.documentKey, EEditorWorkingCopyState::Error);
			return rejected();
		}
		if (m_backend.ApplyPreparedRevert(prepared.Transaction()) != EEditorWorkingCopyBackendRevertApplyStatus::Applied) {
			transaction.Rollback();
			m_operations->Set(located->document.documentKey, EEditorWorkingCopyState::Error);
			return { Status::Failed, Reason::BackendApplyFailed, currentSnapshot.revision };
		}
		const auto result = CallbackBoundary::Invoke([&] { return CoreResult(m_core.SetDocumentState(*update)); }, rejected);
		if (result.status != Status::Succeeded) {
			// Restore the exact native state before the rejection is observable.
			transaction.Rollback();
			m_operations->Set(located->document.documentKey,
				result.status == Status::Conflict ? EEditorWorkingCopyState::Conflict : EEditorWorkingCopyState::Error);
			return result;
		}
		transaction.Finalize();
		m_operations->Clear(located->document.documentKey);
		return WithUpdatedSnapshot(result, inputId);
	};
	return pending.Complete(commit());
}

EditorWorkingCopyOperationResult EditorWorkingCopyCoordinator::CommitSuccessfulSave(const LocatedInput& located,
	const std::string& inputId, const EditorWorkingCopyBackendResult& backendResult,
	const std::optional<EditorDocumentIdentity>& requiredIdentity)
{
	const auto currentSnapshot = m_core.Snapshot();
	const auto current = Locate(currentSnapshot, inputId);
	if (!current || !SameDocumentState(located, *current)) {
		m_operations->Set(located.document.documentKey, EEditorWorkingCopyState::Conflict);
		return { .status = EEditorWorkingCopyOperationStatus::Conflict,
			.reason = EEditorWorkingCopyOperationReason::DocumentStateConflict,
			.coreRevision = currentSnapshot.revision };
	}
	if (backendResult.successfulVersion != located.document.documentRevision) {
		m_operations->Set(located.document.documentKey, EEditorWorkingCopyState::Conflict);
		return { .status = EEditorWorkingCopyOperationStatus::Conflict,
			.reason = EEditorWorkingCopyOperationReason::BackendVersionMismatch,
			.coreRevision = currentSnapshot.revision };
	}

	const auto& resultingIdentity = backendResult.ResultingIdentity() ? *backendResult.ResultingIdentity() : located.document.identity;
	if (!resultingIdentity.IsValid()
		|| (requiredIdentity && !SameIdentity(resultingIdentity, *requiredIdentity))) {
		m_operations->Set(located.document.documentKey, EEditorWorkingCopyState::Conflict);
		return { .status = EEditorWorkingCopyOperationStatus::Conflict,
			.reason = EEditorWorkingCopyOperationReason::BackendIdentityMismatch,
			.coreRevision = currentSnapshot.revision };
	}
	if (!located.document.dirty && SameIdentity(resultingIdentity, located.document.identity)) {
		// A forced physical write of a clean document is a successful backend effect but intentionally has no Core
		// document-state transition.  The revalidation above still prevents a callback from hiding a newer edit.
		m_operations->Clear(located.document.documentKey);
		return { .status = EEditorWorkingCopyOperationStatus::Succeeded, .coreRevision = currentSnapshot.revision,
			.workingCopy = ToWorkingCopySnapshot(current->document, currentSnapshot) };
	}

	const auto result = CoreResult(SameIdentity(resultingIdentity, located.document.identity)
		? m_core.SetDocumentState({
			.operation = { .operationId = m_operations->NextCoreOperationId(), .expectedModelRevision = current->coreRevision },
			.inputId = inputId,
			.dirty = false,
			.documentRevision = backendResult.successfulVersion,
		})
		: m_core.ReplaceInputDocument({
			.operation = { .operationId = m_operations->NextCoreOperationId(), .expectedModelRevision = current->coreRevision },
			.inputId = inputId,
			.resolvedDocument = ResolvedEditorDocument{
				.identity = resultingIdentity, .documentRevision = backendResult.successfulVersion, .dirty = false,
			},
		}));
	if (result.status == Status::Succeeded) {
		m_operations->Clear(located.document.documentKey);
		return WithUpdatedSnapshot(result, inputId);
	}
	m_operations->Set(located.document.documentKey,
		result.status == Status::Conflict ? EEditorWorkingCopyState::Conflict : EEditorWorkingCopyState::Error);
	return result;
}

std::optional<EditorWorkingCopyCoordinator::LocatedInput> EditorWorkingCopyCoordinator::Locate(
	const EditorCoreSnapshot& snapshot, const std::string& inputId) const
{
	const auto input = std::find_if(snapshot.group.inputs.begin(), snapshot.group.inputs.end(), [&inputId](const auto& candidate) {
		return candidate.descriptor.inputId == inputId;
	});
	if (input == snapshot.group.inputs.end()) return std::nullopt;
	const auto document = std::find_if(snapshot.documents.begin(), snapshot.documents.end(), [&input](const auto& candidate) {
		return candidate.documentKey == input->documentKey;
	});
	if (document == snapshot.documents.end()) return std::nullopt;
	return std::optional<LocatedInput>{ std::in_place, input->descriptor.inputId, *document, snapshot.revision };
}

EditorWorkingCopyCoordinator::InFlightOperation::Start EditorWorkingCopyCoordinator::InFlightOperation::Begin(
	const std::string& inputId)
{
	const auto snapshot = m_owner.m_core.Snapshot();
	if (!IsValidOperation(m_operation)) return Result{ Status::Failed, Reason::InvalidOperationId, snapshot.revision };
	if (!IsValidInputId(inputId)) return Result{ Status::Failed, Reason::InvalidInput, snapshot.revision };

	const auto& id = m_operation.operationId;
	const std::scoped_lock lock(m_state.m_mutex);
	if (const auto completed = m_state.m_completedOperations.find(id); completed != m_state.m_completedOperations.end()) {
		if (completed->second.fingerprint != m_fingerprint) {
			return Result{ Status::Conflict, Reason::OperationIdConflict, snapshot.revision };
		}
		const auto& prior = completed->second.result;
		return Result{ prior.status, prior.reason, prior.coreRevision, true, prior.workingCopy };
	}
	const auto [entry, inserted] = m_state.m_inFlightOperationIds.insert(id);
	if (!inserted) return Result{ Status::Conflict, Reason::OperationInProgress, snapshot.revision };
	m_id = entry;
	const bool stale = m_operation.expectedModelRevision && *m_operation.expectedModelRevision != snapshot.revision;
	if (!stale) {
		if (const auto located = m_owner.Locate(snapshot, inputId)) return *located;
	}
	const auto result = stale ? Result{ Status::Conflict, Reason::RevisionConflict, snapshot.revision }
		: Result{ Status::NotApplicable, Reason::InputNotFound, snapshot.revision };
	m_state.RememberCompleted(id, std::move(m_fingerprint), result);
	return result;
}

std::optional<Result> EditorWorkingCopyCoordinator::InFlightOperation::BeginEffect(const LocatedInput& located)
{
	std::scoped_lock lock(m_state.m_mutex);
	const auto [entry, inserted] = m_state.m_inFlightDocumentOperations.insert(located.document.documentKey);
	if (!inserted) {
		const Result result{ Status::Conflict, Reason::OperationInProgress, located.coreRevision };
		m_state.RememberCompleted(**m_id, std::move(m_fingerprint), result);
		return result;
	}
	m_document = entry;
	return std::nullopt;
}

void EditorWorkingCopyCoordinator::OperationState::RememberCompleted(const std::string& operationId, std::string fingerprint,
	const EditorWorkingCopyOperationResult& result)
{
	const auto [entry, inserted] = m_completedOperations.try_emplace(operationId, std::move(fingerprint), result);
	if (!inserted) return;
	try {
		m_completedOperationOrder.push_back(operationId);
	} catch (const std::exception&) {
		m_completedOperations.erase(entry);
		throw;
	}
	while (m_completedOperationOrder.size() > m_maxCompletedOperations) {
		m_completedOperations.erase(m_completedOperationOrder.front());
		m_completedOperationOrder.pop_front();
	}
}

std::string EditorWorkingCopyCoordinator::OperationState::NextCoreOperationId()
{
	std::scoped_lock lock(m_mutex);
	return "working-copy:" + std::to_string(m_nextCoreOperation++);
}

void EditorWorkingCopyCoordinator::OperationState::Set(const std::wstring& documentKey, EEditorWorkingCopyState state)
{
	std::scoped_lock lock(m_mutex);
	m_transientStates[documentKey] = state;
}

std::shared_ptr<const EditorWorkingCopySnapshot> EditorWorkingCopyCoordinator::ToWorkingCopySnapshot(
	const EditorDocumentSnapshot& document, const EditorCoreSnapshot& coreSnapshot) const
{
	std::vector<std::string> inputIds;
	for (const auto& input : coreSnapshot.group.inputs) {
		if (input.documentKey == document.documentKey) inputIds.push_back(input.descriptor.inputId);
	}
	return std::make_shared<const EditorWorkingCopySnapshot>(document.identity, document.documentRevision,
		m_operations->StateFor(document), std::move(inputIds));
}

EditorWorkingCopyOperationResult EditorWorkingCopyCoordinator::WithUpdatedSnapshot(
	const EditorWorkingCopyOperationResult& committed, const std::string& inputId) const
{
	const auto after = m_core.Snapshot();
	const auto changed = Locate(after, inputId);
	if (!changed) return committed;
	return { committed.status, committed.reason, committed.coreRevision, committed.replayed,
		ToWorkingCopySnapshot(changed->document, after) };
}

bool EditorWorkingCopyCoordinator::SameDocumentState(const LocatedInput& before, const LocatedInput& after) noexcept
{
	return before.document.documentKey == after.document.documentKey
		&& before.document.documentRevision == after.document.documentRevision
		&& before.document.dirty == after.document.dirty;
}

bool EditorWorkingCopyCoordinator::SameIdentity(
	const EditorDocumentIdentity& left, const EditorDocumentIdentity& right) noexcept
{
	std::wstring leftKey;
	std::wstring rightKey;
	return left.TryComparisonKey(leftKey) && right.TryComparisonKey(rightKey) && leftKey == rightKey;
}

bool EditorWorkingCopyCoordinator::IsValidOperation(const EditorWorkingCopyOperationMetadata& operation) noexcept
{
	return IsValidEditorExternalId(operation.operationId, kMaxEditorOperationIdLength);
}

bool EditorWorkingCopyCoordinator::IsValidInputId(const std::string& inputId) noexcept
{
	return IsValidEditorExternalId(inputId, kMaxEditorInputIdLength);
}

bool EditorWorkingCopyCoordinator::IsValidSaveOptions(const EditorWorkingCopySaveOptions& options) noexcept
{
	if (options.targetPolicy != EEditorWorkingCopySaveTargetPolicy::AcquireIfMissing
		&& options.targetPolicy != EEditorWorkingCopySaveTargetPolicy::ExistingOnly) return false;
	if (options.lineEnding != EEditorWorkingCopyLineEnding::Preserve
		&& options.lineEnding != EEditorWorkingCopyLineEnding::CrLf
		&& options.lineEnding != EEditorWorkingCopyLineEnding::Lf
		&& options.lineEnding != EEditorWorkingCopyLineEnding::Cr) return false;
	const auto isStrictUtf8 = [](const std::string& value) noexcept {
		for (std::size_t index = 0; index < value.size();) {
			const auto first = static_cast<unsigned char>(value[index]);
			if (first <= 0x7fU) {
				++index;
				continue;
			}
			std::size_t trailing = 0;
			std::uint32_t scalar = 0;
			if (first >= 0xc2U && first <= 0xdfU) { trailing = 1; scalar = first & 0x1fU; }
			else if (first >= 0xe0U && first <= 0xefU) { trailing = 2; scalar = first & 0x0fU; }
			else if (first >= 0xf0U && first <= 0xf4U) { trailing = 3; scalar = first & 0x07U; }
			else return false;
			if (index + trailing >= value.size()) return false;
			for (std::size_t offset = 1; offset <= trailing; ++offset) {
				const auto next = static_cast<unsigned char>(value[index + offset]);
				if ((next & 0xc0U) != 0x80U) return false;
				scalar = (scalar << 6U) | (next & 0x3fU);
			}
			if ((trailing == 2 && scalar < 0x800U) || (trailing == 3 && scalar < 0x10000U)
				|| (scalar >= 0xd800U && scalar <= 0xdfffU) || scalar > 0x10ffffU) return false;
			index += trailing + 1;
		}
		return true;
	};
	if (options.suggestedTarget.size() > 4096 || options.suggestedTarget.find('\0') != std::string::npos
		|| !isStrictUtf8(options.suggestedTarget)) return false;
	if (!options.encodingId) return true;
	const auto& encoding = *options.encodingId;
	if (encoding.empty() || encoding.size() > 64 || encoding.find('\0') != std::string::npos || !isStrictUtf8(encoding)) return false;
	return std::all_of(encoding.begin(), encoding.end(), [](unsigned char value) {
		return (value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') || value == '-';
	});
}

void EditorWorkingCopyCoordinator::AppendSaveOptionsFingerprint(std::string& fingerprint, const EditorWorkingCopySaveOptions& options)
{
	fingerprint.append("|target-policy:").append(options.targetPolicy == EEditorWorkingCopySaveTargetPolicy::ExistingOnly ? "existing" : "acquire");
	fingerprint.append(options.suppressFeedback ? "|suppress-feedback" : "|feedback");
	fingerprint.append(options.forceWrite ? "|force-write" : "|skip-clean-write");
	fingerprint.append("|suggested:").append(std::to_string(options.suggestedTarget.size())).push_back(':');
	fingerprint.append(options.suggestedTarget);
	if (options.encodingId) {
		fingerprint.append("|encoding:").append(std::to_string(options.encodingId->size())).push_back(':');
		fingerprint.append(*options.encodingId);
	} else {
		fingerprint.append("|encoding:absent");
	}
	fingerprint.append("|line-ending:").append(std::to_string(static_cast<std::uint8_t>(options.lineEnding)));
}

std::string EditorWorkingCopyCoordinator::Fingerprint(const char* kind, const EditorWorkingCopyOperationMetadata& operation,
	const std::string& inputId)
{
	return std::string(kind) + "|" + (operation.expectedModelRevision ? std::to_string(*operation.expectedModelRevision) : "-")
		+ "|" + std::to_string(inputId.size()) + ":" + inputId;
}

} // namespace workbench::editor
