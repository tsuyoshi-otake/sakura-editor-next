/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "platform/profiles/ControlUserDataProfileRegistry.h"

#include <sakura/foundation/CallbackBoundary.h>
#include <sakura/storage/StorageTypes.h>

#include <mutex>
#include <utility>

namespace platform::profiles {
namespace {

using foundation::CallbackBoundary;
using Status = ControlUserDataProfileRegistryStatus;
using Result = ControlUserDataProfileRegistryResult;
using Mutation = ControlUserDataProfileRegistryMutation;

} // namespace

// A version owns both the live model and the adapter referring to it.
// Publishing is a single non-throwing pointer swap. No allocation, parsing or
// snapshot validation is required to recover from a rejected or throwing CAS.
class ControlUserDataProfileRegistry::Session final {
	friend class ControlUserDataProfileRegistry;

	class Version final {
		friend class Session;
		friend class ControlUserDataProfileRegistry;
	public:
		explicit Version(storage::IStorageService& store) : durable(registry, store) {}
		Version(const Version& source, storage::IStorageService& store)
			: registry(source.registry.CopyForMutation()), durable(registry, store) {}

	private:
		UserDataProfileRegistry registry;
		DurableUserDataProfileRegistryService durable;
	};

public:
	explicit Session(std::shared_ptr<storage::IStorageService> storageService)
		: store(std::move(storageService)), live(std::make_unique<Version>(*store)) {}

private:
	[[nodiscard]] DurableUserDataProfileRegistryResult StorageFailure() const noexcept
	{
		return { DurableUserDataProfileRegistryStatus::StorageFailure, storageRevision, live->registry.Revision() };
	}

	[[nodiscard]] std::uint64_t RevisionAfterWrite(const DurableUserDataProfileRegistryResult& outcome) const noexcept
	{
		// A codec or merge rejection never reached storage. Its zero placeholder
		// cannot replace the last observed global revision used for shutdown CAS.
		using Durable = DurableUserDataProfileRegistryStatus;
		switch (outcome.Status()) {
		case Durable::InvalidArgument:
		case Durable::DuplicateProfileId:
		case Durable::DuplicateDisplayName:
		case Durable::AssociationConflict:
			return storageRevision;
		default:
			return outcome.StorageRevision();
		}
	}

	// Operation inputs are borrowed only for this synchronous, serialized
	// edit. No captured request or pending version survives the call.
	template<class Edit>
	Result Stage(Mutation mutation, Status failure, Edit&& edit)
	{
		std::lock_guard lock(mutex);
		if (!started) return { Status::NotRunning, storageRevision };
		if (!IsValidMutation(mutation)) return { Status::InvalidOperationId, storageRevision };
		std::optional<UserDataProfileOperationResult> operation;
		return CallbackBoundary::Invoke([&]() -> Result {
			auto candidate = std::make_unique<Version>(*live, *store);
			std::optional<DurableUserDataProfileRegistryResult> durable;
			const auto status = edit(*candidate, mutation, operation, durable);
			if (durable) storageRevision = RevisionAfterWrite(*durable);
			Result receipt{ status, storageRevision, std::move(operation), std::move(durable) };
			if (receipt.Succeeded()) live.swap(candidate);
			return receipt;
		}, [&]() noexcept {
			// A throwing persistence operation still reports the completed
			// local operation, but never publishes the staged registry.
			return Result{ failure, storageRevision, std::move(operation), StorageFailure() };
		});
	}

	template<class Apply>
	Result Mutate(Mutation mutation, Apply&& apply)
	{
		return Stage(std::move(mutation), Status::PersistFailed,
			[&](Version& candidate, Mutation& request, auto& operation, auto& durable) {
				operation = apply(candidate.registry);
				if (!operation->Changed()) return Status::OperationRejected;
				if (candidate.registry.Snapshot().SameContent(live->registry.Snapshot())) {
					return Status::AppliedTransient;
				}
				durable = candidate.durable.Save(std::move(request).TakeOperationId(), request.ExpectedStorageRevision());
				return durable->Succeeded() ? Status::Applied : PersistStatus(*durable);
			});
	}

