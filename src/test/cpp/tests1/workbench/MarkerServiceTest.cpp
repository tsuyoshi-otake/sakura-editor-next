/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include <gtest/gtest.h>

#include "workbench/problems/MarkerService.h"

#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace workbench::problems {
namespace {

platform::uri::Uri Resource(const wchar_t* value)
{
	auto parsed = platform::uri::Uri::Parse(value);
	EXPECT_TRUE(parsed);
	return std::move(parsed).TakeValue();
}

MarkerCollectionIdentity Collection(const char* owner = "sample.extension", const std::uint64_t generation = 1,
	const char* collection = "compiler")
{
	return { { owner, generation }, collection };
}

ProblemMarker Marker(const std::uint32_t line, std::string message = "Unexpected token",
	const EMarkerSeverity severity = EMarkerSeverity::Error)
{
	return { { line, 0, line, 4 }, severity, std::move(message), std::string("E100"), std::string("compiler"), {} };
}

ReplaceMarkersRequest ReplaceRequest(MarkerCollectionIdentity collection, const platform::uri::Uri& resource,
	std::vector<ProblemMarker> markers, std::optional<std::uint64_t> expectedRevision = std::nullopt)
{
	return { std::move(collection), resource, expectedRevision, std::move(markers) };
}

ClearCollectionRequest ClearRequest(MarkerCollectionIdentity collection,
	std::optional<std::uint64_t> expectedRevision = std::nullopt)
{
	return { std::move(collection), expectedRevision };
}

TEST(MarkerService, CollectionKeysFenceOwnerReloadsAndRelatedLocationsAffectContentOnly)
{
	const auto current = Collection();
	EXPECT_EQ(current, Collection());
	EXPECT_NE(current, Collection("sample.extension", 2));
	EXPECT_NE(current, Collection("sample.extension", 1, "other"));
	EXPECT_LT(current, Collection("sample.extension", 2));
	EXPECT_NE(current.Owner(), Collection("other.owner").Owner());

	const auto related = [](const wchar_t* uri, MarkerRange extent, std::string message) {
		return ProblemMarker{ { 2, 0, 2, 4 }, EMarkerSeverity::Error, "Unexpected token", "E100", "compiler",
			{ { Resource(uri), extent, std::move(message) } } };
	};
	const auto first = related(L"file:///C:/Work/other.cpp", { 3, 1, 3, 6 }, "note");
	EXPECT_EQ(first, related(L"file:///C:/Work/other.cpp", { 3, 1, 3, 6 }, "note"));
	EXPECT_NE(first, related(L"file:///C:/Work/other.cpp", { 3, 1, 3, 7 }, "note"));
	EXPECT_NE(first, related(L"file:///C:/Work/other.cpp", { 3, 1, 3, 6 }, "changed"));
	const auto differentFile = related(L"file:///C:/Work/other.cpp?", { 3, 1, 3, 6 }, "note");
	EXPECT_NE(first, differentFile);
	EXPECT_FALSE(first.Before(differentFile));
	EXPECT_FALSE(differentFile.Before(first));
}

TEST(MarkerService, ReplacesOneStableResourceAndDeletesItWithAnEmptyReplace)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	const auto collection = Collection();

	const auto replaced = service.Replace(ReplaceRequest(collection, resource, { Marker(8), Marker(2, "First", EMarkerSeverity::Warning) }));
	ASSERT_EQ(EMarkerOperationStatus::Replaced, replaced.status);
	EXPECT_EQ(1U, replaced.revision);
	const auto afterReplace = service.Snapshot();
	ASSERT_EQ(1U, afterReplace.Resources().size());
	ASSERT_EQ(2U, afterReplace.Resources().front().Markers().size());
	EXPECT_EQ(2U, afterReplace.Resources().front().Markers().front().Range().startLine);

	const auto cleared = service.Replace(ReplaceRequest(collection, resource, {}));
	EXPECT_EQ(EMarkerOperationStatus::Deleted, cleared.status);
	EXPECT_EQ(2U, cleared.revision);
	EXPECT_TRUE(service.Snapshot().Resources().empty());
}

