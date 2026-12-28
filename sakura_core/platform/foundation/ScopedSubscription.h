/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <functional>
#include <optional>
#include <utility>

namespace platform::foundation {

//! One caller-owned listener registration. The service must outlive the
//! registration. Reset revokes future delivery, but cannot fence a callback
//! already copied by the provider. Such callbacks must own their state.
template<class Service, class Id>
class ScopedSubscription final {
public:
	explicit ScopedSubscription(Service& source) noexcept : m_source(source) {}
	~ScopedSubscription() { Reset(); }
	ScopedSubscription(const ScopedSubscription&) = delete;
	ScopedSubscription& operator=(const ScopedSubscription&) = delete;

	//! Providers may return an optional ID or a typed result carrying an ID.
	//! Adopting an admitted ID must not throw.
	template<class Register, class Listener, class Extract = std::identity>
	[[nodiscard]] bool Connect(Register attach, Listener&& listener, Extract extract = {})
	{
		if (m_id) return false;
		auto result = std::invoke(attach, m_source, std::forward<Listener>(listener));
		static_assert(noexcept(m_id = extract(result)));
		m_id = extract(result);
		return m_id.has_value();
	}

	void Reset() noexcept
	{
		if (auto id = std::exchange(m_id, std::nullopt)) m_source.Unsubscribe(*id);
	}

private:
	Service& m_source;
	std::optional<Id> m_id;
};

} // namespace platform::foundation
