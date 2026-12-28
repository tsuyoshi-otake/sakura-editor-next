/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include "TestExtensionPackages.h"
#include <algorithm>
#include <iterator>
#include <gtest/gtest.h>
#include "senp/SenpRuntimeService.h"
#include "senp/SenpManagementService.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

// The exact bytes the v1 host sends; the producer side is pinned byte for byte
// by `hello_reply_is_the_exact_v1_handshake_bytes` in `sakura_senp_host/src/main.rs`.
constexpr std::string_view kHello =
	R"({"type":"hello","protocol":1,"abi":"sakura:senp/extension@1.0.0"})";
constexpr std::string_view kDecorations =
	R"({"type":"decorations","slots":[{"line":0,"visualStart":0,"visualLength":1,"depth":0}]})";

TEST(SenpRuntimeService, HelloReplyRequiresExactlyTheV1Members)
{
	using senp::detail::AcceptExtensionHello;
	EXPECT_TRUE(AcceptExtensionHello(kHello));
	// Strict JSON only: comments and trailing commas are not the protocol.
	EXPECT_FALSE(AcceptExtensionHello(
		R"({"type":"hello",/*c*/"protocol":1,"abi":"sakura:senp/extension@1.0.0"})"));
	EXPECT_FALSE(AcceptExtensionHello(
		R"({"type":"hello","protocol":1,"abi":"sakura:senp/extension@1.0.0",})"));
	// The marker text inside another member's value is not a hello reply.
	EXPECT_FALSE(AcceptExtensionHello(
		R"({"type":"error","detail":{"type":"hello","protocol":1,"abi":"sakura:senp/extension@1.0.0"}})"));
	// Exactly the three members: wrong values and extra/missing members fail.
	EXPECT_FALSE(AcceptExtensionHello(
		R"({"type":"hello","protocol":2,"abi":"sakura:senp/extension@1.0.0"})"));
	EXPECT_FALSE(AcceptExtensionHello(
		R"({"type":"hello","protocol":1,"abi":"sakura:senp/extension@1.0.0","extra":1})"));
	EXPECT_FALSE(AcceptExtensionHello(
		R"({"type":"hello","protocol":1})"));
	EXPECT_FALSE(AcceptExtensionHello(R"({"type":"hello","protocol":"1","abi":"sakura:senp/extension@1.0.0"})"));
	EXPECT_FALSE(AcceptExtensionHello(R"(["type","hello","protocol",1])"));
	EXPECT_FALSE(AcceptExtensionHello(""));
}

TEST(SenpRuntimeService, DecorationsReplyUsesStrictJson)
{
	using senp::detail::ClassifyDecorationReply;
	using senp::detail::EDecorateResult;
	std::vector<std::pair<std::uint32_t, senp::IndentDecoration>> slots;
	ASSERT_EQ(EDecorateResult::Succeeded, ClassifyDecorationReply(kDecorations, 1, slots));
	ASSERT_EQ(slots.size(), 1U);
	EXPECT_EQ(slots[0].first, 0U);
	EXPECT_EQ(slots[0].second.VisualStart(), 0U);
	EXPECT_EQ(slots[0].second.VisualLength(), 1U);
	EXPECT_EQ(slots[0].second.Depth(), 0U);
	// Strict JSON only: a trailing comma or a comment is not the protocol.
	EXPECT_EQ(EDecorateResult::Failed, ClassifyDecorationReply(
		R"({"type":"decorations","slots":[{"line":0,"visualStart":0,"visualLength":1,"depth":0},]})", 1, slots));
	EXPECT_EQ(EDecorateResult::Failed, ClassifyDecorationReply(
		R"({"type":"decorations",/*c*/"slots":[]})", 1, slots));
	// Shape checks that already held keep holding.
	EXPECT_EQ(EDecorateResult::Failed, ClassifyDecorationReply(R"({"type":"other","slots":[]})", 1, slots));
	EXPECT_EQ(EDecorateResult::Rejected, ClassifyDecorationReply(
		R"({"type":"decorations","slots":[{"line":0,"visualStart":-1,"visualLength":1,"depth":0}]})", 1, slots));
	EXPECT_EQ(EDecorateResult::Failed, ClassifyDecorationReply("", 1, slots));
}

TEST(SenpRuntimeService, DecorationsReplyMapsSlotsToBatchLines)
{
	using senp::detail::ClassifyDecorationReply;
	using senp::detail::EDecorateResult;
	std::vector<std::pair<std::uint32_t, senp::IndentDecoration>> slots;
	ASSERT_EQ(EDecorateResult::Succeeded, ClassifyDecorationReply(
		R"({"type":"decorations","slots":[{"line":0,"visualStart":0,"visualLength":1,"depth":0},{"line":1,"visualStart":4,"visualLength":2,"depth":1}]})",
		2, slots));
	ASSERT_EQ(slots.size(), 2U);
	EXPECT_EQ(slots[0].first, 0U);
	EXPECT_EQ(slots[1].first, 1U);
	EXPECT_EQ(slots[1].second.Depth(), 1U);
	// A slot index outside the request's lines array is rejected.
	EXPECT_EQ(EDecorateResult::Rejected, ClassifyDecorationReply(
		R"({"type":"decorations","slots":[{"line":2,"visualStart":0,"visualLength":1,"depth":0}]})",
		2, slots));
	EXPECT_EQ(EDecorateResult::Rejected, ClassifyDecorationReply(
		R"({"type":"decorations","slots":[{"line":-1,"visualStart":0,"visualLength":1,"depth":0}]})",
		2, slots));
}

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

template <typename Predicate>
bool WaitFor(Predicate&& condition, std::chrono::milliseconds timeout = 15s)
{
	const auto deadline = Clock::now() + timeout;
	while (Clock::now() < deadline) {
		if (condition()) return true;
		std::this_thread::sleep_for(1ms);
	}
	return condition();
}

// Test-side management authority: a scriptable extension catalog behind a
// mutex, with call counters the worker's access pattern is asserted against.
class FakeManagement final : public senp::ISenpManagementService {
public:
	void SetExtensions(std::vector<senp::ExtensionDescriptor> extensions)
	{
		std::lock_guard lock(m_catalog->mutex);
		m_catalog->snapshot = { senp::EManagementState::Ready, m_catalog->snapshot.Revision() + 1, std::move(extensions) };
	}

