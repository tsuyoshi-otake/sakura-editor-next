/*! @file
 * @brief Pure, bounded PORTS/port-forwarding state authority.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::ports {

//! Reloaded producers must use a strictly newer generation; late producers cannot mutate a replacement.
class PortOwner final {
public:
	PortOwner(std::string id = {}, std::uint64_t generation = 0)
		: m_id(std::move(id)), m_generation(generation) {}

	[[nodiscard]] const std::string& Id() const noexcept { return m_id; }
	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] bool IsValid() const noexcept;
	friend bool operator==(const PortOwner&, const PortOwner&) = default;

private:
	std::string m_id;
	std::uint64_t m_generation;
};

//! A remote endpoint is descriptive state only. The service never opens, binds, or probes it.
class PortEndpoint final {
public:
	PortEndpoint(std::string host = {}, std::uint16_t port = 0)
		: m_host(std::move(host)), m_port(port) {}

	[[nodiscard]] const std::string& Host() const noexcept { return m_host; }
	[[nodiscard]] std::uint16_t Port() const noexcept { return m_port; }
	[[nodiscard]] bool IsValid() const noexcept;
	friend bool operator==(const PortEndpoint&, const PortEndpoint&) = default;

private:
	std::string m_host;
	std::uint16_t m_port;
};

enum class EPortPrivacy : std::uint8_t {
	Private,
	Public,
	ConstantPrivate,
};

enum class EPortProtocol : std::uint8_t {
	Auto,
	Http,
	Https,
	Tcp,
};

enum class EPortSource : std::uint8_t {
	User,
	Provider,
	AutoForward,
	Environment,
};

//! Every forwarding transition is explicitly represented; no backend activity is inferred from a snapshot.
enum class EPortForwardingState : std::uint8_t {
	Discovered,
	Forwarding,
	Forwarded,
	Stopping,
	Stopped,
	Failed,
};

[[nodiscard]] constexpr bool IsTerminalPortForwardingState(const EPortForwardingState state) noexcept
{
	return state == EPortForwardingState::Stopped || state == EPortForwardingState::Failed;
}

class PortForwardingError final {
public:
	PortForwardingError(std::uint32_t code = 0, std::string message = {})
		: m_code(code), m_message(std::move(message)) {}

	[[nodiscard]] std::uint32_t Code() const noexcept { return m_code; }
	[[nodiscard]] const std::string& Message() const noexcept { return m_message; }
	friend bool operator==(const PortForwardingError&, const PortForwardingError&) = default;

private:
	std::uint32_t m_code;
	std::string m_message;
};

struct PortOperation final {
	const std::string operationId;
	const std::optional<std::uint64_t> expectedRevision;
};

//! Stable `portId` is an internal operation identity. VS Code-compatible UI and
//! tunnel adapters project the remote host and port as the visible key.
struct DiscoverPortRequest final {
	const PortOperation operation;
	const PortOwner owner;
	const std::string portId;
	const PortEndpoint remoteEndpoint;
	const EPortPrivacy privacy{ EPortPrivacy::Private };
	const EPortProtocol protocol{ EPortProtocol::Auto };
	const EPortSource source{ EPortSource::Provider };
	const std::string sourceDescription;
	const std::optional<std::string> label;
	const std::optional<std::string> processDescription;
	const bool closeable{ true };
};

struct PortMutationRequest final {
	const PortOperation operation;
	const PortOwner owner;
	const std::string portId;
};

//! Completion is produced by a bounded host adapter after its real tunnel backend reaches a terminal result.
struct CompletePortForwardingRequest final {
	const PortMutationRequest mutation;
	const std::string tunnelId;
	//! Display/open target returned by the tunnel backend (for example
	//! `127.0.0.1:51234` or an HTTPS URL).
	const std::string localAddress;
	const std::optional<std::uint16_t> localPort;
};

struct FailPortForwardingRequest final {
	const PortMutationRequest mutation;
	const PortForwardingError error;
};

struct DisposePortOwnerRequest final {
	const PortOperation operation;
	const PortOwner owner;
};

enum class EPortOperationStatus : std::uint8_t {
	Succeeded,
	Replayed,
	NotApplicable,
	Rejected,
	Conflict,
	StaleRevision,
	RevisionExhausted,
	Stopped,
};

enum class EPortOperationReason : std::uint8_t {
	None,
	InvalidOperationId,
	InvalidOwner,
	InvalidPortId,
	InvalidEndpoint,
	InvalidPrivacy,
	InvalidProtocol,
	InvalidSource,
	InvalidLocalAddress,
	InvalidLabel,
	InvalidSourceDescription,
	InvalidProcessDescription,
	InvalidTunnelId,
	InvalidError,
	PayloadLimitExceeded,
	//! Disposed owner-generation tombstones are lifetime-bounded and never evicted before Stop().
	OwnerLimitExceeded,
	PortLimitExceeded,
	PortAlreadyExists,
	PortNotFound,
	OwnerGenerationConflict,
	OwnerDisposed,
	PortOwnerConflict,
	OperationIdConflict,
	ExpectedRevisionMismatch,
	InvalidTransition,
};

class PortOperationResult final {
public:
	PortOperationResult(EPortOperationStatus status = EPortOperationStatus::Rejected,
		EPortOperationReason reason = EPortOperationReason::None, std::uint64_t revision = 0,
		bool callbackDrainDeferred = false)
		: m_status(status), m_reason(reason), m_revision(revision), m_callbackDrainDeferred(callbackDrainDeferred) {}

	[[nodiscard]] EPortOperationStatus Status() const noexcept { return m_status; }
	[[nodiscard]] EPortOperationReason Reason() const noexcept { return m_reason; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] bool CallbackDrainDeferred() const noexcept { return m_callbackDrainDeferred; }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return m_status == EPortOperationStatus::Succeeded || m_status == EPortOperationStatus::Replayed;
	}

private:
	EPortOperationStatus m_status;
	EPortOperationReason m_reason;
	std::uint64_t m_revision;
	bool m_callbackDrainDeferred;
};

//! A copied projection of a single owner generation. Only the model can
//! change lifecycle or publish a tunnel, and its metadata becomes visible
//! together under the commit lock.
class PortSnapshot final {
public:
	PortSnapshot() = default;
	[[nodiscard]] const std::string& PortId() const noexcept { return m_portId; }
	[[nodiscard]] const PortOwner& Owner() const noexcept { return m_owner; }
	[[nodiscard]] const PortEndpoint& RemoteEndpoint() const noexcept { return m_remoteEndpoint; }
	[[nodiscard]] const auto& LocalAddress() const noexcept { return m_localAddress; }
	[[nodiscard]] auto LocalPort() const noexcept { return m_localPort; }
	//! Backend tunnel identity, never an endpoint alias.
	[[nodiscard]] const auto& TunnelId() const noexcept { return m_tunnelId; }
	[[nodiscard]] EPortPrivacy Privacy() const noexcept { return m_privacy; }
	[[nodiscard]] EPortProtocol Protocol() const noexcept { return m_protocol; }
	[[nodiscard]] EPortSource Source() const noexcept { return m_source; }
	[[nodiscard]] const auto& SourceDescription() const noexcept { return m_sourceDescription; }
	[[nodiscard]] const auto& Label() const noexcept { return m_label; }
	[[nodiscard]] const auto& ProcessDescription() const noexcept { return m_processDescription; }
	[[nodiscard]] bool Closeable() const noexcept { return m_closeable; }
	[[nodiscard]] EPortForwardingState State() const noexcept { return m_state; }
	[[nodiscard]] const auto& Error() const noexcept { return m_error; }

private:
	friend class PortForwardingService;
	explicit PortSnapshot(const DiscoverPortRequest& request);
	void BeginForwarding() noexcept;
	void PublishTunnel(std::string tunnelId, std::string address, std::optional<std::uint16_t> port) noexcept;
	void RecordFailure(PortForwardingError error) noexcept;
	void BeginStop() noexcept { m_state = EPortForwardingState::Stopping; }
	void FinishStop() noexcept { m_state = EPortForwardingState::Stopped; }

	std::string m_portId;
	PortOwner m_owner;
	PortEndpoint m_remoteEndpoint;
	std::optional<std::string> m_localAddress;
	std::optional<std::uint16_t> m_localPort;
	std::optional<std::string> m_tunnelId;
	EPortPrivacy m_privacy = EPortPrivacy::Private;
	EPortProtocol m_protocol = EPortProtocol::Auto;
	EPortSource m_source = EPortSource::Provider;
	std::string m_sourceDescription;
	std::optional<std::string> m_label;
	std::optional<std::string> m_processDescription;
	bool m_closeable = true;
	EPortForwardingState m_state = EPortForwardingState::Discovered;
	std::optional<PortForwardingError> m_error;
};

//! Ordered by stable port ID. A nonzero drop count tells listeners to resnapshot.
class PortForwardingServiceSnapshot final {
public:
	PortForwardingServiceSnapshot(std::uint64_t revision = 0, bool stopped = false,
		std::uint64_t droppedNotificationCount = 0, std::vector<PortSnapshot> ports = {})
		: m_revision(revision), m_stopped(stopped), m_droppedNotificationCount(droppedNotificationCount),
		  m_ports(std::move(ports)) {}

	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] bool Stopped() const noexcept { return m_stopped; }
	[[nodiscard]] std::uint64_t DroppedNotificationCount() const noexcept { return m_droppedNotificationCount; }
	[[nodiscard]] const std::vector<PortSnapshot>& Ports() const noexcept { return m_ports; }
	[[nodiscard]] std::vector<PortSnapshot> TakePorts() && noexcept { return std::move(m_ports); }

private:
	std::uint64_t m_revision;
	bool m_stopped;
	std::uint64_t m_droppedNotificationCount;
	std::vector<PortSnapshot> m_ports;
};

enum class EPortChangeKind : std::uint8_t {
	Discovered,
	ForwardingStarted,
	Forwarded,
	ForwardingFailed,
	Stopping,
	Stopped,
	OwnerDisposed,
};

class PortForwardingServiceChange final {
public:
	PortForwardingServiceChange(std::uint64_t revision = 0, EPortChangeKind kind = EPortChangeKind::Discovered,
		std::optional<std::string> portId = {}, EPortForwardingState state = EPortForwardingState::Discovered)
		: m_revision(revision), m_kind(kind), m_portId(std::move(portId)), m_state(state) {}

	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] EPortChangeKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] const std::optional<std::string>& PortId() const noexcept { return m_portId; }
	[[nodiscard]] EPortForwardingState State() const noexcept { return m_state; }

private:
	std::uint64_t m_revision;
	EPortChangeKind m_kind;
	std::optional<std::string> m_portId;
	EPortForwardingState m_state;
};

//! The handle may outlive the service. Disconnecting does not wait for delivery.
//! Queued changes skip released listeners unless delivery has already acquired them.
class IPortForwardingSubscription {
public:
	virtual ~IPortForwardingSubscription() = default;
};
using PortForwardingSubscription = std::unique_ptr<IPortForwardingSubscription>;
using PortForwardingListener = std::function<void(const PortForwardingServiceChange&)>;

struct PortForwardingServiceLimits final {
	const std::size_t maximumOwners{ 128 };
	const std::size_t maximumPorts{ 256 };
	const std::size_t maximumPayloadBytes{ 64U << 10 };
	const std::size_t maximumSubscriptions{ 256 };
	const std::size_t maximumRememberedOperations{ 512 };
	const std::size_t maximumPendingNotifications{ 512 };
	//! Testable monotonic fence. The production default never wraps.
	const std::uint64_t maximumRevision{ (std::numeric_limits<std::uint64_t>::max)() };
};

/*! 
	@brief Thread-safe pure PORTS model with explicit backend-completion transitions.

	No networking, process launch, retry, or detached work occurs here. A host adapter may call StartForwarding,
	then one completion method after its backend has reached a result. Exact successful operation replay is fenced
	by a bounded operation journal. Listener invocation happens after releasing the model lock and listener faults
	are contained.
*/
class PortForwardingService final {
public:
	explicit PortForwardingService(PortForwardingServiceLimits limits = {});
	~PortForwardingService();

