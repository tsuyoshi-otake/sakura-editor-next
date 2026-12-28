/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include "tex/TexDocument.h"
#include "../remote/RemoteLiveFixture.h"
#include "remote/files/RemoteFiles.h"

#include <gtest/gtest.h>
#include <wincrypt.h>
#include <algorithm>
#include <array>

namespace {

TEST(TexDocument, MapsOnlyTeXFileNamesAndPreservesLinuxCase)
{
	EXPECT_EQ(L"docs/Math \u540d.pdf", tex::PdfName(L"docs/Math \u540d.TeX"));
	EXPECT_EQ(L"C:\\Work\\a.b.pdf", tex::PdfName(L"C:\\Work\\a.b.ltx"));
	EXPECT_EQ(L"root.pdf", tex::PdfName(L"root.latex"));
	for (const auto* path : { L".tex", L"docs/.tex", L"doc", L"doc.tex.log", L"note.md" })
		EXPECT_TRUE(tex::PdfName(path).empty());
	EXPECT_EQ(tex::Status::InvalidSource, tex::LoadLocal(L"remote/doc.tex", true, nullptr).status);
	EXPECT_EQ(tex::Status::InvalidSource,
		tex::LoadLocal(L"vscode-remote://host/path/test.tex", false, nullptr).status);
}

TEST(TexDocument, InvalidPdfAndPreCancelledWorkReturnNoContent)
{
	const std::array<std::uint8_t, 6> invalid{ '%', 'P', 'D', 'F', '-', 'X' };
	const auto page = tex::RenderPage(invalid, 0, nullptr);
	EXPECT_NE(tex::Status::Ready, page.status);
	EXPECT_TRUE(page.bgra.empty());
	const auto stop = ::CreateEventW(nullptr, TRUE, TRUE, nullptr);
	ASSERT_NE(nullptr, stop);
	EXPECT_EQ(tex::Status::Cancelled, tex::LoadLocal(L"C:\\src\\main.tex", true, stop).status);
#ifdef _MSC_VER
	EXPECT_EQ(tex::Status::Cancelled, tex::RenderPage(invalid, 0, stop).status);
#endif
	::CloseHandle(stop);
}

TEST(TexDocumentLive, BuildsAndNavigatesWithoutOverwritingAdjacentPdfOrReusingItOnFailure)
{
	std::array<wchar_t, MAX_PATH> folder{};
	const auto length = ::GetEnvironmentVariableW(L"SAKURA_TEX_TEST_FOLDER", folder.data(), MAX_PATH);
	if (!length || length >= MAX_PATH) GTEST_SKIP() << "Opt in with the disposable TeX sample folder";
	const auto path = std::wstring(folder.data()) + L"\\Example \u540d.tex";
	const auto invalid = std::wstring(folder.data()) + L"\\invalid.tex";
	auto previous = tex::LoadLocal(path, false, nullptr);
	ASSERT_EQ(tex::Status::Ready, previous.status);
	const auto built = tex::LoadLocal(path, true, nullptr);
	ASSERT_EQ(tex::Status::Ready, built.status) << built.detail;
	EXPECT_NE(previous.bytes, built.bytes);
	EXPECT_EQ(previous.bytes, tex::LoadLocal(path, false, nullptr).bytes);
	const auto first = tex::RenderPage(built.bytes, 0, nullptr);
#if defined(_MSC_VER) && __has_include(<winrt/Windows.Data.Pdf.h>)
	ASSERT_EQ(tex::Status::Ready, first.status);
	ASSERT_EQ(2u, first.count);
	ASSERT_EQ(4ULL * first.width * first.height, first.bgra.size());
	EXPECT_TRUE(std::ranges::any_of(first.bgra, [](auto value) { return value < 128; }));
	const auto second = tex::RenderPage(built.bytes, 1, nullptr);
	ASSERT_EQ(tex::Status::Ready, second.status);
	EXPECT_EQ(1u, second.number);
	EXPECT_NE(first.bgra, second.bgra);
	EXPECT_EQ(tex::Status::PdfInvalid, tex::RenderPage(built.bytes, 2, nullptr).status);
#else
	// Compilation and preservation are also supported without the WinRT SDK.
	// The native preview must report its unavailability without exposing pixels.
	EXPECT_EQ(tex::Status::RendererUnavailable, first.status);
	EXPECT_TRUE(first.bgra.empty());
	EXPECT_EQ(tex::Status::RendererUnavailable, tex::RenderPage(built.bytes, 1, nullptr).status);
#endif
	const auto failure = tex::LoadLocal(invalid, true, nullptr);
	EXPECT_EQ(tex::Status::BuildFailed, failure.status);
	EXPECT_TRUE(failure.bytes.empty());
	EXPECT_FALSE(failure.detail.empty());
}

// seed_tex in tools/new-remote-development-fixture.py produces a fixed
// document. Verify the bytes before decoding either page on the test host.
void CheckFixturePages(const std::vector<std::uint8_t>& bytes)
{
	constexpr std::array<std::uint8_t, 32> expected{
		0xf5, 0x3e, 0x2c, 0x3f, 0x12, 0xb2, 0xb8, 0xd8,
		0x18, 0xdd, 0xd4, 0xdc, 0x68, 0xa7, 0xe8, 0x21,
		0x10, 0x7a, 0x38, 0x34, 0x33, 0x6a, 0x83, 0x60,
		0x5a, 0x86, 0xb5, 0xee, 0x11, 0xaa, 0x74, 0xa3,
	};
	std::array<std::uint8_t, 32> digest{};
	DWORD size = static_cast<DWORD>(digest.size());
	ASSERT_TRUE(::CryptHashCertificate2(L"SHA256", 0, nullptr, bytes.data(),
		static_cast<DWORD>(bytes.size()), digest.data(), &size));
	ASSERT_EQ(expected.size(), size);
	ASSERT_EQ(expected, digest);
	for (unsigned number : {0u, 1u}) {
		SCOPED_TRACE(number);
		const auto page = tex::RenderPage(bytes, number, nullptr);
		ASSERT_EQ(tex::Status::Ready, page.status);
		ASSERT_EQ(2u, page.count);
		EXPECT_EQ(number, page.number);
		ASSERT_GE(page.height, 2u);
		ASSERT_EQ(2u * page.height, page.width);
		ASSERT_EQ(4ULL * page.width * page.height, page.bgra.size());
		const auto center = static_cast<std::size_t>(page.height / 2) * page.width;
		// The rectangle on page one is on the left, page two on the right.
		EXPECT_EQ(number == 0, page.bgra[4 * (center + page.width / 4)] < 128);
		EXPECT_EQ(number == 1, page.bgra[4 * (center + 3 * page.width / 4)] < 128);
	}
	EXPECT_EQ(tex::Status::PdfInvalid, tex::RenderPage(bytes, 2, nullptr).status);
}

void ReadRemotePdf(remote::RemoteKind kind)
{
	using namespace remote;
	using namespace remote::test;
	using namespace std::chrono_literals;
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_EDIT_FOLDER");
	const auto local = FixtureVariable(L"SAKURA_TEX_TEST_FOLDER");
	const bool ssh = kind == RemoteKind::Ssh;
	const auto config = ssh ? FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG") : std::wstring{};
	const auto target = FixtureVariable(ssh ? L"SAKURA_REMOTE_TEST_SSH_HOST" : L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	const auto fixture = FixtureVariable(L"SAKURA_REMOTE_TEX_FIXTURE");
	const bool generated = fixture == L"generated";
	if ((!generated && (fixture != L"1" || local.empty())) || target.empty()
		|| !folder.ends_with(L"/senext-edit-fixture") || (ssh && config.empty()))
		GTEST_SKIP() << "Set up the disposable Linux PDF fixture";
	tex::Pdf expected;
	if (!generated) {
		expected = tex::LoadLocal(local + L"\\Example \u540d.tex", false, nullptr);
		ASSERT_EQ(tex::Status::Ready, expected.status);
	}
	RemoteSession session([config] { return config.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(config); });
	ASSERT_TRUE(session.Connect({ kind, target, folder }));
	ASSERT_TRUE(Until(session, [&] {
		return session.IsConnected() || session.Snapshot().state == RemoteSessionState::Failed;
	}, 35s));
	ASSERT_TRUE(session.IsConnected()) << session.Snapshot().errorCode;
	RemoteFiles files(session);
	const auto read = [&](std::wstring_view name, bool present) {
		const auto path = tex::PdfName(name);
		auto reply = std::make_shared<std::optional<RemoteContent>>();
		files.Read(path, std::nullopt, tex::kMaximumPdfBytes, [reply](auto value) { *reply = std::move(value); });
		ASSERT_TRUE(Until(session, [&] { return reply->has_value(); }, 15s));
		const auto& result = reply->value();
		ASSERT_EQ(present, result.Succeeded()) << result.errorCode;
		if (!present) {
			EXPECT_TRUE(result.bytes.empty());
			return;
		}
		EXPECT_TRUE(result.version.Matches(session.Snapshot(), path));
		if (generated) {
			ASSERT_NO_FATAL_FAILURE(CheckFixturePages(result.bytes));
			return;
		}
		ASSERT_EQ(expected.bytes, result.bytes);
		const auto page = tex::RenderPage(result.bytes, 0, nullptr);
		ASSERT_EQ(tex::Status::Ready, page.status);
		EXPECT_EQ(1u, page.count);
		EXPECT_FALSE(page.bgra.empty());
	};
	read(generated ? L"tex/Preview \u540d.tex" : L"tex/Example \u540d.tex", true);
	read(generated ? L"tex/preview \u540d.tex" : L"tex/example \u540d.tex", false);
	read(L"tex/outside.tex", false);
	files.Shutdown();
	session.Disconnect();
	EXPECT_TRUE(WaitState(session, RemoteSessionState::Disconnected));
}

TEST(RemoteTexLiveTest, Wsl) { ReadRemotePdf(remote::RemoteKind::Wsl); }
TEST(RemoteTexLiveTest, Ssh) { ReadRemotePdf(remote::RemoteKind::Ssh); }
} // namespace