	// Arms a one-shot block inside Revision() so pending lines accumulate
	// while the worker is stuck; ReleaseRevision() lets it through.
	void ArmRevisionGate() { m_catalog->revisionGate.store(1); }
	void ReleaseRevision() { m_catalog->revisionGate.store(2); }

	[[nodiscard]] senp::ManagementOperationResult Start() override { return Unavailable(); }
	[[nodiscard]] senp::ManagementOperationResult InstallDeveloperPackage(
		std::wstring_view, bool) override { return Unavailable(); }
	[[nodiscard]] senp::ManagementOperationResult InstallBuiltInPackage(
		std::wstring_view) override { return Unavailable(); }
	[[nodiscard]] senp::ManagementOperationResult UninstallBuiltInPackage(
		std::wstring_view) override { return Unavailable(); }
	[[nodiscard]] senp::ManagementOperationResult SetExtensionEnabled(
		std::wstring_view, bool) override { return Unavailable(); }
	[[nodiscard]] senp::ManagementOperationResult UninstallPackage(
		std::wstring_view) override { return Unavailable(); }
	[[nodiscard]] senp::ManagementOperationResult Refresh() override { return Unavailable(); }
	void Stop() noexcept override {}
	[[nodiscard]] senp::ManagementSnapshot Snapshot() const override
	{
		++m_catalog->snapshotCalls;
		std::lock_guard lock(m_catalog->mutex);
		return m_catalog->snapshot;
	}
	[[nodiscard]] std::uint64_t Revision() const override
	{
		++m_catalog->revisionCalls;
		if (m_catalog->revisionGate.load() == 1) {
			(void)WaitFor([this] { return m_catalog->revisionGate.load() != 1; }, 30s);
		}
		std::lock_guard lock(m_catalog->mutex);
		return m_catalog->snapshot.Revision();
	}

	int SnapshotCalls() const noexcept { return m_catalog->snapshotCalls.load(); }
	int RevisionCalls() const noexcept { return m_catalog->revisionCalls.load(); }

private:
	[[nodiscard]] senp::ManagementOperationResult Unavailable() const
	{
		return { senp::EManagementOperationStatus::Unavailable, {} };
	}

	class Catalog final {
		friend class FakeManagement;
		std::mutex mutex;
		senp::ManagementSnapshot snapshot;
		std::atomic<int> revisionGate{ 0 };
		std::atomic<int> snapshotCalls{ 0 };
		std::atomic<int> revisionCalls{ 0 };
	};
	const std::unique_ptr<Catalog> m_catalog = std::make_unique<Catalog>();
};

// One scripted host instance. Counters are atomic because the worker thread
// owns the calls.
class HostScript final {
public:
	using OnOpen = std::function<bool(std::wstring_view, std::wstring_view)>;
	using OnDecorate = std::function<senp::detail::EDecorateResult(const std::vector<senp::detail::DecorateLine>&,
		std::vector<std::pair<std::uint32_t, senp::IndentDecoration>>&)>;
	//! Configure before Start. The worker owns the counters and opened identity.
	void SetOpen(OnOpen value) { onOpen = std::move(value); }
	void SetDecorate(OnDecorate value) { onDecorate = std::move(value); }
	void RefuseOpen() noexcept { openSucceeds = false; }
	[[nodiscard]] int OpenCalls() const noexcept { return openCalls.load(); }
	[[nodiscard]] int DecorateCalls() const noexcept { return decorateCalls.load(); }
	[[nodiscard]] int CloseCalls() const noexcept { return closeCalls.load(); }
	[[nodiscard]] int MaxFrameLines() const noexcept { return maxFrameLines.load(); }
	[[nodiscard]] std::wstring OpenedSha256() const {
		std::lock_guard lock(identity->mutex);
		return identity->digest;
	}
private:
	friend class FakeHost;
	class OpenedIdentity final {
		friend class FakeHost;
		friend class HostScript;
		std::mutex mutex;
		std::wstring digest;
	};
	const std::unique_ptr<OpenedIdentity> identity = std::make_unique<OpenedIdentity>();
	std::atomic<int> openCalls{ 0 };
	std::atomic<int> decorateCalls{ 0 };
	std::atomic<int> closeCalls{ 0 };
	std::atomic<int> maxFrameLines{ 0 };
	bool openSucceeds = true;
	//! Consulted before openSucceeds so a test can refuse opens by package
	//! identity regardless of which scripted host instance handles them.
	OnOpen onOpen;
	OnDecorate onDecorate;
};

class FakeHost final : public senp::detail::ISenpExtensionHost {
public:
	explicit FakeHost(std::shared_ptr<HostScript> script) : m_script(std::move(script)) {}

	[[nodiscard]] bool Open(std::wstring_view modulePath, std::wstring_view moduleSha256) override
	{
		{
			std::lock_guard lock(m_script->identity->mutex);
			m_script->identity->digest = moduleSha256;
		}
		++m_script->openCalls;
		if (m_script->onOpen) return m_script->onOpen(modulePath, moduleSha256);
		return m_script->openSucceeds;
	}
	[[nodiscard]] senp::detail::EDecorateResult Decorate(std::uint32_t,
		const std::vector<senp::detail::DecorateLine>& lines,
		std::vector<std::pair<std::uint32_t, senp::IndentDecoration>>& slots) override
	{
		++m_script->decorateCalls;
		int expected = m_script->MaxFrameLines();
		while (static_cast<int>(lines.size()) > expected
			&& !m_script->maxFrameLines.compare_exchange_weak(expected,
				static_cast<int>(lines.size()))) {
		}
		if (m_script->onDecorate) return m_script->onDecorate(lines, slots);
		std::ranges::transform(lines, std::back_inserter(slots), [](const auto& line) {
			return std::pair{ line.line, senp::IndentDecoration{ 0, 1, 0 } };
		});
		return senp::detail::EDecorateResult::Succeeded;
	}
	void Close() noexcept override { ++m_script->closeCalls; }

private:
	std::shared_ptr<HostScript> m_script;
};

