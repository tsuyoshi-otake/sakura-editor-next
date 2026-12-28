/*! @file @brief Control-process-only composition for durable user-data profiles. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "platform/profiles/DurableUserDataProfileRegistryService.h"

#include <memory>

namespace platform::profiles {

enum class ControlUserDataProfileRegistryStatus : unsigned char {
	Started,
	AlreadyStarted,
	Stopped,
	AlreadyStopped,
	LoadFailed,
	NotRunning,
	InvalidOperationId,
	Applied,
	AppliedTransient,
	OperationRejected,
	PersistConflict,
	PersistFailed,
	Imported,
	ImportRejected,
	Resolved,
	ProfileNotFound,
};

//! Every control-owned operation has one typed terminal status.  A failed durable
//! mutation leaves the live registry at its pre-operation state.
class ControlUserDataProfileRegistryResult final {
public:
	ControlUserDataProfileRegistryResult() : ControlUserDataProfileRegistryResult(ControlUserDataProfileRegistryStatus::NotRunning) {}
	explicit ControlUserDataProfileRegistryResult(ControlUserDataProfileRegistryStatus status)
		: ControlUserDataProfileRegistryResult(status, 0) {}
	ControlUserDataProfileRegistryResult(ControlUserDataProfileRegistryStatus status,
		std::uint64_t storageRevision, std::optional<UserDataProfileOperationResult> operation = {},
		std::optional<DurableUserDataProfileRegistryResult> durable = {},
		std::optional<UserDataProfileResolveResult> resolved = {},
		std::optional<UserDataProfileRegistrySnapshot> snapshot = {})
		: m_status(status), m_storageRevision(storageRevision), m_operation(std::move(operation)),
		  m_durable(std::move(durable)), m_resolved(std::move(resolved)), m_snapshot(std::move(snapshot)) {}

	[[nodiscard]] ControlUserDataProfileRegistryStatus Status() const noexcept { return m_status; }
	[[nodiscard]] std::uint64_t StorageRevision() const noexcept { return m_storageRevision; }
	[[nodiscard]] const std::optional<UserDataProfileOperationResult>& Operation() const noexcept { return m_operation; }
	[[nodiscard]] const std::optional<DurableUserDataProfileRegistryResult>& Durable() const noexcept { return m_durable; }
	[[nodiscard]] const std::optional<UserDataProfileResolveResult>& Resolution() const noexcept { return m_resolved; }
	[[nodiscard]] const std::optional<UserDataProfileRegistrySnapshot>& Snapshot() const noexcept { return m_snapshot; }
	[[nodiscard]] bool Succeeded() const noexcept
	{
		return m_status == ControlUserDataProfileRegistryStatus::Started
			|| m_status == ControlUserDataProfileRegistryStatus::AlreadyStarted
			|| m_status == ControlUserDataProfileRegistryStatus::Stopped
			|| m_status == ControlUserDataProfileRegistryStatus::AlreadyStopped
			|| m_status == ControlUserDataProfileRegistryStatus::Applied
			|| m_status == ControlUserDataProfileRegistryStatus::AppliedTransient
			|| m_status == ControlUserDataProfileRegistryStatus::Imported
			|| m_status == ControlUserDataProfileRegistryStatus::Resolved;
	}

private:
	ControlUserDataProfileRegistryStatus m_status;
	std::uint64_t m_storageRevision;
	std::optional<UserDataProfileOperationResult> m_operation;
	std::optional<DurableUserDataProfileRegistryResult> m_durable;
	std::optional<UserDataProfileResolveResult> m_resolved;
	std::optional<UserDataProfileRegistrySnapshot> m_snapshot;
};

//! Durable mutations keep caller-provided replay identity and CAS precondition.
class ControlUserDataProfileRegistryMutation final {
public:
	ControlUserDataProfileRegistryMutation() : ControlUserDataProfileRegistryMutation(std::string{}) {}
	explicit ControlUserDataProfileRegistryMutation(std::string operationId)
		: ControlUserDataProfileRegistryMutation(std::move(operationId), {}) {}
	ControlUserDataProfileRegistryMutation(std::string operationId,
		std::optional<std::uint64_t> expectedStorageRevision)
		: m_operationId(std::move(operationId)), m_expectedStorageRevision(expectedStorageRevision) {}

	[[nodiscard]] const std::string& OperationId() const noexcept { return m_operationId; }
	[[nodiscard]] std::optional<std::uint64_t> ExpectedStorageRevision() const noexcept { return m_expectedStorageRevision; }
	[[nodiscard]] std::string TakeOperationId() && noexcept { return std::move(m_operationId); }

private:
	std::string m_operationId;
	std::optional<std::uint64_t> m_expectedStorageRevision;
};

/*! 
	@brief The only profile-registry mutator composed in the hidden control process.

	This type intentionally has no IPC, HWND, PID, path-display, or UI dependency.
	Editors may receive a resolved immutable descriptor, but never retain this object
	or use its storage service.  Persistent mutations publish only after their CAS
	write commits.  Transient-only mutations are intentionally not written.
*/
class ControlUserDataProfileRegistry final {
public:
	explicit ControlUserDataProfileRegistry(std::shared_ptr<::platform::storage::IStorageService> storage);
	~ControlUserDataProfileRegistry();
	ControlUserDataProfileRegistry(const ControlUserDataProfileRegistry&) = delete;
	ControlUserDataProfileRegistry& operator=(const ControlUserDataProfileRegistry&) = delete;
	[[nodiscard]] ControlUserDataProfileRegistryResult Start();
	[[nodiscard]] ControlUserDataProfileRegistryResult Stop(ControlUserDataProfileRegistryMutation shutdownSave);

