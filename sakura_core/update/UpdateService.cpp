/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "update/UpdateService.h"

#include "platform/foundation/ListenerRegistry.h"
#include "update/UpdateDigest.h"
#include "update/UpdateFeed.h"

#include <sakura/request/RequestService.h>
#include <sakura/serialization/JsoncDocument.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

namespace update {
namespace {

using platform::request::ERequestOutcome;
using platform::request::ETransportFailure;
using platform::request::HttpHeader;
using platform::request::IRequestCancellation;
using platform::request::Request;
using platform::request::RequestResult;

//! The one cancellation token an update owns. `CancelUpdate` sets it and the
//! worker, wherever it happens to be inside the request stack, unwinds.
class UpdateCancellation final : public IRequestCancellation {
public:
	bool IsCancellationRequested() const noexcept override
	{
		return m_requested.load(std::memory_order_acquire);
	}

	void Request() noexcept { m_requested.store(true, std::memory_order_release); }
	void Reset() noexcept { m_requested.store(false, std::memory_order_release); }

private:
	std::atomic<bool> m_requested{ false };
};

//! Names the transport failure rather than collapsing everything into "the
//! update check failed". A proxy refusal and an expired certificate need
//! different actions from the user.
std::wstring DescribeRequestFailure(const RequestResult& result)
{
	switch (result.Outcome()) {
	case ERequestOutcome::Cancelled:
		return L"The update check was cancelled.";
	case ERequestOutcome::InvalidRequest:
		return L"The update location is not a valid request.";
	case ERequestOutcome::OfflineCacheMiss:
		return L"No cached update information is available while offline.";
	case ERequestOutcome::RedirectLimitExceeded:
	case ERequestOutcome::InvalidRedirect:
		return L"The update download was redirected in a way that could not be followed.";
	case ERequestOutcome::HttpsDowngradeRejected:
		return L"The update download was redirected to an insecure address and was refused.";
	case ERequestOutcome::Timeout:
		return L"The update request timed out.";
	case ERequestOutcome::ResponseHeaderLimitExceeded:
	case ERequestOutcome::ResponseBodyLimitExceeded:
		return L"The update response was larger than this editor will read.";
	case ERequestOutcome::ServerAuthenticationRequired:
		return L"The update server requires authentication.";
	case ERequestOutcome::ProxyAuthenticationRequired:
		return L"The configured proxy requires authentication.";
	case ERequestOutcome::UnsupportedProxyPolicy:
		return L"The configured proxy policy is not supported.";
	case ERequestOutcome::TlsCertificateFailure:
		return L"The update server's certificate could not be verified.";
	case ERequestOutcome::TransportFailure:
	default:
		break;
	}
	if (result.TransportFailure() == ETransportFailure::Timeout) {
		return L"The update request timed out.";
	}
	return L"The update server could not be reached.";
}

} // namespace

bool AllowsAutomaticCheck(EUpdateMode mode) noexcept
{
	return mode == EUpdateMode::Start || mode == EUpdateMode::Default;
}

bool AllowsPeriodicCheck(EUpdateMode mode) noexcept
{
	return mode == EUpdateMode::Default;
}

bool UpdateServiceDependencies::IsComplete() const noexcept
{
	return requestService != nullptr
		&& stagingStore != nullptr
		&& installLocation != nullptr
		&& launcher != nullptr
		&& digest != nullptr
		&& executor != nullptr
		&& scheduler != nullptr;
}

struct UpdateService::Impl final {
private:
	friend class UpdateService;
	const UpdateServiceDependencies dependencies;
	const UpdateServiceOptions options;

	std::mutex mutex;
	UpdateState state;
	UpdateInstallTarget installTarget;
	UpdateCancellation cancellation;
	//! Set by `UpdateService`'s constructor, right after the surrounding
	//! `shared_ptr` exists. Lets `Impl`'s own methods arm a delayed self-check
	//! without a raw `this` capture, which would dangle if the service were
	//! destroyed before the timer fired.
	std::weak_ptr<Impl> self;

private:
	using SubscriptionId = std::uint64_t;
	using Listeners = platform::foundation::ListenerRegistry<SubscriptionId, UpdateServiceListener, IUpdateSubscription>;

	const std::shared_ptr<Listeners> listeners = std::make_shared<Listeners>();
	SubscriptionId nextSubscriptionId = 1;
	std::atomic_bool closed{ false };

public:
	Impl(UpdateServiceDependencies suppliedDependencies, const UpdateServiceOptions& suppliedOptions)
		: dependencies(std::move(suppliedDependencies))
		, options(suppliedOptions)
	{
	}

