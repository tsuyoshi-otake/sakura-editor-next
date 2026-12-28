/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <utility>
#include <future>
#include <memory>
#include <stdexcept>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <sakura/request/RequestService.h>

#include "update/IUpdateService.h"
#include "update/UpdateAutoCheckTimer.h"
#include "update/UpdateExecutor.h"
#include "update/UpdateService.h"
#include "update/UpdateTypes.h"
#include "update/UpdateVersion.h"

namespace {

using platform::request::ERequestOutcome;
using platform::request::ETransportFailure;
using platform::request::HttpResponse;
using platform::request::IRequestCancellation;
using platform::request::IRequestService;
using platform::request::Request;
using platform::request::RequestResult;

using update::EPendingUpdateOutcome;
using update::EUpdateMode;
using update::EUpdateStateType;
using update::EUpdateType;
using update::IUpdateDigest;
using update::IUpdateExecutor;
using update::IUpdateInstallLocation;
using update::IUpdateLauncher;
using update::IUpdateScheduler;
using update::IUpdateStagingStore;
using update::InstallerInvocation;
using update::RunPendingUpdate;
using update::UpdateInstallTarget;
using update::UpdateManifest;
using update::UpdateService;
using update::UpdateServiceDependencies;
using update::UpdateServiceOptions;
using update::UpdateState;
using update::UpdateVersion;

constexpr UpdateVersion kCurrentVersion{ 3, 1, 0, 7221 };
constexpr UpdateVersion kNewerVersion{ 3, 1, 0, 7300 };
constexpr std::uint64_t kPayloadSize = 32;
constexpr std::wstring_view kPayloadDigest = L"8d45e72d30a2294a4d8ae5b9c82c1df424af2fb1c2deeb36264611d6ac5f5109";
constexpr std::wstring_view kInstallDirectory = LR"(C:\Program Files\sakura)";
constexpr std::wstring_view kDownloadUrl =
	L"https://github.com/tsuyoshi-otake/sakura-editor-next/releases/download/"
	L"v3.1.0-build.7300/sakura_install3-1-0-7300-x64.exe";

//! One stable release carrying this architecture's installer, sized and
//! digested to agree with `Payload()` below.
constexpr std::string_view kLatestRelease = R"({
	"tag_name": "v3.1.0-build.7300",
	"draft": false,
	"prerelease": false,
	"html_url": "https://github.com/tsuyoshi-otake/sakura-editor-next/releases/tag/v3.1.0-build.7300",
	"body": "The seventy-third build.",
	"assets": [
		{
			"name": "sakura_install3-1-0-7300-x64.exe",
			"state": "uploaded",
			"size": 32,
			"digest": "sha256:8d45e72d30a2294a4d8ae5b9c82c1df424af2fb1c2deeb36264611d6ac5f5109",
			"browser_download_url": "https://github.com/tsuyoshi-otake/sakura-editor-next/releases/download/v3.1.0-build.7300/sakura_install3-1-0-7300-x64.exe"
		}
	]
})";

//! The same release with the `digest` field absent. GitHub populates it for
//! every asset today, so this is the shape a future feed change — or a
//! malformed/non-SHA-256 digest that `ParseAssetDigest` refuses — would take.
constexpr std::string_view kLatestReleaseWithoutDigest = R"({
	"tag_name": "v3.1.0-build.7300",
	"draft": false,
	"prerelease": false,
	"html_url": "https://github.com/tsuyoshi-otake/sakura-editor-next/releases/tag/v3.1.0-build.7300",
	"body": "The seventy-third build.",
	"assets": [
		{
			"name": "sakura_install3-1-0-7300-x64.exe",
			"state": "uploaded",
			"size": 32,
			"browser_download_url": "https://github.com/tsuyoshi-otake/sakura-editor-next/releases/download/v3.1.0-build.7300/sakura_install3-1-0-7300-x64.exe"
		}
	]
})";

std::vector<std::uint8_t> Bytes(std::string_view text)
{
	return std::vector<std::uint8_t>(text.begin(), text.end());
}

std::vector<std::uint8_t> Payload()
{
	return std::vector<std::uint8_t>(static_cast<std::size_t>(kPayloadSize), std::uint8_t{ 0x53 });
}

RequestResult Ok(std::vector<std::uint8_t> body)
{
	return { ERequestOutcome::Success, ETransportFailure::None, HttpResponse{ 200, {}, std::move(body) } };
}

//! Answers the feed URL and the asset URL separately, so a test can break one
//! without disturbing the other, and records what it was asked for.
class FakeRequestService final : public IRequestService {
public:
	void AnswerFeed(RequestResult response) { feedResult = std::move(response); }
	void AnswerDownload(RequestResult response) { downloadResult = std::move(response); }
	//! Take ownership of the hook before invoking it so a reentrant request
	//! cannot accidentally fire the same cancellation twice.
	void BeforeNextResponse(std::function<void()> callback) { beforeAnswering = std::move(callback); }
	[[nodiscard]] const auto& Urls() const noexcept { return urls; }
	[[nodiscard]] bool SawCancellationToken() const noexcept { return sawCancellationToken; }

	RequestResult Execute(const Request& request, const IRequestCancellation* cancellation) override
	{
		urls.push_back(request.Url());
		if (cancellation != nullptr) sawCancellationToken = true;
		if (auto callback = std::exchange(beforeAnswering, {})) callback();
		return request.Url().find(L"api.github.com") != std::wstring::npos ? feedResult : downloadResult;
	}

private:
	RequestResult feedResult = Ok(Bytes(kLatestRelease));
	RequestResult downloadResult = Ok(Payload());
	std::function<void()> beforeAnswering;
	std::vector<std::wstring> urls;
	bool sawCancellationToken = false;
};

