/*! @file
 * @brief Presentation-neutral Hot Exit lifecycle contracts.
 */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/editor/EditorCoreTypes.h"
#include "workbench/editor/persistence/WorkingCopyPersistenceTypes.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace workbench::editor::persistence {

enum class EEditorWorkingCopyLifecycleStatus : std::uint8_t {
	Succeeded, Deferred, NotApplicable, Suppressed, Cancelled, Failed, Conflict, Unsupported, Stopped,
};

//! Value-free terminal reason; implementations must never put document text or a path in this value.
enum class EEditorWorkingCopyLifecycleReason : std::uint8_t {
	None, InvalidScope, ExplicitCommandLine, MultipleFiles, DebugOrGrep, LayoutOrGroupNotReady,
	SessionNotFound, BackupNotFound, InvalidStoredRecord, InvalidSnapshot, StaleSnapshot,
	TooManyInputs, UnsupportedInput, BackupMismatch, ChecksumOrEncodingInvalid, ApplierCancelled,
	ApplierFailed, CoreAdoptionFailed, CoreRollbackFailed, CoreActivationFailed, NativeProjectionFailed,
	StoreConflict, StoreFailed, OperationInFlight, ShutdownInProgress, Stopped,
};

enum class EEditorWorkingCopyShutdownState : std::uint8_t { Running, BeforeShutdown, WillShutdown, Stopped };

struct EditorWorkingCopyLifecycleResult final {
	EditorWorkingCopyLifecycleResult() noexcept
		: EditorWorkingCopyLifecycleResult(EEditorWorkingCopyLifecycleStatus::Failed, EEditorWorkingCopyLifecycleReason::None) {}
	explicit EditorWorkingCopyLifecycleResult(EEditorWorkingCopyLifecycleStatus outcome) noexcept
		: EditorWorkingCopyLifecycleResult(outcome, EEditorWorkingCopyLifecycleReason::None) {}
	EditorWorkingCopyLifecycleResult(EEditorWorkingCopyLifecycleStatus outcome,
		EEditorWorkingCopyLifecycleReason cause, bool mutated = false,
		std::optional<std::string> restored = {}, std::optional<std::string> active = {}) noexcept
		: status(outcome), reason(cause), mutatedDurableState(mutated)
		, m_restored(std::move(restored)), m_active(std::move(active)) {}

	const EEditorWorkingCopyLifecycleStatus status;
	const EEditorWorkingCopyLifecycleReason reason;
	const bool mutatedDurableState;
	//! Only a committed native recovery supplies the two selection IDs. A later
	//! projection failure must retain them without another allocating copy.
	[[nodiscard]] const auto& RestoredInputId() const noexcept { return m_restored; }
	[[nodiscard]] const auto& EffectiveActiveInputId() const noexcept { return m_active; }
	[[nodiscard]] EditorWorkingCopyLifecycleResult ProjectionFailed(EEditorWorkingCopyLifecycleReason cause) && noexcept
	{
		return { EEditorWorkingCopyLifecycleStatus::Failed, cause, mutatedDurableState,
			std::move(m_restored), std::move(m_active) };
	}

private:
	std::optional<std::string> m_restored;
	std::optional<std::string> m_active;
};

//! Snapshot source output; it deliberately contains no HWND, title, file-system path, or view state.
struct EditorWorkingCopyPersistenceSnapshot final {
	const WorkingCopyPersistenceIdentity identity;
	const std::string inputId;
	const std::string inputTypeId;
	const std::uint64_t contentVersion = 0;
	const bool dirty = false;
	const EWorkingCopyTextEncoding encoding = EWorkingCopyTextEncoding::Unknown;
	const EWorkingCopyEol eol = EWorkingCopyEol::Unknown;
	const std::string content;

	[[nodiscard]] bool IsValid() const noexcept;
};

//! Lightweight completion boundary used after save/close. It deliberately omits document text.
struct EditorWorkingCopyCleanEvent final {
	const WorkingCopyPersistenceIdentity identity;
	const std::uint64_t contentVersion = 0;

	[[nodiscard]] bool IsValid() const noexcept;
};

enum class EEditorWorkingCopySnapshotStatus : std::uint8_t { Captured, NoInput, Unsupported, Failed };
struct EditorWorkingCopySnapshotResult final {
	const EEditorWorkingCopySnapshotStatus status = EEditorWorkingCopySnapshotStatus::Failed;
	const std::shared_ptr<const EditorWorkingCopyPersistenceSnapshot> snapshot;
};

