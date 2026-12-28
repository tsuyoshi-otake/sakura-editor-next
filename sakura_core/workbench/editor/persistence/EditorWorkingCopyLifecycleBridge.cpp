/*! @file
 * @brief UI-neutral composition bridge for editor working-copy lifecycle boundaries.
 */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/editor/persistence/EditorWorkingCopyLifecycleBridge.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <utility>

namespace workbench::editor::persistence {
namespace {

using platform::foundation::CallbackBoundary;

[[nodiscard]] EditorWorkingCopyLifecycleResult Result(EEditorWorkingCopyLifecycleStatus status,
	EEditorWorkingCopyLifecycleReason reason = EEditorWorkingCopyLifecycleReason::None) noexcept
{
	return { status, reason };
}

// The bridge translates failures in lifecycle calls separately from failures
// in the metadata source. A missing input, unreadable metadata and a stale
// completion each have different caller-visible outcomes.
template<class Operation>
EditorWorkingCopyLifecycleResult InvokeLifecycle(Operation&& operation) noexcept
{
	return CallbackBoundary::Invoke(operation, []() noexcept {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::StoreFailed);
	});
}

[[nodiscard]] bool CanCompleteSave(const EditorWorkingCopyCurrentChange& current,
	const EditorWorkingCopyCompletionToken& token,
	EEditorWorkingCopySaveCompletionMode mode) noexcept
{
	if (current.ContentVersion() != token.contentVersion) return false;
	return mode == EEditorWorkingCopySaveCompletionMode::AllowIdentityReplacement
		|| current.Identity() == token.Identity();
}

} // namespace

bool EditorWorkingCopyCurrentChange::IsValid() const noexcept
{
	return m_identity.IsValid() && m_version != 0 && m_version <= kMaximumWorkingCopyPersistenceGeneration;
}

bool EditorWorkingCopyCompletionToken::IsValid() const noexcept
{
	return m_identity.IsValid() && contentVersion != 0
		&& contentVersion <= kMaximumWorkingCopyPersistenceGeneration
		&& persistenceFence != 0 && persistenceFence <= kMaximumWorkingCopyPersistenceGeneration;
}

