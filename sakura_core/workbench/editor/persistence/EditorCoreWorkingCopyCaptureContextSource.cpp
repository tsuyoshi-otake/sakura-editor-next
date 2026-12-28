/*! @file
 * @brief Editor Core snapshot source for native working-copy capture metadata.
 */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/editor/persistence/EditorCoreWorkingCopyCaptureContextSource.h"

#include "workbench/editor/persistence/WorkingCopyPersistenceCodec.h"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

namespace workbench::editor::persistence {
namespace {

// Borrow keys and indices only from the detached snapshot being projected.
// Inactive fallback must not rescan the entire registry for each input.
using DocumentsByKey = std::unordered_map<std::wstring_view, std::size_t>;

[[nodiscard]] std::optional<WorkingCopyPersistenceIdentity> ToPersistenceIdentity(
	const EditorDocumentIdentity& identity) noexcept
{
	try {
		std::optional<std::string> resource;
		if (identity.Resource()) {
			const auto text = identity.Resource()->ToString();
			if (text.empty() || text.find(L'\0') != std::wstring::npos
				|| text.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
				return std::nullopt;
			}
			const int required = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
				text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
			if (required <= 0
				|| static_cast<std::size_t>(required) > kMaximumWorkingCopyPersistenceResourceBytes) {
				return std::nullopt;
			}
			std::string encoded(static_cast<std::size_t>(required), '\0');
			if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
					static_cast<int>(text.size()), encoded.data(), required, nullptr, nullptr) != required) {
				return std::nullopt;
			}
			resource.emplace(std::move(encoded));
		}
		WorkingCopyPersistenceIdentity result(
			std::string(kWorkingCopyTextInputTypeId), std::move(resource), identity.OpaqueId());
		return result.IsValid() ? std::optional{ std::move(result) } : std::nullopt;
	}
	catch (const std::bad_alloc&) {
		return std::nullopt;
	}
	catch (const std::length_error&) {
		return std::nullopt;
	}
}

[[nodiscard]] std::optional<CEditDocWorkingCopyCaptureContext> CaptureCandidate(
	const EditorCoreSnapshot& snapshot, const DocumentsByKey& documents, const EditorInputSnapshot& input)
{
	if (!IsValidWorkingCopyPersistenceId(input.descriptor.inputId)
		|| !input.descriptor.IsValid() || input.documentKey.empty()) return std::nullopt;
	const auto found = documents.find(input.documentKey);
	if (found == documents.end()) return std::nullopt;
	const auto& document = snapshot.documents[found->second];
	if (!document.documentRevision || document.documentRevision > kMaximumWorkingCopyPersistenceGeneration) return std::nullopt;
	std::wstring key;
	if (!input.descriptor.documentIdentity.TryComparisonKey(key) || key != input.documentKey
		|| !document.identity.TryComparisonKey(key) || key != input.documentKey
		|| !ToPersistenceIdentity(input.descriptor.documentIdentity)) return std::nullopt;
	return CEditDocWorkingCopyCaptureContext{
		.inputId = input.descriptor.inputId,
		.inputTypeId = std::string(kWorkingCopyTextInputTypeId),
		.documentIdentity = input.descriptor.documentIdentity,
		.documentRevision = document.documentRevision,
	};
}

} // namespace

EditorCoreWorkingCopyCaptureContextSource::EditorCoreWorkingCopyCaptureContextSource(
	const EditorCoreService& editorCore) noexcept
	: m_editorCore(editorCore)
{
}

std::optional<CEditDocWorkingCopyCaptureContext>
EditorCoreWorkingCopyCaptureContextSource::CurrentCaptureContext() const
{
	try {
		const auto snapshot = m_editorCore.Snapshot();
		if (!snapshot.group.activeInputId
			|| !IsValidWorkingCopyPersistenceId(*snapshot.group.activeInputId)) {
			return std::nullopt;
		}

		const auto input = std::find_if(snapshot.group.inputs.begin(), snapshot.group.inputs.end(),
			[&](const EditorInputSnapshot& candidate) {
				return candidate.descriptor.inputId == *snapshot.group.activeInputId;
			});
		if (input == snapshot.group.inputs.end()) return std::nullopt;
		DocumentsByKey documents;
		documents.reserve(snapshot.documents.size());
		for (std::size_t i = 0; i < snapshot.documents.size(); ++i) {
			if (!documents.emplace(snapshot.documents[i].documentKey, i).second) return std::nullopt;
		}
		if (auto active = CaptureCandidate(snapshot, documents, *input)) return active;

		// A readonly editor can be active while this process still owns one dirty
		// native CEditDoc. Capture that exact retained working copy for Hot Exit.
		// More than one eligible inactive input is outside the one-document native
		// capability and remains ambiguous rather than choosing by order or title.
		std::optional<CEditDocWorkingCopyCaptureContext> retained;
		for (const auto& candidate : snapshot.group.inputs) {
			if (candidate.descriptor.inputId == *snapshot.group.activeInputId) continue;
			auto context = CaptureCandidate(snapshot, documents, candidate);
			if (!context) continue;
			if (retained) return std::nullopt;
			retained.emplace(std::move(*context));
		}
		return retained;
	}
	catch (const std::bad_alloc&) {
		return std::nullopt;
	}
	catch (const std::length_error&) {
		return std::nullopt;
	}
}

std::optional<EditorWorkingCopyCurrentChange>
EditorCoreWorkingCopyCaptureContextSource::CurrentChange() const
{
	const auto context = CurrentCaptureContext();
	if (!context) return std::nullopt;
	auto identity = ToPersistenceIdentity(context->documentIdentity);
	if (!identity) return std::nullopt;
	return EditorWorkingCopyCurrentChange{
		std::move(*identity), context->documentRevision,
	};
}

} // namespace workbench::editor::persistence
