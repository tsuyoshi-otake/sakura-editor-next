/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <gtest/gtest.h>

#include "workbench/viewcontainer/ViewContainerPageRegistry.h"

#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace workbench::viewcontainer {
namespace {

[[nodiscard]] ViewContainerPageDescriptor Descriptor(std::string id)
{
	return { std::move(id), { layout::EViewContainerLocation::Sidebar },
		[] { return std::unique_ptr<IViewContainerPage>{}; } };
}

TEST(ViewContainerPageRegistryTransaction, PublishesPreparedBatchExactlyOnce)
{
	ViewContainerPageRegistry registry;
	auto prepared = registry.PrepareBatch({ Descriptor("sample.first"),
		Descriptor("sample.second") });

	ASSERT_EQ(EViewContainerPageRegistrationStatus::Registered, prepared.Status());
	ASSERT_EQ(2U, prepared.PreparedCount());
	ASSERT_TRUE(registry.CanCommit(prepared));
	EXPECT_EQ(nullptr, registry.Find("sample.first"));
	const auto first = registry.Commit(prepared);
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Registered, first.status);
	EXPECT_EQ(2U, first.registeredCount);
	EXPECT_NE(nullptr, registry.Find("sample.first"));
	EXPECT_NE(nullptr, registry.Find("sample.second"));
	EXPECT_EQ(2U, registry.Size());
	EXPECT_FALSE(registry.CanCommit(prepared));
	const auto replay = registry.Commit(prepared);
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Failed, replay.status);
	EXPECT_EQ(0U, replay.registeredCount);
	EXPECT_NE(nullptr, registry.Find("sample.first"));
	EXPECT_NE(nullptr, registry.Find("sample.second"));
	EXPECT_EQ(2U, registry.Size());
}

TEST(ViewContainerPageRegistryTransaction, RejectsStaleAndForeignPreparedBatches)
{
	ViewContainerPageRegistry registry;
	ViewContainerPageRegistry other;
	// Two candidates share one owner and base revision. Only the second is
	// offered to a foreign registry. Rejection must leave both committable.
	std::array pending{
		registry.PrepareBatch({ Descriptor("sample.stale") }),
		registry.PrepareBatch({ Descriptor("sample.foreign") }),
	};
	EXPECT_FALSE(other.CanCommit(pending.back()));
	const auto rejected = other.Commit(pending.back());
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Failed, rejected.status);
	EXPECT_EQ(0U, rejected.registeredCount);
	EXPECT_EQ(0U, other.Size());
	for (const auto& batch : pending) {
		EXPECT_TRUE(registry.CanCommit(batch));
	}
	ASSERT_EQ(EViewContainerPageRegistrationStatus::Registered,
		registry.RegisterBatch({ Descriptor("sample.current") }).status);

	// A real publication now invalidates both batches, including the one
	// whose earlier submission was rejected by the foreign owner.
	for (auto& batch : pending) {
		EXPECT_FALSE(registry.CanCommit(batch));
		const auto stale = registry.Commit(batch);
		EXPECT_EQ(EViewContainerPageRegistrationStatus::Failed, stale.status);
		EXPECT_EQ(0U, stale.registeredCount);
		EXPECT_EQ(nullptr, registry.Find("sample.stale"));
		EXPECT_EQ(nullptr, registry.Find("sample.foreign"));
		EXPECT_NE(nullptr, registry.Find("sample.current"));
		EXPECT_EQ(1U, registry.Size());
	}
}

TEST(ViewContainerPageRegistryTransaction, InvalidPreparationLeavesRegistryUnchanged)
{
	ViewContainerPageRegistry registry;
	auto prepared = registry.PrepareBatch({ Descriptor("sample.duplicate"),
		Descriptor("sample.duplicate") });

	EXPECT_EQ(EViewContainerPageRegistrationStatus::DuplicateContainerId, prepared.Status());
	EXPECT_FALSE(prepared.Succeeded());
	EXPECT_FALSE(registry.CanCommit(prepared));
	EXPECT_EQ(EViewContainerPageRegistrationStatus::Failed,
		registry.Commit(prepared).status);
	EXPECT_EQ(0U, registry.Size());
}

TEST(ViewContainerPageRegistryTransaction, RemovalInvalidatesPreparedAdditionsAndAllowsReinstall)
{
	ViewContainerPageRegistry registry;
	ASSERT_TRUE(registry.RegisterBatch({ Descriptor("sample.first") }).Succeeded());
	auto stale = registry.PrepareBatch({ Descriptor("sample.second") });
	ASSERT_TRUE(registry.Remove("sample.first"));
	EXPECT_EQ(nullptr, registry.Find("sample.first"));
	EXPECT_FALSE(registry.CanCommit(stale));
	EXPECT_FALSE(registry.Remove("sample.first"));
	ASSERT_TRUE(registry.RegisterBatch({ Descriptor("sample.first") }).Succeeded());
	EXPECT_EQ(1U, registry.Size());
}

} // namespace
} // namespace workbench::viewcontainer
