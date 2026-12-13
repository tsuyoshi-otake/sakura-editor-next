/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "RemoteFileFixture.h"
#include "window/EditorTestSuite.hpp"
#include "remote/development/RemoteReplace.h"
#include "workbench/search/WorkspaceSearchEngine.h"

#include <stdexcept>

namespace {

using namespace remote;
using namespace remote::test;
using workbench::search::SearchQuery;

class RemoteReplaceTest : public RemoteFileFixture {
protected:
	RemoteDevelopment development{ session };
	RemoteReplace replacement{ session, files };
	RemoteSearchResults source;
	SearchQuery query;

	bool Search(bool pair = false, bool multipleFiles = false)
	{
		if (!Connect()) return false;
		const auto hit = [](std::string fields) {
			return R"({"path":"src/Hello.txt","length":6,"version":")" + kVersion + R"(",)" + fields + "}";
		};
		auto rows = pair ?
			hit(R"("line":1,"column":4,"preview":"\ud83d\ude00 Needle","previewOffset":3)") + "," +
				hit(R"("line":3,"column":1,"preview":"needle","previewOffset":0)") :
			hit(R"("line":1,"column":1,"preview":"needle","previewOffset":0)");
		if (multipleFiles) {
			for (const auto& name : {"hello.txt", "Last.txt"}) {
				auto another = hit(R"("line":1,"column":1,"preview":"needle","previewOffset":0)");
				another.replace(another.find("Hello.txt"), 9, name);
				rows += "," + another;
			}
		}
		script->Expect("search", R"({"matches":[)" + rows + R"(],"truncated":false,"skipped":1})");
		query.text = L"needle";
		Capture<RemoteSearchResults> found;
		if (!development.Search(query, found) || !Complete(found) || !found.Get().Succeeded()) return false;
		source = found.Get();
		query.replaceText = L"next";
		return true;
	}

	void ExpectWrite(const std::string& data, int size, std::string error = {}, const char* name = "Hello.txt")
	{
		script->Expect("writeBegin", kUpload, kVersion);
		if (size) {
			script->Expect("writeChunk", R"({"offset":)" + std::to_string(size) + "}",
				R"("data":")" + data + '"');
		}
		script->Expect("writeCommit", Entry(name, "file", size), std::string(64, 'c'), std::move(error));
	}

