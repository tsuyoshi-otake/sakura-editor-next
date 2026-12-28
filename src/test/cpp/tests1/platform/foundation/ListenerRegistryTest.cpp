/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include <gtest/gtest.h>

#include "platform/foundation/ListenerRegistry.h"

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>

namespace platform::foundation {
namespace {

struct Registration {
	virtual ~Registration() = default;
};

using Id = std::uint64_t;
using Listener = std::function<void()>;
using Registry = ListenerRegistry<Id, Listener, Registration>;

TEST(ListenerRegistry, FailedAdmissionPreservesTheExistingRegistration)
{
	auto registry = std::make_shared<Registry>();
	auto original = std::make_shared<const Listener>([] {});
	auto replacement = std::make_shared<const Listener>([] {});
	EXPECT_FALSE(Registry::AttachPrepared(registry, 1, {}, 2));
	EXPECT_FALSE(Registry::AttachPrepared(registry, 1, original, 0));
	EXPECT_FALSE(registry->HasListeners());

	auto connection = Registry::AttachPrepared(registry, 1, original, 2);
	ASSERT_TRUE(connection);
	EXPECT_FALSE(Registry::AttachPrepared(registry, 1, replacement, 2));
	EXPECT_FALSE(Registry::AttachPrepared(registry, 2, replacement, 1));
	EXPECT_EQ(1U, registry->Size());
	EXPECT_EQ(original, registry->Acquire(1));
	connection.reset();
	EXPECT_FALSE(registry->HasListeners());
	auto admitted = Registry::AttachPrepared(registry, 2, replacement, 1);
	EXPECT_TRUE(admitted);
	EXPECT_EQ(replacement, registry->Acquire(2));
}

TEST(ListenerRegistry, OrderedCursorHonorsTheDispatchLimitThroughTheLastRepresentableId)
{
	constexpr Id lastId = std::numeric_limits<Id>::max();
	auto registry = std::make_shared<Registry>();
	auto first = std::make_shared<const Listener>([] {});
	auto last = std::make_shared<const Listener>([] {});
	auto start = Registry::AttachPrepared(registry, 1, first, 3);
	auto removed = Registry::AttachPrepared(registry, lastId - 1, first, 3);
	auto end = Registry::AttachPrepared(registry, lastId, last, 3);
	ASSERT_TRUE(start);
	ASSERT_TRUE(removed);
	ASSERT_TRUE(end);

	Id cursor = 0;
	EXPECT_FALSE(registry->AcquireNext(cursor, 0));
	EXPECT_EQ(0U, cursor);
	EXPECT_EQ(first, registry->AcquireNext(cursor, lastId - 1));
	EXPECT_EQ(1U, cursor);
	removed.reset();
	EXPECT_FALSE(registry->AcquireNext(cursor, lastId - 1));
	EXPECT_EQ(1U, cursor);
	EXPECT_EQ(last, registry->AcquireNext(cursor, lastId));
	EXPECT_EQ(lastId, cursor);
	EXPECT_FALSE(registry->AcquireNext(cursor, lastId));
	EXPECT_EQ(lastId, cursor);
}

TEST(ListenerRegistry, ACallAlreadyAcquiredOutlivesClearAndProviderDestruction)
{
	int calls = 0;
	auto registry = std::make_shared<Registry>();
	auto connection = Registry::AttachPrepared(registry, 1,
		std::make_shared<const Listener>([&] { ++calls; }), 1);
	ASSERT_TRUE(connection);
	Id cursor = 0;
	auto inFlight = registry->AcquireNext(cursor, 1);
	ASSERT_TRUE(inFlight);
	std::weak_ptr<const Listener> lifetime = inFlight;
	registry->Clear();
	EXPECT_FALSE(registry->Acquire(1));
	registry.reset();
	connection.reset();
	(*inFlight)();
	EXPECT_EQ(1, calls);
	inFlight.reset();
	EXPECT_TRUE(lifetime.expired());
}

} // namespace
} // namespace platform::foundation