TEST(MarkerService, LinuxDriveLikeNamesAndRemoteAliasesRemainExactAcrossReplaceQueryAndDelete)
{
	MarkerService service;
	const auto upper = Resource(L"vscode-remote://ssh-remote+Builder/C:/File");
	const auto lower = Resource(L"vscode-remote://ssh-remote+Builder/c:/File");
	const auto alias = Resource(L"vscode-remote://ssh-remote+builder/C:/File");
	ASSERT_TRUE(service.Replace(ReplaceRequest(Collection(), upper, { Marker(1, "upper") })).Succeeded());
	ASSERT_TRUE(service.Replace(ReplaceRequest(Collection(), lower, { Marker(2, "lower") })).Succeeded());
	ASSERT_TRUE(service.Replace(ReplaceRequest(Collection(), alias, { Marker(3, "alias") })).Succeeded());
	ASSERT_EQ(3U, service.Snapshot().Resources().size());
	const auto matched = service.Snapshot({ .resource = lower });
	ASSERT_EQ(1U, matched.Resources().size());
	EXPECT_EQ("lower", matched.Resources().front().Markers().front().Message());
	ASSERT_TRUE(service.Delete({ Collection(), upper, std::nullopt }).Succeeded());
	EXPECT_TRUE(service.Snapshot({ .resource = upper }).Resources().empty());
	ASSERT_EQ(2U, service.Snapshot().Resources().size());
	ASSERT_TRUE(service.Replace(ReplaceRequest(Collection(), lower, {})).Succeeded());
	const auto remaining = service.Snapshot();
	ASSERT_EQ(1U, remaining.Resources().size());
	EXPECT_EQ(alias.ToString(), remaining.Resources().front().Resource().ToString());
}

TEST(MarkerService, KeepsCollectionsSeparateAcrossOwnersAndGenerations)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	ASSERT_EQ(EMarkerOperationStatus::Replaced,
		service.Replace(ReplaceRequest(Collection("owner.one"), resource, { Marker(1, "one") })).status);
	ASSERT_EQ(EMarkerOperationStatus::Replaced,
		service.Replace(ReplaceRequest(Collection("owner.two"), resource, { Marker(2, "two") })).status);
	ASSERT_EQ(2U, service.Snapshot().Resources().size());

	ASSERT_EQ(EMarkerOperationStatus::Replaced,
		service.Replace(ReplaceRequest(Collection("owner.one", 2), resource, { Marker(3, "replacement") })).status);
	const auto snapshot = service.Snapshot();
	ASSERT_EQ(2U, snapshot.Resources().size());
	EXPECT_EQ("owner.one", snapshot.Resources()[0].Collection().Owner().Id());
	EXPECT_EQ(2U, snapshot.Resources()[0].Collection().Owner().Generation());
	EXPECT_EQ("owner.two", snapshot.Resources()[1].Collection().Owner().Id());
	EXPECT_EQ(EMarkerOperationStatus::StaleGeneration,
		service.Replace(ReplaceRequest(Collection("owner.one", 1), resource, { Marker(4) })).status);
}

TEST(MarkerService, RejectsStaleRevisionAndPreservesTheLastGoodMarkers)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	const auto collection = Collection();
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(collection, resource, { Marker(1, "good") })).status);

	const auto stale = service.Replace(ReplaceRequest(collection, resource, { Marker(2, "bad") }, 0));
	EXPECT_EQ(EMarkerOperationStatus::StaleRevision, stale.status);
	EXPECT_EQ(1U, stale.revision);
	const auto snapshot = service.Snapshot();
	ASSERT_EQ(1U, snapshot.Resources().size());
	EXPECT_EQ("good", snapshot.Resources().front().Markers().front().Message());
}