	[[nodiscard]] UpdateState Snapshot()
	{
		std::lock_guard<std::mutex> guard(mutex);
		return state;
	}

	[[nodiscard]] UpdateSubscription Observe(UpdateServiceListener listener)
	{
		if (!listener) return {};
		// Captures may call back into the service on destruction. Keep a reference
		// until after the model lock has been released, even on failed admission.
		const auto target = std::make_shared<const UpdateServiceListener>(std::move(listener));
		std::lock_guard<std::mutex> guard(mutex);
		if (closed || nextSubscriptionId == (std::numeric_limits<SubscriptionId>::max)()) return {};
		auto connection = Listeners::AttachPrepared(listeners, nextSubscriptionId, target, options.maximumSubscriptions);
		if (connection) ++nextSubscriptionId;
		return connection;
	}

	void Close() noexcept
	{
		{
			std::lock_guard<std::mutex> guard(mutex);
			closed = true;
			cancellation.Request();
		}
		listeners->Clear();
	}

	//! Commit the state and the delivery order together, but acquire one
	//! callback at a time. An earlier callback may disconnect a later one or
	//! even destroy the service. Return false to stop any follow-up work.
	bool Publish(UpdateState next)
	{
		std::vector<SubscriptionId> ids;
		UpdateState published;
		{
			std::lock_guard<std::mutex> guard(mutex);
			if (closed) return false;
			if (state == next) return true;
			state = std::move(next);
			published = state;
			listeners->Collect(ids);
		}
		for (const auto id : ids) {
			if (const auto listener = listeners->Acquire(id)) (*listener)(published);
		}
		// A listener may have synchronously closed the service during delivery.
		return !closed.load();
	}

	void PublishIdle(std::wstring reason)
	{
		Publish({ EUpdateStateType::Idle, installTarget.Type(), std::nullopt, std::move(reason) });
	}

	//! Arms the update service's own delayed self-check. `initial` selects
	//! between `update.mode`'s two distinct timers: the one-time startup check
	//! (`AllowsAutomaticCheck`; `start` and `default`) and the recurring poll
	//! that only `default` rearms after every settle back to `idle`
	//! (`AllowsPeriodicCheck`). A build with an incomplete dependency set —
	//! which `IsComplete` already refuses to run at all — simply never arms
	//! anything.
	void ScheduleNext(bool initial)
	{
		if (closed || !dependencies.scheduler) return;
		const bool eligible = initial ? AllowsAutomaticCheck(options.mode) : AllowsPeriodicCheck(options.mode);
		if (!eligible) return;
		const auto delay = initial ? options.initialCheckDelay : options.periodicCheckInterval;
		std::weak_ptr<Impl> weak = self;
		dependencies.scheduler->PostDelayed(delay, [weak] {
			if (const auto impl = weak.lock()) impl->TriggerCheck(false);
		});
	}

	//! `Initialize()`'s three ways of landing at `idle` all want the startup
	//! timer, never the recurring one — `start` mode must still get its one
	//! automatic check even though `Initialize()` never reaches
	//! `PublishIdleAndSchedulePeriodicCheck`.
	void PublishIdleAndScheduleInitialCheck(std::wstring reason)
	{
		PublishIdle(std::move(reason));
		ScheduleNext(/*initial=*/true);
	}

	//! Every place a check/download/apply cycle (or its cancellation) settles
	//! back at `idle` wants the recurring timer rearmed, regardless of whether
	//! the cycle that just finished was the user's own click or the automatic
	//! poll — upstream's poll timer runs on a fixed cadence, not "N minutes
	//! since the last automatic tick specifically".
	void PublishIdleAndSchedulePeriodicCheck(std::wstring reason)
	{
		PublishIdle(std::move(reason));
		ScheduleNext(/*initial=*/false);
	}

	//! `CancelUpdate` publishes `cancelling`; this is the worker noticing and
	//! finishing the transition to `idle`. Returns whether the caller should stop.
	bool ObserveCancellation()
	{
		if (closed) return true;
		if (!cancellation.IsCancellationRequested()) return false;
		cancellation.Reset();
		PublishIdleAndSchedulePeriodicCheck(std::wstring());
		return true;
	}

	[[nodiscard]] std::optional<Update> CurrentUpdate()
	{
		std::lock_guard<std::mutex> guard(mutex);
		return state.Candidate();
	}

