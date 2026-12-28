/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/editor/CEditorServiceLegacyAdapter.h"

namespace workbench::editor {
namespace {

// Only legacy reads are fault boundaries. A missing input and a throwing
// backend have distinct terminal outcomes, and neither can enter Core replay.
template<class Apply>
EditorOperationResult WithCurrentDocument(EditorCoreService& core, ILegacyEditorBackend& legacy, Apply&& apply)
{
	std::optional<ResolvedEditorDocument> current;
	const bool read = platform::foundation::CallbackBoundary::Try([&] {
		if (auto document = legacy.TryGetCurrentDocument()) current.emplace(std::move(*document));
	});
	if (!read || !current) {
		return {
			.status = read ? EEditorOperationStatus::NotApplicable : EEditorOperationStatus::Failed,
			.reason = read ? EEditorOperationReason::DocumentNotResolved : EEditorOperationReason::LegacyBackendFailure,
			.revision = core.Snapshot().revision,
		};
	}
	return apply(std::move(*current));
}

} // namespace

CEditorServiceLegacyAdapter::CEditorServiceLegacyAdapter(
	EditorCoreService& core, ILegacyEditorBackend& legacy) noexcept
	: m_core(core)
	, m_legacy(legacy)
{
}

EditorCoreSnapshot CEditorServiceLegacyAdapter::Snapshot() const
{
	return m_core.Snapshot();
}

EditorOperationResult CEditorServiceLegacyAdapter::AdoptCurrentDocument(
	EditorOperationMetadata operation, std::string inputId)
{
	return WithCurrentDocument(m_core, m_legacy, [&](ResolvedEditorDocument&& current) {
		return m_core.OpenResolvedInput({
			.operation = std::move(operation),
			.input = { .inputId = std::move(inputId), .documentIdentity = current.identity },
			.resolvedDocument = std::move(current),
		});
	});
}

EditorOperationResult CEditorServiceLegacyAdapter::ReplaceInputDocumentWithCurrent(
	EditorOperationMetadata operation, std::string inputId)
{
	return WithCurrentDocument(m_core, m_legacy, [&](ResolvedEditorDocument&& current) {
		return m_core.ReplaceInputDocument({
			.operation = std::move(operation),
			.inputId = std::move(inputId),
			.resolvedDocument = std::move(current),
		});
	});
}

EditorOperationResult CEditorServiceLegacyAdapter::ResolveCurrentDocument(
	const EditorOperationMetadata& operation)
{
	return WithCurrentDocument(m_core, m_legacy, [&](ResolvedEditorDocument&& current) {
		return m_core.ResolveDocument({ .operation = operation, .resolvedDocument = std::move(current) });
	});
}

EditorOperationResult CEditorServiceLegacyAdapter::ReleaseDocument(const ReleaseDocumentRequest& request)
{
	return m_core.ReleaseDocument(request);
}

EditorOperationResult CEditorServiceLegacyAdapter::OpenResolvedInput(const OpenResolvedInputRequest& request)
{
	return m_core.OpenResolvedInput(request);
}

EditorOperationResult CEditorServiceLegacyAdapter::ShowInput(const ShowInputRequest& request)
{
	return m_core.ShowInput(request);
}

EditorOperationResult CEditorServiceLegacyAdapter::SetDocumentState(const SetDocumentStateRequest& request)
{
	return m_core.SetDocumentState(request);
}

EditorOperationResult CEditorServiceLegacyAdapter::CloseInput(const CloseInputRequest& request)
{
	return m_core.CloseInput(request);
}

} // namespace workbench::editor