TEST(MarkerService, RejectsInvalidRangesAndBoundViolationsWithoutChangingTheSnapshot)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	const auto collection = Collection();
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(collection, resource, { Marker(1, "good") })).status);

	const ProblemMarker backwards{ { 3, 0, 2, 4 }, EMarkerSeverity::Error, "Unexpected token", "E100", "compiler", {} };
	EXPECT_EQ(EMarkerOperationStatus::InvalidMarker,
		service.Replace(ReplaceRequest(collection, resource, { backwards })).status);
	EXPECT_EQ(EMarkerOperationStatus::MaximumPayloadExceeded,
		service.Replace(ReplaceRequest(collection, resource, { Marker(2, std::string(4'097U, 'x')) })).status);
	const auto snapshot = service.Snapshot();
	ASSERT_EQ(1U, snapshot.Resources().size());
	EXPECT_EQ("good", snapshot.Resources().front().Markers().front().Message());
}

TEST(MarkerService, RejectsInvalidRelatedInformationWithoutChangingTheSnapshot)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	const auto collection = Collection();
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(collection, resource, { Marker(1, "good") })).status);

	const auto other = Resource(L"file:///C:/Work/other.cpp");
	const ProblemMarker valid{ { 2, 0, 2, 4 }, EMarkerSeverity::Error, "Unexpected token", "E100", "compiler",
		{ { other, { 3, 1, 3, 6 }, "declared here" } } };
	EXPECT_EQ(EMarkerOperationStatus::Replaced,
		service.Replace(ReplaceRequest(collection, resource, { valid })).status);
	ASSERT_EQ(1U, service.Snapshot().Resources().front().Markers().front().RelatedInformation().size());

	const ProblemMarker badRange{ { 3, 0, 3, 4 }, EMarkerSeverity::Error, "Unexpected token", "E100", "compiler",
		{ { other, { 3, 1, 2, 6 }, "backwards" } } };
	EXPECT_EQ(EMarkerOperationStatus::InvalidMarker,
		service.Replace(ReplaceRequest(collection, resource, { badRange })).status);

	const ProblemMarker tooMany{ { 5, 0, 5, 4 }, EMarkerSeverity::Error, "Unexpected token", "E100", "compiler",
		std::vector<ProblemRelatedInformation>(65, { other, { 0, 0, 0, 1 }, "item" }) };
	EXPECT_EQ(EMarkerOperationStatus::InvalidMarker,
		service.Replace(ReplaceRequest(collection, resource, { tooMany })).status);

	const auto snapshot = service.Snapshot();
	ASSERT_EQ(1U, snapshot.Resources().size());
	// The last accepted replacement (the valid related-information marker) survives.
	EXPECT_EQ("Unexpected token", snapshot.Resources().front().Markers().front().Message());
	ASSERT_EQ(1U, snapshot.Resources().front().Markers().front().RelatedInformation().size());
}

TEST(MarkerService, DisposesOnlyTheExactOwnerGeneration)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	const auto owner = MarkerOwner { "owner", 7 };
	ASSERT_EQ(EMarkerOperationStatus::Replaced,
		service.Replace(ReplaceRequest({ owner, "compiler" }, resource, { Marker(1) })).status);
	EXPECT_EQ(EMarkerOperationStatus::StaleGeneration, service.DisposeOwner({ { "owner", 8 }, std::nullopt }).status);
	EXPECT_FALSE(service.Snapshot().Resources().empty());
	EXPECT_EQ(EMarkerOperationStatus::OwnerDisposed, service.DisposeOwner({ owner, std::nullopt }).status);
	EXPECT_TRUE(service.Snapshot().Resources().empty());
	EXPECT_EQ(EMarkerOperationStatus::NotApplicable, service.DisposeOwner({ owner, std::nullopt }).status);
	EXPECT_EQ(EMarkerOperationStatus::StaleGeneration,
		service.Replace(ReplaceRequest({ owner, "compiler" }, resource, { Marker(2) })).status);
	EXPECT_EQ(EMarkerOperationStatus::Replaced,
		service.Replace(ReplaceRequest(Collection("owner", 8), resource, { Marker(3) })).status);
}

TEST(MarkerService, ClearsAllResourcesInOneCollectionAtomicallyAndPreservesSiblingCollections)
{
	MarkerService service;
	const auto first = Resource(L"file:///C:/Work/first.cpp");
	const auto second = Resource(L"file:///C:/Work/second.cpp");
	const auto target = Collection("owner", 1, "compiler");
	const auto sibling = Collection("owner", 1, "linter");
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(target, first, { Marker(1) })).status);
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(target, second, { Marker(2) })).status);
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(sibling, first, { Marker(3) })).status);

	std::vector<MarkerChange> changes;
	const auto observation = service.Observe([&](const MarkerChange& change) {
		changes.push_back(change);
	});
	ASSERT_EQ(EMarkerSubscriptionStatus::Subscribed, observation.status);
	const auto cleared = service.ClearCollection(ClearRequest(target));
	EXPECT_EQ(EMarkerOperationStatus::CollectionCleared, cleared.status);
	EXPECT_EQ(4U, cleared.revision);
	EXPECT_TRUE(cleared.Succeeded());
	const auto snapshot = service.Snapshot();
	ASSERT_EQ(1U, snapshot.Resources().size());
	EXPECT_EQ(sibling, snapshot.Resources().front().Collection());
	EXPECT_EQ(1U, changes.size());
	EXPECT_EQ(EMarkerChangeKind::CollectionCleared, changes.front().kind);
	EXPECT_EQ(target, *changes.front().Collection());
	EXPECT_FALSE(changes.front().Resource().has_value());
}