	void TriggerCheck(bool explicitRequest);
	void RunCheck();
	void RunDownload();
	void RunApply();

	[[nodiscard]] bool VerifyPayload(const Update& candidate, const std::vector<std::uint8_t>& bytes, std::wstring& reason);
};

void UpdateService::Impl::RunCheck()
{
	if (ObserveCancellation()) return;

	const auto repository = ParseGitHubRemoteUrl(options.remoteUrl);
	if (!repository) {
		PublishIdleAndSchedulePeriodicCheck(L"This build does not record a GitHub repository to check for updates.");
		return;
	}

	Request request{ L"GET", BuildLatestReleaseUrl(*repository), {
		HttpHeader{ L"Accept", L"application/vnd.github+json" },
		HttpHeader{ L"X-GitHub-Api-Version", L"2022-11-28" },
		HttpHeader{ L"User-Agent", options.userAgent },
	} };
	request.BoundResponse(platform::request::RequestLimits::ForBody(
		std::chrono::seconds(30), platform::serialization::CJsoncDocument::kMaximumInputBytes));

	const RequestResult result = dependencies.requestService->Execute(request, &cancellation);
	if (ObserveCancellation()) return;

	if (!result || !result.Response()) {
		PublishIdleAndSchedulePeriodicCheck(DescribeRequestFailure(result));
		return;
	}
	// GitHub answers 404 for a repository that has published no release at all,
	// which is "no update" rather than a failure worth alarming the user about.
	if (result.Response()->StatusCode() == 404) {
		PublishIdleAndSchedulePeriodicCheck(std::wstring());
		return;
	}
	if (result.Response()->StatusCode() != 200) {
		PublishIdleAndSchedulePeriodicCheck(L"The update server answered with status "
			+ std::to_wstring(result.Response()->StatusCode()) + L".");
		return;
	}

	const UpdateFeedRequest feedRequest{ options.currentVersion, options.architecture };

	const std::string_view body(
		reinterpret_cast<const char*>(result.Response()->Body().data()), result.Response()->Body().size());
	auto feed = ParseGitHubReleaseFeed(body, feedRequest);

	switch (feed.Outcome()) {
	case EUpdateFeedOutcome::NoUpdateAvailable:
		PublishIdleAndSchedulePeriodicCheck(std::wstring());
		return;
	case EUpdateFeedOutcome::UpdateAvailable:
		break;
	default:
		PublishIdleAndSchedulePeriodicCheck(std::move(feed).TakeDiagnostic());
		return;
	}

	installTarget = dependencies.installLocation->Resolve();

	std::wstring guidance;
	if (installTarget.Type() == EUpdateType::Archive) {
		guidance = L"No installed copy of Sakura Editor NEXT could be found on this computer, "
			L"so the update has to be downloaded from the release page.";
	}
	if (!Publish({ EUpdateStateType::AvailableForDownload, installTarget.Type(),
		std::move(feed).TakeCandidate(), std::move(guidance) })) return;

	// With no installation to write to there is nothing to walk forward into: the
	// user has to go to the release page, which is upstream's archive behaviour.
	if (installTarget.Type() != EUpdateType::Setup) return;
	if (!options.enableWindowsBackgroundUpdates) return;
	if (options.mode == EUpdateMode::Manual || options.mode == EUpdateMode::None) return;

	UpdateState downloading;
	{
		std::lock_guard<std::mutex> guard(mutex);
		if (state.Type() != EUpdateStateType::AvailableForDownload) return;
		downloading = state;
	}
	if (Publish(std::move(downloading).TransitionTo(EUpdateStateType::Downloading))) RunDownload();
}

bool UpdateService::Impl::VerifyPayload(
	const Update& candidate, const std::vector<std::uint8_t>& bytes, std::wstring& reason)
{
	if (candidate.SizeBytes() == 0 || bytes.size() != candidate.SizeBytes()) {
		reason = L"The downloaded update was not the size the release said it would be, so it was discarded.";
		return false;
	}
	if (!candidate.Sha256()) {
		// No digest means nothing was verified — a size is not a verification, and
		// the next step after returning true is running this file as an installer
		// against the user's installation. Refusing here is what makes "verified"
		// mean one thing. `ParseAssetDigest` also lands here for a digest that is
		// present but not a well-formed `sha256:<64 hex>`, which must fail for the
		// same reason rather than degrade to the size check.
		reason = L"The release published no checksum for this update, so it was discarded.";
		return false;
	}
	const auto computed = dependencies.digest->ComputeSha256Hex(bytes);
	if (!computed) {
		reason = L"The downloaded update could not be verified, so it was discarded.";
		return false;
	}
	// `DigestsMatch`, not `==`: a digest that is not a well-formed SHA-256 value
	// must fail, and string equality would happily accept two equally malformed
	// ones.
	if (!DigestsMatch(*computed, *candidate.Sha256())) {
		reason = L"The downloaded update did not match the checksum the release published, so it was discarded.";
		return false;
	}
	reason.clear();
	return true;
}

void UpdateService::Impl::RunDownload()
{
	if (ObserveCancellation()) return;

	auto candidate = CurrentUpdate();
	if (!candidate) {
		PublishIdleAndSchedulePeriodicCheck(L"There is no update to download.");
		return;
	}
	if (candidate->SizeBytes() > options.maximumInstallerBytes) {
		PublishIdleAndSchedulePeriodicCheck(L"The published update is larger than this editor will download.");
		return;
	}

	Request request{ L"GET", candidate->DownloadUrl(), {
		HttpHeader{ L"Accept", L"application/octet-stream" },
		HttpHeader{ L"User-Agent", options.userAgent },
	} };
	request.BoundResponse(platform::request::RequestLimits::ForBody(
		std::chrono::minutes(10), options.maximumInstallerBytes));

	const RequestResult result = dependencies.requestService->Execute(request, &cancellation);
	if (ObserveCancellation()) return;

	if (!result || !result.Response()) {
		PublishIdleAndSchedulePeriodicCheck(DescribeRequestFailure(result));
		return;
	}
	if (result.Response()->StatusCode() != 200) {
		PublishIdleAndSchedulePeriodicCheck(L"The update download answered with status "
			+ std::to_wstring(result.Response()->StatusCode()) + L".");
		return;
	}

	std::wstring reason;
	if (!VerifyPayload(*candidate, result.Response()->Body(), reason)) {
		PublishIdleAndSchedulePeriodicCheck(std::move(reason));
		return;
	}

	const auto installerPath = dependencies.stagingStore->StoreInstaller(
		candidate->Version(), candidate->AssetName(), result.Response()->Body());
	if (!installerPath) {
		PublishIdleAndSchedulePeriodicCheck(L"The downloaded update could not be written to this profile.");
		return;
	}

	const auto manifest = UpdateManifest::Staged(*candidate, *installerPath, installTarget.InstallDirectory());
	if (!dependencies.stagingStore->WriteManifest(manifest)) {
		PublishIdleAndSchedulePeriodicCheck(L"The downloaded update could not be recorded in this profile.");
		return;
	}
	dependencies.stagingStore->RemoveOtherStagedBuilds(candidate->Version());

	if (!Publish({ EUpdateStateType::Downloaded, installTarget.Type(), std::move(candidate) })) return;

	if (!options.enableWindowsBackgroundUpdates) return;

	UpdateState updating;
	{
		std::lock_guard<std::mutex> guard(mutex);
		if (state.Type() != EUpdateStateType::Downloaded) return;
		updating = state;
	}
	if (Publish(std::move(updating).TransitionTo(EUpdateStateType::Updating))) RunApply();
}

void UpdateService::Impl::RunApply()
{
	if (closed) return;
	const auto manifest = dependencies.stagingStore->ReadManifest();
	if (!manifest) {
		PublishIdleAndSchedulePeriodicCheck(L"The downloaded update is no longer available in this profile.");
		return;
	}
	if (!dependencies.stagingStore->InstallerMatches(manifest->InstallerPath(), manifest->SizeBytes())) {
		dependencies.stagingStore->ClearManifest();
		PublishIdleAndSchedulePeriodicCheck(L"The downloaded update is no longer available in this profile.");
		return;
	}
	if (manifest->InstallDirectory().empty()) {
		dependencies.stagingStore->ClearManifest();
		PublishIdleAndSchedulePeriodicCheck(
			L"This installation's location could not be determined, so the update was not staged.");
		return;
	}

	Publish({ EUpdateStateType::Ready, installTarget.Type(), CurrentUpdate() });
}

//! The guarded entry both the public `CheckForUpdates` and the automatic timer's
//! own tick call. `explicitRequest` is exactly upstream's distinction: a user
//! gesture always resets the cancellation token and starts fresh. The timer's
//! own call additionally has to survive finding the service already busy with
//! something else — it rearms itself for the next interval rather than
//! dropping the tick, or `update.mode` = `default` would stop polling forever
//! after the first tick that ever overlapped a user action.
void UpdateService::Impl::TriggerCheck(bool explicitRequest)
{
	if (closed || !dependencies.IsComplete()) return;
	if (options.mode == EUpdateMode::None) return;
	if (!explicitRequest && !AllowsAutomaticCheck(options.mode)) return;

	bool busy = false;
	{
		std::lock_guard<std::mutex> guard(mutex);
		// Only a settled, uninteresting state may start a check. Re-checking while
		// an update is already downloaded would throw that download away.
		busy = state.Type() != EUpdateStateType::Idle && state.Type() != EUpdateStateType::Uninitialized;
	}
	if (busy) {
		if (!explicitRequest) ScheduleNext(/*initial=*/false);
		return;
	}
	cancellation.Reset();

	if (!Publish({ EUpdateStateType::CheckingForUpdates, installTarget.Type() })) return;

	std::weak_ptr<Impl> weak = self;
	dependencies.executor->Post([weak] {
		if (const auto impl = weak.lock()) impl->RunCheck();
	});
}

UpdateService::UpdateService(UpdateServiceDependencies dependencies, const UpdateServiceOptions& options)
	: m_impl(std::make_shared<Impl>(std::move(dependencies), options))
{
	m_impl->self = m_impl;
}

UpdateService::~UpdateService()
{
	// A running task or a public call delivering a notification may still
	// own the implementation. Retire all observers before returning.
	m_impl->Close();
}

void UpdateService::Initialize()
{
	const auto owner = m_impl;
	if (!owner->dependencies.IsComplete()) {
		owner->Publish({ EUpdateStateType::Disabled, EUpdateType::Setup, std::nullopt,
			L"Updating is not available in this build." });
		return;
	}

	owner->installTarget = owner->dependencies.installLocation->Resolve();

	if (owner->options.mode == EUpdateMode::None) {
		owner->Publish({ EUpdateStateType::Disabled, owner->installTarget.Type() });
		return;
	}

	auto manifest = owner->dependencies.stagingStore->ReadManifest();
	if (!manifest) {
		owner->PublishIdleAndScheduleInitialCheck(std::wstring());
		return;
	}

	// A recorded failure is reported once and then forgotten, so a broken
	// installer cannot make every future session open with the same complaint.
	if (!manifest->LastFailure().empty()) {
		owner->dependencies.stagingStore->ClearManifest();
		owner->PublishIdleAndScheduleInitialCheck(manifest->LastFailure());
		return;
	}

	const bool stillNewer = IsNewerBuild(manifest->Version(), owner->options.currentVersion);
	const bool stillPresent = owner->dependencies.stagingStore->InstallerMatches(
		manifest->InstallerPath(), manifest->SizeBytes());
	if (!stillNewer || !stillPresent || manifest->InstallDirectory().empty()) {
		// Either the update already applied, or its payload is gone. Both mean the
		// manifest describes nothing, and keeping it would resurrect a dead offer.
		owner->dependencies.stagingStore->ClearManifest();
		owner->PublishIdleAndScheduleInitialCheck(std::wstring());
		return;
	}

	auto assetName = BuildUpdateAssetName(manifest->Version(), owner->options.architecture);
	owner->Publish({ EUpdateStateType::Ready, owner->installTarget.Type(),
		std::move(*manifest).Restore(std::move(assetName)) });
}

UpdateState UpdateService::State() const
{
	return m_impl->Snapshot();
}

void UpdateService::CheckForUpdates(bool explicitRequest)
{
	const auto owner = m_impl;
	owner->TriggerCheck(explicitRequest);
}

void UpdateService::DownloadUpdate()
{
	const auto owner = m_impl;
	if (!owner->dependencies.IsComplete()) return;

	std::optional<Update> candidate;
	{
		std::lock_guard<std::mutex> guard(owner->mutex);
		if (owner->state.Type() != EUpdateStateType::AvailableForDownload) return;
		candidate = owner->state.Candidate();
	}
	if (!candidate) return;

	// With nowhere to install, "download" is the release page, exactly as upstream.
	// It deliberately leaves the state alone: nothing was downloaded.
	if (owner->installTarget.Type() == EUpdateType::Archive) {
		(void)owner->dependencies.launcher->OpenReleasePage(candidate->ReleaseUrl());
		return;
	}

	owner->cancellation.Reset();

	if (!owner->Publish({ EUpdateStateType::Downloading, owner->installTarget.Type(), std::move(candidate) })) return;

	std::weak_ptr<Impl> weak = owner;
	owner->dependencies.executor->Post([weak] {
		if (const auto impl = weak.lock()) impl->RunDownload();
	});
}

void UpdateService::ApplyUpdate()
{
	const auto owner = m_impl;
	if (!owner->dependencies.IsComplete()) return;

	UpdateState updating;
	{
		std::lock_guard<std::mutex> guard(owner->mutex);
		if (owner->state.Type() != EUpdateStateType::Downloaded) return;
		updating = owner->state;
	}
	if (!owner->Publish(std::move(updating).TransitionTo(EUpdateStateType::Updating))) return;

	std::weak_ptr<Impl> weak = owner;
	owner->dependencies.executor->Post([weak] {
		if (const auto impl = weak.lock()) impl->RunApply();
	});
}

void UpdateService::QuitAndInstall()
{
	const auto owner = m_impl;
	if (!owner->dependencies.IsComplete()) return;

	{
		std::lock_guard<std::mutex> guard(owner->mutex);
		if (owner->state.Type() != EUpdateStateType::Ready) return;
	}

	auto manifest = owner->dependencies.stagingStore->ReadManifest();
	if (!manifest) {
		owner->PublishIdleAndSchedulePeriodicCheck(L"The downloaded update is no longer available in this profile.");
		return;
	}
	manifest->ArmForExit();
	if (!owner->dependencies.stagingStore->WriteManifest(*manifest)) {
		owner->PublishIdleAndSchedulePeriodicCheck(L"The update could not be armed for the next restart.");
		return;
	}

	owner->Publish(owner->Snapshot().TransitionTo(EUpdateStateType::Restarting));
}

void UpdateService::AbortQuitAndInstall()
{
	const auto owner = m_impl;
	if (!owner->dependencies.IsComplete()) return;

	{
		std::lock_guard<std::mutex> guard(owner->mutex);
		if (owner->state.Type() != EUpdateStateType::Restarting) return;
	}

	// The user cancelled the quit, so the update must not run on the next exit —
	// which may be an ordinary exit minutes from now.
	auto manifest = owner->dependencies.stagingStore->ReadManifest();
	if (manifest && manifest->ApplyOnExit()) {
		manifest->AbortRestart();
		(void)owner->dependencies.stagingStore->WriteManifest(*manifest);
	}

	owner->Publish(owner->Snapshot().TransitionTo(EUpdateStateType::Ready));
}

void UpdateService::CancelUpdate()
{
	const auto owner = m_impl;
	{
		std::lock_guard<std::mutex> guard(owner->mutex);
		if (owner->state.Type() != EUpdateStateType::CheckingForUpdates
			&& owner->state.Type() != EUpdateStateType::Downloading) {
			return;
		}
	}
	owner->cancellation.Request();

	owner->Publish(owner->Snapshot().TransitionTo(EUpdateStateType::Cancelling));
}

UpdateSubscription UpdateService::Observe(UpdateServiceListener listener)
{
	const auto owner = m_impl;
	return owner->Observe(std::move(listener));
}

EPendingUpdateOutcome RunPendingUpdate(IUpdateStagingStore& stagingStore, IUpdateLauncher& launcher)
{
	auto manifest = stagingStore.ReadManifest();
	if (!manifest || !manifest->ApplyOnExit()) return EPendingUpdateOutcome::NotArmed;

	if (!stagingStore.InstallerMatches(manifest->InstallerPath(), manifest->SizeBytes())) {
		stagingStore.ClearManifest();
		return EPendingUpdateOutcome::InvalidManifest;
	}

	const InstallerInvocation invocation{ manifest->InstallerPath(), manifest->InstallDirectory(),
		stagingStore.InstallLogPath(manifest->Version()), true };

	if (!BuildInstallerArguments(invocation)) {
		stagingStore.ClearManifest();
		return EPendingUpdateOutcome::InvalidManifest;
	}

	if (!launcher.LaunchInstaller(invocation)) {
		// Disarm and record why, so the next session explains itself instead of
		// trying the same failing launch on every exit.
		manifest->RecordLaunchFailure(L"The update installer could not be started, so this editor was not updated.");
		(void)stagingStore.WriteManifest(*manifest);
		return EPendingUpdateOutcome::LaunchFailed;
	}

	// The manifest stays on disk with `applyOnExit` set: the installer replaces
	// this installation and the next session's `Initialize` sees a version that is
	// no longer newer, which is what clears it.
	return EPendingUpdateOutcome::Launched;
}

} // namespace update
