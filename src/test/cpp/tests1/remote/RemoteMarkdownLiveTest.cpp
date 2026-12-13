/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include "RemoteLiveFixture.h"
#include "markdown/MarkdownParser.h"
#include "markdown/MarkdownRemoteImageFetcher.h"
#include "remote/identity/RemoteIdentity.h"
#include "remote/window/RemoteMarkdownImages.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <future>

namespace {

using namespace remote;
using namespace remote::test;
using namespace std::chrono_literals;

void LiveMarkdown(RemoteKind kind)
{
	const bool ssh = kind == RemoteKind::Ssh;
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_EDIT_FOLDER");
	const auto config = ssh ? FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG") : std::wstring();
	const auto target = FixtureVariable(ssh ? L"SAKURA_REMOTE_TEST_SSH_HOST" : L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	if (target.empty() || !folder.ends_with(L"/senext-edit-fixture") || (ssh && config.empty()))
		GTEST_SKIP() << "Explicit disposable remote Markdown fixture required";
	RemoteSession session([config] { return config.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(config); });
	ASSERT_TRUE(session.Connect({ kind, target, folder }));
	ASSERT_TRUE(Until(session, [&] {
		return session.IsConnected() || session.Snapshot().state == RemoteSessionState::Failed;
	}, 35s));
	ASSERT_TRUE(session.IsConnected()) << session.Snapshot().errorCode;
	RemoteFiles files(session);
	RemoteMarkdownImages images(session, files);

	const auto read = [&](const std::wstring& path) {
		auto value = std::make_shared<std::optional<RemoteContent>>();
		files.Read(path, std::nullopt, 4096, [value](auto result) { *value = std::move(result); });
		if (!Until(session, [&] { return value->has_value(); }, 10s)) {
			ADD_FAILURE() << "Timed out reading Markdown fixture";
			return std::string();
		}
		EXPECT_TRUE((*value)->Succeeded()) << (*value)->errorCode;
		return std::string((*value)->bytes.begin(), (*value)->bytes.end());
	};
	markdown::ParseOptions options;
	options.remoteDocumentPath = L"markdown/Readme.md";
	const auto uri = RemoteFileUri(session.Snapshot().options, *options.remoteDocumentPath);
	ASSERT_TRUE(uri);
	const auto source = uri->ToString();
	EXPECT_FALSE(images.Begin(L"vscode-remote://other/markdown/Readme.md"));
	const auto reader = images.Begin(source);
	ASSERT_TRUE(reader);
	const auto bytes = read(*options.remoteDocumentPath);
	const auto doc = markdown::ParseMarkdown(std::wstring(bytes.begin(), bytes.end()), options);
	ASSERT_EQ(6u, doc.blocks.size());
	const auto& formula = doc.blocks[4];
	const auto isMath = [](const auto& span) { return span.kind == markdown::InlineKind::Math; };
	ASSERT_EQ(1, std::ranges::count_if(formula.inlineSpans, isMath));
	const auto span = std::ranges::find_if(formula.inlineSpans, isMath);
	EXPECT_EQ(L"E=mc^2", formula.text.substr(span->start, span->length));
	EXPECT_NE(formula.text.npos, formula.text.find(L"$plain$"));
	EXPECT_EQ(markdown::BlockKind::Math, doc.blocks[5].kind);
	EXPECT_EQ(L"\\frac{1}{2}", doc.blocks[5].text);
	ASSERT_EQ(1u, doc.blocks[1].inlineSpans.size());
	const auto& link = doc.blocks[1].inlineSpans.front().resource;
	ASSERT_TRUE(link);
	EXPECT_EQ(markdown::ResourceDisposition::ResolvedWorkspace, link->disposition);
	EXPECT_EQ(L"markdown/Next \u540d.md", link->resolvedPath);
	EXPECT_EQ("# Linked document\n", read(link->resolvedPath));
	ASSERT_EQ(2u, doc.blocks[2].images.size());
	ASSERT_EQ(1u, doc.blocks[3].images.size());
	const auto fetch = [&](const markdown::ImageNode& image, const char* color) {
		ASSERT_EQ(markdown::ResourceDisposition::ResolvedWorkspace, image.source.disposition);
		const auto& path = image.source.resolvedPath;
		auto result = std::async(std::launch::async, [reader, path] { return reader->Fetch(path, nullptr); });
		ASSERT_TRUE(Until(session, [&] {
			images.Poll(source);
			return result.wait_for(0s) == std::future_status::ready;
		}, 17s));
		const auto fetched = result.get();
		if (!color) {
			EXPECT_EQ(markdown::ERemoteImageFetchOutcome::RequestFailed, fetched.outcome);
			EXPECT_FALSE(fetched.bytes);
			return;
		}
		ASSERT_TRUE(fetched);
		EXPECT_EQ(L"image/svg+xml", fetched.mediaType);
		const std::string actual(fetched.bytes->begin(), fetched.bytes->end());
		EXPECT_EQ(read(path), actual);
		EXPECT_NE(actual.npos, actual.find(color));
	};
	fetch(doc.blocks[2].images[0], "#e31455");
	fetch(doc.blocks[2].images[1], "#007ec6");
	const auto stat = std::make_shared<std::optional<RemoteMetadata>>();
	files.Stat(L"markdown/escape.svg", [stat](auto result) { *stat = std::move(result); });
	ASSERT_TRUE(Until(session, [&] { return stat->has_value(); }, 10s));
	ASSERT_TRUE((*stat)->Succeeded()) << (*stat)->errorCode;
	ASSERT_EQ(L"symlink", (*stat)->entry.type);
	fetch(doc.blocks[3].images[0], nullptr);

	// Retiring a render must release a waiting thread even when the UI has
	// not started a read. A previous URI/epoch can never be rebound.
	const auto waiting = [](const auto& render) {
		return std::async(std::launch::async, [render] { return render->Fetch(L"markdown/Badge.svg", nullptr); });
	};
	auto first = waiting(reader);
	const auto current = images.Begin(source);
	ASSERT_TRUE(current);
	ASSERT_EQ(std::future_status::ready, first.wait_for(2s));
	EXPECT_EQ(markdown::ERemoteImageFetchOutcome::Cancelled, first.get().outcome);
	EXPECT_TRUE(images.Matches(source));
	auto second = waiting(current);
	session.Disconnect();
	images.Poll(source);
	ASSERT_EQ(std::future_status::ready, second.wait_for(2s));
	EXPECT_EQ(markdown::ERemoteImageFetchOutcome::Cancelled, second.get().outcome);
	EXPECT_FALSE(images.Matches(source));
	EXPECT_FALSE(images.Begin(source));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
}

TEST(RemoteMarkdownLiveTest, Wsl) { LiveMarkdown(RemoteKind::Wsl); }
TEST(RemoteMarkdownLiveTest, Ssh) { LiveMarkdown(RemoteKind::Ssh); }

} // namespace