class FakeStagingStore final : public IUpdateStagingStore {
public:
	enum class Fault { None, WriteInstaller, WriteManifest };
	void RejectNext(Fault fault) noexcept { m_fault = fault; }

	void Restore(UpdateManifest staged, bool present = true)
	{
		manifest = std::move(staged);
		installerMatches = present;
	}
	[[nodiscard]] const auto& Manifest() const noexcept { return manifest; }
	[[nodiscard]] int StoreInstallerCalls() const noexcept { return storeInstallerCalls; }
	[[nodiscard]] int ClearManifestCalls() const noexcept { return clearManifestCalls; }
	[[nodiscard]] const auto& KeptBuild() const noexcept { return keptBuild; }
	[[nodiscard]] const auto& StoredBytes() const noexcept { return storedBytes; }

	std::optional<UpdateManifest> ReadManifest() override { return manifest; }

	bool WriteManifest(const UpdateManifest& written) override
	{
		if (m_fault == Fault::WriteManifest) {
			m_fault = Fault::None;
			return false;
		}
		manifest = written;
		return true;
	}

	void ClearManifest() noexcept override
	{
		++clearManifestCalls;
		manifest.reset();
	}

	std::optional<std::wstring> StoreInstaller(
		const UpdateVersion& version,
		std::wstring_view assetName,
		const std::vector<std::uint8_t>& bytes) override
	{
		++storeInstallerCalls;
		if (m_fault == Fault::WriteInstaller) {
			m_fault = Fault::None;
			return std::nullopt;
		}
		storedBytes = bytes;
		return LR"(C:\stage\)" + std::to_wstring(version.Revision()) + L"\\" + std::wstring(assetName);
	}

	bool InstallerMatches(std::wstring_view, std::uint64_t) override { return installerMatches; }

	std::wstring InstallLogPath(const UpdateVersion& version) override
	{
		return LR"(C:\stage\)" + std::to_wstring(version.Revision()) + LR"(\install.log)";
	}

	void RemoveOtherStagedBuilds(const UpdateVersion& keep) noexcept override { keptBuild = keep; }

private:
	Fault m_fault = Fault::None;
	std::optional<UpdateManifest> manifest;
	bool installerMatches = true;
	int storeInstallerCalls = 0;
	int clearManifestCalls = 0;
	std::optional<UpdateVersion> keptBuild;
	std::vector<std::uint8_t> storedBytes;
};

class FakeInstallLocation final : public IUpdateInstallLocation {
public:
	explicit FakeInstallLocation(EUpdateType type) : m_type(type) {}
	UpdateInstallTarget Resolve() override
	{
		if (m_type == EUpdateType::Archive) return {};
		return { EUpdateType::Setup, std::wstring(kInstallDirectory) };
	}
private:
	const EUpdateType m_type;
};

class FakeLauncher final : public IUpdateLauncher {
public:
	explicit FakeLauncher(bool succeeds = true) : launchSucceeds(succeeds) {}
	[[nodiscard]] const auto& Launched() const noexcept { return launched; }
	[[nodiscard]] const auto& OpenedUrl() const noexcept { return openedUrl; }

	bool LaunchInstaller(const InstallerInvocation& invocation) override
	{
		launched.emplace(invocation);
		return launchSucceeds;
	}

	bool OpenReleasePage(std::wstring_view url) override
	{
		openedUrl = url;
		return true;
	}
private:
	const bool launchSucceeds;
	std::optional<InstallerInvocation> launched;
	std::wstring openedUrl;
};

class FakeDigest final : public IUpdateDigest {
public:
	explicit FakeDigest(std::optional<std::wstring> digest) : m_digest(std::move(digest)) {}
	std::optional<std::wstring> ComputeSha256Hex(const std::vector<std::uint8_t>&) override { return m_digest; }
private:
	const std::optional<std::wstring> m_digest;
};

//! Runs the work where it was posted, so every transition is observable by the
//! line after the call that caused it.
class InlineExecutor final : public IUpdateExecutor {
public:
	void Post(std::function<void()> work) override
	{
		if (work) work();
	}
};

//! Records the one delayed item `UpdateService` ever arms, instead of waiting
//! on a real clock. `Fire()` takes ownership of the pending item before
//! invoking it, so a callback that reschedules itself (the periodic-poll case)
//! is observed as a fresh, distinct `pending` rather than this call recursing
//! into its own replacement.
class FakeScheduler final : public IUpdateScheduler {
public:
	[[nodiscard]] std::optional<std::chrono::milliseconds> Delay() const noexcept { return m_delay; }

	void PostDelayed(std::chrono::milliseconds delay, std::function<void()> work) override
	{
		m_delay = delay;
		m_work = std::move(work);
	}

	void Fire()
	{
		m_delay.reset();
		if (auto due = std::exchange(m_work, {})) due();
	}

private:
	std::optional<std::chrono::milliseconds> m_delay;
	std::function<void()> m_work;
};

//! Everything one service needs, assembled so a test can reach in and change a
//! single collaborator before constructing the service under test.
class Harness final {
	FakeRequestService requests;
	FakeStagingStore store;
	FakeInstallLocation installLocation;
	FakeLauncher launcher;
	FakeDigest digest;
	InlineExecutor executor;
	FakeScheduler scheduler;
	std::vector<EUpdateStateType> observed;

public:
	explicit Harness(EUpdateType type = EUpdateType::Setup,
		std::optional<std::wstring> digestValue = std::wstring(kPayloadDigest))
		: installLocation(type), digest(std::move(digestValue)) {}

