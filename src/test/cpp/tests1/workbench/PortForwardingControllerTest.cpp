/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include "workbench/ports/PortForwardingController.h"
#include "workbench/ports/CPortsTool.h"
#include "remote/session/RemoteProcess.h"
#include "cxx/ResourceHolder.hpp"

#include <gtest/gtest.h>
#include <CommCtrl.h>
#include <winsock.h>
#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace workbench::ports {
namespace {

PortConnection Session(std::uint64_t epoch)
{
	const remote::RemoteConnectionOptions options{ remote::RemoteKind::Wsl, L"local-fixture", L"/" };
	return { .transport = PortConnection::Transport::Wsl, .target = options.target, .epoch = epoch,
		.identity = remote::RemoteProjectIdentity{ options, remote::RemoteFileUri(options)->ToString(),
			L"tester", 1000, std::wstring(64, L'a'), 8, 1 } };
}

class TestLease final : public IPortTunnel {
public:
	explicit TestLease(std::shared_ptr<PortTunnelState> state, int& retired) : m_state(std::move(state)), m_retired(retired) {}
	~TestLease() override { ++m_retired; }
	PortTunnelState State() const noexcept override { return *m_state; }

private:
	std::shared_ptr<PortTunnelState> m_state;
	int& m_retired;
};

TEST(PortForwardingController, RejectsUnboundAndInvalidConnectionsWithoutLaunching)
{
	int starts = 0;
	PortForwardingController controller([&](const PortConnection&, std::uint16_t, std::uint16_t) {
		++starts;
		return std::unique_ptr<IPortTunnel>{};
	});
	EXPECT_FALSE(controller.Forward(3000, 4000));
	EXPECT_FALSE(controller.SetConnection(Session(0)));
	EXPECT_FALSE(controller.SetConnection({ PortConnection::Transport::Ssh, L"-oProxyCommand=bad", 1 }));
	EXPECT_FALSE(controller.SetConnection({ PortConnection::Transport::Ssh, L"host;bad", 2 }));
	EXPECT_FALSE(controller.SetConnection({ PortConnection::Transport::Wsl, L"bad\nname", 3 }));
	EXPECT_FALSE(controller.SetConnection({ PortConnection::Transport::Wsl, L"local-fixture", 3 }));
	auto changed = Session(4);
	changed.target = L"another-distro";
	EXPECT_FALSE(changed.IsValid());
	EXPECT_FALSE(detail::BuildRelayLaunch(changed));
	changed = Session(4);
	changed.transport = PortConnection::Transport::Ssh;
	EXPECT_FALSE(changed.IsValid());
	changed = Session(4);
	changed.identity->machineId.clear();
	EXPECT_FALSE(changed.IsValid());
	EXPECT_FALSE(controller.SetConnection(Session(2)));
	ASSERT_TRUE(controller.SetConnection(Session(4)));
	EXPECT_FALSE(controller.Forward(0, 3000));
	EXPECT_FALSE(controller.Forward(3000, 0));
	EXPECT_EQ(0, starts);
	EXPECT_FALSE(controller.Forward(3000, 4000));
	EXPECT_EQ(1, starts);
	const auto snapshot = controller.Snapshot();
	ASSERT_EQ(1u, snapshot.Ports().size());
	EXPECT_EQ(EPortForwardingState::Failed, snapshot.Ports().front().State());
	EXPECT_FALSE(snapshot.Ports().front().LocalAddress());
}

TEST(PortForwardingController, PublishesAfterReadinessAndReleasesBeforeRetry)
{
	int retired = 0;
	int starts = 0;
	auto state = std::make_shared<PortTunnelState>(PortTunnelState::Starting);
	PortForwardingController controller([&](const PortConnection& session, std::uint16_t remote, std::uint16_t local) {
		EXPECT_EQ(Session(4), session);
		EXPECT_EQ(3000, remote);
		EXPECT_EQ(43000, local);
		++starts;
		return std::make_unique<TestLease>(state, retired);
	});
	ASSERT_TRUE(controller.SetConnection(Session(4)));
	ASSERT_TRUE(controller.Forward(3000, 43000));
	EXPECT_FALSE(controller.Forward(3000, 43001));
	EXPECT_FALSE(controller.Poll());
	auto snapshot = controller.Snapshot();
	ASSERT_EQ(1u, snapshot.Ports().size());
	EXPECT_EQ(EPortForwardingState::Forwarding, snapshot.Ports()[0].State());
	EXPECT_FALSE(snapshot.Ports()[0].LocalAddress());
	*state = PortTunnelState::AddressUnavailable;
	ASSERT_TRUE(controller.Poll());
	snapshot = controller.Snapshot();
	ASSERT_TRUE(snapshot.Ports()[0].Error().has_value());
	EXPECT_EQ(EPortForwardingState::Failed, snapshot.Ports()[0].State());
	EXPECT_EQ(1, retired);

	*state = PortTunnelState::Ready;
	ASSERT_TRUE(controller.Forward(3000, 43000));
	ASSERT_TRUE(controller.Poll());
	EXPECT_FALSE(controller.Poll());
	EXPECT_EQ(2, starts);
	snapshot = controller.Snapshot();
	ASSERT_EQ(1u, snapshot.Ports().size());
	const auto& port = snapshot.Ports().front();
	EXPECT_EQ(EPortForwardingState::Forwarded, port.State());
	EXPECT_EQ(EPortPrivacy::ConstantPrivate, port.Privacy());
	EXPECT_EQ(3000, port.RemoteEndpoint().Port());
	EXPECT_EQ("127.0.0.1:43000", port.LocalAddress());
	ASSERT_TRUE(controller.Stop(3000));
	EXPECT_FALSE(controller.Stop(3000));
	EXPECT_EQ(2, retired);
	EXPECT_EQ(EPortForwardingState::Stopped, controller.Snapshot().Ports().at(0).State());
}

TEST(PortForwardingController, DisconnectAndReplacementFenceLateReadiness)
{
	int retired = 0;
	std::vector<std::shared_ptr<PortTunnelState>> states;
	PortForwardingController controller([&](const PortConnection&, std::uint16_t, std::uint16_t) {
		states.push_back(std::make_shared<PortTunnelState>(PortTunnelState::Starting));
		return std::make_unique<TestLease>(states.back(), retired);
	});
	ASSERT_TRUE(controller.SetConnection(Session(1)));
	ASSERT_TRUE(controller.Forward(8000, 4000));
	ASSERT_TRUE(controller.SetConnection(Session(1)));
	EXPECT_EQ(0, retired);
	ASSERT_TRUE(controller.SetConnection(Session(2)));
	EXPECT_EQ(1, retired);
	ASSERT_TRUE(controller.Forward(8000, 4001));
	*states[0] = PortTunnelState::Ready;
	EXPECT_FALSE(controller.Poll());
	EXPECT_FALSE(controller.SetConnection(Session(1)));
	EXPECT_FALSE(controller.Snapshot().Ports().at(0).LocalAddress());
	*states[1] = PortTunnelState::Ready;
	ASSERT_TRUE(controller.Poll());
	EXPECT_EQ(4001, controller.Snapshot().Ports().at(0).LocalPort());
	EXPECT_EQ(4001, controller.ForwardedLocalPort(8000));
	*states[1] = PortTunnelState::ConnectionFailed;
	EXPECT_FALSE(controller.ForwardedLocalPort(8000));
	ASSERT_TRUE(controller.Poll());
	EXPECT_EQ(2, retired);
	EXPECT_EQ(EPortForwardingState::Stopped, controller.Snapshot().Ports().at(0).State());
	ASSERT_TRUE(controller.Forward(8000, 4002));
	controller.Disconnect();
	EXPECT_EQ(3, retired);
	EXPECT_FALSE(controller.IsConnected());
	EXPECT_FALSE(controller.SetConnection(Session(2)));
	EXPECT_TRUE(controller.Snapshot().Ports().empty());
	*states.back() = PortTunnelState::Ready;
	EXPECT_FALSE(controller.Poll());
	EXPECT_TRUE(controller.Snapshot().Ports().empty());
}

TEST(PortForwardingController, NativePanelHidesLocalAddressUntilReadyAndKeepsItDuringFocusChanges)
{
	INITCOMMONCONTROLSEX init{ sizeof(init), ICC_LISTVIEW_CLASSES };
	ASSERT_TRUE(::InitCommonControlsEx(&init));
	cxx::ResourceHolder<&::DestroyWindow> parent(::CreateWindowExW(0, L"STATIC", L"Ports test parent",
		WS_OVERLAPPED, 0, 0, 800, 400, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr));
	ASSERT_NE(nullptr, parent.get());
	int retired = 0;
	auto state = std::make_shared<PortTunnelState>(PortTunnelState::Starting);
	CPortsTool panel([&](const PortConnection& connection, std::uint16_t remote, std::uint16_t local) {
		EXPECT_EQ(Session(5), connection);
		EXPECT_EQ(8000, remote);
		EXPECT_EQ(4000, local);
		return std::make_unique<TestLease>(state, retired);
	});
	ASSERT_TRUE(panel.SetConnection(Session(5)));
	EXPECT_FALSE(panel.ForwardedLocalPort(8000));
	ASSERT_TRUE(panel.Create(parent.get()));
	panel.Layout({ 0, 0, 800, 400 }, 96);
	const auto root = panel.GetHwnd();
	const auto table = ::GetDlgItem(root, 7);
	ASSERT_NE(nullptr, table);
	ASSERT_TRUE(::SetDlgItemTextW(root, 2, L"8000"));
	ASSERT_TRUE(::SetDlgItemTextW(root, 4, L"4000"));
	::SendDlgItemMessageW(root, 5, BM_CLICK, 0, 0);
	ASSERT_EQ(1, ListView_GetItemCount(table));
	wchar_t cell[64]{};
	ListView_GetItemText(table, 0, 0, cell, 64);
	EXPECT_STREQ(L"127.0.0.1:8000", cell);
	ListView_GetItemText(table, 0, 1, cell, 64);
	EXPECT_STREQ(L"", cell);
	panel.Deactivate();
	*state = PortTunnelState::Ready;
	EXPECT_FALSE(panel.ForwardedLocalPort(8000));
	panel.Poll();
	EXPECT_EQ(4000, panel.ForwardedLocalPort(8000));
	EXPECT_FALSE(panel.ForwardedLocalPort(4000));
	EXPECT_FALSE(panel.ForwardedLocalPort(0));
	EXPECT_EQ(0, retired);
	ListView_GetItemText(table, 0, 1, cell, 64);
	EXPECT_STREQ(L"127.0.0.1:4000", cell);
	::SendDlgItemMessageW(root, 6, BM_CLICK, 0, 0);
	EXPECT_FALSE(panel.ForwardedLocalPort(8000));
	EXPECT_EQ(1, retired);
	ListView_GetItemText(table, 0, 1, cell, 64);
	EXPECT_STREQ(L"", cell);
	panel.Disconnect();
	EXPECT_FALSE(panel.ForwardedLocalPort(8000));
	EXPECT_EQ(0, ListView_GetItemCount(table));
	EXPECT_FALSE(::IsWindowEnabled(::GetDlgItem(root, 5)));
	panel.Close();
	EXPECT_FALSE(::IsWindow(root));
}

class TestSocket final {
public:
	explicit TestSocket(SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) : m_socket(socket) {}
	~TestSocket() { Close(); }
	TestSocket(const TestSocket&) = delete;
	TestSocket& operator=(const TestSocket&) = delete;
	SOCKET Get() const { return m_socket; }
	bool IsOpen() const noexcept { return m_socket != INVALID_SOCKET; }
	void Close()
	{
		if (IsOpen()) ::closesocket(m_socket);
		m_socket = INVALID_SOCKET;
	}
	std::uint16_t Bind()
	{
		sockaddr_in address{};
		address.sin_family = AF_INET;
		address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
		int size = sizeof(address);
		if (::bind(m_socket, reinterpret_cast<sockaddr*>(&address), size) != 0 ||
			::getsockname(m_socket, reinterpret_cast<sockaddr*>(&address), &size) != 0) return 0;
		return ::ntohs(address.sin_port);
	}
	bool Connect(std::uint16_t port) const
	{
		sockaddr_in address{};
		address.sin_family = AF_INET;
		address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
		address.sin_port = ::htons(port);
		return ::connect(m_socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
	}
	bool Readable() const
	{
		fd_set set{};
		FD_SET(m_socket, &set);
		timeval timeout{ 5, 0 };
		return ::select(0, &set, nullptr, nullptr, &timeout) == 1;
	}
	std::string Receive(std::size_t size) const
	{
		std::string response(size, '\0');
		std::size_t offset = 0;
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(8);
		while (offset < size && std::chrono::steady_clock::now() < until && Readable()) {
			const int count = ::recv(m_socket, response.data() + offset, static_cast<int>(size - offset), 0);
			if (count <= 0) break;
			offset += count;
		}
		response.resize(offset);
		return response;
	}

private:
	SOCKET m_socket;
};

bool WaitForTerminalStart(PortForwardingController& controller)
{
	const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(18);
	while (std::chrono::steady_clock::now() < until) {
		if (controller.Poll()) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
	}
	return false;
}

// Run the real stdio helper and socket pump locally, without needing SSH
// credentials or a WSL distribution. No interpreter is installed or searched.
TEST(PortForwardingController, LocalRelayExchangesBinaryBytesAndReleasesListener)
{
	wchar_t python[32768]{};
	const auto length = ::GetEnvironmentVariableW(L"SAKURA_DEBUGPY_TEST_PYTHON", python, 32768);
	if (!length) GTEST_SKIP() << "Set SAKURA_DEBUGPY_TEST_PYTHON to an absolute test interpreter path.";
	ASSERT_LT(length, 32768u);
	WSADATA startup{};
	ASSERT_EQ(0, ::WSAStartup(MAKEWORD(2, 2), &startup));
	struct Cleanup { ~Cleanup() { ::WSACleanup(); } } cleanup;
	TestSocket server, reservation;
	const auto remote = server.Bind();
	const auto local = reservation.Bind();
	ASSERT_NE(0, remote);
	ASSERT_NE(0, local);
	ASSERT_EQ(0, ::listen(server.Get(), 4));
	PortForwardingController controller([&](const PortConnection&, std::uint16_t source, std::uint16_t target) {
		return detail::StartRelay({ .executable = python }, source, target);
	});
	ASSERT_TRUE(controller.SetConnection(Session(1)));
	ASSERT_TRUE(controller.Forward(remote, local));
	ASSERT_TRUE(WaitForTerminalStart(controller));
	ASSERT_EQ(EPortForwardingState::Failed, controller.Snapshot().Ports().at(0).State());
	reservation.Close();
	ASSERT_TRUE(controller.Forward(remote, local));
	ASSERT_TRUE(WaitForTerminalStart(controller));
	ASSERT_EQ(EPortForwardingState::Forwarded, controller.Snapshot().Ports().at(0).State());
	ASSERT_TRUE(server.Readable());
	TestSocket probe(::accept(server.Get(), nullptr, nullptr));
	ASSERT_TRUE(probe.IsOpen());
	probe.Close();
	TestSocket client;
	ASSERT_TRUE(client.Connect(local));
	const std::string payload("ping\n\0\x1a", 7);
	ASSERT_EQ(7, ::send(client.Get(), payload.data(), 7, 0));
	ASSERT_TRUE(server.Readable());
	TestSocket destination(::accept(server.Get(), nullptr, nullptr));
	ASSERT_TRUE(destination.IsOpen());
	EXPECT_EQ(payload, destination.Receive(payload.size()));
	ASSERT_EQ(4, ::send(destination.Get(), "pong", 4, 0));
	EXPECT_EQ("pong", client.Receive(4));
	controller.Disconnect();
	EXPECT_TRUE(controller.Snapshot().Ports().empty());
	EXPECT_TRUE(client.Readable());
	EXPECT_TRUE(client.Receive(1).empty());
	TestSocket after;
	EXPECT_FALSE(after.Connect(local));
}

std::wstring PortTestSetting(const wchar_t* name)
{
	const DWORD capacity = ::GetEnvironmentVariableW(name, nullptr, 0);
	if (!capacity || capacity > 32768) return {};
	std::wstring text(capacity, L'\0');
	const DWORD length = ::GetEnvironmentVariableW(name, text.data(), capacity);
	if (!length || length >= capacity) return {};
	text.resize(length);
	return text;
}

// Exercise the actual relay using the same launcher as the product. The SSH
// test alone supplies -F. Never consult user SSH config or the running agent.
void ExerciseRemotePorts(PortConnection session, const std::wstring& sshConfig)
{
	const auto requested = PortTestSetting(L"SAKURA_PORTS_TEST_HTTP_PORT");
	const auto folder = PortTestSetting(L"SAKURA_REMOTE_TEST_FOLDER");
	if (requested.empty() || session.target.empty() || folder.empty()) GTEST_SKIP() << "No opted-in remote HTTP fixture.";
	ASSERT_LE(requested.size(), 5u);
	unsigned int number = 0;
	for (auto value : requested) {
		ASSERT_TRUE(value >= L'0' && value <= L'9');
		number = number * 10 + static_cast<unsigned int>(value - L'0');
	}
	ASSERT_GE(number, 1u);
	ASSERT_LE(number, 65535u);
	const auto remotePort = static_cast<std::uint16_t>(number);
	if (session.transport == PortConnection::Transport::Ssh) {
		ASSERT_TRUE(sshConfig.size() >= 4 && sshConfig[1] == L':' &&
			(sshConfig[2] == L'\\' || sshConfig[2] == L'/')) << "An absolute SSH fixture config is required.";
		const auto attributes = ::GetFileAttributesW(sshConfig.c_str());
		ASSERT_NE(INVALID_FILE_ATTRIBUTES, attributes);
		ASSERT_FALSE(attributes & FILE_ATTRIBUTE_DIRECTORY);
	}

	remote::RemoteSessionSnapshot snapshot;
	snapshot.options = { session.transport == PortConnection::Transport::Ssh
		? remote::RemoteKind::Ssh : remote::RemoteKind::Wsl, session.target, folder };
	auto transport = session.transport == PortConnection::Transport::Ssh
		? remote::CreateRemoteTestProcess(sshConfig) : remote::CreateRemoteProcess();
	ASSERT_TRUE(transport);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
	ASSERT_TRUE(transport->Open(snapshot.options, {}, deadline).errorCode.empty());
	ASSERT_TRUE(remote::RemoteHandshake(*transport, {}, deadline, snapshot).errorCode.empty());
	session.identity = remote::BuildRemoteProjectIdentity(snapshot);
	ASSERT_TRUE(transport->Close());
	ASSERT_TRUE(session.IsValid());

	WSADATA startup{};
	ASSERT_EQ(0, ::WSAStartup(MAKEWORD(2, 2), &startup));
	struct Cleanup { ~Cleanup() { ::WSACleanup(); } } cleanup;
	PortForwardingController controller([&](const PortConnection& connection, std::uint16_t source,
		std::uint16_t target) -> std::unique_ptr<IPortTunnel> {
		if (connection.transport == PortConnection::Transport::Wsl) return StartPortTunnel(connection, source, target);
		auto launch = detail::BuildRelayLaunch(connection);
		if (!launch || !launch->identity || sshConfig.empty()) return {};
		launch->arguments.insert(launch->arguments.begin(),
			{ L"-F", sshConfig, L"-oIdentitiesOnly=yes", L"-oIdentityAgent=none", L"-oGlobalKnownHostsFile=none" });
		return detail::StartRelay(std::move(*launch), source, target);
	});
	TestSocket first, second;
	const auto firstPort = first.Bind();
	const auto secondPort = second.Bind();
	ASSERT_NE(0, firstPort);
	ASSERT_NE(0, secondPort);
	ASSERT_NE(firstPort, secondPort);
	ASSERT_TRUE(controller.SetConnection(session));
	ASSERT_TRUE(controller.Forward(remotePort, firstPort));
	ASSERT_TRUE(WaitForTerminalStart(controller));
	const auto conflict = controller.Snapshot().Ports().at(0);
	ASSERT_EQ(EPortForwardingState::Failed, conflict.State());
	ASSERT_TRUE(conflict.Error().has_value());
	EXPECT_EQ(static_cast<std::uint32_t>(PortTunnelState::AddressUnavailable), conflict.Error()->Code());
	EXPECT_FALSE(conflict.LocalAddress());
	first.Close();
	auto stale = session;
	++stale.epoch;
	stale.identity->inode = stale.identity->inode == 1 ? 2 : 1;
	ASSERT_TRUE(controller.SetConnection(stale));
	ASSERT_TRUE(controller.Forward(remotePort, firstPort));
	ASSERT_TRUE(WaitForTerminalStart(controller));
	const auto mismatch = controller.Snapshot().Ports().at(0);
	ASSERT_EQ(EPortForwardingState::Failed, mismatch.State());
	EXPECT_FALSE(mismatch.LocalAddress());
	EXPECT_FALSE(controller.ForwardedLocalPort(remotePort));
	TestSocket rejected;
	EXPECT_FALSE(rejected.Connect(firstPort));
	session.epoch = stale.epoch + 1;
	ASSERT_TRUE(controller.SetConnection(session));
	for (const auto local : { firstPort, secondPort }) {
		if (local == secondPort) {
			second.Close();
			++session.epoch;
			ASSERT_TRUE(controller.SetConnection(session));
		}
		ASSERT_TRUE(controller.Forward(remotePort, local));
		const auto pending = controller.Snapshot().Ports().at(0);
		EXPECT_EQ(EPortForwardingState::Forwarding, pending.State());
		EXPECT_FALSE(pending.LocalAddress());
		ASSERT_TRUE(WaitForTerminalStart(controller));
		const auto active = controller.Snapshot().Ports().at(0);
		ASSERT_EQ(EPortForwardingState::Forwarded, active.State());
		EXPECT_EQ(session.epoch, active.Owner().Generation());
		EXPECT_EQ(EPortPrivacy::ConstantPrivate, active.Privacy());
		EXPECT_EQ(remotePort, active.RemoteEndpoint().Port());
		EXPECT_EQ(local, controller.ForwardedLocalPort(remotePort));
		EXPECT_EQ("127.0.0.1:" + std::to_string(local), active.LocalAddress());
		TestSocket client;
		ASSERT_TRUE(client.Connect(local));
		constexpr char request[] = "GET / HTTP/1.0\r\nHost: localhost\r\nConnection: close\r\n\r\n";
		constexpr int requestLength = sizeof(request) - 1;
		ASSERT_EQ(requestLength, ::send(client.Get(), request, requestLength, 0));
		const auto reply = client.Receive(8192);
		ASSERT_TRUE(reply.starts_with("HTTP/1.0 200 ") || reply.starts_with("HTTP/1.1 200 "));
		const auto separator = reply.find("\r\n\r\n");
		ASSERT_NE(std::string::npos, separator);
		const auto body = reply.substr(separator + 4);
		ASSERT_TRUE(body == "sakura-ports-ok" || body == "sakura-ports-ok\n" || body == "sakura-ports-ok\r\n");
		client.Close();
		if (local == firstPort) {
			// Optional manual check. Keep the actual controller-owned listener open
			// only for the disposable HTTP fixture. A timer cannot prove a browser visit.
			if (PortTestSetting(L"SAKURA_PORTS_TEST_BROWSER") == L"1") {
				std::cout << "Browser check (45 s) http://127.0.0.1:" << local << "/" << std::endl;
				std::this_thread::sleep_for(std::chrono::seconds(45));
			}
			controller.Disconnect();
			EXPECT_FALSE(controller.SetConnection(session));
			EXPECT_TRUE(controller.Snapshot().Ports().empty());
		} else {
			ASSERT_TRUE(controller.Stop(remotePort));
			EXPECT_EQ(EPortForwardingState::Stopped, controller.Snapshot().Ports().at(0).State());
		}
		EXPECT_FALSE(controller.Poll());
		TestSocket closed;
		EXPECT_FALSE(closed.Connect(local));
	}
	controller.Disconnect();
}

TEST(PortForwardingController, WslWorkspaceLoopbackForwarding)
{
	ExerciseRemotePorts({ PortConnection::Transport::Wsl, PortTestSetting(L"SAKURA_REMOTE_TEST_WSL_DISTRO"), 1 }, {});
}

TEST(PortForwardingController, SshWorkspaceLoopbackForwarding)
{
	ExerciseRemotePorts({ PortConnection::Transport::Ssh, PortTestSetting(L"SAKURA_REMOTE_TEST_SSH_HOST"), 1 },
		PortTestSetting(L"SAKURA_REMOTE_TEST_SSH_CONFIG"));
}

} // namespace
} // namespace workbench::ports
