/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "platform/storage/CInMemoryStorageService.h"

#include <algorithm>
#include <iterator>
#include <atomic>
#include <memory>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace platform::storage {
namespace {

StorageAddress ProfileAddress(std::string profileId, std::string key)
{
	return { EStorageScope::Profile, std::move(profileId),
		"workbench.layout", std::move(key) };
}

StorageMutationRequest Put(std::string operationId, StorageAddress address, std::string value,
	std::optional<std::uint64_t> expectedRevision = std::nullopt)
{
	return { std::move(operationId), expectedRevision,
		{ StorageMutation{ std::move(address),
			EStorageTarget::Machine, std::move(value) } } };
}

TEST(StorageService, CompareAndSetPreventsLostUpdate)
{
	CInMemoryStorageService storage;
	const auto address = ProfileAddress("profile-a", "panel.position");

	const auto first = storage.Apply(Put("writer-a", address, "bottom", 0));
	const auto stale = storage.Apply(Put("writer-b", address, "right", 0));

	EXPECT_EQ(EStorageMutationStatus::Succeeded, first.Status());
	EXPECT_EQ(1u, first.Revision());
	EXPECT_EQ(EStorageMutationStatus::Conflict, stale.Status());
	EXPECT_EQ(1u, stale.Revision());
	const auto stored = storage.Find(address);
	ASSERT_TRUE(stored);
	EXPECT_EQ("bottom", stored->Value());
}

TEST(StorageService, ReplayedOperationIsIdempotentAndMismatchedReuseFails)
{
	CInMemoryStorageService storage;
	const auto address = ProfileAddress("profile-a", "sidebar.visible");
	const auto request = Put("operation-1", address, "true", 0);

	const auto first = storage.Apply(request);
	const auto replay = storage.Apply(request);
	const auto mismatch = storage.Apply(Put("operation-1", address, "false", 1));

	EXPECT_EQ(EStorageMutationStatus::Succeeded, first.Status());
	EXPECT_FALSE(first.Replayed());
	EXPECT_EQ(EStorageMutationStatus::Succeeded, replay.Status());
	EXPECT_TRUE(replay.Replayed());
	EXPECT_EQ(first.Revision(), replay.Revision());
	EXPECT_EQ(EStorageMutationStatus::Failed, mismatch.Status());
	EXPECT_EQ(1u, storage.Snapshot().Revision());
}

TEST(StorageService, ReplayDoesNotExtendTheFifoWindowOrInvalidateYoungerReceipts)
{
	CInMemoryStorageService storage(1, 2);
	const auto address = ProfileAddress("profile-a", "sidebar.visible");
	const auto first = Put("operation-1", address, "first", 0);
	const auto second = Put("operation-2", address, "second", 1);
	const auto third = Put("operation-3", address, "third", 2);
	ASSERT_EQ(EStorageMutationStatus::Succeeded, storage.Apply(first).Status());
	ASSERT_EQ(EStorageMutationStatus::Succeeded, storage.Apply(second).Status());
	ASSERT_TRUE(storage.Apply(first).Replayed());
	ASSERT_EQ(EStorageMutationStatus::Succeeded, storage.Apply(third).Status());

	const auto younger = storage.Apply(second);
	EXPECT_TRUE(younger.Replayed());
	EXPECT_EQ(2u, younger.Revision());
	const auto evicted = storage.Apply(first);
	EXPECT_FALSE(evicted.Replayed());
	EXPECT_EQ(EStorageMutationStatus::Conflict, evicted.Status());
	EXPECT_TRUE(storage.Apply(third).Replayed());
	const auto stored = storage.Find(address);
	ASSERT_TRUE(stored);
	EXPECT_EQ("third", stored->Value());
	EXPECT_EQ(3u, storage.Snapshot().Revision());
}

TEST(StorageService, BatchIsAtomicAndPublishesOneRevision)
{
	CInMemoryStorageService storage(7);
	const auto first = ProfileAddress("profile-a", "one");
	const auto second = ProfileAddress("profile-a", "two");
	StorageMutationRequest batch{ "batch", 0,
		{
			{ first, EStorageTarget::User, "1" },
			{ second, EStorageTarget::Machine, "2" },
		} };

	const auto result = storage.Apply(batch);
	ASSERT_EQ(EStorageMutationStatus::Succeeded, result.Status());
	ASSERT_TRUE(result.ChangeBatch());
	EXPECT_EQ(0u, result.ChangeBatch()->BaseRevision());
	EXPECT_EQ(1u, result.ChangeBatch()->Revision());
	EXPECT_EQ(7u, result.ChangeBatch()->Generation());
	EXPECT_EQ(2u, result.ChangeBatch()->Changes().size());
	const auto firstEntry = storage.Find(first);
	const auto secondEntry = storage.Find(second);
	ASSERT_TRUE(firstEntry);
	ASSERT_TRUE(secondEntry);
	EXPECT_EQ(1u, firstEntry->Revision());
	EXPECT_EQ(EStorageTarget::User, firstEntry->Target());
	EXPECT_EQ(1u, secondEntry->Revision());
}

TEST(StorageService, InvalidMutationLeavesWholeBatchUnchanged)
{
	CInMemoryStorageService storage;
	StorageMutationRequest batch{ "invalid-batch", std::nullopt, {
			{ ProfileAddress("profile-a", "valid"), EStorageTarget::Machine, "1" },
			{ StorageAddress{ EStorageScope::Workspace, {}, "owner", "invalid" }, EStorageTarget::Machine, "2" },
		} };

	const auto result = storage.Apply(batch);
	EXPECT_EQ(EStorageMutationStatus::Failed, result.Status());
	EXPECT_EQ(0u, storage.Snapshot().Revision());
	EXPECT_TRUE(storage.Snapshot().Entries().empty());
}

TEST(StorageService, RejectsUnserializableRequestsBeforeChangingState)
{
	CInMemoryStorageService storage;
	const auto address = ProfileAddress("profile-a", "bounded");

	auto badOperation = Put(std::string(kMaximumStorageOperationIdBytes + 1, 'o'), address, "value");
	const StorageMutationRequest badTarget{ "bad-target", std::nullopt,
		{ { address, static_cast<EStorageTarget>(0xff), "value" } } };
	auto badValue = Put("bad-value", address, std::string("\xc0\xaf", 2));
	const StorageMutationRequest tooMany{ "too-many", std::nullopt,
		std::vector<StorageMutation>(kMaximumStorageItems + 1, { address, EStorageTarget::Machine, "value" }) };

	EXPECT_EQ(EStorageMutationStatus::Failed, storage.Apply(badOperation).Status());
	EXPECT_EQ(EStorageMutationStatus::Failed, storage.Apply(badTarget).Status());
	EXPECT_EQ(EStorageMutationStatus::Failed, storage.Apply(badValue).Status());
	EXPECT_EQ(EStorageMutationStatus::Failed, storage.Apply(tooMany).Status());
	EXPECT_EQ(0U, storage.Snapshot().Revision());
	EXPECT_TRUE(storage.Snapshot().Entries().empty());
}

TEST(StorageService, RemovalAndReplayRetainTheOriginalTargetAndReceipt)
{
	CInMemoryStorageService storage;
	const auto address = ProfileAddress("profile-a", "sidebar");
	const StorageMutationRequest create{ "create", 0, { { address, EStorageTarget::User, "left" } } };
	const StorageMutationRequest remove{ "remove", 1, { { address, EStorageTarget::Machine, std::nullopt } } };
	ASSERT_EQ(EStorageMutationStatus::Succeeded, storage.Apply(create).Status());
	const auto removed = storage.Apply(remove);
	ASSERT_TRUE(removed.ChangeBatch());
	ASSERT_EQ(1U, removed.ChangeBatch()->Changes().size());
	const auto& deletion = removed.ChangeBatch()->Changes().front();
	EXPECT_EQ(EStorageTarget::User, deletion.Target());
	EXPECT_FALSE(deletion.Entry());
	EXPECT_FALSE(storage.Find(address));

	ASSERT_EQ(EStorageMutationStatus::Succeeded, storage.Apply(Put("later", address, "new", 2)).Status());
	const auto replay = storage.Apply(remove);
	EXPECT_TRUE(replay.Replayed());
	EXPECT_EQ(removed.Revision(), replay.Revision());
	EXPECT_EQ(removed.ChangeBatch(), replay.ChangeBatch());
	EXPECT_EQ(3U, storage.Snapshot().Revision());
	ASSERT_TRUE(storage.Find(address));
	EXPECT_EQ("new", storage.Find(address)->Value());
}

TEST(StorageService, EnforcesSnapshotCapacityBeforeCommit)
{
	CInMemoryStorageService storage;
	std::vector<StorageMutation> mutations;
	mutations.reserve(kMaximumStorageItems);
	for (std::size_t index = 0; index < kMaximumStorageItems; ++index) {
		mutations.push_back({
			ProfileAddress("profile-a", "key-" + std::to_string(index)),
			EStorageTarget::Machine,
			"value",
		});
	}
	ASSERT_EQ(EStorageMutationStatus::Succeeded, storage.Apply({ "fill", 0, std::move(mutations) }).Status());
	ASSERT_EQ(kMaximumStorageItems, storage.Snapshot().Entries().size());

	const auto overflow = storage.Apply(Put(
		"overflow", ProfileAddress("profile-a", "one-more"), "value", 1));
	EXPECT_EQ(EStorageMutationStatus::Failed, overflow.Status());
	EXPECT_EQ(1U, overflow.Revision());
	EXPECT_EQ(kMaximumStorageItems, storage.Snapshot().Entries().size());
	EXPECT_FALSE(storage.Find(ProfileAddress("profile-a", "one-more")));
}

TEST(StorageService, RevisionAndGenerationExhaustionAreExplicitAndDoNotWrap)
{
	constexpr auto maximum = (std::numeric_limits<std::uint64_t>::max)();
	CInMemoryStorageService revisionExhausted(9, 8, maximum);
	const auto request = Put("revision-exhausted", ProfileAddress("profile-a", "key"), "value", maximum);
	const auto failed = revisionExhausted.Apply(request);
	const auto replay = revisionExhausted.Apply(request);

	EXPECT_EQ(EStorageMutationStatus::Failed, failed.Status());
	EXPECT_EQ(maximum, failed.Revision());
	EXPECT_FALSE(failed.Replayed());
	EXPECT_TRUE(replay.Replayed());
	EXPECT_TRUE(revisionExhausted.Snapshot().Entries().empty());

	CInMemoryStorageService generationExhausted(maximum);
	EXPECT_EQ(0U, generationExhausted.RestartGeneration());
	EXPECT_EQ(maximum, generationExhausted.Snapshot().Generation());
}

TEST(StorageService, ChangeSubscriptionsPublishOnlyCommittedBatchesInRegistrationAndMutationOrder)
{
	CInMemoryStorageService storage(9);
	const auto empty = storage.WatchChanges({});
	EXPECT_EQ(EStorageWatchRejection::EmptyCallback, empty.Rejection());
	EXPECT_FALSE(empty.IsSubscribed());
	empty.Unsubscribe();

	std::vector<std::string> firstListener;
	std::vector<std::string> secondListener;
	const auto first = storage.WatchChanges([&firstListener](const StorageChangeBatch& batch) {
		std::ranges::transform(batch.Changes(), std::back_inserter(firstListener), [](const auto& change) {
			return change.Address().Key() + ":" + (change.Target() == EStorageTarget::User ? "user" : "machine");
		});
	});
	auto second = storage.WatchChanges([&secondListener](const StorageChangeBatch& batch) {
		secondListener.push_back(std::to_string(batch.Generation()) + ":"
			+ std::to_string(batch.BaseRevision()) + ":" + std::to_string(batch.Revision()));
	});
	const auto owner = std::move(second);
	ASSERT_FALSE(first.Rejection());
	ASSERT_FALSE(owner.Rejection());
	EXPECT_TRUE(first.IsSubscribed());
	EXPECT_FALSE(second.IsSubscribed());
	EXPECT_TRUE(owner.IsSubscribed());

	StorageMutationRequest batch{ "subscribed-batch", 0,
		{
			{ ProfileAddress("profile-a", "first"), EStorageTarget::User, "1" },
			{ ProfileAddress("profile-a", "second"), EStorageTarget::Machine, "2" },
		} };
	const auto committed = storage.Apply(batch);
	const auto replay = storage.Apply(batch);
	StorageMutationRequest sameValue{ "same-value", 1,
		{ { ProfileAddress("profile-a", "first"),
			EStorageTarget::User, "1" } } };
	const auto noChange = storage.Apply(sameValue);
	const auto conflict = storage.Apply(Put("stale", ProfileAddress("profile-a", "first"), "3", 0));
	StorageMutationRequest invalid{ "invalid", std::nullopt, {
		{ StorageAddress{ EStorageScope::Workspace, {}, "owner", "bad" }, EStorageTarget::Machine, "no" } } };
	const auto failed = storage.Apply(invalid);

	ASSERT_EQ(EStorageMutationStatus::Succeeded, committed.Status());
	EXPECT_TRUE(replay.Replayed());
	EXPECT_EQ(EStorageMutationStatus::NotApplicable, noChange.Status());
	EXPECT_EQ(EStorageMutationStatus::Conflict, conflict.Status());
	EXPECT_EQ(EStorageMutationStatus::Failed, failed.Status());
	EXPECT_EQ((std::vector<std::string>{ "first:user", "second:machine" }), firstListener);
	EXPECT_EQ((std::vector<std::string>{ "9:0:1" }), secondListener);
}

TEST(StorageService, ChangeSubscriptionSupportsReentrantMutationAndSelfUnsubscribe)
{
	CInMemoryStorageService storage;
	std::vector<std::string> deliveryOrder;
	StorageChangeWatch first;
	StorageChangeWatch revoked;
	StorageChangeWatch late;
	first = storage.WatchChanges([&](const StorageChangeBatch& batch) {
		deliveryOrder.push_back("first:" + std::to_string(batch.Revision()));
		if (batch.Revision() == 1) {
			first.Unsubscribe();
			const auto nested = storage.Apply(Put("nested", ProfileAddress("profile-a", "nested"), "yes", 1));
			EXPECT_EQ(EStorageMutationStatus::Succeeded, nested.Status());
			// The nested batch is queued. Drop a listener before its turn in
			// either batch, then register one for the next delivery snapshot.
			revoked = StorageChangeWatch{};
			late = storage.WatchChanges([&](const StorageChangeBatch& change) {
				deliveryOrder.push_back("late:" + std::to_string(change.Revision()));
			});
		}
	});
	const auto second = storage.WatchChanges([&](const StorageChangeBatch& batch) {
		deliveryOrder.push_back("second:" + std::to_string(batch.Revision()));
	});
	revoked = storage.WatchChanges([&](const StorageChangeBatch&) { deliveryOrder.push_back("revoked"); });
	ASSERT_TRUE(first.IsSubscribed());
	ASSERT_TRUE(second.IsSubscribed());
	ASSERT_TRUE(revoked.IsSubscribed());

	const auto outer = storage.Apply(Put("outer", ProfileAddress("profile-a", "outer"), "yes", 0));

	EXPECT_EQ(EStorageMutationStatus::Succeeded, outer.Status());
	EXPECT_FALSE(first.IsSubscribed());
	EXPECT_TRUE(late.IsSubscribed());
	EXPECT_EQ((std::vector<std::string>{ "first:1", "second:1", "second:2", "late:2" }), deliveryOrder);
	EXPECT_EQ("yes", storage.Find(ProfileAddress("profile-a", "nested"))->Value());
}

TEST(StorageService, SubscriptionHandleCanOutliveServiceAndUnsubscribeTerminally)
{
	struct ReleaseObserver {
		IStorageService& service;
		const StorageChangeWatch& sibling;
		StorageChangeWatch& probe;
		~ReleaseObserver()
		{
			sibling.Unsubscribe();
			probe = service.WatchChanges([](const StorageChangeBatch&) {});
		}
	};

	StorageChangeWatch sibling;
	StorageChangeWatch probe;
	StorageChangeWatch subscription;
	{
		auto storage = std::make_unique<CInMemoryStorageService>();
		const auto attach = [&] {
			return storage->WatchChanges(
				[observer = std::make_shared<ReleaseObserver>(*storage, sibling, probe)](const StorageChangeBatch&) {});
		};
		sibling = storage->WatchChanges([](const StorageChangeBatch&) {});
		subscription = attach();
		ASSERT_TRUE(subscription.IsSubscribed());
		subscription.Unsubscribe();
		subscription.Unsubscribe();
		EXPECT_FALSE(sibling.IsSubscribed());
		EXPECT_TRUE(probe.IsSubscribed());

		sibling = std::move(probe);
		subscription = attach();
		ASSERT_TRUE(subscription.IsSubscribed());
	}

	EXPECT_FALSE(sibling.IsSubscribed());
	EXPECT_EQ(EStorageWatchRejection::ServiceStopped, probe.Rejection());
	EXPECT_FALSE(subscription.IsSubscribed());
	subscription.Unsubscribe();
	EXPECT_FALSE(subscription.IsSubscribed());
	EXPECT_FALSE(subscription.Rejection());
}

TEST(StorageService, ThrowingListenerDoesNotSuppressLaterListenersOrCommitResult)
{
	CInMemoryStorageService storage;
	const auto throwing = storage.WatchChanges([](const StorageChangeBatch&) {
		throw std::runtime_error("test listener failure");
	});
	std::uint64_t deliveredRevision = 0;
	const auto later = storage.WatchChanges([&deliveredRevision](const StorageChangeBatch& batch) {
		deliveredRevision = batch.Revision();
	});
	ASSERT_TRUE(throwing.IsSubscribed());
	ASSERT_TRUE(later.IsSubscribed());

	const auto result = storage.Apply(Put("listener-fault", ProfileAddress("profile-a", "value"), "yes", 0));

	EXPECT_EQ(EStorageMutationStatus::Succeeded, result.Status());
	EXPECT_EQ(result.Revision(), deliveredRevision);
}

} // namespace
} // namespace platform::storage
