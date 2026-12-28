/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "RemoteLiveFixture.h"
#include "RemoteTransferFixture.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <memory>
#include <thread>
#include <utility>

namespace {

using namespace remote;
using namespace remote::test;
using namespace terminal;
using namespace std::chrono_literals;
using Phase = RemoteTransferPhase;

template<class Condition>
bool Wait(Condition ready, std::chrono::seconds timeout = 5s)
{
	const auto end = std::chrono::steady_clock::now() + timeout;
	while (!ready()) {
		if (std::chrono::steady_clock::now() >= end) return false;
		std::this_thread::sleep_for(2ms);
	}
	return true;
}

TerminalLaunchOptions Bash()
{
	TerminalLaunchOptions launch{ L"/bin/bash", {}, {}, { 100, 28 } };
	return launch;
}

RemoteTransferRequest Sample()
{
	return { { { L"test ' A\" \u65e5.txt", { 'a', 'b', 'c' } }, { L"empty.txt", {} } } };
}

struct TransferTerminal {
	const std::shared_ptr<TransferScript> script = std::make_shared<TransferScript>();
	const std::shared_ptr<RemoteTerminalStatus> status = std::make_shared<RemoteTerminalStatus>();
	std::unique_ptr<ITerminalBackend> backend = CreateRemoteTerminalBackend(BoundTransferProject(), status,
		[wire = script] { return std::make_unique<TransferChannel>(wire); });
	RemoteTransfer& transfer = status->transfer;

	bool Start()
	{
		return backend && backend->Start(Bash()).succeeded && Wait([&] {
			return status->phase == RemoteTerminalPhase::Running;
		});
	}

	bool Pending()
	{
		return transfer.Begin(transfer.Capture(), Sample()) && WaitPhase(Phase::PastePending);
	}