TEST(MarkerService, ClearCollectionRejectsAnExpectedRevisionMismatchWithoutChangingData)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	const auto collection = Collection();
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(collection, resource, { Marker(1) })).status);

	const auto cleared = service.ClearCollection(ClearRequest(collection, 0));
	EXPECT_EQ(EMarkerOperationStatus::StaleRevision, cleared.status);
	EXPECT_EQ(1U, cleared.revision);
	EXPECT_EQ(1U, service.Snapshot().Resources().size());
}

TEST(MarkerService, ClearCollectionRejectsAStaleGenerationWithoutClearingNewerData)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	const auto oldCollection = Collection("owner", 1);
	const auto currentCollection = Collection("owner", 2);
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(oldCollection, resource, { Marker(1) })).status);
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(currentCollection, resource, { Marker(2, "current") })).status);

	const auto cleared = service.ClearCollection(ClearRequest(oldCollection));
	EXPECT_EQ(EMarkerOperationStatus::StaleGeneration, cleared.status);
	const auto snapshot = service.Snapshot();
	ASSERT_EQ(1U, snapshot.Resources().size());
	EXPECT_EQ("current", snapshot.Resources().front().Markers().front().Message());
}

TEST(MarkerService, ClearCollectionReturnsNotApplicableForAMissingCollectionWithoutAdvancingRevision)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	const auto present = Collection("owner", 1, "present");
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(present, resource, { Marker(1) })).status);

	const auto cleared = service.ClearCollection(ClearRequest(Collection("owner", 1, "missing")));
	EXPECT_EQ(EMarkerOperationStatus::NotApplicable, cleared.status);
	EXPECT_EQ(1U, cleared.revision);
	EXPECT_EQ(1U, service.Revision());
	EXPECT_EQ(1U, service.Snapshot().Resources().size());
}

TEST(MarkerService, ClearCollectionNotificationObservesOnlyThePostCommitSnapshotDuringReentrancy)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	const auto target = Collection("owner", 1, "compiler");
	const auto sibling = Collection("owner", 1, "linter");
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(target, resource, { Marker(1) })).status);
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(sibling, resource, { Marker(2) })).status);
	std::optional<ProblemsSnapshot> observed;
	const auto observation = service.Observe([&](const MarkerChange& change) {
		if (change.kind == EMarkerChangeKind::CollectionCleared) observed = service.Snapshot();
	});
	ASSERT_EQ(EMarkerSubscriptionStatus::Subscribed, observation.status);

	EXPECT_EQ(EMarkerOperationStatus::CollectionCleared, service.ClearCollection(ClearRequest(target)).status);
	ASSERT_TRUE(observed);
	ASSERT_EQ(1U, observed->Resources().size());
	EXPECT_EQ(sibling, observed->Resources().front().Collection());
}