	[[nodiscard]] const auto& Events() const noexcept { return observed; }
	[[nodiscard]] FakeRequestService& Network() noexcept { return requests; }
	[[nodiscard]] FakeStagingStore& Staging() noexcept { return store; }
	[[nodiscard]] const FakeLauncher& Launcher() const noexcept { return launcher; }
	[[nodiscard]] FakeScheduler& Timer() noexcept { return scheduler; }

	static UpdateServiceOptions Options(EUpdateMode mode = EUpdateMode::Default, std::size_t subscriptions = 256)
	{
		return { kCurrentVersion, L"https://github.com/tsuyoshi-otake/sakura-editor-next.git",
			L"x64", mode, true, subscriptions };
	}

	UpdateServiceDependencies Dependencies()
	{
		UpdateServiceDependencies dependencies;
		dependencies.requestService = &requests;
		dependencies.stagingStore = &store;
		dependencies.installLocation = &installLocation;
		dependencies.launcher = &launcher;
		dependencies.digest = &digest;
		dependencies.executor = &executor;
		dependencies.scheduler = &scheduler;
		return dependencies;
	}

	void Observe(UpdateService& service)
	{
		m_subscription = service.Observe([this](const UpdateState& state) { observed.push_back(state.Type()); });
		EXPECT_TRUE(m_subscription);
	}

private:
	update::UpdateSubscription m_subscription;
};

//! The manifest a previous session would have left behind for a staged update.
UpdateManifest StagedManifest(UpdateVersion version = kNewerVersion,
	std::wstring installer = LR"(C:\stage\7300\sakura_install3-1-0-7300-x64.exe)")
{
	return { version, L"v3.1.0-build.7300", std::move(installer), std::wstring(kInstallDirectory), kPayloadSize,
		std::wstring(kPayloadDigest), L"https://github.com/tsuyoshi-otake/sakura-editor-next/releases/tag/v3.1.0-build.7300" };
}

} // namespace

TEST(UpdateService, ContextIdentifiersRoundTripAndOnlyActionableStatesMapToCommands)
{
	using State = EUpdateStateType;
	const auto check = [](State state, std::string_view id, std::string_view command = {}) {
		EXPECT_EQ(id, update::UpdateStateTypeId(state));
		EXPECT_EQ(state, update::ParseUpdateStateTypeId(id));
		EXPECT_EQ(command, update::UpdateIndicatorCommandId(state));
		EXPECT_EQ(!command.empty(), update::IsActionableUpdateState(state));
	};
	check(State::Uninitialized, "uninitialized");
	check(State::Disabled, "disabled");
	check(State::Idle, "idle");
	check(State::CheckingForUpdates, "checking for updates");
	check(State::AvailableForDownload, "available for download", "update.downloadNow");
	check(State::Downloading, "downloading");
	check(State::Downloaded, "downloaded", "update.install");
	check(State::Updating, "updating");
	check(State::Ready, "ready", "update.restart");
	check(State::Overwriting, "overwriting");
	check(State::Cancelling, "cancelling");
	check(State::Restarting, "restarting");
	EXPECT_FALSE(update::ParseUpdateStateTypeId("checkingForUpdates"));
	EXPECT_FALSE(update::ParseUpdateStateTypeId("Ready"));
	EXPECT_FALSE(update::ParseUpdateStateTypeId(""));
}

TEST(UpdateService, ModeIdentifiersAreExact)
{
	const auto check = [](EUpdateMode mode, std::string_view id) {
		EXPECT_EQ(id, update::UpdateModeId(mode));
		EXPECT_EQ(mode, update::ParseUpdateModeId(id));
	};
	check(EUpdateMode::None, "none");
	check(EUpdateMode::Manual, "manual");
	check(EUpdateMode::Start, "start");
	check(EUpdateMode::Default, "default");
	EXPECT_FALSE(update::ParseUpdateModeId("Manual"));
	EXPECT_FALSE(update::ParseUpdateModeId("automatic"));
	EXPECT_FALSE(update::ParseUpdateModeId(""));
}

TEST(UpdateService, ObserverRemovalCancelsPendingDeliveryAndReleasesCapacity)
{
	Harness harness;
	const auto options = harness.Options(EUpdateMode::Manual, 2);
	UpdateService service(harness.Dependencies(), options);
	EXPECT_FALSE(service.Observe({}));

	update::UpdateSubscription first;
	update::UpdateSubscription second;
	first = service.Observe([&](const UpdateState& state) {
		EXPECT_EQ(EUpdateStateType::Idle, state.Type());
		EXPECT_EQ(state.Type(), service.State().Type());
		first.reset();
		second.reset();
		harness.Observe(service);
	});
	second = service.Observe([](const UpdateState&) { ADD_FAILURE() << "Delivered after disconnection"; });
	ASSERT_TRUE(first);
	ASSERT_TRUE(second);
	EXPECT_FALSE(service.Observe([](const UpdateState&) {}));

	service.Initialize();
	EXPECT_FALSE(first);
	EXPECT_FALSE(second);
	EXPECT_TRUE(harness.Events().empty());

	service.CheckForUpdates(true);
	const std::vector<EUpdateStateType> expected{
		EUpdateStateType::CheckingForUpdates,
		EUpdateStateType::AvailableForDownload,
	};
	EXPECT_EQ(expected, harness.Events());
}