	[[nodiscard]] ControlUserDataProfileRegistryResult CreateNamed(
		UserDataProfileCreateRequest request, ControlUserDataProfileRegistryMutation mutation);
	[[nodiscard]] ControlUserDataProfileRegistryResult CreateTransient(
		UserDataProfileCreateRequest request, ControlUserDataProfileRegistryMutation mutation);
	[[nodiscard]] ControlUserDataProfileRegistryResult Rename(UserDataProfileId profileId, std::wstring displayName,
		ControlUserDataProfileRegistryMutation mutation);
	[[nodiscard]] ControlUserDataProfileRegistryResult Delete(UserDataProfileId profileId,
		ControlUserDataProfileRegistryMutation mutation);
	[[nodiscard]] ControlUserDataProfileRegistryResult AssociateWorkspace(UserDataProfileId profileId, WorkspaceUri workspace,
		ControlUserDataProfileRegistryMutation mutation);
	[[nodiscard]] ControlUserDataProfileRegistryResult AssociateEmptyWindow(UserDataProfileId profileId, EmptyWindowId windowId,
		ControlUserDataProfileRegistryMutation mutation);
	[[nodiscard]] ControlUserDataProfileRegistryResult ImportPortableDocument(std::string_view document,
		ControlUserDataProfileRegistryMutation mutation);
	[[nodiscard]] std::string ExportPortableDocument() const;
	[[nodiscard]] ControlUserDataProfileRegistryResult SwitchTo(const UserDataProfileId& profileId) const;
	[[nodiscard]] ControlUserDataProfileRegistryResult Resolve(const UserDataProfileResolveRequest& request) const;
	//! Returns an immutable control snapshot.  IPC callers receive copies only and
	//! never gain a mutable registry or storage handle.
	[[nodiscard]] ControlUserDataProfileRegistryResult Snapshot() const;
	[[nodiscard]] std::uint64_t StorageRevision() const;

private:
	[[nodiscard]] static bool IsValidMutation(const ControlUserDataProfileRegistryMutation& mutation) noexcept;
	[[nodiscard]] static ControlUserDataProfileRegistryStatus PersistStatus(const DurableUserDataProfileRegistryResult& result) noexcept;

	class Session;
	const std::unique_ptr<Session> m_session;
};

} // namespace platform::profiles
