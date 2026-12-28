/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <sakura/storage/StorageTypes.h>

#include <list>
#include <memory>
#include <optional>
#include <utility>

namespace platform::storage {

/*!
	@brief RAII registration for a storage change listener.

	Destroying the handle, or calling Unsubscribe(), prevents later queued
	deliveries for this listener. A callback that is already running is allowed
	to finish; callbacks may safely unsubscribe themselves or mutate storage.
	A handle may outlive the service and then becomes unsubscribed.
	The service itself must remain alive until its active Apply call and all
	synchronous callbacks it invokes have returned.
*/
class IStorageChangeSubscription {
public:
	virtual ~IStorageChangeSubscription() = default;
	virtual void Unsubscribe() noexcept = 0;
	[[nodiscard]] virtual bool IsSubscribed() const noexcept = 0;
};

enum class EStorageWatchRejection : std::uint8_t {
	EmptyCallback,
	ServiceStopped,
	RegistrationIdsExhausted,
	Unsupported,
};

//! A rejected watch never owns a registration. A successful watch can become
//! inactive without changing its registration outcome, including on shutdown.
class StorageChangeWatch final {
public:
	StorageChangeWatch() noexcept = default;
	explicit StorageChangeWatch(EStorageWatchRejection rejection) noexcept : m_rejection(rejection) {}
	explicit StorageChangeWatch(std::unique_ptr<IStorageChangeSubscription> registration) noexcept
		: m_registration(std::move(registration)) {}

	[[nodiscard]] std::optional<EStorageWatchRejection> Rejection() const noexcept { return m_rejection; }
	[[nodiscard]] bool IsSubscribed() const noexcept { return m_registration && m_registration->IsSubscribed(); }
	void Unsubscribe() const noexcept
	{
		if (m_registration) m_registration->Unsubscribe();
	}

private:
	std::optional<EStorageWatchRejection> m_rejection;
	std::unique_ptr<IStorageChangeSubscription> m_registration;
};

class IStorageService {
public:
	virtual ~IStorageService() = default;

	[[nodiscard]] virtual StorageMutationResult Apply(const StorageMutationRequest& request) = 0;
	[[nodiscard]] virtual StorageSnapshot Snapshot() const = 0;

	/*!
		@brief Registers for committed value changes.

		Keep the returned watch alive for the desired delivery lifetime. A null
		callback is rejected. Watches belong to the service, so closing and
		reopening its backing store does not end a watch.

		Callbacks run after the mutation lock is released, in registration order.
		Each batch snapshots the registrations at the start of delivery. A watch
		revoked before its turn is skipped, even in an already queued batch.
		Failed, conflicting, replayed and no-effective-change requests are silent.
	*/
	[[nodiscard]] virtual StorageChangeWatch WatchChanges(StorageChangeCallback callback) = 0;

protected:
	//! One ordered delivery queue per authority. A reentrant commit joins
	//! the active drain. Reserve the queue node before committing so that
	//! no allocation is required to publish an accepted change.
	class ChangePublisher final {
	public:
		class Pending final {
		public:
			explicit Pending(const StorageChangeBatch& batch);
			Pending(const Pending&) = delete;
			Pending& operator=(const Pending&) = delete;

		private:
			friend class ChangePublisher;
			std::list<StorageChangeBatch> m_batches;
		};

		ChangePublisher();
		~ChangePublisher();
		ChangePublisher(const ChangePublisher&) = delete;
		ChangePublisher& operator=(const ChangePublisher&) = delete;
		[[nodiscard]] StorageChangeWatch Watch(StorageChangeCallback callback);
		//! Called under the mutation lock. Only the caller receiving true
		//! drains, after it has released that lock.
		[[nodiscard]] bool Enqueue(Pending&& pending) noexcept;
		void Drain() noexcept;
		void Stop() noexcept;

	private:
		class State;
		std::shared_ptr<State> m_state;
	};
};

} // namespace platform::storage