TEST(UpdateService, ObserverMayOutliveServiceAndReleaseDuringNotification)
{
	Harness harness;
	auto service = std::make_unique<UpdateService>(harness.Dependencies(), harness.Options());
	auto first = service->Observe([&](const UpdateState& state) {
		EXPECT_EQ(EUpdateStateType::Idle, state.Type());
		service.reset();
	});
	auto capture = std::make_shared<int>(0);
	std::weak_ptr<int> lifetime = capture;
	auto second = service->Observe([capture](const UpdateState&) {
		ADD_FAILURE() << "Delivered after service destruction " << ++*capture;
	});
	ASSERT_TRUE(first);
	ASSERT_TRUE(second);
	capture.reset();
	ASSERT_FALSE(lifetime.expired());

	service->Initialize();
	EXPECT_FALSE(service);
	EXPECT_TRUE(lifetime.expired());
	EXPECT_FALSE(harness.Timer().Delay());
	second.reset();
	first.reset();
}

TEST(UpdateService, WalksFromIdleAllTheWayToReadyWhenBackgroundUpdatesAreEnabled)
{
	Harness harness;
	UpdateService service(harness.Dependencies(), harness.Options());
	harness.Observe(service);

	service.Initialize();
	ASSERT_EQ(EUpdateStateType::Idle, service.State().Type());

	service.CheckForUpdates(true);

	const std::vector<EUpdateStateType> expected{
		EUpdateStateType::Idle,
		EUpdateStateType::CheckingForUpdates,
		EUpdateStateType::AvailableForDownload,
		EUpdateStateType::Downloading,
		EUpdateStateType::Downloaded,
		EUpdateStateType::Updating,
		EUpdateStateType::Ready,
	};
	EXPECT_EQ(expected, harness.Events());

	const UpdateState state = service.State();
	EXPECT_EQ(EUpdateStateType::Ready, state.Type());
	EXPECT_EQ(EUpdateType::Setup, state.UpdateType());
	ASSERT_TRUE(state.Candidate().has_value());
	EXPECT_EQ(kNewerVersion, state.Candidate()->Version());
	EXPECT_EQ(std::wstring(kDownloadUrl), state.Candidate()->DownloadUrl());
	EXPECT_TRUE(state.Reason().empty());

	// The staged payload and the manifest that describes it must both exist, and
	// the update must not be armed until the user asks for the restart.
	EXPECT_EQ(1, harness.Staging().StoreInstallerCalls());
	EXPECT_EQ(Payload(), harness.Staging().StoredBytes());
	ASSERT_TRUE(harness.Staging().Manifest().has_value());
	EXPECT_FALSE(harness.Staging().Manifest()->ApplyOnExit());
	EXPECT_EQ(std::wstring(kInstallDirectory), harness.Staging().Manifest()->InstallDirectory());
	ASSERT_TRUE(harness.Staging().KeptBuild().has_value());
	EXPECT_EQ(kNewerVersion, *harness.Staging().KeptBuild());
	EXPECT_TRUE(harness.Network().SawCancellationToken());
}

TEST(UpdateService, StopsAtAvailableForDownloadUntilTheUserAsksWhenTheModeIsManual)
{
	Harness harness;
	const auto options = harness.Options(EUpdateMode::Manual);
	UpdateService service(harness.Dependencies(), options);
	harness.Observe(service);
	service.Initialize();

	// `manual` suppresses the poll but not the user.
	service.CheckForUpdates(false);
	EXPECT_EQ(EUpdateStateType::Idle, service.State().Type());
	EXPECT_TRUE(harness.Network().Urls().empty());

	service.CheckForUpdates(true);
	EXPECT_EQ(EUpdateStateType::AvailableForDownload, service.State().Type());
	EXPECT_EQ(1u, harness.Network().Urls().size());
	EXPECT_EQ(
		L"https://api.github.com/repos/tsuyoshi-otake/sakura-editor-next/releases/latest",
		harness.Network().Urls().front());
	EXPECT_EQ(0, harness.Staging().StoreInstallerCalls());

	service.DownloadUpdate();
	EXPECT_EQ(EUpdateStateType::Ready, service.State().Type());
	EXPECT_EQ(1, harness.Staging().StoreInstallerCalls());
}

TEST(UpdateService, ReportsDisabledAndChecksNothingWhenTheModeIsNone)
{
	Harness harness;
	const auto options = harness.Options(EUpdateMode::None);
	UpdateService service(harness.Dependencies(), options);
	service.Initialize();

	EXPECT_EQ(EUpdateStateType::Disabled, service.State().Type());

	service.CheckForUpdates(true);
	EXPECT_EQ(EUpdateStateType::Disabled, service.State().Type());
	EXPECT_TRUE(harness.Network().Urls().empty());
}

TEST(UpdateService, ReportsDisabledWhenTheBuildDidNotComposeTheUpdateStack)
{
	Harness harness;
	auto dependencies = harness.Dependencies();
	dependencies.launcher = nullptr;
	UpdateService service(dependencies, harness.Options());
	service.Initialize();

	const UpdateState state = service.State();
	EXPECT_EQ(EUpdateStateType::Disabled, state.Type());
	EXPECT_EQ(L"Updating is not available in this build.", state.Reason());
}

