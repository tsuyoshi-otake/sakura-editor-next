/*! @file
	@brief Editor-process bootstrap client for the control platform service.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <Windows.h>

#include <sakura/controlipc/ControlIpcTransport.h>
#include <sakura/controlipc/ControlPlatformEndpoint.h>
#include "platform/controlipc/ControlProfileRpc.h"
#include "platform/controlipc/ControlProjectLaunchRpc.h"
#include "platform/controlipc/ControlStorageRpc.h"
#include <sakura/storage/StorageSnapshotCache.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace platform::controlipc {

//! Observable lifecycle of one editor-side control-platform connection.
enum class EControlPlatformClientState : std::uint8_t {
	Stopped,
	Discovering,
	Connecting,
	Hello,
	Snapshotting,
	Ready,
	RetryScheduled,
	Unavailable,
	ReconnectRequired,
	Stopping,
};

//! Every EnsureReady call has one of these terminal outcomes; no intermediate state is returned as success.
enum class EControlPlatformClientOutcome : std::uint8_t {
	Ready,
	AlreadyReady,
	ConnectionInFlight,
	RetryScheduled,
	Unavailable,
	ReconnectRequired,
	Stopped,
};

enum class EControlPlatformRetryClass : std::uint8_t {
	None,
	ReadOnlyRetry,
	MutationRetryWithSameOperationId,
	MutationConflictDoNotRetry,
};

class ControlPlatformClientResult final {
public:
	ControlPlatformClientResult() : ControlPlatformClientResult(EControlPlatformClientOutcome::Stopped) {}
	explicit ControlPlatformClientResult(EControlPlatformClientOutcome outcome)
		: ControlPlatformClientResult(outcome, EControlPlatformRetryClass::None) {}
	ControlPlatformClientResult(EControlPlatformClientOutcome outcome,
		EControlPlatformRetryClass retryClass,
		EControlIpcTerminalStatus terminalStatus = EControlIpcTerminalStatus::InternalError,
		EControlPlatformEndpointDiscoveryDisposition discoveryDisposition = EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure,
		EControlIpcTransportDisconnectReason transportReason = EControlIpcTransportDisconnectReason::None,
		std::wstring diagnostic = {})
		: m_outcome(outcome), m_retryClass(retryClass), m_terminalStatus(terminalStatus),
		  m_discoveryDisposition(discoveryDisposition), m_transportReason(transportReason),
		  m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] EControlPlatformClientOutcome Outcome() const noexcept { return m_outcome; }
	[[nodiscard]] EControlPlatformRetryClass RetryClass() const noexcept { return m_retryClass; }
	[[nodiscard]] EControlIpcTerminalStatus TerminalStatus() const noexcept { return m_terminalStatus; }
	[[nodiscard]] EControlPlatformEndpointDiscoveryDisposition DiscoveryDisposition() const noexcept { return m_discoveryDisposition; }
	[[nodiscard]] EControlIpcTransportDisconnectReason TransportReason() const noexcept { return m_transportReason; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }

	[[nodiscard]] bool IsReady() const noexcept
	{
		return m_outcome == EControlPlatformClientOutcome::Ready || m_outcome == EControlPlatformClientOutcome::AlreadyReady;
	}

private:
	EControlPlatformClientOutcome m_outcome;
	EControlPlatformRetryClass m_retryClass;
	EControlIpcTerminalStatus m_terminalStatus;
	EControlPlatformEndpointDiscoveryDisposition m_discoveryDisposition;
	EControlIpcTransportDisconnectReason m_transportReason;
	std::wstring m_diagnostic;
};

//! Terminal result of one editor-originated control-storage mutation.  This is
//! deliberately narrower than IStorageService: editor processes never become
//! authoritative storage writers and may only issue one revisioned command.
enum class EControlPlatformMutationOutcome : std::uint8_t {
	Succeeded,
	NotApplicable,
	Conflict,
	RetryWithSameOperationId,
	ResnapshotRequired,
	NotReady,
	OperationInFlight,
	Stopped,
	Failed,
};

//! Storage and profile operations share the same race with a requested
//! resnapshot. Keep the original receipt and diagnostics even if the cache
//! generation changed while the operation was outstanding.
template<class OutcomeType, class Receipt>
class ControlPlatformOperationResult final {
public:
	ControlPlatformOperationResult() : ControlPlatformOperationResult(OutcomeType::Failed) {}
	explicit ControlPlatformOperationResult(OutcomeType outcome)
		: ControlPlatformOperationResult(outcome, {}) {}
	ControlPlatformOperationResult(OutcomeType outcome, Receipt receipt,
		EControlIpcTerminalStatus terminalStatus = EControlIpcTerminalStatus::InternalError,
		EControlPlatformEndpointDiscoveryDisposition discoveryDisposition =
			EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure,
		EControlIpcTransportDisconnectReason transportReason = EControlIpcTransportDisconnectReason::None,
		std::wstring diagnostic = {})
		: m_outcome(outcome), m_receipt(std::move(receipt)), m_terminalStatus(terminalStatus),
		  m_discoveryDisposition(discoveryDisposition), m_transportReason(transportReason), m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] OutcomeType Outcome() const noexcept { return m_outcome; }
	[[nodiscard]] const Receipt& Received() const noexcept { return m_receipt; }
	[[nodiscard]] Receipt TakeReceipt() && { return std::move(m_receipt); }
	[[nodiscard]] EControlIpcTerminalStatus TerminalStatus() const noexcept { return m_terminalStatus; }
	[[nodiscard]] EControlPlatformEndpointDiscoveryDisposition DiscoveryDisposition() const noexcept { return m_discoveryDisposition; }
	[[nodiscard]] EControlIpcTransportDisconnectReason TransportReason() const noexcept { return m_transportReason; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }
	[[nodiscard]] std::wstring TakeDiagnostic() && noexcept { return std::move(m_diagnostic); }

	//! A competing cache invalidation cannot authorize replay of a dispatched
	//! write with an ambiguous result, or replace a shutdown or failure.
	[[nodiscard]] ControlPlatformOperationResult AfterResnapshot() &&
	{
		if (m_outcome != OutcomeType::Stopped && m_outcome != OutcomeType::Failed &&
			m_outcome != OutcomeType::RetryWithSameOperationId) {
			m_outcome = OutcomeType::ResnapshotRequired;
		}
		return std::move(*this);
	}

private:
	OutcomeType m_outcome;
	Receipt m_receipt;
	EControlIpcTerminalStatus m_terminalStatus;
	EControlPlatformEndpointDiscoveryDisposition m_discoveryDisposition;
	EControlIpcTransportDisconnectReason m_transportReason;
	std::wstring m_diagnostic;
};

using ControlPlatformMutationResult = ControlPlatformOperationResult<EControlPlatformMutationOutcome, storage::StorageMutationResult>;

//! Terminal result of one editor-originated user-data profile operation.  The
//! response is copied only after the authenticated, generation-pinned channel
//! has returned exactly one valid ProfileResponse.
enum class EControlPlatformProfileOutcome : std::uint8_t {
	Succeeded,
	Conflict,
	RetryWithSameOperationId,
	ResnapshotRequired,
	NotReady,
	OperationInFlight,
	Stopped,
	Failed,
};

//! Diagnostics are generic protocol text. They must never carry a profile
//! identity, profile document, endpoint name, or filesystem path.
using ControlPlatformProfileResult =
	ControlPlatformOperationResult<EControlPlatformProfileOutcome, std::optional<ControlProfileRpcResponse>>;

//! Endpoint discovery seam. Implementations return only a copied, untrusted snapshot.
class IControlPlatformEndpointReader {
public:
	virtual ~IControlPlatformEndpointReader() = default;
	[[nodiscard]] virtual std::optional<ControlPlatformEndpointSnapshot> Read(
		const ControlPlatformEndpointReadRequirements& requirements) = 0;
	//! Compatibility default for existing fake readers.  Production readers
	//! override this to preserve the typed endpoint disposition.
	[[nodiscard]] virtual ControlPlatformEndpointDiscoveryResult ReadDetailed(
		const ControlPlatformEndpointReadRequirements& requirements)
	{
		auto snapshot = Read(requirements);
		return snapshot
			? ControlPlatformEndpointDiscoveryResult{ EControlPlatformEndpointDiscoveryDisposition::Discovered,
				std::move(snapshot), ERROR_SUCCESS, {} }
			: ControlPlatformEndpointDiscoveryResult{ EControlPlatformEndpointDiscoveryDisposition::NotPublished,
				std::nullopt, ERROR_FILE_NOT_FOUND, L"Control IPC endpoint was not published" };
	}
	//! Editor runtime shutdown is terminal. Stateless test readers need no cleanup.
	virtual void Close() noexcept {}
};

//! Production reader over the protected shared-memory endpoint ABI.
class CControlPlatformEndpointReader final : public IControlPlatformEndpointReader {
public:
	explicit CControlPlatformEndpointReader(CControlPlatformEndpoint& endpoint) noexcept : m_endpoint(endpoint) {}
	[[nodiscard]] std::optional<ControlPlatformEndpointSnapshot> Read(
		const ControlPlatformEndpointReadRequirements& requirements) override;
	[[nodiscard]] ControlPlatformEndpointDiscoveryResult ReadDetailed(
		const ControlPlatformEndpointReadRequirements& requirements) override;

private:
	CControlPlatformEndpoint& m_endpoint;
};

//! Exchange seam. A call returns every frame observed by one bounded request exchange.
class IControlPlatformClientChannel {
public:
	virtual ~IControlPlatformClientChannel() = default;
	[[nodiscard]] virtual ControlIpcTransportResult Connect(const ControlPlatformEndpointSnapshot& endpoint,
		std::chrono::milliseconds deadline) = 0;
	[[nodiscard]] virtual ControlIpcTransportResult Exchange(const ControlIpcFrame& request,
		std::vector<ControlIpcFrame>& responses, std::chrono::milliseconds deadline) = 0;
	virtual void Close() noexcept = 0;
};

//! Caller-owned lifetime of one acknowledged publish. Hold this local object
//! until the launched child finishes its handoff. Destruction withdraws the
//! original pipe even when the child never started. It may outlive the client.
class ProjectLaunchPublication final {
public:
	ProjectLaunchPublication() noexcept = default;
	~ProjectLaunchPublication() noexcept;
	ProjectLaunchPublication(const ProjectLaunchPublication&) = delete;
	ProjectLaunchPublication& operator=(const ProjectLaunchPublication&) = delete;

private:
	friend class CControlPlatformClient;
	friend class CEditorControlPlatformRuntime;
	[[nodiscard]] bool Retain(const std::shared_ptr<IControlPlatformClientChannel>& channel) noexcept;
	void Release() noexcept;

	std::atomic<std::shared_ptr<IControlPlatformClientChannel>> m_channel{};
};

//! Production adapter. Tests should inject IControlPlatformClientChannel instead of creating pipes.
class CControlPlatformNamedPipeChannel final : public IControlPlatformClientChannel {
public:
	[[nodiscard]] ControlIpcTransportResult Connect(const ControlPlatformEndpointSnapshot& endpoint,
		std::chrono::milliseconds deadline) override;
	[[nodiscard]] ControlIpcTransportResult Exchange(const ControlIpcFrame& request,
		std::vector<ControlIpcFrame>& responses, std::chrono::milliseconds deadline) override;
	void Close() noexcept override;

private:
	CControlIpcNamedPipeClient m_client;
};

//! The initial endpoint reader and the connected client use the same retry
//! schedule. Each owner keeps its own attempt count. Salt comes from process
//! composition, so tests can use deterministic jitter without an ambient RNG.
class ControlPlatformRetryPolicy final {
public:
	ControlPlatformRetryPolicy() noexcept : ControlPlatformRetryPolicy(0) {}
	explicit ControlPlatformRetryPolicy(std::uint32_t jitterSalt) noexcept
		: ControlPlatformRetryPolicy(jitterSalt, 5) {}
	ControlPlatformRetryPolicy(std::uint32_t jitterSalt, std::uint32_t maximumAttempts,
		std::chrono::milliseconds baseDelay = std::chrono::milliseconds(50),
		std::chrono::milliseconds maximumDelay = std::chrono::seconds(5)) noexcept
		: m_jitterSalt(jitterSalt), m_maximumAttempts(maximumAttempts), m_baseDelay(baseDelay), m_maximumDelay(maximumDelay) {}

	[[nodiscard]] bool IsValid() const noexcept { return m_baseDelay.count() > 0 && m_maximumDelay >= m_baseDelay; }
	[[nodiscard]] bool Exhausted(std::uint32_t attempts) const noexcept { return attempts >= m_maximumAttempts; }
	[[nodiscard]] std::chrono::milliseconds DelayFor(std::uint32_t attempt) const noexcept;

private:
	std::uint32_t m_jitterSalt;
	std::uint32_t m_maximumAttempts;
	std::chrono::milliseconds m_baseDelay;
	std::chrono::milliseconds m_maximumDelay;
};

//! Timing and transport dependencies exist before discovery. An empty clock
//! or channel factory selects the production implementation.
class ControlPlatformConnectionPolicy final {
public:
	using Clock = std::function<std::chrono::steady_clock::time_point()>;
	using ChannelFactory = std::function<std::unique_ptr<IControlPlatformClientChannel>()>;

	ControlPlatformConnectionPolicy() : ControlPlatformConnectionPolicy(ControlPlatformRetryPolicy{}) {}
	explicit ControlPlatformConnectionPolicy(ControlPlatformRetryPolicy retry)
		: ControlPlatformConnectionPolicy(retry, std::chrono::seconds(5)) {}
	ControlPlatformConnectionPolicy(ControlPlatformRetryPolicy retry,
		std::chrono::milliseconds exchangeDeadline,
		ChannelFactory channelFactory = {}, Clock now = {})
		: m_retry(retry), m_exchangeDeadline(exchangeDeadline), m_channelFactory(std::move(channelFactory)), m_now(std::move(now)) {}

	[[nodiscard]] bool IsValid() const noexcept { return m_exchangeDeadline.count() > 0 && m_retry.IsValid(); }
	[[nodiscard]] const ControlPlatformRetryPolicy& Retry() const noexcept { return m_retry; }
	[[nodiscard]] std::chrono::milliseconds ExchangeDeadline() const noexcept { return m_exchangeDeadline; }
	[[nodiscard]] std::unique_ptr<IControlPlatformClientChannel> CreateChannel() const;
	[[nodiscard]] std::chrono::steady_clock::time_point Now() const
	{
		return m_now ? m_now() : std::chrono::steady_clock::now();
	}

private:
	ControlPlatformRetryPolicy m_retry;
	std::chrono::milliseconds m_exchangeDeadline;
	ChannelFactory m_channelFactory;
	Clock m_now;
};

//! Freeze the authority and anti-rollback floor together. Zero is reserved
//! for a composition path without a previously trusted descriptor.
class ControlPlatformClientOptions final {
public:
	ControlPlatformClientOptions(std::string profileId, std::wstring profileHash, std::uint64_t minimumGeneration,
		ControlPlatformConnectionPolicy connection)
		: m_profileId(std::move(profileId)), m_profileHash(std::move(profileHash)),
		  m_minimumGeneration(minimumGeneration), m_connection(std::move(connection)) {}

	[[nodiscard]] const std::string& ProfileId() const noexcept { return m_profileId; }
	[[nodiscard]] const std::wstring& ProfileHash() const noexcept { return m_profileHash; }
	[[nodiscard]] std::uint64_t MinimumGeneration() const noexcept { return m_minimumGeneration; }
	[[nodiscard]] const ControlPlatformConnectionPolicy& Connection() const noexcept { return m_connection; }

private:
	std::string m_profileId;
	std::wstring m_profileHash;
	std::uint64_t m_minimumGeneration;
	ControlPlatformConnectionPolicy m_connection;
};

/*! 
	@brief UI-independent editor bootstrap state machine.

	EnsureReady owns a complete read-only discovery/connect/hello/snapshot attempt. A
	second caller while that attempt is in progress observes ConnectionInFlight;
	it cannot create a second transport. Stop closes the active channel and wins
	over every later completion, so scheduled retries never survive shutdown.
	RequireResnapshot cancels an active attempt and fences its eventual completion:
	no stale attempt may publish Ready or repopulate the cache afterward.

	The owner must keep this object alive until every concurrent EnsureReady call
	has returned. Stop is the cancellation boundary; destruction is not a join.
*/
class CControlPlatformClient final {
public:
	CControlPlatformClient(ControlPlatformClientOptions options,
		IControlPlatformEndpointReader& endpointReader, storage::CStorageSnapshotCache& cache);
	~CControlPlatformClient();
	CControlPlatformClient(const CControlPlatformClient&) = delete;
	CControlPlatformClient& operator=(const CControlPlatformClient&) = delete;