	void TearDown() override
	{
		replacement.Shutdown();
		development.Shutdown();
		RemoteFileFixture::TearDown();
	}
};

TEST_F(RemoteReplaceTest, FilePreservesBomMixedEndingsAstralColumnsAndExactMatchedCase)
{
	ASSERT_TRUE(Search(true));
	query.replaceText = L"\u8336";
	// UTF-8 BOM, supplementary-plane character, " Needle\r\nx\rneedle\n".
	script->Expect("read", Content("77u/8J+YgCBOZWVkbGUNCngNbmVlZGxlCg==", 25), kVersion);
	ExpectWrite("77u/8J+YgCDojLYNCngN6Iy2Cg==", 19);
	Capture<RemoteReplaceResult> result;
	ASSERT_NE(0u, replacement.Replace(source, 0, {}, query, true, result));
	EXPECT_TRUE(replacement.Busy());
	source = {}; // Search pane refresh or detach cannot invalidate captured rows.
	ASSERT_TRUE(Complete(result));
	EXPECT_FALSE(replacement.Busy());
	ASSERT_TRUE(result.Get().Succeeded());
	EXPECT_EQ(2u, result.Get().replaced);
	EXPECT_EQ(L"src/Hello.txt", result.Get().path);
	EXPECT_EQ(L"Test-Distro", result.Get().scope.target);
	EXPECT_EQ(L"/work", result.Get().scope.workspace);
	EXPECT_EQ(session.Snapshot().epoch, result.Get().epoch);
	EXPECT_TRUE(result.Get().version.Matches(session.Snapshot(), L"src/Hello.txt"));
}

TEST_F(RemoteReplaceTest, PreserveCaseMatchesPreviewForMixedAndPairedWords)
{
	using workbench::search::ApplyPreserveCase;
	EXPECT_EQ(L"NewValue", ApplyPreserveCase(L"newValue", L"Abc"));
	EXPECT_EQ(L"newValue", ApplyPreserveCase(L"NewValue", L"aBc"));
	EXPECT_EQ(L"NEW_value", ApplyPreserveCase(L"new_Value", L"FOO_bar"));
	EXPECT_EQ(L"NEW-Value", ApplyPreserveCase(L"new-value", L"FOO-Bar"));
	EXPECT_EQ(L"New-Value_x", ApplyPreserveCase(L"new-Value_x", L"Foo-BAR_Y"));
	EXPECT_EQ(L"", ApplyPreserveCase(L"", L"A"));
	ASSERT_TRUE(Search(true));
	query.preserveCase = true;
	query.replaceText = L"nExt";
	script->Expect("read", Content("77u/8J+YgCBOZWVkbGUNCngNbmVlZGxlCg==", 25), kVersion);
	ExpectWrite("77u/8J+YgCBORXh0DQp4DW5leHQK", 21);
	Capture<RemoteReplaceResult> result;
	ASSERT_NE(0u, replacement.Replace(source, 0, {}, query, true, result));
	ASSERT_TRUE(Complete(result));
	ASSERT_TRUE(result.Get().Succeeded()) << result.Get().errorCode;
	EXPECT_EQ(2u, result.Get().replaced);
}

TEST_F(RemoteReplaceTest, BatchChecksAllPinsBeforeAdmissionAndKeepsOrderedReceipts)
{
	ASSERT_TRUE(Search(false, true));
	ASSERT_EQ(3u, source.paths.size());
	auto stale = source;
	stale.versions.back() = source.versions.front();
	Capture<RemoteReplaceResult> refused, ambiguous;
	EXPECT_EQ(0u, replacement.Replace(stale, {}, {}, query, true, refused));
	EXPECT_EQ(L"stale_version", refused.Get().errorCode);
	EXPECT_EQ(0u, replacement.Replace(source, {}, 0, query, true, ambiguous));
	EXPECT_EQ(L"invalid_response", ambiguous.Get().errorCode);
	for (const auto& name : {"Hello.txt", "hello.txt", "Last.txt"}) {
		script->Expect("read", Content("bmVlZGxl", 6), kVersion);
		ExpectWrite("bmV4dA==", 4, {}, name);
	}
	Capture<RemoteReplaceResult> result;
	std::vector<std::size_t> progress;
	ASSERT_NE(0u, replacement.Replace(source, {}, {}, query, true, result, [&](auto n) {
		progress.push_back(n);
		if (n == 1) throw std::runtime_error("progress observer disconnected");
	}));
	const auto paths = source.paths;
	source = {};
	ASSERT_TRUE(Complete(result));
	ASSERT_TRUE(result.Get().Succeeded()) << result.Get().errorCode;
	EXPECT_EQ((std::vector<std::size_t>{1, 2}), progress);
	EXPECT_EQ(3u, result.Get().replaced);
	ASSERT_EQ(paths.size(), result.Get().Completed().size());
	for (std::size_t i = 0; i < paths.size(); ++i) {
		const auto& receipt = result.Get().Completed()[i];
		EXPECT_EQ(paths[i], receipt.Path());
		EXPECT_TRUE(receipt.Version().Matches(session.Snapshot(), receipt.Path()));
		EXPECT_EQ(1u, receipt.Replaced());
	}
	EXPECT_FALSE(replacement.Busy());
}

TEST_F(RemoteReplaceTest, BatchStopsAtConflictOrUnknownAndKeepsTheConfirmedPrefix)
{
	ASSERT_TRUE(Search(false, true));
	for (bool lost : {false, true}) {
		script->Expect("read", Content("bmVlZGxl", 6), kVersion);
		ExpectWrite("bmV4dA==", 4);
		if (lost) {
			script->Expect("read", Content("bmVlZGxl", 6), kVersion);
			ExpectWrite("bmV4dA==", 4, "outcome_unknown", "hello.txt");
		} else {
			script->Expect("read", "{}", kVersion, "conflict");
		}
		Capture<RemoteReplaceResult> result;
		ASSERT_NE(0u, replacement.Replace(source, {}, {}, query, true, result));
		ASSERT_TRUE(Complete(result));
		ASSERT_EQ(1u, result.calls->size());
		EXPECT_EQ(lost ? L"outcome_unknown" : L"conflict", result.Get().errorCode);
		ASSERT_EQ(1u, result.Get().Completed().size());
		EXPECT_EQ(1u, result.Get().replaced);
		EXPECT_EQ(L"src/Hello.txt", result.Get().Completed().front().Path());
		EXPECT_EQ(L"src/hello.txt", result.Get().path);
		EXPECT_FALSE(replacement.Busy());
	}
}

TEST_F(RemoteReplaceTest, CancelDuringBatchProgressNeverUploadsNoOpOrLaterFiles)
{
	ASSERT_TRUE(Search(false, true));
	query.replaceText = L"NeEdLe";
	query.preserveCase = true;
	script->Expect("read", Content("bmVlZGxl", 6), kVersion);
	script->Expect("read", Content("bmVlZGxl", 6), kVersion);
	script->Expect("stat", Entry("last"));
	Capture<RemoteReplaceResult> result;
	RemoteReplace::Id id{};
	id = replacement.Replace(source, {}, {}, query, true, result, [&](auto count) {
		EXPECT_EQ(1u, count);
		EXPECT_TRUE(replacement.Cancel(id));
	});
	ASSERT_NE(0u, id);
	ASSERT_TRUE(Complete(result));
	Capture<RemoteMetadata> barrier;
	ASSERT_NE(0u, files.Stat(L"last", barrier));
	ASSERT_TRUE(Complete(barrier));
	EXPECT_EQ(1u, result.calls->size());
	EXPECT_EQ(L"cancelled", result.Get().errorCode);
	ASSERT_EQ(1u, result.Get().Completed().size());
	EXPECT_EQ(0u, result.Get().Completed().front().Replaced());
	EXPECT_EQ(0u, result.Get().replaced);
	EXPECT_FALSE(replacement.Busy());
}

TEST_F(RemoteReplaceTest, BatchCancelDuringCommitWaitsForReceiptAndStopsBeforeNextRead)
{
	ASSERT_TRUE(Search(false, true));
	query.replaceText.clear();
	script->Expect("read", Content("bmVlZGxl", 6), kVersion);
	script->Expect("stat", Entry("first"));
	script->Expect("writeBegin", kUpload, kVersion);
	script->Expect("stat", Entry("second"));
	script->Expect("writeCommit", Entry("Hello.txt", "file", 0));
	Capture<RemoteReplaceResult> result;
	const auto id = replacement.Replace(source, {}, {}, query, true, result);
	ASSERT_NE(0u, id);
	ASSERT_NE(0u, files.Stat(L"first", [this, id, result](RemoteMetadata) {
		EXPECT_NE(0u, files.Stat(L"second", [this, id, result](RemoteMetadata) {
			EXPECT_TRUE(replacement.Cancel(id));
			EXPECT_FALSE(replacement.Cancel(id));
			EXPECT_TRUE(replacement.Busy());
			EXPECT_TRUE(result.calls->empty());
		}));
	}));
	ASSERT_TRUE(Complete(result));
	EXPECT_EQ(L"cancelled", result.Get().errorCode);
	EXPECT_EQ(L"src/hello.txt", result.Get().path);
	ASSERT_EQ(1u, result.Get().Completed().size());
	EXPECT_EQ(L"src/Hello.txt", result.Get().Completed().front().Path());
	EXPECT_EQ(1u, result.Get().replaced);
	EXPECT_FALSE(replacement.Busy());
}

TEST_F(RemoteReplaceTest, PreservesUtf16ByteOrderBomAndAstralCharacters)
{
	ASSERT_TRUE(Search(true));
	query.replaceText = L"\u8336\U0001f30f";
	{
		script->Expect("read", Content("//492ADeIABOAGUAZQBkAGwAZQANAAoAeAANAG4AZQBlAGQAbABlAAoA", 42), kVersion);
		ExpectWrite("//492ADeIAA2gzzYD98NAAoAeAANADaDPNgP3woA", 30);
		Capture<RemoteReplaceResult> result;
		ASSERT_NE(0u, replacement.Replace(source, 0, {}, query, true, result));
		ASSERT_TRUE(Complete(result));
		EXPECT_TRUE(result.Get().Succeeded()) << result.Get().errorCode;
		EXPECT_EQ(2u, result.Get().replaced);
	}
	{
		script->Expect("read", Content("/v/YPd4AACAATgBlAGUAZABsAGUADQAKAHgADQBuAGUAZQBkAGwAZQAK", 42), kVersion);
		ExpectWrite("/v/YPd4AACCDNtg83w8ADQAKAHgADYM22DzfDwAK", 30);
		Capture<RemoteReplaceResult> result;
		ASSERT_NE(0u, replacement.Replace(source, 0, {}, query, true, result));
		ASSERT_TRUE(Complete(result));
		EXPECT_TRUE(result.Get().Succeeded()) << result.Get().errorCode;
		EXPECT_EQ(2u, result.Get().replaced);
	}
}

TEST_F(RemoteReplaceTest, InvalidUtf16NeverUploadsOrSwitchesToUtf8)
{
	ASSERT_TRUE(Search());
	{
		script->Expect("read", Content("//5uAGUAZQBkAGwAZQAA", 15), kVersion);
		Capture<RemoteReplaceResult> result;
		ASSERT_NE(0u, replacement.Replace(source, 0, {}, query, true, result));
		ASSERT_TRUE(Complete(result));
		EXPECT_EQ(L"unsupported", result.Get().errorCode);
		EXPECT_TRUE(result.Get().Completed().empty());
	}
	{
		script->Expect("read", Content("/v8AbgBlAGUAZABsAGXYAA==", 16), kVersion);
		Capture<RemoteReplaceResult> result;
		ASSERT_NE(0u, replacement.Replace(source, 0, {}, query, true, result));
		ASSERT_TRUE(Complete(result));
		EXPECT_EQ(L"unsupported", result.Get().errorCode);
		EXPECT_TRUE(result.Get().Completed().empty());
	}
	{
		script->Expect("read", Content("//5uAGUAZQBkAGwAZQAAAA==", 16), kVersion);
		Capture<RemoteReplaceResult> result;
		ASSERT_NE(0u, replacement.Replace(source, 0, {}, query, true, result));
		ASSERT_TRUE(Complete(result));
		EXPECT_EQ(L"unsupported", result.Get().errorCode);
		EXPECT_TRUE(result.Get().Completed().empty());
	}
}

class RemoteWordTest : public RemoteReplaceTest, public ::window::EditorTestSuite {
protected:
	void SetUp() override { ASSERT_NO_FATAL_FAILURE(SetUpEditor()); }
	void TearDown() override {
		RemoteReplaceTest::TearDown();
		TearDownEditor();
	}
};

TEST_F(RemoteWordTest, NativeWordCandidatesUseTheOriginalCaseAndDiscardPartialIdentifiers)
{
	ASSERT_TRUE(Connect());
	const auto hit = [](const std::string& name, const std::string& preview) {
		return R"({"path":"src/)" + name + R"(","length":6,"column":1,"line":1,"previewOffset":0,)"
			R"("preview":")" + preview + R"(","version":")" + kVersion + R"("})";
	};
	script->Expect("search", R"({"matches":[)" + hit("Other.txt", "NEEDLE_in_word") + "," +
		hit("Hello.txt", "NEEDLE!") + R"(],"truncated":false,"skipped":0})", R"("words":["needle","second"])");
	using Value = platform::serialization::JsoncValue;
	auto unexpected = [](RemoteReply) { ADD_FAILURE() << "invalid array reached transport"; };
	const Value tooLong(std::wstring(129, L'x'));
	const Value number(std::int64_t{1});
	for (const auto& inputs : {Value::Array{}, Value::Array{tooLong}, Value::Array{number},
		Value::Array(129, Value(std::wstring(L"x")))}) {
		EXPECT_FALSE(session.Send(L"search", {{L"words", Value(inputs)}}, unexpected));
	}
	EXPECT_FALSE(session.Send(L"search", {{L"paths", Value(Value::Array{tooLong})}}, unexpected));
	query.text = L"needle second";
	query.wholeWord = true;
	Capture<RemoteSearchResults> found;
	const auto id = development.Search(query, found);
	ASSERT_TRUE(Complete(found));
	ASSERT_NE(0u, id) << found.Get().errorCode;

	ASSERT_TRUE(found.Get().Succeeded()) << found.Get().message;
	ASSERT_EQ(1u, found.Get().results.matchCount);
	ASSERT_EQ(1u, found.Get().paths.size());
	EXPECT_EQ(L"src/Hello.txt", found.Get().paths.front());
	ASSERT_EQ(1u, found.Get().versions.size());
	EXPECT_TRUE(found.Get().versions.front().Matches(session.Snapshot(), found.Get().paths.front()));
	query.preserveCase = true;
	query.replaceText = L"next";
	script->Expect("read", Content("TkVFRExFIQ==", 7), kVersion);
	ExpectWrite("TkVYVCE=", 5);
	Capture<RemoteReplaceResult> written;
	ASSERT_NE(0u, replacement.Replace(found.Get(), {}, {}, query, true, written));
	ASSERT_TRUE(Complete(written));
	EXPECT_TRUE(written.Get().Succeeded()) << written.Get().errorCode;
	EXPECT_EQ(1u, written.Get().replaced);
}

TEST_F(RemoteWordTest, PinnedBytesMustAlsoHaveWordBoundariesBeyondThePreview)
{
	ASSERT_TRUE(Search());
	query.wholeWord = true;
	script->Expect("read", Content("bmVlZGxlX3g=", 8), kVersion);
	Capture<RemoteReplaceResult> result;
	ASSERT_NE(0u, replacement.Replace(source, 0, {}, query, true, result));
	ASSERT_TRUE(Complete(result));
	EXPECT_EQ(L"conflict", result.Get().errorCode);
	EXPECT_EQ(0u, result.Get().replaced);
	source.results.files.front().matches.front().preview += L"x";
	Capture<RemoteReplaceResult> rejected;
	EXPECT_EQ(0u, replacement.Replace(source, 0, {}, query, true, rejected));
	EXPECT_EQ(L"conflict", rejected.Get().errorCode);
}

TEST_F(RemoteReplaceTest, IndividualMatchLeavesOtherOccurrencesAndTheirCaseUntouched)
{
	ASSERT_TRUE(Search(true));
	query.replaceText = L"\u8336";
	script->Expect("read", Content("77u/8J+YgCBOZWVkbGUNCngNbmVlZGxlCg==", 25), kVersion);
	ExpectWrite("77u/8J+YgCBOZWVkbGUNCngN6Iy2Cg==", 22);
	Capture<RemoteReplaceResult> result;
	ASSERT_NE(0u, replacement.Replace(source, 0, 1, query, true, result));
	ASSERT_TRUE(Complete(result));
	ASSERT_TRUE(result.Get().Succeeded());
	EXPECT_EQ(1u, result.Get().replaced);
}

TEST_F(RemoteReplaceTest, IdenticalBytesSkipUploadAndEmptyReplacementKeepsBom)
{
	ASSERT_TRUE(Search());
	query.replaceText = query.text;
	script->Expect("read", Content("bmVlZGxl", 6), kVersion);
	Capture<RemoteReplaceResult> unchanged;
	ASSERT_NE(0u, replacement.Replace(source, 0, 0, query, true, unchanged));
	ASSERT_TRUE(Complete(unchanged));
	EXPECT_TRUE(unchanged.Get().Succeeded());
	EXPECT_EQ(0u, unchanged.Get().replaced);
	query.replaceText.clear();
	script->Expect("read", Content("77u/bmVlZGxl", 9), kVersion);
	ExpectWrite("77u/", 3);
	Capture<RemoteReplaceResult> remove;
	ASSERT_NE(0u, replacement.Replace(source, 0, 0, query, true, remove));
	ASSERT_TRUE(Complete(remove));
	EXPECT_TRUE(remove.Get().Succeeded());
}

TEST_F(RemoteReplaceTest, RejectsMissingConsentUnsupportedModesAndInconsistentSnapshotsBeforeRead)
{
	ASSERT_TRUE(Search());
	const auto reject = [&](const RemoteSearchResults& input, const SearchQuery& request,
		bool consent, const wchar_t* code) {
		Capture<RemoteReplaceResult> result;
		EXPECT_EQ(0u, replacement.Replace(input, 0, {}, request, consent, result));
		ASSERT_EQ(1u, result.calls->size());
		EXPECT_EQ(code, result.Get().errorCode);
		EXPECT_FALSE(replacement.Busy());
	};
	reject(source, query, false, L"consent_required");
	auto request = query;
	request.useRegex = true;
	reject(source, request, true, L"unsupported");
	request = query;
	request.wholeWord = true;
	reject(source, request, true, L"unsupported"); // uninitialized editor profile
	request = query;
	request.replaceText = L"first\nsecond";
	reject(source, request, true, L"invalid_params");
	request.replaceText.assign(4097, L'x');
	reject(source, request, true, L"invalid_params");
	auto input = source;
	input.results.completion = workbench::search::ESearchCompletion::LimitHit;
	reject(input, query, true, L"incomplete_results");
	input = source;
	input.versions.clear();
	reject(input, query, true, L"invalid_response");
	input = source;
	input.paths.front() = L"src/hello.txt";
	reject(input, query, true, L"stale_version");
	input = source;
	input.results.files.front().fullPath = L"file:///C:/unrelated";
	reject(input, query, true, L"invalid_response");
	input = source;
	input.results.files.front().matches.push_back(source.results.files.front().matches.front());
	++input.results.matchCount;
	reject(input, query, true, L"invalid_response");
	input = source;
	input.results.files.front().matches.front().preview = L"bogus!";
	reject(input, query, true, L"conflict");
	Capture<RemoteReplaceResult> missing;
	EXPECT_EQ(0u, replacement.Replace(source, 0, 1, query, true, missing));
	EXPECT_EQ(L"invalid_response", missing.Get().errorCode);
}

TEST_F(RemoteReplaceTest, InvalidBytesWrongRangesAndChangedVersionNeverUpload)
{
	ASSERT_TRUE(Search());
	const auto reject = [&](std::string content, const wchar_t* code) {
		script->Expect("read", std::move(content), kVersion);
		Capture<RemoteReplaceResult> result;
		ASSERT_NE(0u, replacement.Replace(source, 0, {}, query, true, result));
		ASSERT_TRUE(Complete(result));
		EXPECT_EQ(code, result.Get().errorCode);
		EXPECT_EQ(0u, result.Get().replaced);
	};
	reject(Content("/w==", 1), L"unsupported");
	reject(Content("bmVlZGxlAA==", 7), L"unsupported");
	reject(Content("eG5lZWRsZQ==", 7), L"conflict");
	reject(Content("bmVlZGxl", 6, 0, std::string(64, 'b')), L"conflict");
	reject(Content("", (2 << 20) + 1), L"too_large");
	source.results.files.front().matches.front().line = 2;
	reject(Content("bmVlZGxl", 6), L"conflict");
}

TEST_F(RemoteReplaceTest, OverlapRejectedAndCancellationIsTerminalBeforeWrite)
{
	ASSERT_TRUE(Search());
	script->Expect("read", Content("bmVlZGxl", 6), kVersion);
	script->Expect("stat", Entry("other"));
	Capture<RemoteReplaceResult> result, overlap;
	const auto id = replacement.Replace(source, 0, {}, query, true, result);
	ASSERT_NE(0u, id);
	EXPECT_EQ(0u, replacement.Replace(source, 0, {}, query, true, overlap));
	EXPECT_EQ(L"busy", overlap.Get().errorCode);
	EXPECT_TRUE(replacement.Cancel(id));
	EXPECT_FALSE(replacement.Cancel(id));
	EXPECT_EQ(L"cancelled", result.Get().errorCode);
	Capture<RemoteMetadata> barrier;
	ASSERT_NE(0u, files.Stat(L"other", barrier));
	ASSERT_TRUE(Complete(barrier));
	EXPECT_EQ(1u, result.calls->size());
	EXPECT_FALSE(replacement.Busy());
}

TEST_F(RemoteReplaceTest, CancellationAfterPinnedReadWaitsForStagingCleanup)
{
	ASSERT_TRUE(Search());
	script->Expect("read", Content("bmVlZGxl", 6), kVersion);
	script->Expect("stat", Entry("other"));
	script->Expect("writeBegin", kUpload, kVersion);
	script->Expect("writeAbort", "{}", std::string(64, 'c'));
	Capture<RemoteReplaceResult> result;
	const auto id = replacement.Replace(source, 0, {}, query, true, result);
	ASSERT_NE(0u, id);
	// FIFO replies place this callback after read and before writeBegin.
	ASSERT_NE(0u, files.Stat(L"other", [this, id, result](RemoteMetadata) {
		EXPECT_TRUE(replacement.Cancel(id));
		EXPECT_TRUE(replacement.Busy());
		EXPECT_TRUE(result.calls->empty());
	}));
	ASSERT_TRUE(Complete(result));
	EXPECT_EQ(L"cancelled", result.Get().errorCode);
	EXPECT_FALSE(replacement.Busy());
}

TEST_F(RemoteReplaceTest, ShutdownAfterCommitSubmissionReportsOriginalScopeExactlyOnce)
{
	ASSERT_TRUE(Search());
	query.replaceText.clear();
	script->Expect("read", Content("bmVlZGxl", 6), kVersion);
	script->Expect("stat", Entry("first"));
	script->Expect("writeBegin", kUpload, kVersion);
	script->Expect("stat", Entry("second"));
	script->Expect("writeCommit", Entry("Hello.txt", "file", 0));
	script->Expect("stat", Entry("last"));
	Capture<RemoteReplaceResult> result;
	Capture<RemoteMetadata> last;
	const auto id = replacement.Replace(source, 0, {}, query, true, result);
	ASSERT_NE(0u, id);
	// Each marker is queued before the next upload reply can be delivered.
	// The second one sees a submitted, non-cancellable zero-byte commit.
	ASSERT_NE(0u, files.Stat(L"first", [this, id, last](RemoteMetadata) {
		EXPECT_NE(0u, files.Stat(L"second", [this, id, last](RemoteMetadata) {
			EXPECT_FALSE(replacement.Cancel(id));
			replacement.Shutdown();
			EXPECT_NE(0u, files.Stat(L"last", last));
		}));
	}));
	ASSERT_TRUE(Complete(last));
	ASSERT_EQ(1u, result.calls->size());
	EXPECT_TRUE(result.Get().OutcomeUnknown());
	EXPECT_EQ(source.epoch, result.Get().epoch);
	EXPECT_EQ(L"Test-Distro", result.Get().scope.target);
	EXPECT_EQ(L"src/Hello.txt", result.Get().path);
	EXPECT_FALSE(replacement.Busy());
}

TEST_F(RemoteReplaceTest, SameTokenAfterUnknownOutcomeOnlyReconcilesAndNeverReplays)
{
	ASSERT_TRUE(Search());
	script->Expect("read", Content("bmVlZGxl", 6), kVersion);
	ExpectWrite("bmV4dA==", 4, "outcome_unknown");
	Capture<RemoteReplaceResult> uncertain;
	ASSERT_NE(0u, replacement.Replace(source, 0, {}, query, true, uncertain));
	ASSERT_TRUE(Complete(uncertain));
	EXPECT_TRUE(uncertain.Get().OutcomeUnknown());
	EXPECT_EQ(0u, uncertain.Get().replaced);
	script->Expect("read", Content("bmVlZGxl", 6), kVersion);
	Capture<RemoteReplaceResult> inspected;
	ASSERT_NE(0u, replacement.Replace(source, 0, {}, query, true, inspected));
	ASSERT_TRUE(Complete(inspected));
	EXPECT_EQ(L"reconciliation_required", inspected.Get().errorCode);
}

TEST_F(RemoteReplaceTest, LostAckKeepsOriginalScopeAndReconnectInvalidatesRows)
{
	ASSERT_TRUE(Search());
	script->Expect("read", Content("bmVlZGxl", 6), kVersion);
	ExpectWrite("bmV4dA==", 4, "lost_ack");
	Capture<RemoteReplaceResult> lost;
	ASSERT_NE(0u, replacement.Replace(source, 0, {}, query, true, lost));
	ASSERT_TRUE(Complete(lost));
	EXPECT_TRUE(lost.Get().OutcomeUnknown());
	EXPECT_EQ(source.epoch, lost.Get().epoch);
	EXPECT_EQ(L"/work", lost.Get().scope.workspace);
	EXPECT_EQ(L"src/Hello.txt", lost.Get().path);
	ASSERT_TRUE(Connect());
	Capture<RemoteReplaceResult> stale;
	EXPECT_EQ(0u, replacement.Replace(source, 0, {}, query, true, stale));
	EXPECT_EQ(L"stale_version", stale.Get().errorCode);
	EXPECT_EQ(1u, lost.calls->size());
}

} // namespace