// Runtime fixture: scriptable hosts in creation order, an atomic repaint
// counter, and a management authority with Ready extensions.
class RuntimeFixture final {
public:
	void Start(senp::detail::SenpRuntimeHooks::HostFactory factory = {})
	{
		if (!factory) factory = [this]() -> std::unique_ptr<senp::detail::ISenpExtensionHost> {
			// Hosts created past the scripted list share the fallback script.
			auto script = nextScript < scripts.size() ? scripts[nextScript++] : fallbackScript;
			return std::make_unique<FakeHost>(std::move(script));
		};
		senp::detail::SenpRuntimeHooks hooks{ std::move(factory),
			[this](std::uintptr_t) { ++repaints; },
			[this] { return Clock::time_point(Clock::duration(ticks.load())); } };
		service = senp::CreateWin32SenpRuntimeService(management, std::move(hooks));
		ASSERT_TRUE(service->Start());
	}
	void ScriptHosts(std::vector<std::shared_ptr<HostScript>> hosts) { scripts = std::move(hosts); }
	[[nodiscard]] const auto& Scripts() const noexcept { return scripts; }
	[[nodiscard]] const auto& Fallback() const noexcept { return fallbackScript; }
	[[nodiscard]] FakeManagement& Management() noexcept { return management; }
	[[nodiscard]] senp::ISenpRuntimeService& Service() const noexcept { return *service; }
	[[nodiscard]] int Repaints() const noexcept { return repaints.load(); }
	void Advance(std::chrono::minutes duration) noexcept {
		ticks.fetch_add(std::chrono::duration_cast<Clock::duration>(duration).count());
	}

	static senp::ExtensionDescriptor Extension(const std::wstring& id, std::wstring_view sha = {})
	{
		return senp::ExtensionDescriptor({ .id = id, .modulePath = L"C:/fake/" + id + L".wasm",
			.moduleSha256 = sha.empty() ? std::wstring(64, L'a') : std::wstring(sha),
			.enabled = true, .contributesIndentDecorations = true });
	}

	std::optional<std::vector<senp::IndentDecoration>> Request(
		std::wstring_view line, std::uint32_t tabSize = 4, std::uintptr_t repaintWindow = 0)
	{
		return service->RequestIndentDecorations(line, tabSize, repaintWindow);
	}
	std::optional<std::vector<senp::IndentDecoration>> WaitCached(
		std::wstring_view line, std::uint32_t tabSize = 4)
	{
		std::optional<std::vector<senp::IndentDecoration>> result;
		if (!WaitFor([&] {
				result = Request(line, tabSize);
				return result.has_value();
			})) return std::nullopt;
		return result;
	}

private:
	using Clock = std::chrono::steady_clock;
	FakeManagement management;
	std::vector<std::shared_ptr<HostScript>> scripts;
	const std::shared_ptr<HostScript> fallbackScript = std::make_shared<HostScript>();
	std::atomic<int> repaints{ 0 };
	// The worker reads the crash clock while the test changes it.
	std::atomic<Clock::duration::rep> ticks{};
	// Only the worker-side factory may advance the script cursor.
	std::size_t nextScript = 0;
	// Join the worker before releasing the objects captured by its hooks.
	std::unique_ptr<senp::ISenpRuntimeService> service;
};

TEST(SenpRuntimeService, FailedHostRestartsAndLineCompletesFromSurvivors)
{
	RuntimeFixture fixture;
	const auto hostA = std::make_shared<HostScript>();
	hostA->SetDecorate([](const std::vector<senp::detail::DecorateLine>&,
		std::vector<std::pair<std::uint32_t, senp::IndentDecoration>>&) {
		return senp::detail::EDecorateResult::Failed;
	});
	const auto hostB = std::make_shared<HostScript>();
	fixture.ScriptHosts({ hostA, hostB });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a"), fixture.Extension(L"ext.b") });
	fixture.Start();

	// The same line requested ten times meets one failed exchange, not ten:
	// the line keeps resolving from B's survivor result while A's first
	// crash is being handled.
	int lastCalls = 0;
	for (int i = 0; i < 10; ++i) {
		const auto result = fixture.Request(L"\tvalue", 4, 7);
		if (i == 9) EXPECT_TRUE(result.has_value());
		(void)WaitFor([&] {
			return hostA->DecorateCalls() > lastCalls || result.has_value();
		}, 2s);
		lastCalls = hostA->DecorateCalls();
	}
	EXPECT_EQ(hostA->DecorateCalls(), 1);
	EXPECT_EQ(hostA->CloseCalls(), 1);
	EXPECT_EQ(hostA->OpenCalls(), 1);
	// Crash one is below the limit: the identity stays desired and its host
	// is reopened on the shared fallback script. That host joining the
	// effective set invalidates the cache, so the next request is decorated
	// again - now from both A's restarted host and B - and stored+repainted.
	ASSERT_TRUE(WaitFor([&] { return fixture.Fallback()->OpenCalls() >= 1; }));
	EXPECT_EQ(fixture.Service().Snapshot().state, senp::ERuntimeState::Ready);
	std::optional<std::vector<senp::IndentDecoration>> recomputed;
	ASSERT_TRUE(WaitFor([&] {
		recomputed = fixture.Request(L"\tvalue", 4, 7);
		return recomputed.has_value();
	}));
	ASSERT_TRUE(recomputed);
	EXPECT_EQ(recomputed->size(), 2U);
	EXPECT_EQ(fixture.Repaints(), 2);
}

TEST(SenpRuntimeService, ThirdCrashInsideFiveMinutesPublishesTheDiagnostic)
{
	RuntimeFixture fixture;
	const auto hostA = std::make_shared<HostScript>();
	const auto fail = [](const std::vector<senp::detail::DecorateLine>&,
		std::vector<std::pair<std::uint32_t, senp::IndentDecoration>>&) {
		return senp::detail::EDecorateResult::Failed;
	};
	hostA->SetDecorate(fail);
	fixture.Fallback()->SetDecorate(fail);
	fixture.ScriptHosts({ hostA });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Start();

	// Crashes one and two restart the host at the next boundary instead of
	// retiring it; the third inside the window publishes VS Code's
	// repeated-crash diagnostic and retires the identity.
	fixture.Request(L"first");
	ASSERT_TRUE(WaitFor([&] { return fixture.Fallback()->OpenCalls() >= 1; }));
	EXPECT_EQ(fixture.Service().Snapshot().state, senp::ERuntimeState::Ready);
	fixture.Request(L"second");
	ASSERT_TRUE(WaitFor([&] { return fixture.Fallback()->OpenCalls() >= 2; }));
	EXPECT_EQ(fixture.Service().Snapshot().state, senp::ERuntimeState::Ready);
	fixture.Request(L"third");
	ASSERT_TRUE(WaitFor([&] {
		return fixture.Service().Snapshot().state == senp::ERuntimeState::ReadyWithDiagnostics;
	}));
	const auto snapshot = fixture.Service().Snapshot();
	EXPECT_NE(snapshot.diagnostic.find(L"ext.a"), std::wstring::npos);
	EXPECT_NE(snapshot.diagnostic.find(L"3 times within the last 5 minutes"), std::wstring::npos);
	EXPECT_EQ(snapshot.activeHosts, 0U);
	// The retired identity is never reopened, even across a revision bump
	// that still advertises the same identity. `other` resolves from the
	// remaining (zero) hosts.
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	ASSERT_TRUE(fixture.WaitCached(L"other"));
	EXPECT_EQ(hostA->OpenCalls(), 1);
	EXPECT_EQ(fixture.Fallback()->OpenCalls(), 2);
}