EditorWorkingCopyLifecycleBridge::EditorWorkingCopyLifecycleBridge(WorkingCopyPersistenceScope scope,
	EditorWorkingCopyLifecycle& lifecycle,
	const IEditorWorkingCopyCurrentChangeSource& currentChangeSource) noexcept
	: m_scope(std::move(scope))
	, m_lifecycle(lifecycle)
	, m_currentChangeSource(currentChangeSource)
{
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycleBridge::Restore(
	const EditorWorkingCopyRestorePolicy& policy, bool layoutAndGroupReady)
{
	if (!m_scope.IsValid()) return InvalidScopeResult();
	return InvokeLifecycle([&] {
		return m_lifecycle.Restore({
			.scope = m_scope,
			.layoutAndGroupReady = layoutAndGroupReady,
			.explicitCommandLine = policy.explicitCommandLine,
			.multipleFiles = policy.multipleFiles,
			.debugOrGrep = policy.debugOrGrep,
		});
	});
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycleBridge::NotifyCurrentChanged(std::uint64_t nowTicks)
{
	if (!m_scope.IsValid()) return InvalidScopeResult();
	std::optional<EditorWorkingCopyCurrentChange> current;
	if (!CallbackBoundary::Try([&] { current = m_currentChangeSource.CurrentChange(); })) {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed,
			EEditorWorkingCopyLifecycleReason::InvalidSnapshot);
	}
	if (!current) return Result(EEditorWorkingCopyLifecycleStatus::NotApplicable);
	if (!current->IsValid()) {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed,
			EEditorWorkingCopyLifecycleReason::InvalidSnapshot);
	}
	return InvokeLifecycle([&] {
		return m_lifecycle.NotifyChanged(m_scope, current->Identity(), current->ContentVersion(), nowTicks);
	});
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycleBridge::Flush(std::uint64_t nowTicks, bool force)
{
	if (!m_scope.IsValid()) return InvalidScopeResult();
	return InvokeLifecycle([&] {
		return m_lifecycle.Flush(m_scope, nowTicks, force);
	});
}

std::optional<EditorWorkingCopyCompletionToken>
EditorWorkingCopyLifecycleBridge::CaptureCurrentCompletionToken() const
{
	if (!m_scope.IsValid()) return std::nullopt;
	// A metadata provider can reenter Flush or cleanup. Never pair a sample
	// from the earlier publication with the later publication's fence.
	const auto fence = m_lifecycle.CaptureCompletionFence(m_scope);
	if (!fence) return std::nullopt;
	return CallbackBoundary::Invoke([&]() -> std::optional<EditorWorkingCopyCompletionToken> {
		auto current = m_currentChangeSource.CurrentChange();
		if (!current || !current->IsValid() || m_lifecycle.CaptureCompletionFence(m_scope) != fence) {
			return std::nullopt;
		}
		return std::optional<EditorWorkingCopyCompletionToken>(
			std::in_place, std::move(*current).TakeIdentity(), current->ContentVersion(), *fence);
	}, []() noexcept { return std::optional<EditorWorkingCopyCompletionToken>{}; });
}

std::optional<EditorWorkingCopyCompletionToken> EditorWorkingCopyLifecycleBridge::PrepareForClose(std::uint64_t nowTicks)
{
	// Publishing a pending dirty session advances the fence even if the text did not change.
	const auto flushed = Flush(nowTicks, true);
	if (flushed.status != EEditorWorkingCopyLifecycleStatus::Succeeded
		&& flushed.status != EEditorWorkingCopyLifecycleStatus::NotApplicable) return std::nullopt;
	auto token = CaptureCurrentCompletionToken();
	if (token && m_retainedAfterSave && token->Identity() == m_retainedAfterSave->Identity()
		&& token->contentVersion == m_retainedAfterSave->contentVersion
		&& token->persistenceFence == m_retainedAfterSave->persistenceFence) return std::nullopt;
	return token;
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycleBridge::CompleteCurrentSave(
	const EditorWorkingCopyCompletionToken& token,
	EEditorWorkingCopySaveCompletionMode mode, const ConfirmWorkingCopyCleanupRetry& confirmRetry)
{
	if (!m_scope.IsValid()) return InvalidScopeResult();
	if (!token.IsValid()) {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed,
			EEditorWorkingCopyLifecycleReason::InvalidSnapshot);
	}
	std::optional<EditorWorkingCopyCurrentChange> current;
	if (!CallbackBoundary::Try([&] { current = m_currentChangeSource.CurrentChange(); })) {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed,
			EEditorWorkingCopyLifecycleReason::InvalidSnapshot);
	}
	if (!current || !current->IsValid() || !CanCompleteSave(*current, token, mode)) return StaleResult();
	const auto result = Complete(token, current->Identity(),
		mode == EEditorWorkingCopySaveCompletionMode::AllowIdentityReplacement, confirmRetry);
	if (confirmRetry && result.status == EEditorWorkingCopyLifecycleStatus::Failed) {
		// Move the sampled identity directly into the immutable retention
		// record. A second copy after failed cleanup could itself fail.
		m_retainedAfterSave.emplace(std::move(*current).TakeIdentity(), token.contentVersion, token.persistenceFence);
	}
	return result;
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycleBridge::CompletePreClose(
	const EditorWorkingCopyCompletionToken& token, const ConfirmWorkingCopyCleanupRetry& confirmRetry)
{
	if (!m_scope.IsValid()) return InvalidScopeResult();
	if (!token.IsValid()) {
		return Result(EEditorWorkingCopyLifecycleStatus::Failed,
			EEditorWorkingCopyLifecycleReason::InvalidSnapshot);
	}
	return Complete(token, token.Identity(), false, confirmRetry);
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycleBridge::Complete(const EditorWorkingCopyCompletionToken& token,
	const WorkingCopyPersistenceIdentity& identity, bool allowIdentityReplacement,
	const ConfirmWorkingCopyCleanupRetry& confirmRetry)
{
	return InvokeLifecycle([&] {
		return m_lifecycle.OnSavedOrClosed(m_scope,
			{ .identity = identity, .contentVersion = token.contentVersion }, token.persistenceFence, allowIdentityReplacement, confirmRetry);
	});
}

void EditorWorkingCopyLifecycleBridge::BeginShutdown() noexcept
{
	m_lifecycle.BeginShutdown();
}

void EditorWorkingCopyLifecycleBridge::WillShutdown() noexcept
{
	m_lifecycle.WillShutdown();
}

void EditorWorkingCopyLifecycleBridge::Stop() noexcept
{
	m_lifecycle.Stop();
}

EEditorWorkingCopyShutdownState EditorWorkingCopyLifecycleBridge::ShutdownState() const noexcept
{
	return m_lifecycle.ShutdownState();
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycleBridge::InvalidScopeResult() const noexcept
{
	return Result(EEditorWorkingCopyLifecycleStatus::Failed,
		EEditorWorkingCopyLifecycleReason::InvalidScope);
}

EditorWorkingCopyLifecycleResult EditorWorkingCopyLifecycleBridge::StaleResult() noexcept
{
	return Result(EEditorWorkingCopyLifecycleStatus::Conflict,
		EEditorWorkingCopyLifecycleReason::StaleSnapshot);
}

} // namespace workbench::editor::persistence