	bool WaitPhase(Phase expected)
	{
		return Wait([&] { return transfer.Snapshot().phase == expected; });
	}
};

TEST(RemoteTransferTest, RequiresNegotiationAndAnExactLiveReceiver)
{
	for (const auto* name : { L"", L".", L"..", L"dir/name", L"dir\\name", L"x\n", L"x\r", L"x\x1b", L"x\x85" }) {
		EXPECT_FALSE(ValidTransferLeafName(name));
	}
	EXPECT_FALSE(ValidTransferLeafName(std::wstring(L"a\0b", 3)));
	EXPECT_FALSE(ValidTransferLeafName(std::wstring(1, static_cast<wchar_t>(0xd800))));
	EXPECT_TRUE(ValidTransferLeafName(std::wstring(80, L'\u65e5')));
	EXPECT_FALSE(ValidTransferLeafName(std::wstring(81, L'\u65e5')));
	TransferTerminal unsupported;
	unsupported.script->unsupported = true;
	ASSERT_TRUE(unsupported.Start());
	EXPECT_FALSE(unsupported.transfer.Capture().Available());

	TransferTerminal first, other;
	EXPECT_FALSE(first.transfer.Capture().Available());
	ASSERT_TRUE(first.Start());
	ASSERT_TRUE(other.Start());
	const auto original = first.transfer.Capture();
	EXPECT_EQ(2u, original.epoch);
	EXPECT_FALSE(other.transfer.Begin(original, Sample()));
	first.transfer.FenceInput();
	EXPECT_FALSE(first.transfer.Begin(original, Sample()));
	const auto fresh = first.transfer.Capture();
	EXPECT_FALSE(first.transfer.Begin(fresh, {}));
	auto invalid = Sample();
	invalid.files.front().name = L"..";
	EXPECT_FALSE(first.transfer.Begin(fresh, std::move(invalid)));
	auto excess = Sample();
	excess.files.resize(17, { L"empty", {} });
	EXPECT_FALSE(first.transfer.Begin(fresh, std::move(excess)));
	EXPECT_EQ(0u, first.script->beginCalls.load());
}

TEST(RemoteTransferTest, PublishesExactPathsAndRequiresFreshConfirmationWithoutReplay)
{
	TransferTerminal h;
	ASSERT_TRUE(h.Start());
	auto captured = h.transfer.Capture();
	ASSERT_TRUE(h.transfer.Begin(captured, Sample()));
	ASSERT_TRUE(h.WaitPhase(Phase::PastePending));
	const auto pending = h.transfer.Snapshot();
	ASSERT_EQ(2u, pending.paths.size());
	auto edited = h.transfer.Snapshot();
	edited.paths.clear();
	edited.transferId.clear();
	EXPECT_EQ(pending.paths, h.transfer.Snapshot().paths);
	EXPECT_EQ(pending.transferId, h.transfer.Snapshot().transferId);
	const auto prefix = L"/tmp/sakura-terminal-1000/" + std::wstring(pending.transferId.begin(), pending.transferId.end());
	EXPECT_EQ(prefix + L"/0-test ' A\" \u65e5.txt", pending.paths[0]);
	EXPECT_EQ(prefix + L"/1-empty.txt", pending.paths[1]);
	EXPECT_EQ(3u, pending.completedBytes);
	EXPECT_EQ(3u, pending.totalBytes);
	EXPECT_TRUE(h.script->abcDigest.load());
	EXPECT_TRUE(h.script->emptyDigest.load());
	EXPECT_TRUE(h.script->abcData.load());
	EXPECT_EQ(1u, h.script->chunkCalls.load());
	EXPECT_EQ(0u, h.script->pasteCalls.load());
	EXPECT_FALSE(h.transfer.Begin(h.transfer.Capture(), Sample()));
	EXPECT_FALSE(h.transfer.ConfirmPaste(captured, pending.transferId));
	const auto approved = h.transfer.Capture();
	EXPECT_FALSE(h.transfer.ConfirmPaste(approved, "foreign"));
	ASSERT_TRUE(h.transfer.ConfirmPaste(approved, pending.transferId));
	EXPECT_FALSE(h.transfer.ConfirmPaste(approved, pending.transferId));
	ASSERT_TRUE(h.WaitPhase(Phase::InputAccepted));
	EXPECT_FALSE(h.transfer.Cancel(pending.transferId));
	EXPECT_FALSE(h.transfer.ConfirmPaste(h.transfer.Capture(), pending.transferId));
	EXPECT_FALSE(h.transfer.Begin(captured, Sample()));
	EXPECT_EQ(1u, h.script->pasteCalls.load());
	EXPECT_EQ(0u, h.script->keyCalls.load());
}

TEST(RemoteTransferTest, ChunksAreBoundedAndYieldToTerminalIo)
{
	TransferTerminal h;
	ASSERT_TRUE(h.Start());
	auto request = Sample();
	request.files.front().bytes.resize(2 * 393216 + 7, 0xff);
	ASSERT_TRUE(h.transfer.Begin(h.transfer.Capture(), std::move(request)));
	ASSERT_TRUE(h.WaitPhase(Phase::PastePending));
	EXPECT_EQ(3u, h.script->chunkCalls.load());
	EXPECT_EQ(2u * 393216u + 7u, h.script->received.load());
	EXPECT_GE(h.script->ioCalls.load(), 4u);
	EXPECT_TRUE(h.transfer.Cancel(h.transfer.Snapshot().transferId));
	ASSERT_TRUE(h.WaitPhase(Phase::Cancelled));
	EXPECT_TRUE(h.transfer.Snapshot().cleanupConfirmed);
	EXPECT_TRUE(h.transfer.Snapshot().paths.empty());
}

TEST(RemoteTransferTest, LostAndPartialInputAcknowledgementsAreNeverRetriedOrDeleted)
{
	for (bool lost : { false, true }) {
		TransferTerminal h;
		h.script->loseInputAck = lost;
		h.script->partialInput = !lost;
		ASSERT_TRUE(h.Start());
		ASSERT_TRUE(h.Pending());
		const auto id = h.transfer.Snapshot().transferId;
		ASSERT_TRUE(h.transfer.ConfirmPaste(h.transfer.Capture(), id));
		ASSERT_TRUE(h.WaitPhase(Phase::InputOutcomeUnknown));
		EXPECT_FALSE(h.transfer.ConfirmPaste(h.transfer.Capture(), id));
		EXPECT_FALSE(h.transfer.Cancel(id));
		EXPECT_EQ(1u, h.script->pasteCalls.load());
		EXPECT_EQ(0u, h.script->abortCalls.load());
	}
}

TEST(RemoteTransferTest, LaterInputRevokesUndispatchedConfirmationAndReceiverCanDecline)
{
	TransferTerminal h;
	ASSERT_TRUE(h.Start());
	ASSERT_TRUE(h.Pending());
	h.script->pauseIo = true;
	ASSERT_TRUE(Wait([&] { return h.script->ioBlocked.load(); }));
	const auto id = h.transfer.Snapshot().transferId;
	const auto approval = h.transfer.Capture();
	ASSERT_TRUE(h.transfer.ConfirmPaste(approval, id));
	h.transfer.FenceInput();
	EXPECT_EQ(Phase::PastePending, h.transfer.Snapshot().phase);
	EXPECT_FALSE(h.transfer.ConfirmPaste(approval, id));
	h.script->pauseIo = false;
	const std::array<std::uint8_t, 1> key{ 'x' };
	const auto stale = h.transfer.Capture();
	EXPECT_EQ(TerminalBackendWriteStatus::Completed, h.backend->WriteInput(key).status);
	EXPECT_FALSE(h.transfer.ConfirmPaste(stale, id));
	EXPECT_EQ(0u, h.script->pasteCalls.load());
	h.script->refusePaste = true;
	ASSERT_TRUE(h.transfer.ConfirmPaste(h.transfer.Capture(), id));
	ASSERT_TRUE(h.WaitPhase(Phase::PastePending));
	EXPECT_EQ(L"receiver_changed", h.transfer.Snapshot().errorCode);
	EXPECT_EQ(1u, h.script->pasteCalls.load());
	h.script->refusePaste = false;
	h.script->expirePaste = true;
	ASSERT_TRUE(h.transfer.ConfirmPaste(h.transfer.Capture(), id));
	ASSERT_TRUE(h.WaitPhase(Phase::Expired));
	EXPECT_FALSE(h.transfer.ConfirmPaste(h.transfer.Capture(), id));
	EXPECT_EQ(2u, h.script->pasteCalls.load());
}

TEST(RemoteTransferTest, CancellationBeforeAndAfterDispatchHaveDifferentOutcomes)
{
	TransferTerminal h;
	h.script->pauseChunk = true;
	ASSERT_TRUE(h.Start());
	ASSERT_TRUE(h.transfer.Begin(h.transfer.Capture(), Sample()));
	ASSERT_TRUE(Wait([&] { return h.script->chunkCalls.load() == 1; }));
	auto id = h.transfer.Snapshot().transferId;
	EXPECT_TRUE(h.transfer.Snapshot().paths.empty());
	EXPECT_TRUE(h.transfer.Cancel(id));
	h.script->pauseChunk = false;
	ASSERT_TRUE(h.WaitPhase(Phase::Cancelled));
	EXPECT_TRUE(h.transfer.Snapshot().cleanupConfirmed);
	EXPECT_EQ(0u, h.script->commitCalls.load());
	EXPECT_EQ(1u, h.script->abortCalls.load());
	ASSERT_TRUE(h.Pending());
	id = h.transfer.Snapshot().transferId;
	h.script->pausePaste = true;
	ASSERT_TRUE(h.transfer.ConfirmPaste(h.transfer.Capture(), id));
	ASSERT_TRUE(Wait([&] { return h.script->pasteCalls.load() == 1; }));
	EXPECT_FALSE(h.transfer.Cancel(id));
	h.backend->ForceTerminate();
	h.script->pausePaste = false;
	ASSERT_TRUE(h.WaitPhase(Phase::InputOutcomeUnknown));
	EXPECT_EQ(1u, h.script->abortCalls.load());
}

TEST(RemoteTransferTest, RejectsUnverifiedPathsIdsAndOffsetsWithoutPasting)
{
	for (int fault = 0; fault < 4; ++fault) {
		TransferTerminal h;
		h.script->corruptPath = fault == 0;
		h.script->corruptId = fault == 1;
		h.script->invalidOffset = fault == 2;
		h.script->denyBegin = fault == 3;
		ASSERT_TRUE(h.Start());
		ASSERT_TRUE(h.transfer.Begin(h.transfer.Capture(), Sample()));
		ASSERT_TRUE(h.WaitPhase(Phase::TransferFailed));
		const auto snapshot = h.transfer.Snapshot();
		EXPECT_TRUE(snapshot.paths.empty());
		EXPECT_FALSE(snapshot.errorCode.empty());
		EXPECT_EQ(fault == 3 ? 0u : 1u, h.script->abortCalls.load());
		EXPECT_EQ(0u, h.script->pasteCalls.load());
	}
}

bool Type(ITerminalBackend& backend, std::string_view input)
{
	while (!input.empty()) {
		const auto* bytes = reinterpret_cast<const std::uint8_t*>(input.data());
		const auto result = backend.WriteInput({ bytes, input.size() });
		if (result.status != TerminalBackendWriteStatus::Completed || !result.bytesTransferred) return false;
		input.remove_prefix(result.bytesTransferred);
	}
	return true;
}

bool Observe(ITerminalBackend& backend, std::string_view marker)
{
	std::array<std::uint8_t, 4096> buffer{};
	std::string output;
	const auto until = std::chrono::steady_clock::now() + 12s;
	while (std::chrono::steady_clock::now() < until && output.size() < 256 * 1024) {
		const auto result = backend.ReadOutput(buffer, 100ms);
		if (result.status == TerminalBackendReadStatus::Timeout) continue;
		if (result.status != TerminalBackendReadStatus::Data) return false;
		output.append(reinterpret_cast<const char*>(buffer.data()), result.bytesTransferred);
		if (output.find(marker) != output.npos) return true;
	}
	return false;
}

void LiveTransfer(const RemoteConnectionOptions& options, const std::wstring& config = {})
{
	RemoteSession parent([config] { return config.empty() ? CreateRemoteProcess() : CreateRemoteTestProcess(config); });
	ASSERT_TRUE(parent.Connect(options));
	ASSERT_TRUE(Until(parent, [&] { return parent.IsConnected() ||
		parent.Snapshot().state == RemoteSessionState::Failed; }, 35s));
	ASSERT_TRUE(parent.IsConnected());
	auto status = std::make_shared<RemoteTerminalStatus>();
	auto backend = CreateRemoteTerminalBackend(parent.Snapshot(), status,
		[config] { return CreateRemoteTerminalProcess(config); });
	ASSERT_TRUE(backend);
	ASSERT_TRUE(backend->Start(Bash()).succeeded);
	ASSERT_TRUE(Wait([&] { return status->phase == RemoteTerminalPhase::Running; }, 35s));
	ASSERT_TRUE(Type(*backend, "unset HISTFILE PROMPT_COMMAND; set +H; PS1='Sakura-'$((12+5))'> '\r"));
	ASSERT_TRUE(Observe(*backend, "Sakura-17> "));

	// 2 x 1 RGBA PNG. The two pixels include transparent and partial alpha.
	RemoteTransferRequest request;
	request.files.push_back({ L"\u753b\u50cf ' 1.png", {
		0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
		0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
		0x08, 0x06, 0x00, 0x00, 0x00, 0xf4, 0x22, 0x7f, 0x8a, 0x00, 0x00, 0x00,
		0x14, 0x49, 0x44, 0x41, 0x54, 0x78, 0x01, 0x01, 0x09, 0x00, 0xf6, 0xff,
		0x00, 0xff, 0x20, 0x30, 0x00, 0x0c, 0x2d, 0x46, 0x80, 0x0b, 0xc4, 0x02,
		0x4f, 0x21, 0x29, 0x0b, 0x30, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e,
		0x44, 0xae, 0x42, 0x60, 0x82
	} });
	request.files.push_back({ L"quoted $x \"name\".txt", { 'a', 'b', 'c' } });
	auto& transfer = status->transfer;
	ASSERT_TRUE(transfer.Begin(transfer.Capture(), std::move(request)));
	ASSERT_TRUE(Wait([&] { return transfer.Snapshot().phase != Phase::Transferring; }, 25s));
	const auto published = transfer.Snapshot();
	ASSERT_EQ(Phase::PastePending, published.phase) << published.errorCode;
	ASSERT_EQ(2u, published.paths.size());

	// The original foreground Bash must interpret both quoted arguments.
	// A marker concatenated in Python cannot be satisfied by terminal echo.
	// Clean up only this explicitly opted-in fixture's verified private batch.
	const auto command = std::string("python3 -I -c 'import pathlib,sys,os,hashlib,zlib,stat; ")
		+ "P=pathlib.Path; a,b=map(P,sys.argv[1:]); d=a.parent; "
		+ "assert b.parent==d==P(\"/tmp/sakura-terminal-\"+str(os.geteuid()))/\"" + published.transferId + "\"; "
		+ "assert a.name==\"0-\\u753b\\u50cf \"+chr(39)+\" 1.png\"; "
		+ "assert b.name==\"1-quoted $x \\\"name\\\".txt\"; "
		+ "assert stat.S_IMODE(d.stat().st_mode)==0o700 and all(stat.S_IMODE(x.stat().st_mode)==0o600 for x in (a,b)); "
		+ "p=a.read_bytes(); assert b.read_bytes()==b\"abc\"; "
		+ "assert hashlib.sha256(p).hexdigest()==\"a9d8cb3ed1a0d003a9009bd6ddf4fa638fa28b8b8c6294e5e7cb6901f0d32f0c\"; "
		+ "assert p[16:26].hex()==\"00000002000000010806\"; "
		+ "assert zlib.decompress(p[41:61]).hex()==\"00ff2030000c2d4680\"; "
		+ "a.unlink(); b.unlink(); (d/\".sakura-transfer-v1\").unlink(); d.rmdir(); print(\"png-\"+\"verified\")' ";
	ASSERT_TRUE(Type(*backend, command));
	ASSERT_TRUE(transfer.ConfirmPaste(transfer.Capture(), published.transferId));
	ASSERT_TRUE(Wait([&] { return transfer.Snapshot().phase != Phase::Submitting; }, 12s));
	const auto accepted = transfer.Snapshot();
	ASSERT_EQ(Phase::InputAccepted, accepted.phase) << accepted.errorCode;
	EXPECT_FALSE(transfer.ConfirmPaste(transfer.Capture(), published.transferId));
	// Only the test supplies Enter, separately, after acknowledged input.
	ASSERT_TRUE(Type(*backend, "\r"));
	EXPECT_TRUE(Observe(*backend, "png-verified"));
	backend->Close();
	EXPECT_TRUE(status->localCleanupConfirmed.load());
	EXPECT_TRUE(status->stopConfirmed.load());
	parent.Disconnect();
	EXPECT_TRUE(WaitState(parent, RemoteSessionState::Disconnected));
}

TEST(RemoteTransferLiveTest, Wsl)
{
	const auto target = FixtureVariable(L"SAKURA_REMOTE_TEST_WSL_DISTRO");
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_FOLDER");
	if (FixtureVariable(L"SAKURA_REMOTE_TEST_TRANSFER") != L"1" || target.empty() || folder.empty()) {
		GTEST_SKIP() << "Requires an explicitly enabled disposable transfer fixture";
	}
	LiveTransfer({ RemoteKind::Wsl, target, folder });
}

TEST(RemoteTransferLiveTest, Ssh)
{
	const auto target = FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_HOST");
	const auto config = FixtureVariable(L"SAKURA_REMOTE_TEST_SSH_CONFIG");
	const auto folder = FixtureVariable(L"SAKURA_REMOTE_TEST_FOLDER");
	if (FixtureVariable(L"SAKURA_REMOTE_TEST_TRANSFER") != L"1" || target.empty() || folder.empty() || config.empty()) {
		GTEST_SKIP() << "Requires an explicitly enabled disposable transfer fixture";
	}
	LiveTransfer({ RemoteKind::Ssh, target, folder }, config);
}

} // namespace