TEST(SenpRuntimeService, CrashesOlderThanFiveMinutesDoNotCount)
{
	RuntimeFixture fixture;
	const auto hostA = std::make_shared<HostScript>();
	const auto fail = [](const std::vector<senp::detail::DecorateLine>&,
		std::vector<std::pair<std::uint32_t, senp::IndentDecoration>>&) {
		return senp::detail::EDecorateResult::Failed;
	};
	hostA->SetDecorate(fail);
	fixture.Fallback()->SetDecorate(fail);
	fixture.ScriptHosts({ hostA });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Start();

	// Three failures each more than five minutes apart: every crash is the
	// first inside the window, so the identity restarts every time and is
	// never retired. Without the window the third failure would retire it.
	for (int i = 0; i < 3; ++i) {
		fixture.Request(L"window-" + std::to_wstring(i));
		ASSERT_TRUE(WaitFor([&] { return fixture.Fallback()->OpenCalls() >= i + 1; }));
		EXPECT_EQ(fixture.Service().Snapshot().state, senp::ERuntimeState::Ready);
		EXPECT_TRUE(fixture.Service().Snapshot().diagnostic.empty());
		fixture.Advance(std::chrono::minutes(6));
	}
}

TEST(SenpRuntimeService, FailedReopenCountsAsACrash)
{
	RuntimeFixture fixture;
	const auto hostA = std::make_shared<HostScript>();
	hostA->SetDecorate([](const std::vector<senp::detail::DecorateLine>&,
		std::vector<std::pair<std::uint32_t, senp::IndentDecoration>>&) {
		return senp::detail::EDecorateResult::Failed;
	});
	// Every restart attempt fails to open: one failed decorate plus two
	// failed opens reaches the limit with no further request at all.
	fixture.Fallback()->RefuseOpen();
	fixture.ScriptHosts({ hostA });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Start();

	fixture.Request(L"first");
	ASSERT_TRUE(WaitFor([&] {
		return fixture.Service().Snapshot().state == senp::ERuntimeState::ReadyWithDiagnostics;
	}));
	EXPECT_EQ(fixture.Fallback()->OpenCalls(), 2);
	EXPECT_NE(fixture.Service().Snapshot().diagnostic.find(L"ext.a"), std::wstring::npos);
}

TEST(SenpRuntimeService, PackageChangeClearsTheCrashHistory)
{
	RuntimeFixture fixture;
	const auto hostA = std::make_shared<HostScript>();
	const auto fail = [](const std::vector<senp::detail::DecorateLine>&,
		std::vector<std::pair<std::uint32_t, senp::IndentDecoration>>&) {
		return senp::detail::EDecorateResult::Failed;
	};
	hostA->SetDecorate(fail);
	fixture.Fallback()->SetDecorate(fail);
	fixture.ScriptHosts({ hostA });
	const auto extA = fixture.Extension(L"ext.a");
	fixture.Management().SetExtensions({ extA });
	fixture.Start();

	// Each step waits for both the crash (Close) and the restart (Open)
	// it causes before sending the next request: waiting on the reopen
	// count alone can be satisfied by a reconcile's open ahead of the
	// crash, which lets two requests share one batch (one crash).
	const auto settled = [&](int closes, int opens) {
		return WaitFor([&] {
			return hostA->CloseCalls() + fixture.Fallback()->CloseCalls() >= closes
				&& fixture.Fallback()->OpenCalls() >= opens;
		});
	};

	// Two crashes under the sha-'a' package.
	fixture.Request(L"first");
	ASSERT_TRUE(settled(1, 1));
	fixture.Request(L"second");
	ASSERT_TRUE(settled(2, 2));

	// A digest change drops the identity; the sha-'b' crash is its own
	// first. `swap` is the request that wakes the worker to the new set:
	// the reconcile closes the sha-'a' host and opens sha-'b', which then
	// crashes once and restarts.
	auto upgraded = extA;
	senp::test::Revise(upgraded, { .moduleSha256 = std::wstring(64, L'b') });
	fixture.Management().SetExtensions({ upgraded });
	fixture.Request(L"swap");
	ASSERT_TRUE(settled(4, 4));
	EXPECT_EQ(fixture.Service().Snapshot().state, senp::ERuntimeState::Ready);

	// Back at sha-'a': had its two crashes survived, this first failure
	// would already be the third and no restart would follow. It restarts
	// instead, and retiring takes two further failures of its own.
	fixture.Management().SetExtensions({ extA });
	fixture.Request(L"reverted-1");
	ASSERT_TRUE(settled(6, 6));
	EXPECT_EQ(fixture.Service().Snapshot().state, senp::ERuntimeState::Ready);
	EXPECT_TRUE(fixture.Service().Snapshot().diagnostic.empty());
	fixture.Request(L"reverted-2");
	ASSERT_TRUE(settled(7, 7));
	EXPECT_EQ(fixture.Service().Snapshot().state, senp::ERuntimeState::Ready);
	fixture.Request(L"reverted-3");
	ASSERT_TRUE(WaitFor([&] {
		return fixture.Service().Snapshot().state == senp::ERuntimeState::ReadyWithDiagnostics;
	}));
	EXPECT_EQ(fixture.Fallback()->OpenCalls(), 7);
}