TEST(UpdateService, DiscardsADownloadWhoseChecksumOrSizeDisagreesWithTheRelease)
{
	{
		Harness harness(EUpdateType::Setup, std::wstring(L"0000000000000000000000000000000000000000000000000000000000000000"));
		UpdateService service(harness.Dependencies(), harness.Options());
		service.Initialize();
		service.CheckForUpdates(true);

		const UpdateState state = service.State();
		EXPECT_EQ(EUpdateStateType::Idle, state.Type());
		EXPECT_EQ(
			L"The downloaded update did not match the checksum the release published, so it was discarded.",
			state.Reason());
		// Nothing unverified reaches the profile.
		EXPECT_EQ(0, harness.Staging().StoreInstallerCalls());
		EXPECT_FALSE(harness.Staging().Manifest().has_value());
	}
	{
		Harness harness;
		harness.Network().AnswerDownload(Ok(std::vector<std::uint8_t>(static_cast<std::size_t>(kPayloadSize) + 1, std::uint8_t{ 0x53 })));
		UpdateService service(harness.Dependencies(), harness.Options());
		service.Initialize();
		service.CheckForUpdates(true);

		const UpdateState state = service.State();
		EXPECT_EQ(EUpdateStateType::Idle, state.Type());
		EXPECT_EQ(
			L"The downloaded update was not the size the release said it would be, so it was discarded.",
			state.Reason());
		EXPECT_EQ(0, harness.Staging().StoreInstallerCalls());
	}
	{
		// A digest that cannot be computed is a failure, not a reason to trust the
		// size alone.
		Harness harness(EUpdateType::Setup, std::nullopt);
		UpdateService service(harness.Dependencies(), harness.Options());
		service.Initialize();
		service.CheckForUpdates(true);

		const UpdateState state = service.State();
		EXPECT_EQ(EUpdateStateType::Idle, state.Type());
		EXPECT_EQ(L"The downloaded update could not be verified, so it was discarded.", state.Reason());
	}
	{
		// A release that publishes no digest at all is the same refusal. The size
		// agreeing proves only that the right number of bytes arrived, and the very
		// next step would be running them as an installer. `ParseAssetDigest` also
		// yields no digest for a malformed or non-SHA-256 `digest` field, so this
		// branch covers that shape too.
		Harness harness;
		harness.Network().AnswerFeed(Ok(Bytes(kLatestReleaseWithoutDigest)));
		UpdateService service(harness.Dependencies(), harness.Options());
		service.Initialize();
		service.CheckForUpdates(true);

		const UpdateState state = service.State();
		EXPECT_EQ(EUpdateStateType::Idle, state.Type());
		EXPECT_EQ(
			L"The release published no checksum for this update, so it was discarded.", state.Reason());
		// Nothing unverified reaches the profile.
		EXPECT_EQ(0, harness.Staging().StoreInstallerCalls());
		EXPECT_FALSE(harness.Staging().Manifest().has_value());
	}
}

TEST(UpdateService, FailedStagingNeverPublishesReadyAndASeparateCheckCanRecover)
{
	using Fault = FakeStagingStore::Fault;
	for (const auto fault : { Fault::WriteInstaller, Fault::WriteManifest }) {
		Harness harness;
		harness.Staging().RejectNext(fault);
		UpdateService service(harness.Dependencies(), harness.Options());
		service.Initialize();
		service.CheckForUpdates(true);
		const auto failed = service.State();
		EXPECT_EQ(EUpdateStateType::Idle, failed.Type());
		EXPECT_FALSE(failed.Candidate());
		EXPECT_FALSE(failed.Reason().empty());
		EXPECT_FALSE(harness.Staging().Manifest());
		EXPECT_FALSE(harness.Staging().KeptBuild());
		EXPECT_TRUE(harness.Timer().Delay());
		service.CheckForUpdates(true);
		EXPECT_EQ(EUpdateStateType::Ready, service.State().Type());
		ASSERT_TRUE(harness.Staging().Manifest());
		EXPECT_FALSE(harness.Staging().Manifest()->ApplyOnExit());
	}
}

TEST(UpdateService, SendsAnArchiveBuildToTheReleasePageInsteadOfInstallingOverIt)
{
	Harness harness(EUpdateType::Archive);
	UpdateService service(harness.Dependencies(), harness.Options());
	service.Initialize();
	service.CheckForUpdates(true);

	UpdateState state = service.State();
	ASSERT_EQ(EUpdateStateType::AvailableForDownload, state.Type());
	EXPECT_EQ(EUpdateType::Archive, state.UpdateType());
	EXPECT_FALSE(state.Reason().empty());

	service.DownloadUpdate();

	// The browser opened and the state deliberately did not move: nothing was
	// downloaded, so claiming otherwise would be a fake capability.
	EXPECT_EQ(
		L"https://github.com/tsuyoshi-otake/sakura-editor-next/releases/tag/v3.1.0-build.7300",
		harness.Launcher().OpenedUrl());
	EXPECT_EQ(EUpdateStateType::AvailableForDownload, service.State().Type());
	EXPECT_EQ(0, harness.Staging().StoreInstallerCalls());
	EXPECT_EQ(1u, harness.Network().Urls().size());
}

TEST(UpdateService, UnwindsToIdleWhenTheCheckIsCancelledWhileItIsInFlight)
{
	Harness harness;
	UpdateService service(harness.Dependencies(), harness.Options());
	harness.Observe(service);
	service.Initialize();

	harness.Network().BeforeNextResponse([&service] { service.CancelUpdate(); });
	service.CheckForUpdates(true);

	const std::vector<EUpdateStateType> expected{
		EUpdateStateType::Idle,
		EUpdateStateType::CheckingForUpdates,
		EUpdateStateType::Cancelling,
		EUpdateStateType::Idle,
	};
	EXPECT_EQ(expected, harness.Events());
	EXPECT_EQ(0, harness.Staging().StoreInstallerCalls());

	// The token is reset by the unwind, so the next check is not cancelled by the
	// last one.
	service.CheckForUpdates(true);
	EXPECT_EQ(EUpdateStateType::Ready, service.State().Type());
}