	[[nodiscard]] ControlPlatformClientResult EnsureReady();
	void Stop() noexcept;
	//! Invalidates the cache and requires a new full snapshot before reads may be treated as ready.
	[[nodiscard]] ControlPlatformClientResult RequireResnapshot(std::uint64_t observedGeneration);
	/*! 
		@brief Sends one ready-only revisioned storage mutation over a fresh,
		authenticated connection.

		This method never performs hidden bootstrap/retry work.  An Exchange loss
		after the Apply request is the only result that asks its caller to retry,
		and that retry must retain request.operationId exactly.
	*/
	[[nodiscard]] ControlPlatformMutationResult Apply(const storage::StorageMutationRequest& request);
	/*! 
		@brief Sends one profile read or CAS mutation over a fresh authenticated channel.

		The client must already be Ready with a generation-matched storage cache.
		Read failures are terminal and never start a hidden bootstrap.  Only an
		ambiguous loss after a mutation ProfileRequest yields
		RetryWithSameOperationId, and the caller-owned operationId is untouched.
	*/
	[[nodiscard]] ControlPlatformProfileResult ExecuteProfile(const ControlProfileRpcRequest& request);
	//! Ready-only transfer on one fresh authenticated channel. Never replay on loss.
	//! A decoded refusal carries a status. Missing or invalid replies return nullopt.
	//! Publish requires an empty caller-owned publication. Other operations take no handle.
	[[nodiscard]] std::optional<ProjectLaunchResponse> ExecuteProjectLaunch(
		const ProjectLaunchRequest& request, ProjectLaunchPublication* publication = nullptr);