class IEditorWorkingCopySnapshotSource {
public:
	virtual ~IEditorWorkingCopySnapshotSource() = default;
	[[nodiscard]] virtual EditorWorkingCopySnapshotResult Capture() = 0;
};

struct EditorWorkingCopyRecoveryRequest final {
	const EditorSessionInputDescriptor input;
	const std::shared_ptr<const WorkingCopyBackup> backup;
};

enum class EEditorWorkingCopyRecoveryStatus : std::uint8_t { Prepared, Cancelled, Failed, Unsupported };
enum class EEditorWorkingCopyRecoveryCommitStatus : std::uint8_t { Committed, TargetChanged, NotPrepared };
struct EditorWorkingCopyRecoveryPrepareResult final {
	EditorWorkingCopyRecoveryPrepareResult() = default;
	explicit EditorWorkingCopyRecoveryPrepareResult(EEditorWorkingCopyRecoveryStatus outcome) noexcept
		: EditorWorkingCopyRecoveryPrepareResult(outcome, std::nullopt) {}
	EditorWorkingCopyRecoveryPrepareResult(EEditorWorkingCopyRecoveryStatus outcome,
		std::optional<EditorDocumentIdentity> identity) noexcept
		: status(outcome), m_coreIdentity(std::move(identity)) {}

	const EEditorWorkingCopyRecoveryStatus status = EEditorWorkingCopyRecoveryStatus::Failed;
	//! Canonical core identity produced after validating the persisted identity and decoded text metadata.
	[[nodiscard]] const auto& CoreIdentity() const noexcept { return m_coreIdentity; }

private:
	std::optional<EditorDocumentIdentity> m_coreIdentity;
};

/*! @brief Non-destructive recovery boundary.
 * Prepare validates and stages text/encoding/EOL. Commit makes the staged native document available.
 * Both stages must be independent of tab, window, and focus presentation.
 */
class IEditorWorkingCopyRecoveryApplier {
public:
	virtual ~IEditorWorkingCopyRecoveryApplier() = default;
	[[nodiscard]] virtual EditorWorkingCopyRecoveryPrepareResult Prepare(const EditorWorkingCopyRecoveryRequest& request) = 0;
	//! Discards the currently staged native recovery document without mutating its target.
	//! This is idempotent and is required after every successful Prepare that does not reach Commit.
	virtual void AbortPrepared() noexcept {}
	[[nodiscard]] virtual EEditorWorkingCopyRecoveryCommitStatus Commit(
		const EditorWorkingCopyRecoveryRequest& request) noexcept = 0;
};

/*! @brief Core-facing inactive adoption seam.
 * The adapter must adopt the recovered input without selecting it. It keeps the lifecycle independent
 * of the one-group implementation. Adoption precedes the native no-throw commit so adoption failure
 * cannot leave the native document mutated without its corresponding core input.
 */
class IEditorWorkingCopyRecoveredInputAdopter {
public:
	virtual ~IEditorWorkingCopyRecoveredInputAdopter() = default;
	//! On success the recovered input exists in the core but remains inactive. The
	//! native applier's no-throw Commit immediately finalizes the prepared document.
	[[nodiscard]] virtual bool AdoptInactive(const EditorSessionInputDescriptor& input,
		const EditorDocumentIdentity& identity, std::uint64_t contentVersion) = 0;
	//! Removes only the exact still-inactive recovery adopted by AdoptInactive.
	//! A failed native commit invokes this compensating terminal operation.
	[[nodiscard]] virtual bool RollbackInactive(const EditorSessionInputDescriptor& input,
		const EditorDocumentIdentity& identity, std::uint64_t contentVersion) noexcept = 0;
};

struct EditorWorkingCopyRestoreRequest final {
	const WorkingCopyPersistenceScope scope;
	const bool layoutAndGroupReady = false;
	const bool explicitCommandLine = false;
	const bool multipleFiles = false;
	const bool debugOrGrep = false;
};

struct EditorWorkingCopyLifecycleOptions final {
	const std::uint64_t debounceTicks = 20;
	const std::uint64_t maximumAgeTicks = 200;
};

} // namespace workbench::editor::persistence
