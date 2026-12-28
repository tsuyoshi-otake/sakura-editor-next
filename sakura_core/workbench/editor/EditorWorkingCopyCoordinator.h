/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/editor/EditorCoreService.h"
#include "workbench/editor/IEditorWorkingCopyBackend.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace workbench::editor {

//! Coordinates Working Copy effects around the pure EditorCoreService without acquiring UI or platform dependencies.
class EditorWorkingCopyCoordinator final {
public:
	explicit EditorWorkingCopyCoordinator(EditorCoreService& core, IEditorWorkingCopyBackend& backend);
	explicit EditorWorkingCopyCoordinator(EditorCoreService& core, IEditorWorkingCopyBackend& backend,
		std::size_t maxCompletedOperations);
	~EditorWorkingCopyCoordinator();

	[[nodiscard]] EditorWorkingCopyCoordinatorSnapshot Snapshot() const;
	[[nodiscard]] EditorWorkingCopyOperationResult SetDirty(const SetWorkingCopyDirtyRequest& request);
	[[nodiscard]] EditorWorkingCopyOperationResult Save(const SaveWorkingCopyRequest& request);
	[[nodiscard]] EditorWorkingCopyOperationResult SaveAs(const SaveWorkingCopyAsRequest& request);
	[[nodiscard]] EditorWorkingCopyOperationResult Revert(const RevertWorkingCopyRequest& request);
	[[nodiscard]] EditorWorkingCopyOperationResult Close(const CloseWorkingCopyRequest& request);

private:
	struct LocatedInput;
	class OperationState;
	class InFlightOperation;
	//! Ensures a successfully staged revert has exactly one native terminal owner, including stack unwinding.
	class PreparedRevert final {
	public:
		PreparedRevert(IEditorWorkingCopyBackend& backend, EditorWorkingCopyRevertTransaction transaction) noexcept;
		PreparedRevert(const PreparedRevert&) = delete;
		PreparedRevert& operator=(const PreparedRevert&) = delete;
		~PreparedRevert();

		void Finalize() noexcept;
		void Rollback() noexcept;

	private:
		IEditorWorkingCopyBackend* m_backend = nullptr;
		EditorWorkingCopyRevertTransaction m_transaction;
	};

	[[nodiscard]] EditorWorkingCopyOperationResult CommitSuccessfulSave(const LocatedInput& located,
		const std::string& inputId, const EditorWorkingCopyBackendResult& backendResult,
		const std::optional<EditorDocumentIdentity>& requiredIdentity);
	[[nodiscard]] std::optional<LocatedInput> Locate(const EditorCoreSnapshot& snapshot, const std::string& inputId) const;
	[[nodiscard]] std::shared_ptr<const EditorWorkingCopySnapshot> ToWorkingCopySnapshot(
		const EditorDocumentSnapshot& document, const EditorCoreSnapshot& coreSnapshot) const;
	[[nodiscard]] EditorWorkingCopyOperationResult WithUpdatedSnapshot(
		const EditorWorkingCopyOperationResult& committed, const std::string& inputId) const;
	[[nodiscard]] static bool SameDocumentState(const LocatedInput& before, const LocatedInput& after) noexcept;
	[[nodiscard]] static bool SameIdentity(const EditorDocumentIdentity& left, const EditorDocumentIdentity& right) noexcept;
	[[nodiscard]] static bool IsValidOperation(const EditorWorkingCopyOperationMetadata& operation) noexcept;
	[[nodiscard]] static bool IsValidInputId(const std::string& inputId) noexcept;
	[[nodiscard]] static bool IsValidSaveOptions(const EditorWorkingCopySaveOptions& options) noexcept;
	static void AppendSaveOptionsFingerprint(std::string& fingerprint, const EditorWorkingCopySaveOptions& options);
	[[nodiscard]] static std::string Fingerprint(const char* kind, const EditorWorkingCopyOperationMetadata& operation,
		const std::string& inputId);

	EditorCoreService& m_core;
	IEditorWorkingCopyBackend& m_backend;
	const std::unique_ptr<OperationState> m_operations;
};

} // namespace workbench::editor
