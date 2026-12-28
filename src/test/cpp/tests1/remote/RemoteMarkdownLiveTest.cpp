/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include "RemoteLiveFixture.h"
#include "markdown/MarkdownParser.h"
#include "markdown/MarkdownRemoteImageFetcher.h"
#include "remote/identity/RemoteIdentity.h"
#include "remote/presentation/RemoteMarkdownImages.h"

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
	options.BindRemoteDocument(L"markdown/Readme.md");
	const auto uri = RemoteFileUri(session.Snapshot().options, *options.RemoteDocumentPath());
	ASSERT_TRUE(uri);
	const auto source = uri->ToString();
	EXPECT_FALSE(images.Begin(L"vscode-remote://other/markdown/Readme.md"));
	const auto reader = images.Begin(source);
	ASSERT_TRUE(reader);
	const auto bytes = read(*options.RemoteDocumentPath());
	const auto doc = markdown::ParseMarkdown(std::wstring(bytes.begin(), bytes.end()), options);
	ASSERT_EQ(6u, doc.Blocks().size());
	const auto& formula = doc.Blocks()[4];
	const auto isMath = [](const auto& span) { return span.Kind() == markdown::InlineKind::Math; };
	ASSERT_EQ(1, std::ranges::count_if(formula.InlineSpans(), isMath));
	const auto span = std::ranges::find_if(formula.InlineSpans(), isMath);
	EXPECT_EQ(L"E=mc^2", formula.Text().substr(span->Start(), span->Length()));
	EXPECT_NE(formula.Text().npos, formula.Text().find(L"$plain$"));
	EXPECT_EQ(markdown::BlockKind::Math, doc.Blocks()[5].Kind());
	EXPECT_EQ(L"\\frac{1}{2}", doc.Blocks()[5].Text());
	ASSERT_EQ(1u, doc.Blocks()[1].InlineSpans().size());
	const auto& link = doc.Blocks()[1].InlineSpans().front().Resource();
	ASSERT_TRUE(link);
	EXPECT_EQ(markdown::ResourceDisposition::ResolvedWorkspace, link->Disposition());
	EXPECT_EQ(L"markdown/Next \u540d.md", link->ResolvedPath());
	EXPECT_EQ("# Linked document\n", read(link->ResolvedPath()));
	ASSERT_EQ(2u, doc.Blocks()[2].Images().size());
	ASSERT_EQ(1u, doc.Blocks()[3].Images().size());
	const auto fetch = [&](const markdown::ImageNode& image, const char* color) {
		ASSERT_EQ(markdown::ResourceDisposition::ResolvedWorkspace, image.Source().Disposition());
		const auto& path = image.Source().ResolvedPath();
		auto result = std::async(std::launch::async, [reader, path] { return reader->Fetch(path, nullptr); });
		ASSERT_TRUE(Until(session, [&] {
			images.Poll(source);
			return result.wait_for(0s) == std::future_status::ready;
		}, 17s));
		const auto fetched = result.get();
		if (!color) {
			EXPECT_EQ(markdown::ERemoteImageFetchOutcome::RequestFailed, fetched.Outcome());
			EXPECT_FALSE(fetched.Bytes());
			return;
		}
		ASSERT_TRUE(fetched);
		EXPECT_EQ(L"image/svg+xml", fetched.MediaType());
		const std::string actual(fetched.Bytes()->begin(), fetched.Bytes()->end());
		EXPECT_EQ(read(path), actual);
		EXPECT_NE(actual.npos, actual.find(color));
	};
	fetch(doc.Blocks()[2].Images()[0], "#e31455");
	fetch(doc.Blocks()[2].Images()[1], "#007ec6");
	const auto stat = std::make_shared<std::optional<RemoteMetadata>>();
	files.Stat(L"markdown/escape.svg", [stat](auto result) { *stat = std::move(result); });
	ASSERT_TRUE(Until(session, [&] { return stat->has_value(); }, 10s));
	ASSERT_TRUE((*stat)->Succeeded()) << (*stat)->errorCode;
	ASSERT_EQ(L"symlink", (*stat)->entry.type);
	fetch(doc.Blocks()[3].Images()[0], nullptr);

	// Retiring a render must release a waiting thread even when the UI has
	// not started a read. A previous URI/epoch can never be rebound.
	const auto waiting = [](const auto& render) {
		return std::async(std::launch::async, [render] { return render->Fetch(L"markdown/Badge.svg", nullptr); });
	};
	auto first = waiting(reader);
	const auto current = images.Begin(source);
	ASSERT_TRUE(current);
	ASSERT_EQ(std::future_status::ready, first.wait_for(2s));
	EXPECT_EQ(markdown::ERemoteImageFetchOutcome::Cancelled, first.get().Outcome());
	EXPECT_TRUE(images.Matches(source));
	auto second = waiting(current);
	session.Disconnect();
	images.Poll(source);
	ASSERT_EQ(std::future_status::ready, second.wait_for(2s));
	EXPECT_EQ(markdown::ERemoteImageFetchOutcome::Cancelled, second.get().Outcome());
	EXPECT_FALSE(images.Matches(source));
	EXPECT_FALSE(images.Begin(source));
	ASSERT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
}

TEST(RemoteMarkdownLiveTest, Wsl) { LiveMarkdown(RemoteKind::Wsl); }
TEST(RemoteMarkdownLiveTest, Ssh) { LiveMarkdown(RemoteKind::Ssh); }

} // namespace