	[[nodiscard]] EControlPlatformClientState GetState() const noexcept;
	[[nodiscard]] std::uint64_t GetPinnedGeneration() const noexcept;
	[[nodiscard]] std::uint32_t GetRetryAttemptCount() const noexcept;
	[[nodiscard]] std::optional<std::chrono::steady_clock::time_point> GetNextRetryTime() const noexcept;

	//! These helpers define the replay contract used by Apply and its callers.
	[[nodiscard]] static EControlPlatformRetryClass ClassifyMutationResult(
		const storage::StorageMutationRequest& request, const storage::StorageMutationResult& result) noexcept;
	//! Only an ambiguous transport loss may replay, and it must retain request.operationId exactly.
	[[nodiscard]] static EControlPlatformRetryClass ClassifyAmbiguousMutationTransportFailure(
		const storage::StorageMutationRequest& request) noexcept;
	[[nodiscard]] static bool IsMutationRequestReplaySafe(const storage::StorageMutationRequest& request) noexcept;

private:
	[[nodiscard]] ControlPlatformClientResult RunAttempt(std::shared_ptr<IControlPlatformClientChannel> channel);
	[[nodiscard]] ControlPlatformClientResult FinishTransientFailure(EControlIpcTerminalStatus status, std::wstring diagnostic,
		EControlPlatformEndpointDiscoveryDisposition discoveryDisposition = EControlPlatformEndpointDiscoveryDisposition::Discovered,
		EControlIpcTransportDisconnectReason transportReason = EControlIpcTransportDisconnectReason::None);
	[[nodiscard]] ControlPlatformClientResult FinishUnavailable(EControlIpcTerminalStatus status, std::wstring diagnostic,
		EControlPlatformEndpointDiscoveryDisposition discoveryDisposition = EControlPlatformEndpointDiscoveryDisposition::Discovered,
		EControlIpcTransportDisconnectReason transportReason = EControlIpcTransportDisconnectReason::None);
	[[nodiscard]] ControlPlatformClientResult FinishReconnectRequired(EControlIpcTerminalStatus status, std::wstring diagnostic,
		std::uint64_t minimumGeneration,
		EControlPlatformEndpointDiscoveryDisposition discoveryDisposition = EControlPlatformEndpointDiscoveryDisposition::Discovered,
		EControlIpcTransportDisconnectReason transportReason = EControlIpcTransportDisconnectReason::None);
	[[nodiscard]] static bool IsTransientDiscoveryDisposition(EControlPlatformEndpointDiscoveryDisposition disposition) noexcept;
	[[nodiscard]] static bool IsTransientTransportReason(EControlIpcTransportDisconnectReason reason) noexcept;
	[[nodiscard]] ControlPlatformClientResult ValidateSingleTerminalResponse(const ControlIpcFrame& request,
		const std::vector<ControlIpcFrame>& responses, EControlIpcKind expectedKind, ControlIpcFrame& response);
	[[nodiscard]] std::optional<std::uint64_t> NextRequestId() noexcept;
	[[nodiscard]] std::optional<std::chrono::steady_clock::time_point> ReadClock() const noexcept;
	[[nodiscard]] bool TryInvalidateCache() noexcept;

	const ControlPlatformClientOptions m_options;
	IControlPlatformEndpointReader& m_endpointReader;
	storage::CStorageSnapshotCache& m_cache;
	class Session;
	const std::unique_ptr<Session> m_session;
};

} // namespace platform::controlipc