TEST(MarkerService, ClearCollectionIsRejectedAfterStop)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	const auto collection = Collection();
	ASSERT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(collection, resource, { Marker(1) })).status);
	ASSERT_EQ(EMarkerOperationStatus::Stopped, service.Stop().status);
	EXPECT_EQ(EMarkerOperationStatus::Stopped, service.ClearCollection(ClearRequest(collection)).status);
}

TEST(MarkerService, RetainsDisposedOwnerFencesWithinAnExplicitLifetimeCapacity)
{
	MarkerServiceLimits limits;
	limits.maximumOwners = 1;
	MarkerService service(limits);
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	const auto original = Collection("owner.original", 4);
	ASSERT_EQ(EMarkerOperationStatus::Replaced,
		service.Replace(ReplaceRequest(original, resource, { Marker(1) })).status);
	ASSERT_EQ(EMarkerOperationStatus::OwnerDisposed,
		service.DisposeOwner({ original.Owner(), std::nullopt }).status);

	// Disposed identities remain in the bounded registry, so a new identity cannot
	// evict its tombstone and let a delayed generation-four callback return later.
	EXPECT_EQ(EMarkerOperationStatus::MaximumOwnersExceeded,
		service.Replace(ReplaceRequest(Collection("owner.other"), resource, { Marker(2) })).status);
	EXPECT_EQ(EMarkerOperationStatus::StaleGeneration,
		service.Replace(ReplaceRequest(original, resource, { Marker(3) })).status);
	EXPECT_EQ(EMarkerOperationStatus::Replaced,
		service.Replace(ReplaceRequest(Collection("owner.original", 5), resource, { Marker(4) })).status);
}

TEST(MarkerService, ReturnsAStableFilteredProblemsOrdering)
{
	MarkerService service;
	const auto zResource = Resource(L"file:///C:/Work/z.cpp");
	const auto aResource = Resource(L"file:///C:/Work/a.cpp");
	ASSERT_EQ(EMarkerOperationStatus::Replaced,
		service.Replace(ReplaceRequest(Collection("z.owner"), zResource, { Marker(4, "z", EMarkerSeverity::Hint) })).status);
	ASSERT_EQ(EMarkerOperationStatus::Replaced,
		service.Replace(ReplaceRequest(Collection("a.owner"), aResource, { Marker(8, "late"), Marker(2, "early", EMarkerSeverity::Warning) })).status);

	const auto all = service.Snapshot();
	ASSERT_EQ(2U, all.Resources().size());
	EXPECT_EQ(aResource.ToString(), all.Resources()[0].Resource().ToString());
	EXPECT_EQ(2U, all.Resources()[0].Markers()[0].Range().startLine);
	const auto errorsOnly = service.Snapshot({ .maximumSeverity = EMarkerSeverity::Error });
	ASSERT_EQ(1U, errorsOnly.Resources().size());
	EXPECT_EQ("late", errorsOnly.Resources().front().Markers().front().Message());
	const auto ownerOnly = service.Snapshot({ .owner = MarkerOwner { "z.owner", 1 } });
	ASSERT_EQ(1U, ownerOnly.Resources().size());
	EXPECT_EQ(zResource.ToString(), ownerOnly.Resources().front().Resource().ToString());
}