	std::mutex mutex;
	const std::shared_ptr<storage::IStorageService> store;
	std::unique_ptr<Version> live;
	bool started = false;
	std::uint64_t storageRevision = 0;
};

ControlUserDataProfileRegistry::ControlUserDataProfileRegistry(std::shared_ptr<::platform::storage::IStorageService> storage)
	: m_session(std::make_unique<Session>(std::move(storage)))
{
}

ControlUserDataProfileRegistry::~ControlUserDataProfileRegistry() = default;

bool ControlUserDataProfileRegistry::IsValidMutation(const ControlUserDataProfileRegistryMutation& mutation) noexcept
{
	return !mutation.OperationId().empty()
		&& mutation.OperationId().size() <= ::platform::storage::kMaximumStorageOperationIdBytes
		&& ::platform::storage::IsValidStorageUtf8(mutation.OperationId(), false);
}

ControlUserDataProfileRegistryStatus ControlUserDataProfileRegistry::PersistStatus(
	const DurableUserDataProfileRegistryResult& result) noexcept
{
	return result.Status() == DurableUserDataProfileRegistryStatus::Conflict
		? ControlUserDataProfileRegistryStatus::PersistConflict
		: ControlUserDataProfileRegistryStatus::PersistFailed;
}

ControlUserDataProfileRegistryResult ControlUserDataProfileRegistry::Start()
{
	auto& session = *m_session;
	std::lock_guard lock(session.mutex);
	if (session.started) return { Status::AlreadyStarted, session.storageRevision };
	const auto loaded = CallbackBoundary::Invoke([&] {
		return session.live->durable.Load();
	}, [&]() noexcept { return session.StorageFailure(); });
	session.storageRevision = loaded.StorageRevision();
	session.started = loaded.Status() == DurableUserDataProfileRegistryStatus::Loaded
		|| loaded.Status() == DurableUserDataProfileRegistryStatus::NotFound;
	return { session.started ? Status::Started : Status::LoadFailed, session.storageRevision, std::nullopt, loaded };
}

ControlUserDataProfileRegistryResult ControlUserDataProfileRegistry::Stop(ControlUserDataProfileRegistryMutation shutdownSave)
{
	auto& session = *m_session;
	std::lock_guard lock(session.mutex);
	if (!session.started) return { Status::AlreadyStopped, session.storageRevision };
	// Close admission before the one and only shutdown save. Even a throwing
	// storage provider cannot leave a retained registry usable after Close.
	session.started = false;
	if (!IsValidMutation(shutdownSave)) return { Status::InvalidOperationId, session.storageRevision };
	const auto saved = CallbackBoundary::Invoke([&] {
		return session.live->durable.Save(std::move(shutdownSave).TakeOperationId(), shutdownSave.ExpectedStorageRevision());
	}, [&]() noexcept { return session.StorageFailure(); });
	session.storageRevision = session.RevisionAfterWrite(saved);
	return { saved.Succeeded() ? Status::Stopped : PersistStatus(saved), session.storageRevision, std::nullopt, saved };
}

ControlUserDataProfileRegistryResult ControlUserDataProfileRegistry::CreateNamed(
	UserDataProfileCreateRequest request, ControlUserDataProfileRegistryMutation mutation)
{
	return m_session->Mutate(std::move(mutation), [&](UserDataProfileRegistry& candidate) {
		return candidate.Create(std::move(request).ForCreation(UserDataProfileKind::Normal));
	});
}

ControlUserDataProfileRegistryResult ControlUserDataProfileRegistry::CreateTransient(
	UserDataProfileCreateRequest request, ControlUserDataProfileRegistryMutation mutation)
{
	return m_session->Mutate(std::move(mutation), [&](UserDataProfileRegistry& candidate) {
		return candidate.Create(std::move(request).ForCreation(UserDataProfileKind::Transient));
	});
}

ControlUserDataProfileRegistryResult ControlUserDataProfileRegistry::Rename(UserDataProfileId profileId, std::wstring displayName,
	ControlUserDataProfileRegistryMutation mutation)
{
	return m_session->Mutate(std::move(mutation), [&](UserDataProfileRegistry& candidate) {
		return candidate.Rename(profileId, std::move(displayName));
	});
}

ControlUserDataProfileRegistryResult ControlUserDataProfileRegistry::Delete(UserDataProfileId profileId,
	ControlUserDataProfileRegistryMutation mutation)
{
	return m_session->Mutate(std::move(mutation), [&](UserDataProfileRegistry& candidate) {
		return candidate.Remove(profileId);
	});
}

ControlUserDataProfileRegistryResult ControlUserDataProfileRegistry::AssociateWorkspace(UserDataProfileId profileId, WorkspaceUri workspace,
	ControlUserDataProfileRegistryMutation mutation)
{
	return m_session->Mutate(std::move(mutation), [&](UserDataProfileRegistry& candidate) {
		return candidate.AssociateWorkspace(profileId, std::move(workspace));
	});
}

ControlUserDataProfileRegistryResult ControlUserDataProfileRegistry::AssociateEmptyWindow(UserDataProfileId profileId, EmptyWindowId windowId,
	ControlUserDataProfileRegistryMutation mutation)
{
	return m_session->Mutate(std::move(mutation), [&](UserDataProfileRegistry& candidate) {
		return candidate.AssociateEmptyWindow(profileId, std::move(windowId));
	});
}

ControlUserDataProfileRegistryResult ControlUserDataProfileRegistry::ImportPortableDocument(std::string_view document,
	ControlUserDataProfileRegistryMutation mutation)
{
	return m_session->Stage(std::move(mutation), Status::ImportRejected,
		[document](Session::Version& candidate, Mutation& request, auto&, auto& durable) {
			durable = candidate.durable.ImportPortableDocument(
				document, std::move(request).TakeOperationId(), request.ExpectedStorageRevision());
			return durable->Succeeded() ? Status::Imported : Status::ImportRejected;
		});
}

std::string ControlUserDataProfileRegistry::ExportPortableDocument() const
{
	std::lock_guard lock(m_session->mutex);
	return m_session->started ? m_session->live->durable.ExportPortableDocument() : std::string{};
}

ControlUserDataProfileRegistryResult ControlUserDataProfileRegistry::SwitchTo(const UserDataProfileId& profileId) const
{
	return Resolve({ profileId, std::nullopt, std::nullopt });
}

ControlUserDataProfileRegistryResult ControlUserDataProfileRegistry::Resolve(const UserDataProfileResolveRequest& request) const
{
	std::lock_guard lock(m_session->mutex);
	if (!m_session->started) return { Status::NotRunning, m_session->storageRevision };
	auto resolved = m_session->live->durable.Resolve(request);
	return { resolved.Resolved() ? Status::Resolved : Status::ProfileNotFound,
		m_session->storageRevision, std::nullopt, std::nullopt, std::move(resolved) };
}

ControlUserDataProfileRegistryResult ControlUserDataProfileRegistry::Snapshot() const
{
	std::lock_guard lock(m_session->mutex);
	if (!m_session->started) return { Status::NotRunning, m_session->storageRevision };
	// Include live transient profiles here. They are intentionally absent only
	// from durable export, not from a control-authoritative editor snapshot.
	return { Status::Resolved, m_session->storageRevision, std::nullopt, std::nullopt,
		std::nullopt, m_session->live->registry.Snapshot(true) };
}

std::uint64_t ControlUserDataProfileRegistry::StorageRevision() const
{
	std::lock_guard lock(m_session->mutex);
	return m_session->storageRevision;
}

} // namespace platform::profiles