TEST(SenpRuntimeService, TypedRejectionDropsTheResultWithoutACrash)
{
	RuntimeFixture fixture;
	const auto hostA = std::make_shared<HostScript>();
	hostA->SetDecorate([](const std::vector<senp::detail::DecorateLine>& lines,
		std::vector<std::pair<std::uint32_t, senp::IndentDecoration>>& slots) {
		// Garbage a `Succeeded` classification would wrongly merge.
		std::ranges::transform(lines, std::back_inserter(slots), [](const auto& line) {
			return std::pair{ line.line, senp::IndentDecoration{ 9, 9, 9 } };
		});
		return senp::detail::EDecorateResult::Rejected;
	});
	fixture.ScriptHosts({ hostA });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Start();

	// The line reaches its explicit empty result and the host stays live:
	// no close, no restart, no retired id - VS Code drops a rejected
	// provider result for that request, it does not kill the host.
	const auto result = fixture.WaitCached(L"keep");
	ASSERT_TRUE(result);
	EXPECT_TRUE(result->empty());
	EXPECT_EQ(hostA->CloseCalls(), 0);
	EXPECT_EQ(hostA->OpenCalls(), 1);
	EXPECT_EQ(hostA->DecorateCalls(), 1);
	EXPECT_EQ(fixture.Service().Snapshot().state, senp::ERuntimeState::Ready);
	EXPECT_TRUE(fixture.Service().Snapshot().diagnostic.empty());
}

TEST(SenpRuntimeService, RejectedRepliesAreClassifiedNotFailed)
{
	using senp::detail::ClassifyDecorationReply;
	using senp::detail::EDecorateResult;
	std::vector<std::pair<std::uint32_t, senp::IndentDecoration>> slots;
	// The provider's typed refusal is a dropped result, not a host failure.
	EXPECT_EQ(ClassifyDecorationReply(
		R"({"type":"error","code":"extensionRejected","detail":"too many"})", 1, slots),
		EDecorateResult::Rejected);
	// A decorations payload outside the accepted bounds - a depth past
	// UINT32_MAX, a line index outside the request, more than
	// kMaximumReplySlots slots, a non-array slots member - is the same
	// kind of dropped result.
	EXPECT_EQ(ClassifyDecorationReply(
		R"({"type":"decorations","slots":[{"line":0,"visualStart":0,"visualLength":1,"depth":4294967296}]})", 1, slots),
		EDecorateResult::Rejected);
	EXPECT_EQ(ClassifyDecorationReply(
		R"({"type":"decorations","slots":[{"line":5,"visualStart":0,"visualLength":1,"depth":0}]})", 1, slots),
		EDecorateResult::Rejected);
	EXPECT_EQ(ClassifyDecorationReply(
		R"({"type":"decorations","slots":"none"})", 1, slots), EDecorateResult::Rejected);
	std::string tooMany = R"({"type":"decorations","slots":[)";
	for (int i = 0; i <= 10000; ++i) {
		if (i != 0) tooMany.push_back(',');
		tooMany += R"({"line":0,"visualStart":0,"visualLength":1,"depth":0})";
	}
	tooMany += "]}";
	EXPECT_EQ(ClassifyDecorationReply(tooMany, 1, slots), EDecorateResult::Rejected);
	// Host-level answers stay failures: a trapped extension, a host-level
	// or unknown error code, a missing code, an unknown type, and anything
	// that is not the protocol at all.
	EXPECT_EQ(ClassifyDecorationReply(
		R"({"type":"error","code":"extensionTrap","detail":"trap"})", 1, slots),
		EDecorateResult::Failed);
	EXPECT_EQ(ClassifyDecorationReply(
		R"({"type":"error","code":"runtimeUnavailable","detail":"x"})", 1, slots),
		EDecorateResult::Failed);
	EXPECT_EQ(ClassifyDecorationReply(
		R"({"type":"error","detail":"no code"})", 1, slots), EDecorateResult::Failed);
	EXPECT_EQ(ClassifyDecorationReply(R"({"type":"other","slots":[]})", 1, slots),
		EDecorateResult::Failed);
	EXPECT_EQ(ClassifyDecorationReply("{", 1, slots), EDecorateResult::Failed);
	EXPECT_EQ(ClassifyDecorationReply("", 1, slots), EDecorateResult::Failed);
	// A well-formed decorations reply still succeeds.
	EXPECT_EQ(ClassifyDecorationReply(std::string(kDecorations), 1, slots),
		EDecorateResult::Succeeded);
}

TEST(SenpRuntimeService, CacheEvictsLeastRecentlyUsedByBytes)
{
	RuntimeFixture fixture;
	fixture.ScriptHosts({ std::make_shared<HostScript>() });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Start();

	// ~64 KiB per key (the largest admitted line): 300 entries account for
	// well over the 16 MiB cache cap while staying far below the retired
	// 4096-entry count bound.
	const std::wstring body(65000, L'x');
	std::vector<std::wstring> lines;
	for (int i = 0; i < 300; ++i) {
		lines.push_back(body);
		lines.back().replace(0, 6, std::to_wstring(i));
	}
	// lines[0] is touched after every insertion, so it is never the least
	// recently used entry; insertion-order eviction would drop it as soon as
	// the cap is first exceeded, and the hit below would then fail.
	ASSERT_TRUE(fixture.WaitCached(lines[0]));
	for (std::size_t i = 1; i < lines.size(); ++i) {
		ASSERT_TRUE(fixture.WaitCached(lines[i])) << i;
		ASSERT_TRUE(fixture.Request(lines[0]).has_value()) << i;
	}
	EXPECT_EQ(fixture.Scripts()[0]->DecorateCalls(), 300);
	// Each entry is charged its ~65000-byte key twice (map and LRU list)
	// plus its decorations and entry size, so 16 MiB holds 129 of them:
	// lines[0] and the 128 newest. Charging the key once would hold twice
	// as many. Counting stops at the first miss, so it evicts nothing it
	// still has to count.
	std::size_t newest = 0;
	for (auto i = lines.size() - 1; i > 0 && fixture.Request(lines[i]).has_value(); --i) ++newest;
	EXPECT_GE(newest, 120U);
	EXPECT_LE(newest, 135U);
	// The never-touched lines[1] was the least recently used and is gone:
	// asking for it again re-queues the work.
	EXPECT_FALSE(fixture.Request(lines[1]).has_value());
}

TEST(SenpRuntimeService, CacheKeepsTheNewestEntryEvenAboveTheCap)
{
	RuntimeFixture fixture;
	const auto host = std::make_shared<HostScript>();
	// One line whose merged decorations alone exceed the 16 MiB cache cap,
	// as many hosts each contributing a full reply would.
	host->SetDecorate([](const std::vector<senp::detail::DecorateLine>& lines,
		std::vector<std::pair<std::uint32_t, senp::IndentDecoration>>& slots) {
		for (const auto& line : lines) {
			for (std::uint32_t i = 0; i < 1'500'000; ++i) slots.push_back({ line.line, { i, 1, 0 } });
		}
		return senp::detail::EDecorateResult::Succeeded;
	});
	fixture.ScriptHosts({ host });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Start();

	const auto result = fixture.WaitCached(L"\tvalue");
	ASSERT_TRUE(result);
	EXPECT_EQ(result->size(), 1'500'000U);
	// Stored once, never re-queued by its own eviction.
	EXPECT_EQ(host->DecorateCalls(), 1);
}

