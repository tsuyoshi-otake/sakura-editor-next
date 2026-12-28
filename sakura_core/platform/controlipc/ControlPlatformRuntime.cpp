/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "platform/controlipc/ControlPlatformRuntime.h"
#include <algorithm>
#include <sakura/foundation/CallbackBoundary.h>

#include <sakura/controlipc/ControlIpcProtocol.h>
#include <sakura/storage/StorageAuthorityFactory.h>

#include <mutex>
#include <string>
#include <utility>

namespace platform::controlipc {
namespace {

using foundation::CallbackBoundary;
using Code = EControlPlatformRuntimeResultCode;
using StateCode = EControlPlatformRuntimeState;

bool IsResolvedPath(const std::filesystem::path& path)
{
	if (path.empty() || !path.is_absolute()) return false;
	const auto& native = path.native();
	if (native.find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos) return false;
	return std::none_of(path.begin(), path.end(), [](const auto& part) {
		return part == L"." || part == L"..";
	});
}

} // namespace

std::shared_ptr<storage::IStorageAuthority> ControlPlatformRuntimeDependencies::CreateStorage(
	const ControlPlatformRuntimeOptions& options, std::uint64_t generation) const
{
	if (m_storageFactory) return m_storageFactory(options.StorageDirectory(), generation, options.MaximumCompletedOperations());
	return storage::CreateAtomicFileStorageAuthority(options.StorageDirectory(), generation, options.MaximumCompletedOperations());
}

void ControlPlatformRuntimeResult::RecordRollback(ControlPlatformRuntimeResult rollback)
{
	// The failed startup phase is authoritative. A later failure during
	// rollback adds evidence without replacing the original terminal code.
	if (!m_profileRegistryResult && rollback.m_profileRegistryResult && !rollback.m_profileRegistryResult->Succeeded()) {
		m_profileRegistryResult = std::move(rollback.m_profileRegistryResult);
	}
	if (!m_hostResult && rollback.m_hostResult && !rollback.m_hostResult->Stopped()) {
		m_hostResult = std::move(rollback.m_hostResult);
	}
	m_identity.reset();
}

// A single serialized attempt owns the storage writer, registry and the
// sessions borrowing them. Release in the same order on rollback, normal
// shutdown and destruction, even when a participant cannot report its result.
class CControlPlatformRuntime::Session final {
	friend class CControlPlatformRuntime;

public:
	~Session()
	{
		if (state != StateCode::Stopped) (void)Finish();
	}

private:
	[[nodiscard]] ControlPlatformRuntimeResult Finish() noexcept
	{
		ControlPlatformRuntimeResult result(Code::Stopped);
		state = StateCode::Stopping;
		if (host) {
			if (!CallbackBoundary::Try([&] { result.m_hostResult = host->Stop(); })) {
				result.m_code = Code::UnexpectedFailure;
			} else if (!result.m_hostResult->Stopped()) {
				result.m_code = Code::HostStopFailed;
			}
			host.reset();
		}
		// The composition destructor closes and joins its worker. No endpoint
		// can reach a grant, connection or executor after host withdrawal.
		senp.reset();
		if (registry) {
			if (!CallbackBoundary::Try([&] {
				result.m_profileRegistryResult = registry->Stop(
					{ std::move(shutdownOperationId), registry->StorageRevision() });
			})) {
				result.m_code = Code::UnexpectedFailure;
			} else if (!result.m_profileRegistryResult->Succeeded() && result.m_code == Code::Stopped) {
				result.m_code = Code::ProfileRegistrySaveFailed;
			}
			registry.reset();
		}
		if (writer) {
			writer->Close();
			writer.reset();
		}
		identity.reset();
		shutdownOperationId.clear();
		state = StateCode::Stopped;
		return result;
	}

