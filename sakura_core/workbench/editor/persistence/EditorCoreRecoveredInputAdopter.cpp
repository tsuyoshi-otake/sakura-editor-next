/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "workbench/editor/persistence/EditorCoreRecoveredInputAdopter.h"

#include <sakura/foundation/CallbackBoundary.h>
#include "util/string_ex.h"
#include "workbench/editor/persistence/WorkingCopyPersistenceCodec.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>

namespace workbench::editor::persistence {
namespace {

using platform::foundation::CallbackBoundary;

constexpr std::string_view kOperationPrefix = "recovered-input-adoption-";
std::atomic<std::uint64_t> g_nextOperation{ 1 };

// Recovery and compensation use the exact key owned by Editor Core.
// In particular, remote URI path components do not follow Windows drive
// letter folding rules, even when a path starts with "/A:".
bool RecoveryKey(const EditorSessionInputDescriptor& input, const EditorDocumentIdentity& identity,
	std::uint64_t contentVersion, std::wstring& key)
{
	if (!input.IsValid() || input.inputTypeId != kWorkingCopyTextInputTypeId
		|| contentVersion == 0 || contentVersion > kMaximumWorkingCopyPersistenceGeneration
		|| !identity.TryComparisonKey(key)) return false;
	const auto& persisted = input.workingCopyIdentity;
	if (persisted.OpaqueId()) return identity.OpaqueId() == persisted.OpaqueId();
	if (!persisted.CanonicalResource() || !identity.Resource()) return false;
	auto parsed = platform::uri::Uri::Parse(u8stowcs(*persisted.CanonicalResource()));
	if (!parsed) return false;
	const auto stored = EditorDocumentIdentity::FromResource(std::move(parsed).TakeValue());
	std::wstring storedKey;
	return stored.TryComparisonKey(storedKey) && storedKey == key;
}

} // namespace

EditorCoreRecoveredInputAdopter::EditorCoreRecoveredInputAdopter(EditorCoreService& core) noexcept
	: m_core(core)
{
}

bool EditorCoreRecoveredInputAdopter::AdoptInactive(const EditorSessionInputDescriptor& input,
	const EditorDocumentIdentity& identity, std::uint64_t contentVersion)
{
	return CallbackBoundary::Invoke([&] {
		std::wstring key;
		if (!RecoveryKey(input, identity, contentVersion, key)) return false;
		std::string operationId;
		if (!TryNextOperationId(operationId)) return false;
		const auto result = m_core.OpenResolvedInput({
			.operation = { .operationId = std::move(operationId) },
			.input = { .inputId = input.inputId, .documentIdentity = identity },
			.resolvedDocument = ResolvedEditorDocument{
				.identity = identity,
				.documentRevision = contentVersion,
				.dirty = true,
			},
			.activate = false,
		});
		return result.status == EEditorOperationStatus::Succeeded;
	}, []() noexcept { return false; });
}

bool EditorCoreRecoveredInputAdopter::RollbackInactive(const EditorSessionInputDescriptor& input,
	const EditorDocumentIdentity& identity, std::uint64_t contentVersion) noexcept
{
	return CallbackBoundary::Invoke([&] {
		std::wstring key;
		if (!RecoveryKey(input, identity, contentVersion, key)) return false;
		const auto snapshot = m_core.Snapshot();
		if (snapshot.group.activeInputId && *snapshot.group.activeInputId == input.inputId) return false;
		const auto foundInput = std::ranges::find_if(snapshot.group.inputs, [&input](const auto& candidate) {
			return candidate.descriptor.inputId == input.inputId;
		});
		if (foundInput == snapshot.group.inputs.end() || foundInput->documentKey != key) return false;
		const auto foundDocument = std::ranges::find(snapshot.documents, key, &EditorDocumentSnapshot::documentKey);
		if (foundDocument == snapshot.documents.end() || !foundDocument->dirty
			|| foundDocument->documentRevision != contentVersion) return false;

		std::string operationId;
		if (!TryNextOperationId(operationId)) return false;
		const auto result = m_core.CloseInput({
			.operation = { .operationId = std::move(operationId), .expectedModelRevision = snapshot.revision },
			.inputId = input.inputId,
		});
		return result.status == EEditorOperationStatus::Succeeded;
	}, []() noexcept { return false; });
}

bool EditorCoreRecoveredInputAdopter::TryNextOperationId(std::string& operationId) noexcept
{
	auto sequence = g_nextOperation.load(std::memory_order_relaxed);
	for (;;) {
		if (sequence == 0 || sequence == std::numeric_limits<std::uint64_t>::max()) return false;
		if (g_nextOperation.compare_exchange_weak(sequence, sequence + 1,
			std::memory_order_relaxed, std::memory_order_relaxed)) break;
	}

	// Format the complete bounded ID first, so a failed allocation cannot
	// leave a prefix-only operation eligible for a Core request.
	std::array<char, kOperationPrefix.size() + std::numeric_limits<std::uint64_t>::digits10 + 1> text{};
	const auto start = std::copy(kOperationPrefix.begin(), kOperationPrefix.end(), text.data());
	const auto converted = std::to_chars(start, text.data() + text.size(), sequence);
	if (converted.ec != std::errc{}) return false;
	const std::string_view id(text.data(), static_cast<std::size_t>(converted.ptr - text.data()));
	return IsValidEditorExternalId(id, kMaxEditorOperationIdLength)
		&& CallbackBoundary::Try([&] { operationId.assign(id); });
}

} // namespace workbench::editor::persistence