TEST(SenpRuntimeService, BatchFramesStopAtTheLineBound)
{
	RuntimeFixture fixture;
	const auto host = std::make_shared<HostScript>();
	fixture.ScriptHosts({ host });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Management().ArmRevisionGate();
	fixture.Start();

	std::vector<std::wstring> lines;
	for (int i = 0; i < 70; ++i) {
		lines.push_back(L"line " + std::to_wstring(i));
		fixture.Request(lines.back());
	}
	fixture.Management().ReleaseRevision();
	ASSERT_TRUE(std::ranges::all_of(lines, [&fixture](const auto& line) {
		return fixture.WaitCached(line).has_value();
	}));
	EXPECT_EQ(host->DecorateCalls(), 2);
	EXPECT_EQ(host->MaxFrameLines(), 64);
}

TEST(SenpRuntimeService, BatchFramesStopAtTheUnitBound)
{
	RuntimeFixture fixture;
	const auto host = std::make_shared<HostScript>();
	fixture.ScriptHosts({ host });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Management().ArmRevisionGate();
	fixture.Start();

	// A 20000-unit first line travels alone; the 500-unit lines behind it
	// group twenty to a frame (10000 units), and the twenty-first starts the
	// next frame. Without the unit bound all 22 lines share one frame.
	std::vector<std::wstring> lines{ std::wstring(20000, L'\t') };
	for (int i = 0; i < 21; ++i) {
		lines.push_back(std::wstring(500, L' '));
		lines.back().replace(0, 3, std::to_wstring(100 + i));
	}
	for (const auto& line : lines) fixture.Request(line);
	fixture.Management().ReleaseRevision();
	ASSERT_TRUE(std::ranges::all_of(lines, [&fixture](const auto& line) {
		return fixture.WaitCached(line).has_value();
	}));
	EXPECT_EQ(host->DecorateCalls(), 3);
	EXPECT_EQ(host->MaxFrameLines(), 20);
}

TEST(SenpRuntimeService, RetirementDiagnosticKeepsItsReasonUntilReleased)
{
	RuntimeFixture fixture;
	const auto hostA = std::make_shared<HostScript>();
	const auto hostB = std::make_shared<HostScript>();
	// Every ext.a open fails no matter which scripted instance the worker's
	// restarts land on: three crashes inside the window retire it.
	const auto failExtA = [](std::wstring_view modulePath, std::wstring_view) {
		return modulePath.find(L"ext.a") == std::wstring_view::npos;
	};
	hostA->SetOpen(failExtA);
	hostB->SetOpen(failExtA);
	fixture.Fallback()->SetOpen(failExtA);
	fixture.ScriptHosts({ hostA, hostB });
	const auto extA = fixture.Extension(L"ext.a");
	const auto extB = fixture.Extension(L"ext.b");
	fixture.Management().SetExtensions({ extA });
	fixture.Start();

	// The request wakes the worker; three failed opens inside the window
	// retire the identity and publish the repeated-crash diagnostic.
	fixture.Request(L"first");
	ASSERT_TRUE(WaitFor([&] {
		return fixture.Service().Snapshot().state == senp::ERuntimeState::ReadyWithDiagnostics;
	}));
	const auto snapshot = fixture.Service().Snapshot();
	EXPECT_NE(snapshot.diagnostic.find(L"3 times within the last 5 minutes: ext.a"), std::wstring::npos);
	ASSERT_TRUE(fixture.WaitCached(L"first"));

	// Adding B changes the live set; A's retirement keeps its own reason.
	fixture.Management().SetExtensions({ extA, extB });
	ASSERT_TRUE(fixture.WaitCached(L"second"));
	const auto withSurvivor = fixture.Service().Snapshot();
	EXPECT_EQ(withSurvivor.activeHosts, 1U);
	EXPECT_NE(withSurvivor.diagnostic.find(L"3 times within the last 5 minutes: ext.a"), std::wstring::npos);

	// Dropping the retired A changes no live host, yet its diagnostic clears.
	fixture.Management().SetExtensions({ extB });
	ASSERT_TRUE(fixture.WaitCached(L"third"));
	const auto recovered = fixture.Service().Snapshot();
	EXPECT_EQ(recovered.state, senp::ERuntimeState::Ready);
	EXPECT_TRUE(recovered.diagnostic.empty());
	EXPECT_EQ(hostB->CloseCalls(), 0);
}

TEST(SenpRuntimeService, PendingQueueIsByteBounded)
{
	RuntimeFixture fixture;
	const auto host = std::make_shared<HostScript>();
	fixture.ScriptHosts({ host });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	// Hold the worker in the first Revision() poll until every request has
	// been offered, so admission (not drain speed) decides the queue depth.
	fixture.Management().ArmRevisionGate();
	fixture.Start();

	// ~65000-byte keys, each charged twice (queue and dedupe set) plus the
	// entry size: the 4 MiB pending cap admits exactly 32 of the 80 offers.
	// Charging the key once admits 64; a count-only bound admits all 80.
	const std::wstring body(65000, L'y');
	std::vector<std::wstring> lines;
	for (int i = 0; i < 80; ++i) {
		lines.push_back(body);
		lines.back().replace(0, 6, std::to_wstring(i));
	}
	for (const auto& line : lines) fixture.Request(line);
	fixture.Management().ReleaseRevision();
	// Settle barrier: each 65000-unit line is its own frame, so 32 admitted
	// lines mean 32 decorate calls before the counting pass below runs -
	// a rejected offer resolves empty immediately and cannot wait on one.
	ASSERT_TRUE(WaitFor([&] { return host->DecorateCalls() >= 32; }));
	int firstPass = 0;
	for (std::size_t i = 0; i + 1 < lines.size(); ++i) {
		// A cached result is non-empty; a refused admission resolves as the
		// explicit empty terminal rather than `nullopt`.
		const auto result = fixture.Request(lines[i]);
		if (result.has_value() && !result->empty()) ++firstPass;
	}
	EXPECT_EQ(firstPass, 32);
	// Rejected lines are still completable on a later request.
	ASSERT_TRUE(std::ranges::all_of(lines, [&fixture](const auto& line) {
		return fixture.WaitCached(line).has_value();
	}));
}

