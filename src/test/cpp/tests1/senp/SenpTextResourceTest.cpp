/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include "senp/SenpTextResource.h"
#include <limits>

namespace {
using namespace senp;
struct ScopeValues final {
	const std::string profile = "profile-1";
	const std::string extension = "sakura.github-actions";
	const std::string digest = std::string(64, 'a');
	const std::string grant = "grant:9";
	const std::int64_t owner = 1;
	const std::int64_t workspace = 2;
	const std::int64_t account = 3;
	const std::int64_t revision = 4;
};
TextResourceScope Scope(const ScopeValues& values = {})
{
	return { values.profile, values.extension, values.digest, values.grant,
		values.owner, values.workspace, values.account, values.revision };
}
TEST(SenpTextResource, ReadsArbitraryBoundedByteRangesAcrossFixedPages)
{
	SenpTextResourceStore store; const auto scope = Scope(); const auto created = store.Create(scope);
	ASSERT_EQ(created.result, TextResourceResult::Accepted);
	std::string expected(SenpTextResourceStore::kChunkBytes - 7, 'a');
	ASSERT_EQ(store.Append(scope, created.Handle(), 0, expected), TextResourceResult::Accepted);
	ASSERT_EQ(store.Append(scope, created.Handle(), expected.size(), "0123456789ABCDEFGHIJ"), TextResourceResult::Accepted);
	expected += "0123456789ABCDEFGHIJ";
	const auto chunk = store.Read(scope, created.Handle(), SenpTextResourceStore::kChunkBytes - 9, 18);
	EXPECT_EQ(chunk.Result(), TextResourceResult::Accepted); EXPECT_EQ(chunk.State(), TextResourceState::Loading);
	EXPECT_EQ(chunk.Length(), expected.size()); EXPECT_EQ(chunk.Bytes(), expected.substr(chunk.Offset(), 18));
	EXPECT_EQ(store.Usage().allocatedBytes, 2 * SenpTextResourceStore::kChunkBytes);
	EXPECT_EQ(store.Finish(scope, created.Handle(), TextResourceEnd::Complete), TextResourceResult::Accepted);
	const auto end = store.Read(scope, created.Handle(), expected.size(), 1);
	EXPECT_EQ(end.State(), TextResourceState::Complete); EXPECT_TRUE(end.Bytes().empty());
	EXPECT_EQ(store.Append(scope, created.Handle(), expected.size(), "late"), TextResourceResult::Terminal);
}
TEST(SenpTextResource, EveryAuthorizationDimensionAndResourceRevisionFenceAllOperations)
{
	SenpTextResourceStore store; const auto scope = Scope(); const auto created = store.Create(scope);
	ASSERT_EQ(store.Append(scope, created.Handle(), 0, "private"), TextResourceResult::Accepted);
	for (const auto& foreign : {
		Scope({ .profile = "profile-1-other" }), Scope({ .extension = "sakura.github-actions-other" }),
		Scope({ .digest = "b" + std::string(63, 'a') }), Scope({ .grant = "grant:9-other" }),
		Scope({ .owner = 2 }), Scope({ .workspace = 3 }), Scope({ .account = 4 }), Scope({ .revision = 5 }),
	}) {
		const auto read = store.Read(foreign, created.Handle(), 0, 100);
		EXPECT_EQ(read.Result(), TextResourceResult::NotFound); EXPECT_TRUE(read.Bytes().empty()); EXPECT_TRUE(read.Handle().empty());
		EXPECT_EQ(store.Append(foreign, created.Handle(), 7, "!"), TextResourceResult::NotFound);
		EXPECT_EQ(store.Finish(foreign, created.Handle(), TextResourceEnd::Complete), TextResourceResult::NotFound);
		EXPECT_EQ(store.Expire(foreign, created.Handle()), TextResourceResult::NotFound);
		EXPECT_EQ(store.Release(foreign, created.Handle()), TextResourceResult::NotFound);
	}
	EXPECT_EQ(store.Read(scope, created.Handle(), 0, 100).Bytes(), "private");
}
TEST(SenpTextResource, HandlesNeverReplayAfterReleaseOrStoreRecreation)
{
	const auto scope = Scope(); std::wstring previous;
	{ SenpTextResourceStore store; previous = store.Create(scope).Handle();
		EXPECT_EQ(store.Release(scope, previous), TextResourceResult::Accepted);
		EXPECT_NE(store.Create(scope).Handle(), previous);
		EXPECT_EQ(store.Read(scope, previous, 0, 1).Result(), TextResourceResult::NotFound); }
	SenpTextResourceStore next; EXPECT_NE(next.Create(scope).Handle(), previous);
	EXPECT_EQ(next.Read(scope, previous, 0, 1).Result(), TextResourceResult::NotFound);
}
TEST(SenpTextResource, MalformedScopesAndRangesChangeNothing)
{
	SenpTextResourceStore store; const auto scope = Scope();
	for (const auto& invalid : {
		Scope({ .profile = "../profile" }), Scope({ .extension = "UPPER" }),
		Scope({ .digest = "X" + std::string(63, 'a') }), Scope({ .grant = std::string(129, 'a') }),
		Scope({ .owner = 0 }), Scope({ .workspace = -1 }), Scope({ .account = -1 }), Scope({ .revision = -1 }),
	}) {
		EXPECT_EQ(store.Create(invalid).result, TextResourceResult::Invalid);
	}
	EXPECT_EQ(store.Usage().resources, 0u); const auto id = store.Create(scope).Handle();
	EXPECT_EQ(store.Append(scope, id, 0, {}), TextResourceResult::Invalid);
	EXPECT_EQ(store.Append(scope, id, 1, "x"), TextResourceResult::Stale);
	EXPECT_EQ(store.Append(scope, id, 0, std::string(SenpTextResourceStore::kChunkBytes + 1, 'x')), TextResourceResult::Invalid);
	EXPECT_EQ(store.Read(scope, id, 0, 0).Result(), TextResourceResult::Invalid);
	EXPECT_EQ(store.Read(scope, id, 1, 1).Result(), TextResourceResult::Invalid);
	EXPECT_EQ(store.Read(scope, id, 0, (std::numeric_limits<std::size_t>::max)()).Result(), TextResourceResult::Invalid);
	EXPECT_EQ(store.Usage().allocatedBytes, 0u);
}
TEST(SenpTextResource, EmptyCompleteFailureAndPartialFailuresRemainDistinctTerminals)
{
	SenpTextResourceStore store; const auto scope = Scope();
	for (auto reason : { TextResourceEnd::Complete, TextResourceEnd::Failed, TextResourceEnd::Cancelled, TextResourceEnd::LimitExceeded }) {
		for (bool prefix : { false, true }) {
			const auto id = store.Create(scope).Handle();
			if (prefix) ASSERT_EQ(store.Append(scope, id, 0, "prefix"), TextResourceResult::Accepted);
			ASSERT_EQ(store.Finish(scope, id, reason), TextResourceResult::Accepted);
			const auto read = store.Read(scope, id, 0, 99);
			EXPECT_EQ(read.End(), reason); EXPECT_EQ(read.Bytes(), prefix ? "prefix" : "");
			EXPECT_EQ(read.State(), reason == TextResourceEnd::Complete ? TextResourceState::Complete
				: prefix ? TextResourceState::Partial : TextResourceState::Failed);
			EXPECT_EQ(store.Finish(scope, id, TextResourceEnd::Complete), TextResourceResult::Terminal);
		}
	}
}
TEST(SenpTextResource, ResourceLimitPreservesOnlyTheAcceptedPrefixAndRequiresProducerFinalization)
{
	SenpTextResourceStore store; const auto scope = Scope(); const auto id = store.Create(scope).Handle();
	const std::string chunk(SenpTextResourceStore::kChunkBytes, 'x');
	for (std::size_t offset = 0; offset < SenpTextResourceStore::kResourceBytes; offset += chunk.size())
		ASSERT_EQ(store.Append(scope, id, offset, chunk), TextResourceResult::Accepted);
	EXPECT_EQ(store.Append(scope, id, SenpTextResourceStore::kResourceBytes, "!"), TextResourceResult::LimitReached);
	const auto read = store.Read(scope, id, 0, 1);
	EXPECT_EQ(read.Length(), SenpTextResourceStore::kResourceBytes); EXPECT_EQ(read.State(), TextResourceState::Partial);
	EXPECT_EQ(read.End(), TextResourceEnd::LimitExceeded); EXPECT_EQ(read.Bytes(), "x");
	EXPECT_EQ(store.Append(scope, id, read.Length(), "!"), TextResourceResult::Terminal);
	EXPECT_EQ(store.Release(scope, id), TextResourceResult::Accepted); EXPECT_EQ(store.Usage().allocatedBytes, 0u);
}
TEST(SenpTextResource, TotalBudgetCountsAllocatedPagesAndNeverEvictsAnotherReader)
{
	SenpTextResourceStore store; const auto scope = Scope();
	const auto scopeB = Scope({ .extension = "sakura.github-pull-requests" });
	const auto scopeC = Scope({ .extension = "sakura.senp-sample" });
	// Two owners at their 32 MiB quotas together fill the global 64 MiB pool.
	const auto first = store.Create(scope).Handle();
	const auto second = store.Create(scopeB).Handle(); const auto third = store.Create(scopeC).Handle();
	const std::string chunk(SenpTextResourceStore::kChunkBytes, 'x');
	for (std::size_t offset = 0; offset < SenpTextResourceStore::kResourceBytes; offset += chunk.size())
		ASSERT_EQ(store.Append(scope, first, offset, chunk), TextResourceResult::Accepted);
	for (std::size_t offset = 0; offset < SenpTextResourceStore::kResourceBytes; offset += chunk.size())
		ASSERT_EQ(store.Append(scopeB, second, offset, chunk), TextResourceResult::Accepted);
	EXPECT_EQ(store.Usage().allocatedBytes, SenpTextResourceStore::kTotalBytes);
	EXPECT_EQ(store.Append(scopeC, third, 0, "x"), TextResourceResult::LimitReached);
	EXPECT_EQ(store.Read(scopeC, third, 0, 1).State(), TextResourceState::Failed);
	EXPECT_EQ(store.Read(scope, first, 0, 1).Bytes(), "x");
	EXPECT_EQ(store.Expire(scope, first), TextResourceResult::Expired);
	EXPECT_EQ(store.Usage().allocatedBytes, SenpTextResourceStore::kResourceBytes);
	const auto fourth = store.Create(scope).Handle();
	ASSERT_EQ(store.Append(scope, fourth, 0, "x"), TextResourceResult::Accepted);
	EXPECT_EQ(store.Usage().allocatedBytes, SenpTextResourceStore::kResourceBytes + SenpTextResourceStore::kChunkBytes);
}
TEST(SenpTextResource, ExpiryErasesPrivateBytesAndCloseReclaimsAllSlots)
{
	SenpTextResourceStore store; const auto scope = Scope(); const auto id = store.Create(scope).Handle();
	ASSERT_EQ(store.Append(scope, id, 0, "private"), TextResourceResult::Accepted);
	EXPECT_EQ(store.Expire(scope, id), TextResourceResult::Expired);
	const auto expired = store.Read(scope, id, 7, 1);
	EXPECT_EQ(expired.Result(), TextResourceResult::Expired); EXPECT_EQ(expired.State(), TextResourceState::Expired);
	EXPECT_TRUE(expired.Bytes().empty()); EXPECT_EQ(expired.Length(), 0u); EXPECT_EQ(store.Usage().bytes, 0u);
	// The expired handle counts against the owner's 16 live slots until Release.
	for (std::size_t i = 1; i < SenpTextResourceStore::kOwnerResources; ++i)
		ASSERT_EQ(store.Create(scope).result, TextResourceResult::Accepted);
	EXPECT_EQ(store.Create(scope).result, TextResourceResult::LimitReached);
	// Four owners at their caps fill the global pool; the next is refused.
	for (const auto* suffix : { "-b", "-c", "-d" }) {
		const auto other = Scope({ .extension = std::string("sakura.github-actions") + suffix });
		for (std::size_t i = 0; i < SenpTextResourceStore::kOwnerResources; ++i)
			ASSERT_EQ(store.Create(other).result, TextResourceResult::Accepted);
	}
	const auto foreign = Scope({ .extension = "sakura.github-actions-e" });
	EXPECT_EQ(store.Create(foreign).result, TextResourceResult::LimitReached);
	store.Close(); store.Close(); EXPECT_TRUE(store.Usage().closed); EXPECT_EQ(store.Usage().resources, 0u);
	EXPECT_EQ(store.Create(scope).result, TextResourceResult::Closed);
	EXPECT_EQ(store.Read(scope, id, 0, 1).Result(), TextResourceResult::Closed);
	EXPECT_EQ(store.Release(scope, id), TextResourceResult::Closed);
}
TEST(SenpTextResource, ByteSizedAppendsShareFixedPagesAndNeverCreatePerChunkMetadata)
{
	SenpTextResourceStore store; const auto scope = Scope(); const auto id = store.Create(scope).Handle();
	for (std::size_t offset = 0; offset < 10000; ++offset) ASSERT_EQ(store.Append(scope, id, offset, "x"), TextResourceResult::Accepted);
	EXPECT_EQ(store.Usage().bytes, 10000u); EXPECT_EQ(store.Usage().allocatedBytes, SenpTextResourceStore::kChunkBytes);
	EXPECT_EQ(store.Read(scope, id, 9997, 3).Bytes(), "xxx");
}
TEST(SenpTextResource, Utf8ScalarsSurviveEverySplitAndByteAtATimeDelivery)
{
	const std::string input = "A\xc2\xa2\xe6\x97\xa5\xf0\x9f\x98\x80Z";
	const std::wstring expected = L"A\u00a2\u65e5\xd83d\xde00Z";
	for (std::size_t split = 0; split <= input.size(); ++split) {
		SenpTextResourceDecoder decoder;
		const auto first = decoder.Decode(0, std::string_view(input).substr(0, split), false);
		ASSERT_EQ(first.result, TextDecodeResult::Accepted); EXPECT_LE(decoder.PendingBytes(), 3u);
		const auto second = decoder.Decode(split, std::string_view(input).substr(split), true);
		ASSERT_EQ(second.result, TextDecodeResult::Accepted); EXPECT_EQ(first.text + second.text, expected); EXPECT_TRUE(decoder.IsClosed());
	}
	SenpTextResourceDecoder decoder; std::wstring output;
	for (std::size_t i = 0; i < input.size(); ++i) { const auto part = decoder.Decode(i, std::string_view(input).substr(i, 1), i + 1 == input.size());
		ASSERT_EQ(part.result, TextDecodeResult::Accepted); output += part.text; EXPECT_LE(decoder.PendingBytes(), 3u); }
	EXPECT_EQ(output, expected); EXPECT_EQ(decoder.Offset(), input.size());
}
TEST(SenpTextResource, InvalidUtf8RejectsTheCurrentChunkAndClosesWithoutReplacingAnEarlierPrefix)
{
	for (const std::string input : { "\x80", "\xc0\xaf", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "\xe6\x20", "\xf0\x80", "\xff" }) {
		SenpTextResourceDecoder decoder; ASSERT_EQ(decoder.Decode(0, "ok", false).text, L"ok");
		const auto bad = decoder.Decode(2, input, false);
		EXPECT_EQ(bad.result, TextDecodeResult::InvalidUtf8); EXPECT_TRUE(bad.text.empty()); EXPECT_TRUE(decoder.IsClosed());
		EXPECT_EQ(decoder.Decode(2, "late", true).result, TextDecodeResult::Closed);
	}
}
TEST(SenpTextResource, TruncatedScalarsAreExplicitFailureOnlyAtFinalization)
{
	for (const std::string input : { "\xc2", "\xe6\x97", "\xf0\x9f\x98" }) {
		SenpTextResourceDecoder decoder; const auto part = decoder.Decode(0, input, false);
		EXPECT_EQ(part.result, TextDecodeResult::Accepted); EXPECT_TRUE(part.text.empty()); EXPECT_EQ(decoder.PendingBytes(), input.size());
		EXPECT_EQ(decoder.Decode(input.size(), {}, true).result, TextDecodeResult::InvalidUtf8);
		EXPECT_EQ(decoder.PendingBytes(), 0u);
	}
}
TEST(SenpTextResource, ControlsAnsiOscAndBidiCannotPerformActionsAndNewlinesNormalizeAcrossChunks)
{
	SenpTextResourceDecoder decoder;
	// Use size from the literal, not a NUL-terminated string: NUL is visible too.
	const char bytes[] = "a\r\nb\rc\n\t\0\x1b]52;c;c2VjcmV0\x07\x1b[31m\x7f\xc2\x9b\xe2\x80\xae";
	std::wstring output;
	for (std::size_t i = 0; i < sizeof(bytes) - 1; ++i) {
		const auto part = decoder.Decode(i, std::string_view(bytes + i, 1), i + 2 == sizeof(bytes));
		ASSERT_EQ(part.result, TextDecodeResult::Accepted); output += part.text;
	}
	EXPECT_EQ(output, L"a\nb\nc\n\t\u2400\u241b]52;c;c2VjcmV0\u2407\u241b[31m\u2421\ufffd\ufffd");
}
TEST(SenpTextResource, ArabicMarkAndLineSeparatorsAreReplacedAndBomZeroWidthSurvive)
{
	SenpTextResourceDecoder decoder;
	const std::string input = "\xd8\x9c\xe2\x80\xa8\xe2\x80\xa9\xef\xbb\xbf\xe2\x80\x8b";
	const auto part = decoder.Decode(0, input, true);
	ASSERT_EQ(part.result, TextDecodeResult::Accepted);
	EXPECT_EQ(part.text, L"\ufffd\ufffd\ufffd\ufeff\u200b");
}
TEST(SenpTextResource, ArabicMarkIsReplacedEvenWhenSplitAcrossChunks)
{
	SenpTextResourceDecoder decoder;
	ASSERT_EQ(decoder.Decode(0, "\xd8", false).result, TextDecodeResult::Accepted);
	const auto part = decoder.Decode(1, "\x9c", true);
	ASSERT_EQ(part.result, TextDecodeResult::Accepted);
	EXPECT_EQ(part.text, L"\ufffd");
}
TEST(SenpTextResource, OwnerQuotaBoundsOneOwnerWithoutStarvingOthers)
{
	SenpTextResourceStore store;
	auto ownerA = Scope();
	const auto ownerB = Scope({ .extension = "sakura.github-pull-requests" });
	const std::string chunk(SenpTextResourceStore::kChunkBytes, 'x');
	// Owner A fills its 32 MiB allocated quota across two resources.
	for (int resource = 0; resource < 2; ++resource) {
		const auto id = store.Create(ownerA).Handle();
		for (std::size_t offset = 0; offset < 16 * 1024 * 1024; offset += chunk.size())
			ASSERT_EQ(store.Append(ownerA, id, offset, chunk), TextResourceResult::Accepted);
	}
	// A third resource's first append exceeds the owner quota; B is unaffected.
	const auto thirdA = store.Create(ownerA).Handle();
	EXPECT_EQ(store.Append(ownerA, thirdA, 0, "x"), TextResourceResult::LimitReached);
	EXPECT_EQ(store.Read(ownerA, thirdA, 0, 1).End(), TextResourceEnd::LimitExceeded);
	const auto b = store.Create(ownerB).Handle();
	for (std::size_t offset = 0; offset < 1024 * 1024; offset += chunk.size())
		ASSERT_EQ(store.Append(ownerB, b, offset, chunk), TextResourceResult::Accepted);
	// Sixteen live entries per owner; the seventeenth is refused per owner.
	while (store.Create(ownerA).result == TextResourceResult::Accepted) {}
	while (store.Create(ownerB).result == TextResourceResult::Accepted) {}
	EXPECT_EQ(store.Create(ownerA).result, TextResourceResult::LimitReached);
	EXPECT_EQ(store.Create(ownerB).result, TextResourceResult::LimitReached);
	// The global pool still caps across owners: two more owners fill it to 64.
	const auto ownerC = Scope({ .extension = "sakura.senp-sample" });
	const auto ownerD = Scope({ .extension = "sakura.indent-rainbow" });
	while (store.Create(ownerC).result == TextResourceResult::Accepted) {}
	while (store.Create(ownerD).result == TextResourceResult::Accepted) {}
	// A fifth owner with zero entries is refused by the global cap alone.
	const auto ownerE = Scope({ .extension = "sakura.projects" });
	EXPECT_EQ(store.Create(ownerE).result, TextResourceResult::LimitReached);
	// Releasing one of A's entries frees exactly one slot for A.
	EXPECT_EQ(store.Release(ownerA, thirdA), TextResourceResult::Accepted);
	EXPECT_EQ(store.Create(ownerA).result, TextResourceResult::Accepted);
}
TEST(SenpTextResource, OwnerAccountingReturnsToZeroAfterFullRelease)
{
	SenpTextResourceStore store;
	auto ownerA = Scope();
	const auto ownerB = Scope({ .extension = "sakura.github-pull-requests" });
	std::vector<std::wstring> handles;
	for (int i = 0; i < 16; ++i) {
		const auto id = store.Create(i % 2 ? ownerB : ownerA).Handle();
		ASSERT_FALSE(id.empty()); handles.push_back(id);
		ASSERT_EQ(store.Append(i % 2 ? ownerB : ownerA, id, 0, "x"), TextResourceResult::Accepted);
	}
	for (std::size_t i = 0; i < handles.size(); ++i)
		EXPECT_EQ(store.Release(i % 2 ? ownerB : ownerA, handles[i]), TextResourceResult::Accepted);
	const auto usage = store.Usage();
	EXPECT_EQ(usage.resources, 0u); EXPECT_EQ(usage.bytes, 0u); EXPECT_EQ(usage.allocatedBytes, 0u);
	// The owner's own counters returned too: A again gets its whole 32 MiB and 16 slots.
	const std::string chunk(SenpTextResourceStore::kChunkBytes, 'x');
	const auto full = store.Create(ownerA).Handle();
	for (std::size_t offset = 0; offset < SenpTextResourceStore::kOwnerBytes; offset += chunk.size())
		ASSERT_EQ(store.Append(ownerA, full, offset, chunk), TextResourceResult::Accepted);
	for (std::size_t i = 1; i < SenpTextResourceStore::kOwnerResources; ++i)
		ASSERT_EQ(store.Create(ownerA).result, TextResourceResult::Accepted);
	EXPECT_EQ(store.Create(ownerA).result, TextResourceResult::LimitReached);
}
TEST(SenpTextResource, OwnerIsTheProfileAndExtensionPair)
{
	// The same extension in another profile is another owner; a grant change is the same owner.
	SenpTextResourceStore store;
	const auto owner = Scope();
	const auto otherProfile = Scope({ .profile = "profile-2" });
	const auto otherGrant = Scope({ .grant = "grant:10", .owner = 5 });
	for (std::size_t i = 0; i < SenpTextResourceStore::kOwnerResources; ++i)
		ASSERT_EQ(store.Create(i % 2 ? otherGrant : owner).result, TextResourceResult::Accepted);
	EXPECT_EQ(store.Create(owner).result, TextResourceResult::LimitReached);
	EXPECT_EQ(store.Create(otherGrant).result, TextResourceResult::LimitReached);
	EXPECT_EQ(store.Create(otherProfile).result, TextResourceResult::Accepted);
}
TEST(SenpTextResource, DecoderRejectsStaleAndOversizedInputWithoutConsumingAndEnforcesTheTotalBound)
{
	SenpTextResourceDecoder decoder; const std::string page(SenpTextResourceStore::kChunkBytes, 'x');
	EXPECT_EQ(decoder.Decode(1, "x", false).result, TextDecodeResult::Stale);
	EXPECT_EQ(decoder.Decode(0, page + "x", false).result, TextDecodeResult::Invalid);
	EXPECT_EQ(decoder.Offset(), 0u);
	for (std::size_t offset = 0; offset < SenpTextResourceStore::kResourceBytes; offset += page.size()) {
		const auto part = decoder.Decode(offset, page, false); ASSERT_EQ(part.result, TextDecodeResult::Accepted);
		ASSERT_EQ(part.text.size(), page.size());
	}
	EXPECT_EQ(decoder.Decode(decoder.Offset(), "x", false).result, TextDecodeResult::LimitReached);
	EXPECT_TRUE(decoder.IsClosed());
}
} // namespace