TEST(MarkerService, DeliversCommittedNotificationsInOrderOutsideTheModelLockAndContainsExceptions)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	std::vector<std::uint64_t> revisions;
	const auto observation = service.Observe([&](const MarkerChange& change) {
		revisions.push_back(change.revision);
		if (change.revision == 1) {
			EXPECT_EQ(EMarkerOperationStatus::Replaced,
				service.Replace(ReplaceRequest(Collection("nested"), resource, { Marker(3) })).status);
		}
	});
	ASSERT_EQ(EMarkerSubscriptionStatus::Subscribed, observation.status);
	const auto throwing = service.Observe([](const MarkerChange&) { throw std::runtime_error("listener"); });
	ASSERT_EQ(EMarkerSubscriptionStatus::Subscribed, throwing.status);

	EXPECT_EQ(EMarkerOperationStatus::Replaced,
		service.Replace(ReplaceRequest(Collection(), resource, { Marker(1) })).status);
	ASSERT_EQ(2U, revisions.size());
	EXPECT_EQ(1U, revisions[0]);
	EXPECT_EQ(2U, revisions[1]);
}

TEST(MarkerService, DisconnectReleasesCapacityAndPreservesTheCurrentBatch)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/marker.cpp");
	EXPECT_EQ(EMarkerSubscriptionStatus::InvalidListener, service.Observe({}).status);
	std::vector<MarkerSubscription> registrations;
	std::size_t delivered{};
	const auto first = service.Observe([&](const MarkerChange&) { registrations.clear(); });
	ASSERT_EQ(EMarkerSubscriptionStatus::Subscribed, first.status);
	for (int i = 1; i < 256; ++i) {
		auto connection = service.Observe([&](const MarkerChange&) { ++delivered; }).Take();
		ASSERT_TRUE(connection);
		registrations.push_back(std::move(connection));
	}
	EXPECT_EQ(EMarkerSubscriptionStatus::SubscriptionLimitExceeded,
		service.Observe([](const MarkerChange&) {}).status);
	ASSERT_TRUE(service.Replace(ReplaceRequest(Collection(), resource, { Marker(1) })).Succeeded());
	EXPECT_EQ(255U, delivered);
	ASSERT_TRUE(registrations.empty());
	auto next = service.Observe([&](const MarkerChange&) { ++delivered; }).Take();
	ASSERT_TRUE(next);
	ASSERT_TRUE(service.Replace(ReplaceRequest(Collection(), resource, { Marker(2) })).Succeeded());
	EXPECT_EQ(256U, delivered);
	next.reset();
	ASSERT_TRUE(service.Replace(ReplaceRequest(Collection(), resource, { Marker(3) })).Succeeded());
	EXPECT_EQ(256U, delivered);
}

TEST(MarkerService, RegistrationCanOutliveTheServiceWithoutRetainingTheListener)
{
	MarkerSubscription registration;
	std::weak_ptr<int> witness;
	{
		MarkerService service;
		auto capture = std::make_shared<int>(1);
		witness = capture;
		registration = service.Observe([capture](const MarkerChange&) {}).Take();
		capture.reset();
		ASSERT_TRUE(registration);
		EXPECT_FALSE(witness.expired());
	}
	EXPECT_TRUE(witness.expired());
	registration.reset();
}

TEST(MarkerService, StopClearsStateAndRejectsFurtherMutationAndSubscriptions)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/main.cpp");
	ASSERT_EQ(EMarkerOperationStatus::Replaced,
		service.Replace(ReplaceRequest(Collection(), resource, { Marker(1) })).status);
	ASSERT_EQ(EMarkerOperationStatus::Stopped, service.Stop().status);
	const auto stopped = service.Snapshot();
	EXPECT_TRUE(stopped.Stopped());
	EXPECT_TRUE(stopped.Resources().empty());
	EXPECT_EQ(EMarkerOperationStatus::Stopped,
		service.Replace(ReplaceRequest(Collection(), resource, { Marker(2) })).status);
	EXPECT_EQ(EMarkerSubscriptionStatus::Stopped, service.Observe([](const MarkerChange&) {}).status);
	EXPECT_EQ(EMarkerOperationStatus::Stopped, service.Stop().status);
}