TEST(SenpRuntimeService, PendingAdmissionRejectionIsAnExplicitEmptyResult)
{
	RuntimeFixture fixture;
	fixture.ScriptHosts({ std::make_shared<HostScript>() });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	// Hold the worker in the first Revision() poll so nothing drains while
	// the bounded queue fills.
	fixture.Management().ArmRevisionGate();
	fixture.Start();

	// ~65000-byte keys charge about 130 KiB each, so the 4 MiB cap admits
	// 32 and refuses the rest. A refused line resolves immediately to an
	// explicit empty result - `nullopt` here would promise a repaint that
	// nothing was queued to deliver.
	const std::wstring body(65000, L'y');
	for (int i = 0; i < 32; ++i) {
		auto line = body;
		line.replace(0, 6, std::to_wstring(i));
		EXPECT_FALSE(fixture.Request(line).has_value());
	}
	auto refused = body;
	refused.replace(0, 6, L"refused");
	const auto result = fixture.Request(refused);
	ASSERT_TRUE(result.has_value());
	EXPECT_TRUE(result->empty());
	fixture.Management().ReleaseRevision();
	for (int i = 0; i < 32; ++i) {
		auto line = body;
		line.replace(0, 6, std::to_wstring(i));
		ASSERT_TRUE(fixture.WaitCached(line));
	}
}

TEST(SenpRuntimeService, BatchedDecorateSendsOneFramePerHost)
{
	RuntimeFixture fixture;
	const auto hostA = std::make_shared<HostScript>();
	// A answers each line with its own text length as the depth, so a slot
	// mapped to the wrong line shows up in that line's result.
	hostA->SetDecorate([](const std::vector<senp::detail::DecorateLine>& lines,
		std::vector<std::pair<std::uint32_t, senp::IndentDecoration>>& slots) {
		std::ranges::transform(lines, std::back_inserter(slots), [](const auto& line) {
			return std::pair{ line.line, senp::IndentDecoration{ 4, 1, static_cast<std::uint32_t>(line.text.size()) } };
		});
		return senp::detail::EDecorateResult::Succeeded;
	});
	const auto hostB = std::make_shared<HostScript>();
	fixture.ScriptHosts({ hostA, hostB });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a"), fixture.Extension(L"ext.b") });
	// Hold the worker in the first Revision() poll until all 50 lines are
	// queued, so the drain takes them as one batch.
	fixture.Management().ArmRevisionGate();
	fixture.Start();

	std::vector<std::wstring> lines;
	for (int i = 0; i < 50; ++i) {
		lines.push_back(L"line " + std::to_wstring(i));
		fixture.Request(lines.back());
	}
	fixture.Management().ReleaseRevision();
	for (const auto& line : lines) {
		const auto result = fixture.WaitCached(line);
		ASSERT_TRUE(result);
		// B's {0, 1, 0} sorts before A's {4, 1, len}.
		ASSERT_EQ(result->size(), 2U);
		EXPECT_EQ((*result)[0].VisualStart(), 0U);
		EXPECT_EQ((*result)[1].VisualStart(), 4U);
		EXPECT_EQ((*result)[1].Depth(), line.size());
	}
	EXPECT_EQ(hostA->DecorateCalls(), 1);
	EXPECT_EQ(hostB->DecorateCalls(), 1);
	EXPECT_EQ(hostA->MaxFrameLines(), 50);
	EXPECT_EQ(hostB->MaxFrameLines(), 50);
}

TEST(SenpRuntimeService, ChangedExtensionSetDiscardsTheCacheAndNeverReopensAStoppedWorker)
{
	RuntimeFixture fixture;
	fixture.ScriptHosts({ std::make_shared<HostScript>() });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Start();
	ASSERT_TRUE(fixture.WaitCached(L"same line"));
	fixture.Service().NotifyExtensionsChanged();
	EXPECT_FALSE(fixture.Request(L"same line").has_value());
	ASSERT_TRUE(fixture.WaitCached(L"same line"));
	fixture.Service().Stop();
	const auto revision = fixture.Service().Snapshot().revision;
	fixture.Service().NotifyExtensionsChanged();
	EXPECT_EQ(senp::ERuntimeState::Stopped, fixture.Service().Snapshot().state);
	EXPECT_EQ(revision, fixture.Service().Snapshot().revision);
	const auto refused = fixture.Request(L"same line");
	ASSERT_TRUE(refused.has_value());
	EXPECT_TRUE(refused->empty());
}

TEST(SenpRuntimeService, SnapshotOnlyWhenRevisionChanges)
{
	RuntimeFixture fixture;
	fixture.ScriptHosts({ std::make_shared<HostScript>() });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Start();

	// Each line is awaited before the next is offered, so every line is its
	// own worker pass: twenty Revision() polls, one Snapshot().
	for (int i = 0; i < 20; ++i) {
		ASSERT_TRUE(fixture.WaitCached(L"line " + std::to_wstring(i)));
	}
	EXPECT_GE(fixture.Management().RevisionCalls(), 20);
	EXPECT_EQ(fixture.Management().SnapshotCalls(), 1);
}

TEST(SenpRuntimeService, RevisionChangeRestartsOnlyChangedHosts)
{
	RuntimeFixture fixture;
	const auto hostA = std::make_shared<HostScript>();
	const auto hostB = std::make_shared<HostScript>();
	// The reopened A is a third host instance.
	const auto hostA2 = std::make_shared<HostScript>();
	fixture.ScriptHosts({ hostA, hostB, hostA2 });
	const auto extA = fixture.Extension(L"ext.a");
	const auto extB = fixture.Extension(L"ext.b");
	fixture.Management().SetExtensions({ extA, extB });
	fixture.Start();
	ASSERT_TRUE(fixture.WaitCached(L"first"));

	// Removing A closes only A; B keeps the same live instance.
	fixture.Management().SetExtensions({ extB });
	ASSERT_TRUE(fixture.WaitCached(L"second"));
	EXPECT_EQ(hostA->OpenCalls(), 1);
	EXPECT_EQ(hostA->CloseCalls(), 1);
	EXPECT_EQ(hostB->OpenCalls(), 1);
	EXPECT_EQ(hostB->CloseCalls(), 0);

	// Reintroducing A with a new module digest reopens only A.
	auto upgradedA = extA;
	senp::test::Revise(upgradedA, { .moduleSha256 = std::wstring(64, L'b') });
	fixture.Management().SetExtensions({ extB, upgradedA });
	ASSERT_TRUE(fixture.WaitCached(L"third"));
	EXPECT_EQ(hostA2->OpenCalls(), 1);
	EXPECT_EQ(hostA2->OpenedSha256(), std::wstring(64, L'b'));
	EXPECT_EQ(hostB->OpenCalls(), 1);
	EXPECT_EQ(hostB->CloseCalls(), 0);

	// A revision bump with an identical set must not invalidate the cache.
	// `fourth` forces a reconcile pass so the comparison is settled.
	fixture.Management().SetExtensions({ extB, upgradedA });
	ASSERT_TRUE(fixture.WaitCached(L"fourth"));
	EXPECT_TRUE(fixture.Request(L"third").has_value());
}