TEST(UpdateService, ArmsTheStagedUpdateOnRestartAndDisarmsItWhenTheQuitIsCancelled)
{
	Harness harness;
	UpdateService service(harness.Dependencies(), harness.Options());
	service.Initialize();
	service.CheckForUpdates(true);
	ASSERT_EQ(EUpdateStateType::Ready, service.State().Type());

	service.QuitAndInstall();
	EXPECT_EQ(EUpdateStateType::Restarting, service.State().Type());
	ASSERT_TRUE(harness.Staging().Manifest().has_value());
	EXPECT_TRUE(harness.Staging().Manifest()->ApplyOnExit());

	service.AbortQuitAndInstall();
	EXPECT_EQ(EUpdateStateType::Ready, service.State().Type());
	ASSERT_TRUE(harness.Staging().Manifest().has_value());
	// The user cancelled the quit, so an ordinary exit minutes from now must not
	// run the installer.
	EXPECT_FALSE(harness.Staging().Manifest()->ApplyOnExit());
}

TEST(UpdateService, ResumesAtReadyFromAStagedManifestWithoutTouchingTheNetwork)
{
	Harness harness;
	harness.Staging().Restore(StagedManifest());
	UpdateService service(harness.Dependencies(), harness.Options());
	service.Initialize();

	const UpdateState state = service.State();
	EXPECT_EQ(EUpdateStateType::Ready, state.Type());
	ASSERT_TRUE(state.Candidate().has_value());
	EXPECT_EQ(kNewerVersion, state.Candidate()->Version());
	EXPECT_EQ(L"sakura_install3-1-0-7300-x64.exe", state.Candidate()->AssetName());
	EXPECT_TRUE(harness.Network().Urls().empty());
	EXPECT_EQ(0, harness.Staging().ClearManifestCalls());
}

TEST(UpdateService, ForgetsAStagedManifestThatNoLongerDescribesAnythingInstallable)
{
	{
		// The update already applied: this build is no longer older than the stage.
		Harness harness;
		const auto manifest = StagedManifest(kCurrentVersion);
		harness.Staging().Restore(manifest);
		UpdateService service(harness.Dependencies(), harness.Options());
		service.Initialize();

		EXPECT_EQ(EUpdateStateType::Idle, service.State().Type());
		EXPECT_TRUE(service.State().Reason().empty());
		EXPECT_EQ(1, harness.Staging().ClearManifestCalls());
	}
	{
		// The payload was cleaned up out from under the manifest.
		Harness harness;
		harness.Staging().Restore(StagedManifest(), false);
		UpdateService service(harness.Dependencies(), harness.Options());
		service.Initialize();

		EXPECT_EQ(EUpdateStateType::Idle, service.State().Type());
		EXPECT_EQ(1, harness.Staging().ClearManifestCalls());
	}
	{
		// A recorded failure is reported once and then forgotten, so a broken
		// installer cannot make every future session open with the same complaint.
		Harness harness;
		auto manifest = StagedManifest();
		manifest.RecordLaunchFailure(L"The update installer could not be started, so this editor was not updated.");
		harness.Staging().Restore(manifest);
		UpdateService service(harness.Dependencies(), harness.Options());
		service.Initialize();

		EXPECT_EQ(EUpdateStateType::Idle, service.State().Type());
		EXPECT_EQ(
			L"The update installer could not be started, so this editor was not updated.",
			service.State().Reason());
		EXPECT_EQ(1, harness.Staging().ClearManifestCalls());
		EXPECT_FALSE(harness.Staging().Manifest().has_value());
	}
}

TEST(UpdateService, NamesTheTransportFailureRatherThanSayingTheCheckJustFailed)
{
	{
		Harness harness;
		harness.Network().AnswerFeed({ ERequestOutcome::TlsCertificateFailure, ETransportFailure::TlsCertificateFailure });
		UpdateService service(harness.Dependencies(), harness.Options());
		service.Initialize();
		service.CheckForUpdates(true);

		EXPECT_EQ(EUpdateStateType::Idle, service.State().Type());
		EXPECT_EQ(L"The update server's certificate could not be verified.", service.State().Reason());
	}
	{
		// A repository that has published nothing at all is "no update", not an
		// error worth alarming the user about.
		Harness harness;
		harness.Network().AnswerFeed({ ERequestOutcome::Success, ETransportFailure::None, HttpResponse{ 404 } });
		UpdateService service(harness.Dependencies(), harness.Options());
		service.Initialize();
		service.CheckForUpdates(true);

		EXPECT_EQ(EUpdateStateType::Idle, service.State().Type());
		EXPECT_TRUE(service.State().Reason().empty());
	}
	{
		Harness harness;
		harness.Network().AnswerFeed({ ERequestOutcome::Success, ETransportFailure::None, HttpResponse{ 403 } });
		UpdateService service(harness.Dependencies(), harness.Options());
		service.Initialize();
		service.CheckForUpdates(true);

		EXPECT_EQ(L"The update server answered with status 403.", service.State().Reason());
	}
	{
		// A build with no recorded origin checks nothing and says so.
		Harness harness;
		const UpdateServiceOptions options{ kCurrentVersion, {} };
		UpdateService service(harness.Dependencies(), options);
		service.Initialize();
		service.CheckForUpdates(true);

		EXPECT_EQ(EUpdateStateType::Idle, service.State().Type());
		EXPECT_EQ(
			L"This build does not record a GitHub repository to check for updates.",
			service.State().Reason());
		EXPECT_TRUE(harness.Network().Urls().empty());
	}
}

