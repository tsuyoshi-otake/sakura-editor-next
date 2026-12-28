/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "workbench/editor/CEditDocLegacyEditorBackend.h"

#include "doc/CEditDoc.h"

#include <string_view>
#include <type_traits>
#include <utility>

namespace workbench::editor {

CEditDocLegacyEditorBackend::CEditDocLegacyEditorBackend(CEditDoc& document) noexcept
	: m_document(document)
{
}

CEditDocLegacyEditorBackend::PreparedInput::PreparedInput(EPreparedInputKind kind,
	EditorDocumentIdentity identity, std::wstring path) noexcept
	: m_kind(kind), m_identity(std::move(identity)), m_path(std::move(path))
{
}

bool CEditDocLegacyEditorBackend::PreparedInput::Matches(const CEditDoc& document) const
{
	const auto& file = document.m_cDocFile;
	if (m_kind == EPreparedInputKind::Remote) {
		return document.IsRemoteDocument() && m_path == document.GetRemoteResourceUri()
			&& !file.GetFilePathClass().IsValidPath();
	}
	if (document.IsRemoteDocument()) return false;
	return m_kind == EPreparedInputKind::Untitled
		|| (file.GetFilePathClass().IsValidPath() && m_path == std::wstring_view(file.GetFilePath()));
}

bool CEditDocLegacyEditorBackend::PrepareFileInput() noexcept
{
	ClearInput();
	// Build the complete replacement before publishing it. No failed attempt
	// may leave an older file or remote identity available for adoption.
	m_preparedInput = platform::foundation::CallbackBoundary::Invoke([&]() -> std::optional<PreparedInput> {
		const auto& file = m_document.m_cDocFile;
		if (m_document.IsRemoteDocument()) {
			const auto& remote = m_document.GetRemoteResourceUri();
			auto uri = platform::uri::Uri::Parse(remote);
			if (!uri || uri.Value()->ToString() != remote || file.GetFilePathClass().IsValidPath()) return std::nullopt;
			return PreparedInput(EPreparedInputKind::Remote, EditorDocumentIdentity::FromResource(std::move(uri).TakeValue()), remote);
		}
		if (!file.GetFilePathClass().IsValidPath()) return std::nullopt;
		std::wstring path(file.GetFilePath());
		auto uri = platform::uri::Uri::FromWindowsPath(path);
		if (!uri) return std::nullopt;
		return PreparedInput(EPreparedInputKind::File, EditorDocumentIdentity::FromResource(std::move(uri).TakeValue()), std::move(path));
	}, []() noexcept { return std::optional<PreparedInput>{}; });
	return HasPreparedInput();
}

bool CEditDocLegacyEditorBackend::PrepareUntitledInput(std::string opaqueId) noexcept
{
	ClearInput();
	if (m_document.IsRemoteDocument() || !IsValidEditorExternalId(opaqueId, kMaxEditorOpaqueDocumentIdLength)) return false;
	m_preparedInput.emplace(EPreparedInputKind::Untitled, EditorDocumentIdentity::FromOpaque(std::move(opaqueId)));
	return true;
}

void CEditDocLegacyEditorBackend::ClearInput() noexcept
{
	m_preparedInput.reset();
}

bool CEditDocLegacyEditorBackend::HasPreparedInput() const noexcept
{
	return m_preparedInput.has_value();
}

std::optional<ResolvedEditorDocument> CEditDocLegacyEditorBackend::TryGetCurrentDocument()
{
	// A failed validation or snapshot copy permanently consumes the candidate.
	// Restore it only after a complete result exists, without a second allocation.
	static_assert(std::is_nothrow_move_constructible_v<PreparedInput>);
	static_assert(std::is_nothrow_move_assignable_v<PreparedInput>);
	auto candidate = std::exchange(m_preparedInput, std::nullopt);
	if (!candidate || !candidate->Matches(m_document)) return std::nullopt;
	auto identity = candidate->Identity();
	const bool dirty = m_document.m_cDocEditor.IsModified();
	m_preparedInput = std::move(candidate);
	// Construct directly in the return slot after the last allocating copy.
	// CEditDoc has no stable public text revision yet. First adoption is 0.
	return std::optional<ResolvedEditorDocument>(std::in_place, std::move(identity), std::uint64_t{}, dirty);
}

} // namespace workbench::editor