	PortForwardingService(const PortForwardingService&) = delete;
	PortForwardingService& operator=(const PortForwardingService&) = delete;

	[[nodiscard]] PortOperationResult Discover(const DiscoverPortRequest& request);
	[[nodiscard]] PortOperationResult StartForwarding(const PortMutationRequest& request);
	[[nodiscard]] PortOperationResult CompleteForwarding(const CompletePortForwardingRequest& request);
	[[nodiscard]] PortOperationResult FailForwarding(const FailPortForwardingRequest& request);
	[[nodiscard]] PortOperationResult RequestStop(const PortMutationRequest& request);
	[[nodiscard]] PortOperationResult CompleteStop(const PortMutationRequest& request);
	[[nodiscard]] PortOperationResult DisposeOwner(const DisposePortOwnerRequest& request);
	//! External callers wait for active listener callbacks; a reentrant listener Stop returns deferred.
	//! A listener borrows this service and must not destroy it from inside the callback.
	[[nodiscard]] PortOperationResult Stop() noexcept;

	[[nodiscard]] PortForwardingServiceSnapshot Snapshot() const;
	//! Keep the returned connection while listening. A null handle indicates refusal.
	[[nodiscard]] PortForwardingSubscription Observe(PortForwardingListener listener);

	[[nodiscard]] static bool IsValidStableId(std::string_view value) noexcept;
	[[nodiscard]] static bool IsValidOperationId(std::string_view value) noexcept;

private:
	class Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace workbench::ports