TEST(UpdateService, RefusesToRestartAnUpdateThatIsAlreadyUnderway)
{
	Harness harness;
	UpdateService service(harness.Dependencies(), harness.Options());
	service.Initialize();
	service.CheckForUpdates(true);
	ASSERT_EQ(EUpdateStateType::Ready, service.State().Type());

	// Re-checking from `ready` would throw the finished download away.
	service.CheckForUpdates(true);
	EXPECT_EQ(EUpdateStateType::Ready, service.State().Type());
	EXPECT_EQ(2u, harness.Network().Urls().size());

	// And the two transitions that only make sense earlier are refused here.
	service.DownloadUpdate();
	service.ApplyUpdate();
	EXPECT_EQ(EUpdateStateType::Ready, service.State().Type());
	EXPECT_EQ(1, harness.Staging().StoreInstallerCalls());
}

TEST(UpdateService, ArmsTheStartupCheckOnlyWhenTheModeAllowsAnAutomaticCheck)
{
	{
		// `manual` suppresses the poll entirely, not just the walk past
		// `available for download`.
		Harness harness;
		const auto options = harness.Options(EUpdateMode::Manual);
		UpdateService service(harness.Dependencies(), options);
		service.Initialize();
		EXPECT_FALSE(harness.Timer().Delay().has_value());
	}
	{
		Harness harness;
		const auto options = harness.Options(EUpdateMode::None);
		UpdateService service(harness.Dependencies(), options);
		service.Initialize();
		EXPECT_FALSE(harness.Timer().Delay().has_value());
	}
	{
		Harness harness;
		const auto options = harness.Options(EUpdateMode::Start);
		UpdateService service(harness.Dependencies(), options);
		service.Initialize();
		ASSERT_TRUE(harness.Timer().Delay().has_value());
		EXPECT_EQ(options.initialCheckDelay, *harness.Timer().Delay());
	}
	{
		Harness harness;
		const auto options = harness.Options(EUpdateMode::Default);
		UpdateService service(harness.Dependencies(), options);
		service.Initialize();
		ASSERT_TRUE(harness.Timer().Delay().has_value());
		EXPECT_EQ(options.initialCheckDelay, *harness.Timer().Delay());
	}
}

TEST(UpdateWorkerExecutor, CallbackStopDropsQueuedWorkAndExternalStopJoins)
{
	using namespace std::chrono_literals;
	std::promise<void> release;
	const auto gate = release.get_future().share();
	const auto stopped = std::make_shared<std::promise<void>>();
	auto finished = stopped->get_future();
	update::UpdateWorkerExecutor executor;
	executor.Post([] { throw std::runtime_error("operation failed"); });
	executor.Drain();

	const auto executed = std::make_shared<std::atomic_bool>(false);
	auto payload = std::make_shared<int>(0);
	const std::weak_ptr<int> pending = payload;
	executor.Post([&executor, gate, stopped] {
		if (gate.wait_for(5s) != std::future_status::ready) return;
		executor.Stop();
		stopped->set_value();
	});
	executor.Post([payload, executed] { ++*payload; executed->store(true); });
	payload.reset();
	release.set_value();
	EXPECT_EQ(std::future_status::ready, finished.wait_for(5s));
	executor.Stop();
	EXPECT_TRUE(pending.expired());
	EXPECT_FALSE(executed->load());
	executor.Post([executed] { executed->store(true); });
	executor.Drain();
	EXPECT_FALSE(executed->load());
}

TEST(UpdateAutoCheckTimer, ReplacementCanReleaseTheLastOwnerInsideItsCallback)
{
	using namespace std::chrono_literals;
	std::promise<void> release;
	const auto gate = release.get_future().share();
	const auto stopped = std::make_shared<std::promise<void>>();
	auto finished = stopped->get_future();
	// The callback owns the slot so even a timeout cannot leave it holding
	// a reference to the test's stack.
	const auto owner = std::make_shared<std::optional<update::UpdateAutoCheckTimer>>(std::in_place);
	auto payload = std::make_shared<int>(0);
	const std::weak_ptr<int> old = payload;
	(*owner)->PostDelayed(1h, [payload] { ++*payload; });
	payload.reset();
	(*owner)->PostDelayed(0ms, [owner, gate, stopped] {
		if (gate.wait_for(5s) != std::future_status::ready) return;
		owner->reset();
		stopped->set_value();
	});
	EXPECT_TRUE(old.expired());
	release.set_value();
	ASSERT_EQ(std::future_status::ready, finished.wait_for(5s));
	EXPECT_FALSE(owner->has_value());
}

TEST(UpdateService, TheAutomaticTimerRunsExactlyOnceWhenTheModeIsStart)
{
	Harness harness;
	const auto options = harness.Options(EUpdateMode::Start);
	UpdateService service(harness.Dependencies(), options);
	service.Initialize();
	ASSERT_TRUE(harness.Timer().Delay().has_value());
	EXPECT_EQ(0u, harness.Network().Urls().size());

	// Firing the startup timer is indistinguishable, from the state machine's
	// point of view, from the user clicking Check for Updates: `start` still
	// walks all the way to `ready` because background updates are enabled.
	// That walk costs two requests — the feed, then the download — exactly as
	// an explicit check does.
	harness.Timer().Fire();
	EXPECT_EQ(EUpdateStateType::Ready, service.State().Type());
	EXPECT_EQ(2u, harness.Network().Urls().size());
	// `start` checks once and stops: reaching `ready` is not an idle-settle
	// point, so nothing rearms the timer for a second, unrequested check.
	EXPECT_FALSE(harness.Timer().Delay().has_value());
}