TEST(MarkerService, ExternalAndRepeatedStopWaitForTheStartedListenerDispatch)
{
	using namespace std::chrono_literals;
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/stop.cpp");
	std::mutex callbackMutex;
	std::condition_variable callbackChanged;
	bool entered{};
	bool release{};
	const auto observation = service.Observe([&](const MarkerChange& change) {
		if (change.kind != EMarkerChangeKind::Replaced) return;
		std::unique_lock lock(callbackMutex);
		entered = true;
		callbackChanged.notify_all();
		callbackChanged.wait(lock, [&] { return release; });
	});
	ASSERT_EQ(EMarkerSubscriptionStatus::Subscribed, observation.status);

	std::promise<MarkerOperationResult> replacePromise;
	auto replaceFuture = replacePromise.get_future();
	std::thread replacer([&] { replacePromise.set_value(service.Replace(ReplaceRequest(Collection(), resource, { Marker(1) }))); });
	{
		std::unique_lock lock(callbackMutex);
		EXPECT_TRUE(callbackChanged.wait_for(lock, 2s, [&] { return entered; }));
	}
	std::promise<MarkerOperationResult> firstPromise;
	std::promise<MarkerOperationResult> secondPromise;
	std::promise<void> firstStartedPromise;
	std::promise<void> secondStartedPromise;
	auto firstFuture = firstPromise.get_future();
	auto secondFuture = secondPromise.get_future();
	auto firstStarted = firstStartedPromise.get_future();
	auto secondStarted = secondStartedPromise.get_future();
	std::thread first([&] { firstStartedPromise.set_value(); firstPromise.set_value(service.Stop()); });
	std::thread second([&] { secondStartedPromise.set_value(); secondPromise.set_value(service.Stop()); });
	EXPECT_EQ(std::future_status::ready, firstStarted.wait_for(2s));
	EXPECT_EQ(std::future_status::ready, secondStarted.wait_for(2s));
	EXPECT_EQ(std::future_status::timeout, firstFuture.wait_for(50ms));
	EXPECT_EQ(std::future_status::timeout, secondFuture.wait_for(50ms));
	{
		std::lock_guard lock(callbackMutex);
		release = true;
		callbackChanged.notify_all();
	}
	EXPECT_EQ(std::future_status::ready, replaceFuture.wait_for(2s));
	EXPECT_EQ(std::future_status::ready, firstFuture.wait_for(2s));
	EXPECT_EQ(std::future_status::ready, secondFuture.wait_for(2s));
	const auto replace = replaceFuture.get();
	const auto firstStop = firstFuture.get();
	const auto secondStop = secondFuture.get();
	replacer.join();
	first.join();
	second.join();
	EXPECT_EQ(EMarkerOperationStatus::Replaced, replace.status);
	EXPECT_EQ(EMarkerOperationStatus::Stopped, firstStop.status);
	EXPECT_EQ(EMarkerOperationStatus::Stopped, secondStop.status);
	EXPECT_FALSE(firstStop.callbackDrainDeferred);
	EXPECT_FALSE(secondStop.callbackDrainDeferred);
}

TEST(MarkerService, ReentrantListenerStopDefersItsOwnDrainWithoutDeadlock)
{
	MarkerService service;
	const auto resource = Resource(L"file:///C:/Work/reentrant-stop.cpp");
	std::optional<MarkerOperationResult> stopResult;
	const auto observation = service.Observe([&](const MarkerChange&) {
		if (!stopResult) stopResult = service.Stop();
	});
	ASSERT_EQ(EMarkerSubscriptionStatus::Subscribed, observation.status);
	EXPECT_EQ(EMarkerOperationStatus::Replaced, service.Replace(ReplaceRequest(Collection(), resource, { Marker(1) })).status);
	ASSERT_TRUE(stopResult);
	EXPECT_EQ(EMarkerOperationStatus::Stopped, stopResult->status);
	EXPECT_TRUE(stopResult->callbackDrainDeferred);
	EXPECT_TRUE(service.Snapshot().Stopped());
}

} // namespace
} // namespace workbench::problems
