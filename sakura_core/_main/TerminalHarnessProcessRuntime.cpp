/*! @file @brief Editor-process owner for the integrated terminal control plane. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "_main/TerminalHarnessProcessRuntime.h"

#include <sakura/harnessbridge/HarnessBridgeAuthenticatedSession.h>
#include <sakura/harnessbridge/HarnessBridgeCapability.h>
#include <sakura/harnessbridge/HarnessBridgeEnvironment.h>
#include <sakura/harnessbridge/HarnessBridgeOperationDispatcher.h>
#include <sakura/harnessbridge/HarnessBridgeSecurity.h>
#include <sakura/harnessbridge/HarnessBridgeServiceHost.h>

#include "terminal/DefaultTerminalLaunchProfileService.h"
#include "terminal/tmux/TmuxRuntimeAdapter.h"
#include "terminal/tmux/TmuxWaitChannelService.h"

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <system_error>
#include <utility>

#pragma comment(lib, "bcrypt.lib")

namespace {

using namespace platform::harnessbridge;

bool FillRandom(std::span<std::uint8_t> value) noexcept
{
	return !value.empty() && BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, value.data(),
		static_cast<ULONG>(value.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG))
		&& std::any_of(value.begin(), value.end(), [](const auto byte) { return byte != 0; });
}

std::optional<std::uint64_t> RandomNonzeroU64() noexcept
{
	std::array<std::uint8_t, sizeof(std::uint64_t)> bytes{};
	if (!FillRandom(bytes)) return std::nullopt;
	std::uint64_t value{};
	for (std::size_t index = 0; index < bytes.size(); ++index) {
		value |= static_cast<std::uint64_t>(bytes[index]) << (index * 8);
	}
	return value == 0 ? std::nullopt : std::optional<std::uint64_t>(value);
}

std::optional<std::uint64_t> QueryProcessCreationTime(const std::uint32_t pid) noexcept
{
	if (pid == 0) return std::nullopt;
	const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!process) return std::nullopt;
	FILETIME creation{}, exitTime{}, kernelTime{}, userTime{};
	const bool succeeded = ::GetProcessTimes(process, &creation, &exitTime, &kernelTime, &userTime) != FALSE;
	::CloseHandle(process);
	if (!succeeded) return std::nullopt;
	ULARGE_INTEGER value{};
	value.LowPart = creation.dwLowDateTime;
	value.HighPart = creation.dwHighDateTime;
	return value.QuadPart == 0 ? std::nullopt : std::optional<std::uint64_t>(value.QuadPart);
}

std::optional<std::wstring> Utf8ToWide(const std::string_view value)
{
	if (value.empty() || value.size() > 127) return std::nullopt;
	const int count = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
		static_cast<int>(value.size()), nullptr, 0);
	if (count <= 0) return std::nullopt;
	std::wstring result(static_cast<std::size_t>(count), L'\0');
	if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
		static_cast<int>(value.size()), result.data(), count) != count) return std::nullopt;
	return result;
}

bool HasTrustedTools(const std::filesystem::path& directory) noexcept
{
	return platform::foundation::CallbackBoundary::Invoke([&] {
		std::error_code error;
		if (!directory.is_absolute() || !std::filesystem::is_directory(directory, error)) return false;
		for (const auto* name : { L"sakura-tmux.exe", L"tmux.exe", L"sakura-harness.exe" }) {
			if (!std::filesystem::is_regular_file(directory / name, error)) return false;
		}
		return true;
	}, []() noexcept { return false; });
}

HarnessBridgeTargetDescriptor ToBridgeTarget(const terminal::TerminalTargetCoordinate& source)
{
	return {
		.profileId = source.profileId, .profileGeneration = source.profileGeneration.value,
		.editorId = source.editorId.value, .bridgeEpoch = source.bridgeEpoch.value,
		.runtimeGeneration = source.runtimeGeneration.value, .instanceGeneration = source.instanceGeneration,
		.sessionId = source.sessionId.value, .windowId = source.windowId.value,
		.paneId = source.paneId.value, .instanceId = source.instanceId.value,
	};
}

terminal::TerminalTargetCoordinate ToTerminalTarget(const HarnessBridgeTargetDescriptor& source)
{
	terminal::TerminalTargetCoordinate target;
	target.profileId = source.profileId;
	target.profileGeneration = { source.profileGeneration };
	target.editorId.value = source.editorId;
	target.bridgeEpoch = { source.bridgeEpoch };
	target.runtimeGeneration = { source.runtimeGeneration };
	target.instanceGeneration = source.instanceGeneration;
	target.sessionId = { source.sessionId };
	target.windowId = { source.windowId };
	target.paneId = { source.paneId };
	target.instanceId = { source.instanceId };
	return target;
}

//! Each runtime generation owns a distinct launch/revocation target. A delayed
//! completion from an old runtime must never revoke a new instance's grant.
class TerminalLaunchContext final {
public:
	TerminalLaunchContext(terminal::TerminalTargetCoordinate coordinate, std::wstring endpoint,
		std::filesystem::path tools)
		: coordinateBase(std::move(coordinate)), endpointHash(std::move(endpoint)),
		  terminalToolsDirectory(std::move(tools)) {}

	CHarnessBridgeCapabilityStore& Store() noexcept { return capabilities; }

	void SetReady(bool value) noexcept
	{
		const std::lock_guard lock(capabilityMutex);
		ready = value;
	}

	[[nodiscard]] bool IsReady() noexcept
	{
		const std::lock_guard lock(capabilityMutex);
		return ready;
	}

	void RevokeAll() noexcept
	{
		const std::lock_guard lock(capabilityMutex);
		instanceCapabilities.clear();
		capabilities.RevokeAll();
	}

	void DecorateLaunch(const terminal::TerminalCreateRequest& request,
		terminal::TerminalLaunchOptions& launch)
	{
		const auto eraseHarness = [&launch] {
			launch.OverrideEnvironment({ std::wstring(kHarnessEndpointEnvironmentName), std::nullopt });
			launch.OverrideEnvironment({ std::wstring(kHarnessTargetEnvironmentName), std::nullopt });
			launch.OverrideEnvironment({ std::wstring(kHarnessCapabilityEnvironmentName), std::nullopt });
		};
		if (request.Origin() != terminal::TerminalInstanceOrigin::Interactive
			|| request.EnvironmentPolicy() != terminal::TerminalChildEnvironmentPolicy::InteractiveWithHarnessShim) {
			eraseHarness();
			return;
		}
		const std::lock_guard lock(capabilityMutex);
		if (!ready || !request.InstanceId().IsValid()
			|| request.InstanceGeneration() == 0 || !request.SessionId().IsValid()
			|| !request.PaneId().IsValid() || !request.WindowId() || !request.WindowId()->IsValid()) {
			launch.InvalidateCommand();
			return;
		}

		auto coordinate = coordinateBase;
		coordinate.instanceGeneration = request.InstanceGeneration();
		coordinate.sessionId = request.SessionId();
		coordinate.windowId = *request.WindowId();
		coordinate.paneId = request.PaneId();
		coordinate.instanceId = request.InstanceId();
		const auto target = ToBridgeTarget(coordinate);
		const auto credential = capabilities.Issue(HarnessCapabilityContext::ForTerminalJob(target),
			EHarnessGrant::Message | EHarnessGrant::ConsoleRead | EHarnessGrant::SendInput
				| EHarnessGrant::ManageTerminal,
			std::chrono::steady_clock::time_point::max());
		const auto endpointValue = EncodeHarnessEndpointEnvironment(endpointHash);
		const auto targetValue = EncodeHarnessTargetEnvironment(target);
		const auto credentialValue = credential ? EncodeHarnessCapabilityEnvironment(*credential) : std::nullopt;
		if (!credential || !endpointValue || !targetValue || !credentialValue) {
			if (credential) capabilities.Revoke(credential->id);
			launch.InvalidateCommand();
			return;
		}
		instanceCapabilities[request.InstanceId()] = credential->id;
		launch.OverrideEnvironment({ std::wstring(kHarnessEndpointEnvironmentName), *endpointValue });
		launch.OverrideEnvironment({ std::wstring(kHarnessTargetEnvironmentName), *targetValue });
		launch.OverrideEnvironment({ std::wstring(kHarnessCapabilityEnvironmentName), *credentialValue });
		launch.OverrideEnvironment({ L"NoDefaultCurrentDirectoryInExePath", std::wstring(L"1") });
		launch.PrependChildPath(terminalToolsDirectory.native());
	}

	void OnRuntimeEvent(const terminal::TerminalInstanceEvent& event) noexcept
	{
		if (event.kind != terminal::TerminalInstanceEventKind::Completed) return;
		HarnessOpaqueId credential;
		{
			const std::lock_guard lock(capabilityMutex);
			const auto current = instanceCapabilities.find(event.coordinate.instanceId);
			if (current == instanceCapabilities.end()) return;
			credential = current->second;
			instanceCapabilities.erase(current);
		}
		capabilities.Revoke(credential);
	}

private:
	const terminal::TerminalTargetCoordinate coordinateBase;
	const std::wstring endpointHash;
	const std::filesystem::path terminalToolsDirectory;
	CHarnessBridgeCapabilityStore capabilities;
	std::mutex capabilityMutex;
	std::map<terminal::TerminalInstanceId, HarnessOpaqueId> instanceCapabilities;
	bool ready{};
};

} // namespace

struct CTerminalHarnessProcessRuntime::Impl final {
	explicit Impl(TerminalHarnessProcessRuntimeOptions value) : options(std::move(value)) {}

	[[nodiscard]] bool Start(std::wstring& diagnostic) noexcept;
	void Stop() noexcept;
	[[nodiscard]] bool IsReady() const noexcept { return launches && launches->IsReady(); }
	[[nodiscard]] auto RuntimeService() const noexcept { return runtime; }
	[[nodiscard]] auto LaunchProfiles() const noexcept { return profiles; }

private:
	bool InitializeIdentity(std::wstring& diagnostic)
	{
		if (options.ProfileId().empty() || options.ProfileGeneration() == 0) {
			diagnostic = L"Terminal Harness identity is incomplete.";
			return false;
		}
		const auto profileWide = Utf8ToWide(options.ProfileId());
		const auto epoch = RandomNonzeroU64();
		const auto generation = RandomNonzeroU64();
		if (!profileWide || !epoch || !generation || !FillRandom(editorId) || !FillRandom(bridgeId)) {
			diagnostic = L"Terminal Harness identity generation failed.";
			return false;
		}
		profileIdWide = *profileWide;
		bridgeEpoch = *epoch;
		runtimeGeneration = *generation;
		endpointHash = ComputeHarnessEndpointHash(profileIdWide, editorId, bridgeEpoch);
		if (endpointHash.empty()) {
			diagnostic = L"Terminal Harness endpoint identity generation failed.";
			return false;
		}
		return true;
	}

	[[nodiscard]] bool BindLaunches(std::shared_ptr<TerminalLaunchContext> context)
	{
		auto route = runtime->ObserveEvents(context, &TerminalLaunchContext::OnRuntimeEvent);
		if (!route) return false;
		runtimeSubscription = std::move(route);
		launches = std::move(context);
		return true;
	}

	void DisableLaunches() noexcept
	{
		if (launches) launches->SetReady(false);
	}

	void StopLaunches() noexcept
	{
		runtimeSubscription.Reset();
		if (launches) launches->RevokeAll();
	}

	std::shared_ptr<TerminalLaunchContext> launches;
	terminal::TerminalSubscription runtimeSubscription;
	const TerminalHarnessProcessRuntimeOptions options;
	std::wstring profileIdWide;
	std::array<std::uint8_t, 16> editorId{};
	std::array<std::uint8_t, 16> bridgeId{};
	std::uint64_t bridgeEpoch{};
	std::uint64_t runtimeGeneration{};
	std::wstring endpointHash;
	std::shared_ptr<terminal::CDefaultTerminalLaunchProfileService> profiles;
	std::shared_ptr<terminal::CTerminalRuntimeService> runtime;
	// Shutdown is terminal for a channel service. A new runtime generation
	// owns fresh channels, which must outlive the adapter borrowing them.
	std::optional<terminal::tmux::TmuxWaitChannelService> waitChannels;
	std::unique_ptr<terminal::tmux::TmuxRuntimeAdapter> tmux;
	std::shared_ptr<CHarnessBridgeAuthenticatedSessionFactory> sessionFactory;
	std::unique_ptr<CHarnessBridgeServiceHost> host;
};

CTerminalHarnessProcessRuntime::CTerminalHarnessProcessRuntime(TerminalHarnessProcessRuntimeOptions options)
	: m_impl(std::make_unique<Impl>(std::move(options)))
{
}

CTerminalHarnessProcessRuntime::~CTerminalHarnessProcessRuntime()
{
	Stop();
}

bool CTerminalHarnessProcessRuntime::Start(std::wstring& diagnostic) noexcept
{
	return m_impl->Start(diagnostic);
}

bool CTerminalHarnessProcessRuntime::Impl::Start(std::wstring& diagnostic) noexcept
{
	// Contain allocations in identity construction, listener registration,
	// and error formatting at the owner that can undo every partial stage.
	return platform::foundation::CallbackBoundary::Invoke([&] {
		if (IsReady()) {
			diagnostic.clear();
			return true;
		}
		if (runtime) Stop();
		if (!InitializeIdentity(diagnostic)) return false;
		const bool trustedTools = HasTrustedTools(options.TerminalToolsDirectory());
		profiles = std::make_shared<terminal::CDefaultTerminalLaunchProfileService>();
		terminal::TerminalTargetCoordinate coordinateBase;
		coordinateBase.profileId = options.ProfileId();
		coordinateBase.profileGeneration = { options.ProfileGeneration() };
		coordinateBase.editorId.value = editorId;
		coordinateBase.bridgeEpoch = { bridgeEpoch };
		coordinateBase.runtimeGeneration = { runtimeGeneration };

		auto boundCreateSession = [](terminal::TerminalSessionCallbacks callbacks) {
			return std::make_unique<terminal::CTerminalSession>(
				terminal::CreateConPtyTerminalBackend(), std::move(callbacks));
		};
		auto boundResolveLaunch = [catalog = profiles](const terminal::TerminalSize size,
			const std::wstring_view workingDirectory) {
			return catalog->Resolve(size, workingDirectory);
		};
		const auto context = std::make_shared<TerminalLaunchContext>(coordinateBase,
			endpointHash, options.TerminalToolsDirectory());
		auto boundDecorateLaunch = [weak = std::weak_ptr<TerminalLaunchContext>(context)](
			const terminal::TerminalCreateRequest& request, terminal::TerminalLaunchOptions& launch) {
			if (const auto owner = weak.lock()) owner->DecorateLaunch(request, launch);
			else launch.InvalidateCommand();
		};
		auto boundDefaultWorkingDirectory = options.DefaultWorkingDirectory().native();
		auto boundCoordinateBase = coordinateBase;
		terminal::TerminalRuntimeServiceDependencies dependencies{
			std::move(boundCreateSession), std::move(boundResolveLaunch), std::move(boundDecorateLaunch),
			{}, std::move(boundCoordinateBase), std::move(boundDefaultWorkingDirectory), { 80, 24 } };
		runtime = std::make_shared<terminal::CTerminalRuntimeService>(
			std::move(dependencies), terminal::TerminalRuntimeGeneration{ runtimeGeneration });
		if (!BindLaunches(context)) {
			diagnostic = L"Terminal Harness could not observe terminal completion.";
			Stop();
			return false;
		}
		waitChannels.emplace();
		tmux = std::make_unique<terminal::tmux::TmuxRuntimeAdapter>(
			*runtime,
			[service = runtime] { return service->CollectionSnapshot(); },
			[service = runtime](const terminal::TerminalInstanceId id)
				-> std::optional<terminal::TerminalInstanceSnapshot> {
				const auto* instance = service->Instance(id);
				return instance ? std::optional<terminal::TerminalInstanceSnapshot>(instance->Snapshot())
					: std::nullopt;
			},
			*waitChannels);

		const HarnessBridgeSessionFences fences{ ToBridgeTarget(coordinateBase), bridgeId };
		HarnessBridgePeerProcessCallbacks processCallbacks;
		processCallbacks.queryCreationTime = QueryProcessCreationTime;
		processCallbacks.isJobMember = [this](const HarnessBridgeTargetDescriptor& target,
			const std::uint32_t pid, const std::uint64_t creationTime) {
			return runtime && runtime->OwnsProcess(ToTerminalTarget(target), pid, creationTime);
		};
		sessionFactory = std::make_shared<CHarnessBridgeAuthenticatedSessionFactory>(
			fences, launches->Store(), std::move(processCallbacks),
			[this](const HarnessBridgeSessionContext&, const HarnessBridgeFrame&) {
				if (!host || !tmux) return std::shared_ptr<IHarnessBridgeOperationDispatcher>{};
				return std::static_pointer_cast<IHarnessBridgeOperationDispatcher>(
					std::make_shared<CHarnessBridgeOperationDispatcher>(
						&host->Broker(), tmux.get(), HarnessBridgeOperationDispatcherOptions{}));
			}, HarnessBridgeAuthenticatedSessionOptions{});
		host = std::make_unique<CHarnessBridgeServiceHost>(sessionFactory);

		const auto pid = ::GetCurrentProcessId();
		const HarnessEditorEndpointDescriptor descriptor{
			.endpointHash = endpointHash, .profileId = profileIdWide,
			.editorId = editorId, .bridgeId = bridgeId,
			.profileGeneration = options.ProfileGeneration(),
			.bridgeEpoch = bridgeEpoch, .runtimeGeneration = runtimeGeneration,
			.lifecycle = EHarnessBridgeLifecycle::Starting, .serverPid = pid,
			.serverProcessCreationTime = QueryProcessCreationTime(pid).value_or(0),
			.pipeName = BuildHarnessPipeName(endpointHash),
		};
		if (descriptor.serverProcessCreationTime == 0
			|| host->Start(descriptor, diagnostic) != EHarnessBridgeHostStartResult::Started) {
			if (diagnostic.empty()) diagnostic = L"Terminal Harness Bridge failed to start.";
			return false;
		}
		if (!trustedTools) {
			diagnostic = L"Terminal Harness tools are missing from the trusted Sakura terminal-tools directory.";
			host->Stop();
			return false;
		}
		launches->SetReady(true);
		diagnostic.clear();
		return true;
	}, [&]() noexcept {
		Stop();
		diagnostic.clear();
		(void)platform::foundation::CallbackBoundary::Try([&] {
			diagnostic = L"Terminal Harness composition raised an unexpected error.";
		});
		return false;
	});
}

void CTerminalHarnessProcessRuntime::Stop() noexcept
{
	m_impl->Stop();
}

void CTerminalHarnessProcessRuntime::Impl::Stop() noexcept
{
	DisableLaunches();
	if (host) host->Stop();
	if (tmux) tmux->BeginShutdown();
	StopLaunches();
	if (runtime) {
		runtime->BeginClose();
		static_cast<void>(runtime->WaitForClose(std::chrono::steady_clock::now()
			+ terminal::CTerminalSession::kGracefulCloseTimeout
			+ terminal::CTerminalSession::kForcedCloseTimeout));
	}
	host.reset();
	sessionFactory.reset();
	tmux.reset();
	waitChannels.reset();
	runtime.reset();
	profiles.reset();
	launches.reset();
}

std::shared_ptr<terminal::CTerminalRuntimeService>
CTerminalHarnessProcessRuntime::RuntimeService() const noexcept
{
	return m_impl->RuntimeService();
}

std::shared_ptr<terminal::CDefaultTerminalLaunchProfileService>
CTerminalHarnessProcessRuntime::LaunchProfiles() const noexcept
{
	return m_impl->LaunchProfiles();
}

bool CTerminalHarnessProcessRuntime::IsReady() const noexcept
{
	return m_impl && m_impl->IsReady();
}