TEST(UpdateService, TheAutomaticTimerKeepsRearmingItselfWhenTheModeIsDefault)
{
	Harness harness;
	// A repository with nothing published settles straight back at `idle`,
	// which is the case that must rearm the recurring poll.
	harness.Network().AnswerFeed({ ERequestOutcome::Success, ETransportFailure::None, HttpResponse{ 404 } });

	const auto options = harness.Options(EUpdateMode::Default);
	UpdateService service(harness.Dependencies(), options);
	service.Initialize();
	ASSERT_TRUE(harness.Timer().Delay().has_value());
	EXPECT_EQ(options.initialCheckDelay, *harness.Timer().Delay());

	harness.Timer().Fire();
	EXPECT_EQ(EUpdateStateType::Idle, service.State().Type());
	EXPECT_EQ(1u, harness.Network().Urls().size());
	// The one-time startup delay is gone; `default` rearmed the recurring
	// interval in its place instead of going silent after the first tick.
	ASSERT_TRUE(harness.Timer().Delay().has_value());
	EXPECT_EQ(options.periodicCheckInterval, *harness.Timer().Delay());

	harness.Timer().Fire();
	EXPECT_EQ(2u, harness.Network().Urls().size());
	ASSERT_TRUE(harness.Timer().Delay().has_value());
	EXPECT_EQ(options.periodicCheckInterval, *harness.Timer().Delay());
}

TEST(UpdateService, TheAutomaticTimerRearmsRatherThanGoingSilentWhenAnExplicitCheckIsAlreadyInFlight)
{
	Harness harness;
	const auto options = harness.Options(EUpdateMode::Default);
	UpdateService service(harness.Dependencies(), options);
	service.Initialize();
	ASSERT_TRUE(harness.Timer().Delay().has_value());

	// The user's own explicit check walks all the way to `ready` before the
	// startup timer this constructor armed ever fires.
	service.CheckForUpdates(true);
	ASSERT_EQ(EUpdateStateType::Ready, service.State().Type());
	const auto urlsBeforeTick = harness.Network().Urls().size();

	// The startup timer firing while the service sits at `ready`, not `idle`,
	// must not start a second, overlapping check on top of the finished one —
	// and it must not go silent either: `default`'s polling would otherwise
	// permanently stop the first time it raced a user click.
	harness.Timer().Fire();
	EXPECT_EQ(EUpdateStateType::Ready, service.State().Type());
	EXPECT_EQ(urlsBeforeTick, harness.Network().Urls().size());
	ASSERT_TRUE(harness.Timer().Delay().has_value());
	EXPECT_EQ(options.periodicCheckInterval, *harness.Timer().Delay());
}

TEST(RunPendingUpdate, StartsTheInstallerOnlyWhenTheManifestIsArmedAndStillValid)
{
	{
		FakeStagingStore store;
		FakeLauncher launcher;
		EXPECT_EQ(EPendingUpdateOutcome::NotArmed, RunPendingUpdate(store, launcher));
		EXPECT_FALSE(launcher.Launched().has_value());

		store.Restore(StagedManifest());
		EXPECT_EQ(EPendingUpdateOutcome::NotArmed, RunPendingUpdate(store, launcher));
		EXPECT_FALSE(launcher.Launched().has_value());
	}
	{
		FakeStagingStore store;
		FakeLauncher launcher;
		auto manifest = StagedManifest();
		manifest.ArmForExit();
		store.Restore(manifest);

		EXPECT_EQ(EPendingUpdateOutcome::Launched, RunPendingUpdate(store, launcher));
		ASSERT_TRUE(launcher.Launched().has_value());
		EXPECT_EQ(manifest.InstallerPath(), launcher.Launched()->installerPath);
		EXPECT_EQ(std::wstring(kInstallDirectory), launcher.Launched()->installDirectory);
		EXPECT_EQ(LR"(C:\stage\7300\install.log)", launcher.Launched()->logPath);
		EXPECT_TRUE(launcher.Launched()->relaunchAfterInstall);
		// The manifest deliberately stays armed: the next session's `Initialize`
		// sees a version that is no longer newer and clears it.
		ASSERT_TRUE(store.Manifest().has_value());
		EXPECT_TRUE(store.Manifest()->ApplyOnExit());
	}
}

TEST(RunPendingUpdate, DisarmsAndExplainsItselfWhenTheStagedInstallerCannotRun)
{
	{
		FakeStagingStore store;
		FakeLauncher launcher;
		auto manifest = StagedManifest();
		manifest.ArmForExit();
		store.Restore(manifest, false);

		EXPECT_EQ(EPendingUpdateOutcome::InvalidManifest, RunPendingUpdate(store, launcher));
		EXPECT_FALSE(launcher.Launched().has_value());
		EXPECT_FALSE(store.Manifest().has_value());
	}
	{
		// An invocation Setup would misread must never be built at all.
		FakeStagingStore store;
		FakeLauncher launcher;
		auto manifest = StagedManifest(kNewerVersion, L"sakura_install3-1-0-7300-x64.exe");
		manifest.ArmForExit();
		store.Restore(manifest);

		EXPECT_EQ(EPendingUpdateOutcome::InvalidManifest, RunPendingUpdate(store, launcher));
		EXPECT_FALSE(launcher.Launched().has_value());
		EXPECT_FALSE(store.Manifest().has_value());
	}
	{
		FakeStagingStore store;
		FakeLauncher launcher(false);
		auto manifest = StagedManifest();
		manifest.ArmForExit();
		store.Restore(manifest);

		EXPECT_EQ(EPendingUpdateOutcome::LaunchFailed, RunPendingUpdate(store, launcher));
		ASSERT_TRUE(store.Manifest().has_value());
		EXPECT_FALSE(store.Manifest()->ApplyOnExit());
		EXPECT_EQ(
			L"The update installer could not be started, so this editor was not updated.",
			store.Manifest()->LastFailure());
	}
}