	std::mutex mutex;
	StateCode state = StateCode::Stopped;
	std::optional<ControlPlatformRuntimeIdentity> identity;
	std::shared_ptr<storage::IStorageAuthority> writer;
	std::shared_ptr<profiles::ControlUserDataProfileRegistry> registry;
	std::string shutdownOperationId;
	std::unique_ptr<CControlSenpComposition> senp;
	std::unique_ptr<CControlPlatformServiceHost> host;
};

CControlPlatformRuntime::CControlPlatformRuntime(ControlPlatformRuntimeOptions options) :
	CControlPlatformRuntime(std::move(options), {})
{
}

CControlPlatformRuntime::CControlPlatformRuntime(ControlPlatformRuntimeOptions options,
	ControlPlatformRuntimeDependencies dependencies) :
	m_options(std::move(options)),
	m_dependencies(std::move(dependencies)),
	m_session(std::make_unique<Session>())
{
}

CControlPlatformRuntime::~CControlPlatformRuntime() = default;

bool CControlPlatformRuntime::HasValidOptions(std::wstring& diagnostic) const
{
	if (!IsResolvedPath(m_options.ProfileDirectory())) diagnostic = L"profileDirectory must be an absolute resolved path";
	else if (!IsResolvedPath(m_options.StorageDirectory())) diagnostic = L"storageDirectory must be an absolute resolved path";
	else if (m_options.MaximumCompletedOperations() == 0 ||
		m_options.MaximumCompletedOperations() > storage::kMaximumStorageCompletedOperations) {
		diagnostic = L"maximumCompletedOperations is out of range";
	}
	else if (const auto limits = m_options.PipeOptions().LimitError(); !limits.empty()) {
		diagnostic = limits;
	}
	else if (m_dependencies.Host() && !m_dependencies.Host()->IsComplete()) {
		diagnostic = L"engaged hostDependencies must contain both factories";
	}
	else {
		return true;
	}
	return false;
}

ControlPlatformRuntimeResult CControlPlatformRuntime::Start()
{
	auto& session = *m_session;
	std::lock_guard lock(session.mutex);
	ControlPlatformRuntimeResult result(Code::UnexpectedFailure);
	if (session.state == StateCode::Running) {
		result.m_code = Code::AlreadyRunning;
		result.m_identity = session.identity;
		return result;
	}
	if (!HasValidOptions(result.m_diagnostic)) {
		result.m_code = Code::InvalidOptions;
		return result;
	}

	session.state = StateCode::Starting;
	const auto fail = [&](Code failure, const wchar_t* diagnostic = nullptr) {
		result.m_code = failure;
		result.RecordRollback(session.Finish());
		if (diagnostic) result.m_diagnostic = diagnostic;
		return std::move(result);
	};

	auto phaseFailure = Code::UnexpectedFailure;
	const wchar_t* phaseDiagnostic = L"control platform runtime startup failed";
	return CallbackBoundary::Invoke([&]() -> ControlPlatformRuntimeResult {
		const wchar_t* creationFailure = nullptr;
		profiles::ProfileAuthorityStore authority(m_options.ProfileDirectory(),
			m_dependencies.Backend());
		result.m_authorityResult = authority.Acquire(m_options.LegacyProfileAlias(),
			[&](const profiles::ProfileAuthorityCandidate& candidate) {
				// Stay inside the authority's pre-commit check. Neither a factory
				// failure nor a throwing Open may commit the candidate generation.
				if (!CallbackBoundary::Try([&] {
					session.writer = m_dependencies.CreateStorage(m_options, candidate.AuthorityGeneration());
				})) {
					creationFailure = L"durable storage creation failed";
					return false;
				}
				if (!session.writer) {
					creationFailure = L"storage factory returned null";
					return false;
				}
				auto& opened = result.m_storageOpenResult;
				if (!CallbackBoundary::Try([&] { opened = session.writer->Open(); })) {
					opened = storage::StorageAuthorityOpenResult{
						storage::EStorageAuthorityOpenStatus::IoError,
						"durable storage open raised an unexpected exception" };
				}
				if (opened->Succeeded() && !candidate.ExistingIdentity() && opened->PersistedStateFound()) {
					opened = storage::StorageAuthorityOpenResult{
						storage::EStorageAuthorityOpenStatus::OrphanedState,
						"durable storage exists without a profile authority identity", true };
				}
				return opened->Succeeded();
			});
		if (creationFailure) return fail(Code::StorageCreateFailed, creationFailure);
		if (result.m_storageOpenResult && !result.m_storageOpenResult->Succeeded()) return fail(Code::StorageOpenFailed);
		if (!result.m_authorityResult->Succeeded()) return fail(Code::AuthorityFailed);
		if (!session.writer || !result.m_storageOpenResult) {
			return fail(Code::UnexpectedFailure,
				L"durable storage pre-commit validation did not reach an explicit terminal state");
		}

		const auto& committed = *result.m_authorityResult;
		phaseFailure = Code::ProfileRegistryCreateFailed;
		phaseDiagnostic = L"durable user-data profile registry creation failed";
		session.shutdownOperationId = "profile-registry-shutdown-" + std::to_string(committed.AuthorityGeneration());
		session.registry = std::make_shared<profiles::ControlUserDataProfileRegistry>(session.writer);
		phaseFailure = Code::ProfileRegistryLoadFailed;
		phaseDiagnostic = L"durable user-data profile registry load failed";
		auto loaded = session.registry->Start();
		if (!loaded.Succeeded()) {
			result.m_profileRegistryResult = std::move(loaded);
			return fail(phaseFailure, phaseDiagnostic);
		}

		phaseFailure = Code::HostCreateFailed;
		phaseDiagnostic = L"control SENP composition creation failed";
		ControlSenpCompositionOptions senpOptions;
		senpOptions.SetControlProfileRoot(m_options.ProfileDirectory().native());
		senpOptions.SetControlAuthorityId(committed.ProfileId());
		senpOptions.SetControlAuthorityGeneration(committed.AuthorityGeneration());
		session.senp = std::make_unique<CControlSenpComposition>(std::move(senpOptions), session.registry);

		phaseDiagnostic = L"control platform host creation failed";
		ControlPlatformServiceHostOptions hostOptions{ m_options.ProfileDirectory(), committed.ProfileId(),
			committed.AuthorityGeneration(), m_options.PipeOptions() };
		if (m_dependencies.Host()) {
			session.host = std::make_unique<CControlPlatformServiceHost>(std::move(hostOptions), session.writer,
				session.registry, *m_dependencies.Host(), session.senp->Handler());
		} else {
			session.host = std::make_unique<CControlPlatformServiceHost>(std::move(hostOptions), session.writer,
				session.registry, session.senp->Handler());
		}

		phaseFailure = Code::HostStartFailed;
		phaseDiagnostic = L"control platform host startup failed";
		result.m_hostResult = session.host->Start();
		if (!result.m_hostResult->Started()) return fail(Code::HostStartFailed);

		phaseFailure = Code::UnexpectedFailure;
		phaseDiagnostic = L"control platform runtime startup failed";
		result.m_identity.emplace(committed.ProfileId(), committed.AuthorityGeneration());
		session.identity = result.m_identity;
		result.m_profileRegistryResult = std::move(loaded);
		session.state = StateCode::Running;
		result.m_code = Code::Running;
		return std::move(result);
	}, [&] { return fail(phaseFailure, phaseDiagnostic); });
}

ControlPlatformRuntimeResult CControlPlatformRuntime::Stop()
{
	auto& session = *m_session;
	std::lock_guard lock(session.mutex);
	if (session.state == StateCode::Stopped) {
		return ControlPlatformRuntimeResult(Code::AlreadyStopped);
	}
	auto result = session.Finish();
	if (result.m_code == Code::UnexpectedFailure) result.m_diagnostic = L"control platform runtime shutdown failed";
	return result;
}

EControlPlatformRuntimeState CControlPlatformRuntime::State() const noexcept
{
	std::lock_guard lock(m_session->mutex);
	return m_session->state;
}

std::optional<ControlPlatformRuntimeIdentity> CControlPlatformRuntime::Identity() const
{
	std::lock_guard lock(m_session->mutex);
	return m_session->state == StateCode::Running ? m_session->identity : std::nullopt;
}

std::shared_ptr<profiles::ControlUserDataProfileRegistry> CControlPlatformRuntime::UserDataProfiles() const
{
	std::lock_guard lock(m_session->mutex);
	return m_session->state == StateCode::Running ? m_session->registry : nullptr;
}

} // namespace platform::controlipc