TEST(SenpRuntimeService, RetiredHostInvalidatesTheCache)
{
	RuntimeFixture fixture;
	const auto hostA = std::make_shared<HostScript>();
	const auto failMarked = [](const std::vector<senp::detail::DecorateLine>& lines,
		std::vector<std::pair<std::uint32_t, senp::IndentDecoration>>& slots) {
		for (const auto& line : lines) {
			// Fail on the marked line, otherwise contribute a depth-9 marker.
			if (line.text.find(L"fail-me") != std::wstring::npos) {
				return senp::detail::EDecorateResult::Failed;
			}
			slots.push_back({ line.line, { 0, 1, 9 } });
		}
		return senp::detail::EDecorateResult::Succeeded;
	};
	hostA->SetDecorate(failMarked);
	fixture.Fallback()->SetDecorate(failMarked);
	const auto hostB = std::make_shared<HostScript>();
	fixture.ScriptHosts({ hostA, hostB });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a"), fixture.Extension(L"ext.b") });
	fixture.Start();

	// L is computed under the two-host set.
	const auto first = fixture.WaitCached(L"keep");
	ASSERT_TRUE(first);
	ASSERT_EQ(first->size(), 2U);

	// A's three marked requests crash it to retirement; every result
	// computed with A is invalidated. L's next request is recomputed
	// from B alone.
	for (int i = 0; i < 3; ++i) {
		fixture.Request(L"fail-me-" + std::to_wstring(i));
		ASSERT_TRUE(WaitFor([&] { return fixture.Service().Snapshot().state
			== senp::ERuntimeState::ReadyWithDiagnostics || fixture.Fallback()->OpenCalls() >= i + 1; }));
	}
	ASSERT_TRUE(WaitFor([&] {
		return fixture.Service().Snapshot().state == senp::ERuntimeState::ReadyWithDiagnostics;
	}));
	const auto second = fixture.WaitCached(L"keep");
	ASSERT_TRUE(second);
	ASSERT_EQ(second->size(), 1U);
	EXPECT_EQ(second->front().Depth(), 0U);
	EXPECT_EQ(hostA->DecorateCalls(), 2);
}

TEST(SenpRuntimeService, LineWithUnpairedSurrogateGetsEmptyResult)
{
	RuntimeFixture fixture;
	const auto host = std::make_shared<HostScript>();
	fixture.ScriptHosts({ host });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Start();

	const std::wstring line = std::wstring(L"a") + static_cast<wchar_t>(0xD800) + L"z";
	const auto result = fixture.Request(line);
	ASSERT_TRUE(result.has_value());
	EXPECT_TRUE(result->empty());
	std::this_thread::sleep_for(50ms);
	EXPECT_EQ(host->DecorateCalls(), 0);
}

TEST(SenpRuntimeService, SecondTabSizeIsNotStarved)
{
	RuntimeFixture fixture;
	fixture.ScriptHosts({ std::make_shared<HostScript>() });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Start();

	for (int i = 0; i < 8; ++i) fixture.Request(L"tab4-" + std::to_wstring(i), 4);
	fixture.Request(L"tab8", 8);
	for (int i = 0; i < 8; ++i) ASSERT_TRUE(fixture.WaitCached(L"tab4-" + std::to_wstring(i), 4));
	EXPECT_TRUE(fixture.WaitCached(L"tab8", 8));
}

TEST(SenpRuntimeService, WorkerFailureClosesAdmissionAndStillAllowsJoin)
{
	RuntimeFixture fixture;
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Start([]() -> std::unique_ptr<senp::detail::ISenpExtensionHost> {
		throw std::runtime_error("host creation failed");
	});
	EXPECT_FALSE(fixture.Request(L"first").has_value());
	ASSERT_TRUE(WaitFor([&] { return fixture.Service().Snapshot().state == senp::ERuntimeState::Stopped; }));
	const auto stopped = fixture.Service().Snapshot();
	EXPECT_EQ(0u, stopped.activeHosts);
	const auto refused = fixture.Request(L"after stop");
	ASSERT_TRUE(refused);
	EXPECT_TRUE(refused->empty());
	EXPECT_FALSE(fixture.Service().Start());
	fixture.Service().Stop();
	fixture.Service().Stop();
	EXPECT_EQ(stopped.revision, fixture.Service().Snapshot().revision);
}

TEST(SenpRuntimeService, StopJoinsWithQueuedBatch)
{
	RuntimeFixture fixture;
	const auto host = std::make_shared<HostScript>();
	std::atomic<bool> release{ false };
	host->SetDecorate([&release](const std::vector<senp::detail::DecorateLine>& lines,
		std::vector<std::pair<std::uint32_t, senp::IndentDecoration>>& slots) {
		(void)WaitFor([&] { return release.load(); });
		std::ranges::transform(lines, std::back_inserter(slots), [](const auto& line) {
			return std::pair{ line.line, senp::IndentDecoration{ 0, 1, 0 } };
		});
		return senp::detail::EDecorateResult::Succeeded;
	});
	fixture.ScriptHosts({ host });
	fixture.Management().SetExtensions({ fixture.Extension(L"ext.a") });
	fixture.Start();
	for (int i = 0; i < 10; ++i) fixture.Request(L"queued-" + std::to_wstring(i));
	ASSERT_TRUE(WaitFor([&] { return host->DecorateCalls() >= 1; }));
	release.store(true);
	const auto started = Clock::now();
	fixture.Service().Stop();
	EXPECT_LT(Clock::now() - started, 5s);
	EXPECT_EQ(fixture.Service().Snapshot().state, senp::ERuntimeState::Stopped);
}

} // namespace
