/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#pragma once

#include <cstddef>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <utility>

namespace platform::foundation {

//! Stable, process-local name for a service contract.  IDs belong to the platform
//! contract, rather than to a particular Win32 or legacy implementation.
using ServiceId = std::string;

enum class ServiceRegistrationOutcome : unsigned char {
	Registered,
	InvalidServiceId,
	NullService,
	DuplicateServiceId,
};

enum class ServiceLookupOutcome : unsigned char {
	Found,
	InvalidServiceId,
	ServiceNotRegistered,
	ServiceTypeMismatch,
};

//! The outcome is always present; callers must not infer a missing service from a
//! null pointer alone.
template<class T>
struct ServiceLookupResult {
	const ServiceLookupOutcome outcome = ServiceLookupOutcome::ServiceNotRegistered;
	T* const service = nullptr;

	[[nodiscard]] constexpr bool Found() const noexcept
	{
		return outcome == ServiceLookupOutcome::Found;
	}
};

//! Type-erased, ownership-preserving registry for platform service contracts.
//!
//! Registration is deliberately append-only.  Replacing a service behind an ID
//! would make lifecycle ownership ambiguous, so it is rejected explicitly.
class PlatformServiceRegistry final {
public:
	PlatformServiceRegistry() = default;
	~PlatformServiceRegistry() = default;
	PlatformServiceRegistry(const PlatformServiceRegistry&) = delete;
	PlatformServiceRegistry& operator=(const PlatformServiceRegistry&) = delete;

	template<class T>
	[[nodiscard]] ServiceRegistrationOutcome Register(std::string_view serviceId, std::shared_ptr<T> service)
	{
		static_assert(!std::is_const_v<T>, "Services must be registered through their mutable contract type.");
		if (serviceId.empty()) {
			return ServiceRegistrationOutcome::InvalidServiceId;
		}
		if (!service) {
			return ServiceRegistrationOutcome::NullService;
		}

		const ServiceId stableId(serviceId);
		// Keep a reference outside the lock. Even a failed allocation must not
		// run the service destructor while the registry is locked.
		std::unique_lock lock(m_table->mutex);
		const auto [position, inserted] = m_table->entries.try_emplace(
			stableId, service, std::type_index(typeid(T)));
		return inserted ? ServiceRegistrationOutcome::Registered : ServiceRegistrationOutcome::DuplicateServiceId;
	}

	template<class T>
	[[nodiscard]] ServiceLookupResult<T> Lookup(std::string_view serviceId)
	{
		return Find<T>(serviceId);
	}

	template<class T>
	[[nodiscard]] ServiceLookupResult<const T> Lookup(std::string_view serviceId) const
	{
		return Find<const T>(serviceId);
	}

	[[nodiscard]] bool Contains(std::string_view serviceId) const
	{
		if (serviceId.empty()) return false;
		const ServiceId key(serviceId);
		std::shared_lock lock(m_table->mutex);
		return m_table->entries.contains(key);
	}

private:
	struct Entry {
		Entry(std::shared_ptr<void> owner, std::type_index type) noexcept
			: service(std::move(owner)), contractType(type) {}
		const std::shared_ptr<void> service;
		const std::type_index contractType;
	};

	class Table final {
		friend class PlatformServiceRegistry;
		std::shared_mutex mutex;
		std::unordered_map<ServiceId, Entry> entries;
	};

	template<class T>
	[[nodiscard]] ServiceLookupResult<T> Find(std::string_view serviceId) const
	{
		if (serviceId.empty()) return { ServiceLookupOutcome::InvalidServiceId, nullptr };
		const ServiceId key(serviceId);
		std::shared_lock lock(m_table->mutex);
		const auto& entries = std::as_const(m_table->entries);
		const auto found = entries.find(key);
		if (found == entries.end()) return { ServiceLookupOutcome::ServiceNotRegistered, nullptr };
		if (found->second.contractType != std::type_index(typeid(T))) {
			return { ServiceLookupOutcome::ServiceTypeMismatch, nullptr };
		}
		return { ServiceLookupOutcome::Found, static_cast<T*>(found->second.service.get()) };
	}

	const std::unique_ptr<Table> m_table = std::make_unique<Table>();
};

} // namespace platform::foundation
