/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/editor/EditorCoreTypes.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace workbench::editor {

/*!
	@brief Authoritative pure-model facade for the first editor workbench slice.

	The facade has one editor group, a distinct shared-document registry, bounded
	operation replay, and revisioned post-commit notifications. It intentionally
	has no resolver implementation, save adapter, HWND, legacy document, INI, or
	transport dependency.
*/
class EditorCoreService final {
public:
	explicit EditorCoreService(std::uint64_t generation = 1, std::size_t maxCompletedOperations = kDefaultEditorReplayCapacity);
	~EditorCoreService();

	[[nodiscard]] EditorCoreSnapshot Snapshot() const;
	[[nodiscard]] EditorOperationResult ResolveDocument(const ResolveDocumentRequest& request);
	[[nodiscard]] EditorOperationResult ReleaseDocument(const ReleaseDocumentRequest& request);
	[[nodiscard]] EditorOperationResult OpenResolvedInput(const OpenResolvedInputRequest& request);
	[[nodiscard]] EditorOperationResult ShowInput(const ShowInputRequest& request);
	[[nodiscard]] EditorOperationResult SetDocumentState(const SetDocumentStateRequest& request);
	//! Semantic first-slice spelling for callers that only change dirty/revision document state.
	[[nodiscard]] EditorOperationResult SetDirty(const SetDocumentStateRequest& request)
	{
		return SetDocumentState(request);
	}
	[[nodiscard]] EditorOperationResult ReplaceInputDocument(const ReplaceInputDocumentRequest& request);
	[[nodiscard]] EditorOperationResult CloseInput(const CloseInputRequest& request);
	//! A null result leaves no listener installed. The handle may outlive this service.
	[[nodiscard]] std::unique_ptr<IEditorCoreSubscription> Observe(EditorCoreChangeCallback callback) noexcept;

private:
	class Model;
	[[nodiscard]] static std::string Fingerprint(const OpenResolvedInputRequest& request);
	[[nodiscard]] static std::string Fingerprint(const ResolveDocumentRequest& request);
	[[nodiscard]] static std::string Fingerprint(const ReleaseDocumentRequest& request);
	[[nodiscard]] static std::string Fingerprint(const ShowInputRequest& request);
	[[nodiscard]] static std::string Fingerprint(const SetDocumentStateRequest& request);
	[[nodiscard]] static std::string Fingerprint(const ReplaceInputDocumentRequest& request);
	[[nodiscard]] static std::string Fingerprint(const CloseInputRequest& request);

	const std::unique_ptr<Model> m_model;
};

} // namespace workbench::editor
