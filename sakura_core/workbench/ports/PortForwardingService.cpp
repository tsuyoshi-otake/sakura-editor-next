/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "workbench/ports/PortForwardingService.h"
#include "platform/foundation/ListenerRegistry.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>

namespace workbench::ports {
namespace {

using PortListenerRegistry = platform::foundation::ListenerRegistry<
	std::uint64_t, PortForwardingListener, IPortForwardingSubscription>;

constexpr std::size_t kMaximumStableIdBytes = 160;
constexpr std::size_t kMaximumHostBytes = 255;
constexpr std::size_t kMaximumLabelBytes = 512;
constexpr std::size_t kMaximumSourceDescriptionBytes = 512;
constexpr std::size_t kMaximumProcessDescriptionBytes = 1'024;
constexpr std::size_t kMaximumLocalAddressBytes = 2'048;
constexpr std::size_t kMaximumErrorBytes = 1'024;

bool IsValidUtf8(const std::string_view value, const bool permitControls) noexcept
{
	for (std::size_t index = 0; index < value.size();) {
		const auto first = static_cast<unsigned char>(value[index]);
		if (first < 0x80) {
			if ((!permitControls && (first < 0x20 || first == 0x7f)) || first == 0) return false;
			++index;
			continue;
		}
		std::size_t continuationCount{};
		std::uint32_t codePoint{};
		if (first >= 0xc2 && first <= 0xdf) { continuationCount = 1; codePoint = first & 0x1f; }
		else if (first >= 0xe0 && first <= 0xef) { continuationCount = 2; codePoint = first & 0x0f; }
		else if (first >= 0xf0 && first <= 0xf4) { continuationCount = 3; codePoint = first & 0x07; }
		else return false;
		if (index + continuationCount >= value.size()) return false;
		for (std::size_t continuation = 1; continuation <= continuationCount; ++continuation) {
			const auto next = static_cast<unsigned char>(value[index + continuation]);
			if ((next & 0xc0) != 0x80) return false;
			codePoint = (codePoint << 6) | (next & 0x3f);
		}
		const auto minimum = continuationCount == 1 ? 0x80U : continuationCount == 2 ? 0x800U : 0x10000U;
		if (codePoint < minimum || codePoint > 0x10ffff || (codePoint >= 0xd800 && codePoint <= 0xdfff)) return false;
		if (!permitControls && (codePoint >= 0x80 && codePoint <= 0x9f)) return false;
		index += continuationCount + 1;
	}
	return true;
}

bool IsValidBoundedText(const std::string_view value, const std::size_t maximumBytes, const bool permitControls = false) noexcept
{
	return value.size() <= maximumBytes && IsValidUtf8(value, permitControls);
}

bool IsValidPrivacy(const EPortPrivacy value) noexcept
{
	return value == EPortPrivacy::Private || value == EPortPrivacy::Public || value == EPortPrivacy::ConstantPrivate;
}

bool IsValidProtocol(const EPortProtocol value) noexcept
{
	return value == EPortProtocol::Auto || value == EPortProtocol::Http || value == EPortProtocol::Https || value == EPortProtocol::Tcp;
}

bool IsValidSource(const EPortSource value) noexcept
{
	return value == EPortSource::User || value == EPortSource::Provider || value == EPortSource::AutoForward || value == EPortSource::Environment;
}

void AppendToken(std::string& target, const std::string_view value)
{
	target.append(std::to_string(value.size()));
	target.push_back(':');
	target.append(value);
	target.push_back(';');
}

void AppendNumber(std::string& target, const std::uint64_t value)
{
	AppendToken(target, std::to_string(value));
}

void AppendOperation(std::string& target, const PortOperation& operation)
{
	AppendToken(target, operation.operationId);
	AppendToken(target, operation.expectedRevision ? std::to_string(*operation.expectedRevision) : "-");
}

void AppendOwner(std::string& target, const PortOwner& owner)
{
	AppendToken(target, owner.Id());
	AppendNumber(target, owner.Generation());
}

void AppendEndpoint(std::string& target, const PortEndpoint& endpoint)
{
	AppendToken(target, endpoint.Host());
	AppendNumber(target, endpoint.Port());
}

void AppendMutation(std::string& target, const PortMutationRequest& request)
{
	AppendOperation(target, request.operation);
	AppendOwner(target, request.owner);
	AppendToken(target, request.portId);
}

std::string DiscoverFingerprint(const DiscoverPortRequest& request)
{
	std::string result("discover;");
	AppendOperation(result, request.operation);
	AppendOwner(result, request.owner);
	AppendToken(result, request.portId);
	AppendEndpoint(result, request.remoteEndpoint);
	AppendNumber(result, static_cast<std::uint64_t>(request.privacy));
	AppendNumber(result, static_cast<std::uint64_t>(request.protocol));
	AppendNumber(result, static_cast<std::uint64_t>(request.source));
	AppendToken(result, request.sourceDescription);
	AppendToken(result, request.label.value_or(""));
	AppendToken(result, request.processDescription.value_or(""));
	AppendNumber(result, request.closeable ? 1U : 0U);
	return result;
}

std::string MutationFingerprint(const std::string_view verb, const PortMutationRequest& request)
{
	std::string result(verb);
	result.push_back(';');
	AppendMutation(result, request);
	return result;
}

} // namespace

class PortForwardingService::Impl final {
	friend class PortForwardingService;

	class OwnerGeneration final {
	public:
		explicit OwnerGeneration(std::uint64_t generation) noexcept : m_generation(generation) {}
		[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
		[[nodiscard]] bool Disposed() const noexcept { return m_disposed; }
		void Retire() noexcept { m_disposed = true; }
	private:
		const std::uint64_t m_generation;
		bool m_disposed = false;
	};

	struct CompletedOperation final {
		CompletedOperation(std::string value, PortOperationResult receipt)
			: fingerprint(std::move(value)), result(receipt) {}
		const std::string fingerprint;
		const PortOperationResult result;
	};

	class PendingNotification final {
	public:
		PendingNotification(PortForwardingServiceChange change, PortListenerRegistry& registry)
			: m_change(std::move(change))
		{
			registry.Collect(m_subscriberIds);
		}
		[[nodiscard]] const auto& Change() const noexcept { return m_change; }
		[[nodiscard]] const auto& Recipients() const noexcept { return m_subscriberIds; }
	private:
		PortForwardingServiceChange m_change;
		std::vector<std::uint64_t> m_subscriberIds;
	};

	std::mutex mutex;
	const PortForwardingServiceLimits limits;
	std::map<std::string, PortSnapshot, std::less<>> ports;
	//! Tombstones retain the newest generation even after disposal, fencing late producer messages.
	std::map<std::string, OwnerGeneration, std::less<>> owners;
	std::map<std::string, CompletedOperation, std::less<>> completedOperations;
	std::deque<std::string> completedOperationOrder;
	const std::shared_ptr<PortListenerRegistry> subscriptions = std::make_shared<PortListenerRegistry>();
	std::deque<PendingNotification> pendingNotifications;
	std::uint64_t revision{ 1 };
	std::uint64_t droppedNotificationCount{};
	std::uint64_t nextSubscriptionId{ 1 };
	bool drainingNotifications{};
	std::thread::id notificationDispatchThreadId;
	std::condition_variable notificationDrained;
	bool stopped{};

public:
	explicit Impl(const PortForwardingServiceLimits& requested)
		: limits{
			std::max<std::size_t>(1, requested.maximumOwners),
			std::max<std::size_t>(1, requested.maximumPorts),
			std::max<std::size_t>(1, requested.maximumPayloadBytes),
			std::max<std::size_t>(1, requested.maximumSubscriptions),
			std::max<std::size_t>(1, requested.maximumRememberedOperations),
			std::max<std::size_t>(1, requested.maximumPendingNotifications),
			std::max<std::uint64_t>(1, requested.maximumRevision) } {}

private:
	[[nodiscard]] PortOperationResult Current(const EPortOperationStatus status, const EPortOperationReason reason) const noexcept
	{
		return { status, reason, revision };
	}

	[[nodiscard]] bool CanAdvanceLocked() const noexcept { return revision < limits.maximumRevision; }

	void RememberLocked(std::string operationId, std::string fingerprint, const PortOperationResult& result)
	{
		// Allocate the journal node before the append. If either allocation
		// fails, neither the replay window nor the model has advanced.
		decltype(completedOperations) staged;
		staged.try_emplace(operationId, std::move(fingerprint), result);
		completedOperationOrder.push_back(std::move(operationId));
		completedOperations.merge(staged);
		if (completedOperations.size() > limits.maximumRememberedOperations) {
			completedOperations.erase(completedOperationOrder.front());
			completedOperationOrder.pop_front();
		}
	}

	[[nodiscard]] std::optional<PortOperationResult> ReplayOrConflictLocked(const PortOperation& operation,
		const std::string& fingerprint) const
	{
		const auto found = completedOperations.find(operation.operationId);
		if (found == completedOperations.end()) return std::nullopt;
		if (found->second.fingerprint != fingerprint) return Current(EPortOperationStatus::Conflict, EPortOperationReason::OperationIdConflict);
		const auto& receipt = found->second.result;
		return PortOperationResult{ EPortOperationStatus::Replayed, receipt.Reason(), receipt.Revision() };
	}

	static void SaturatingIncrement(std::uint64_t& value) noexcept
	{
		if (value != std::numeric_limits<std::uint64_t>::max()) ++value;
	}

	[[nodiscard]] bool QueueNotificationLocked(const EPortChangeKind kind, std::optional<std::string_view> portId,
		const EPortForwardingState state) noexcept
	{
		// Delivery is advisory. Even copying the port ID can fail, so keep all
		// allocations inside this boundary after the authoritative commit.
		if (pendingNotifications.size() >= limits.maximumPendingNotifications ||
			!platform::foundation::CallbackBoundary::Try([&] {
				PortForwardingServiceChange change{ revision, kind,
					portId ? std::optional<std::string>(*portId) : std::nullopt, state };
				pendingNotifications.emplace_back(std::move(change), *subscriptions);
			})) {
			SaturatingIncrement(droppedNotificationCount);
			return false;
		}
		if (drainingNotifications) return false;
		drainingNotifications = true;
		return true;
	}

	[[nodiscard]] bool WaitForNotificationDrain() noexcept
	{
		std::unique_lock lock(mutex);
		if (drainingNotifications && notificationDispatchThreadId == std::this_thread::get_id()) return true;
		try {
			notificationDrained.wait(lock, [this]() noexcept { return !drainingNotifications; });
		} catch (const std::system_error&) {
			// The active dispatcher still owns finalization. Stop reports
			// deferred completion if the wait primitive failed before drain.
			return drainingNotifications;
		}
		return false;
	}

	void DrainNotifications() noexcept
	{
		{
			std::lock_guard lock(mutex);
			if (!drainingNotifications || notificationDispatchThreadId != std::thread::id{}) return;
			notificationDispatchThreadId = std::this_thread::get_id();
		}
		for (;;) {
			std::optional<PendingNotification> pending;
			{
				std::lock_guard lock(mutex);
				if (pendingNotifications.empty()) {
					drainingNotifications = false;
					notificationDispatchThreadId = {};
					notificationDrained.notify_all();
					return;
				}
				pending.emplace(std::move(pendingNotifications.front()));
				pendingNotifications.pop_front();
			}
			for (const auto id : pending->Recipients()) {
				std::shared_ptr<const PortForwardingListener> target;
				{
					std::lock_guard lock(mutex);
					if (stopped) break;
					target = subscriptions->Acquire(id);
				}
				if (!target) continue;
				// A callback's copy constructor can reenter the model or throw too.
				(void)platform::foundation::CallbackBoundary::Try([&] {
					auto listener = *target;
					listener(pending->Change());
				});
			}
		}
	}

	template<class Apply>
	[[nodiscard]] PortOperationResult CommitLocked(const PortOperation& operation, std::string fingerprint,
		EPortChangeKind kind, std::optional<std::string_view> portId, EPortForwardingState state,
		bool& shouldDrain, Apply&& publish)
	{
		static_assert(std::is_nothrow_invocable_v<Apply>);
		if (!CanAdvanceLocked()) return Current(EPortOperationStatus::RevisionExhausted, EPortOperationReason::None);
		const PortOperationResult result{ EPortOperationStatus::Succeeded, EPortOperationReason::None, revision + 1 };
		RememberLocked(operation.operationId, std::move(fingerprint), result);
		// From this point onward, publication cannot fail. Readers and listeners
		// observe the same generation, revision, and operation receipt.
		publish();
		++revision;
		shouldDrain = QueueNotificationLocked(kind, portId, state);
		return result;
	}

	[[nodiscard]] PortOperationResult CheckOperationLocked(const PortOperation& operation, const std::string& fingerprint) const
	{
		if (!PortForwardingService::IsValidOperationId(operation.operationId)) return Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidOperationId);
		if (const auto replay = ReplayOrConflictLocked(operation, fingerprint)) return *replay;
		if (operation.expectedRevision && *operation.expectedRevision != revision) return Current(EPortOperationStatus::StaleRevision, EPortOperationReason::ExpectedRevisionMismatch);
		return {};
	}

	[[nodiscard]] static bool IsFinished(const PortOperationResult& result) noexcept
	{
		return result.Status() != EPortOperationStatus::Rejected || result.Reason() != EPortOperationReason::None;
	}

	[[nodiscard]] PortOperationResult CheckOwnerForDiscoverLocked(const PortOwner& owner) const
	{
		if (!owner.IsValid()) return Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidOwner);
		const auto found = owners.find(owner.Id());
		if (found == owners.end()) return {};
		if (owner.Generation() < found->second.Generation()) return Current(EPortOperationStatus::Conflict, EPortOperationReason::OwnerGenerationConflict);
		if (owner.Generation() == found->second.Generation() && found->second.Disposed()) return Current(EPortOperationStatus::Conflict, EPortOperationReason::OwnerDisposed);
		return {};
	}

	[[nodiscard]] PortOperationResult CheckPortOwnerLocked(const PortSnapshot& port, const PortOwner& owner) const
	{
		if (!owner.IsValid()) return Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidOwner);
		if (port.Owner() == owner) return {};
		if (port.Owner().Id() == owner.Id()) return Current(EPortOperationStatus::Conflict, EPortOperationReason::OwnerGenerationConflict);
		return Current(EPortOperationStatus::Conflict, EPortOperationReason::PortOwnerConflict);
	}

};

bool PortOwner::IsValid() const noexcept
{
	return m_generation != 0 && PortForwardingService::IsValidStableId(m_id);
}

bool PortEndpoint::IsValid() const noexcept
{
	return m_port != 0 && !m_host.empty() && IsValidBoundedText(m_host, kMaximumHostBytes);
}

PortSnapshot::PortSnapshot(const DiscoverPortRequest& request)
	: m_portId(request.portId), m_owner(request.owner), m_remoteEndpoint(request.remoteEndpoint),
	  m_privacy(request.privacy), m_protocol(request.protocol), m_source(request.source),
	  m_sourceDescription(request.sourceDescription), m_label(request.label),
	  m_processDescription(request.processDescription), m_closeable(request.closeable) {}

void PortSnapshot::BeginForwarding() noexcept
{
	m_error.reset();
	m_localAddress.reset();
	m_localPort.reset();
	m_tunnelId.reset();
	m_state = EPortForwardingState::Forwarding;
}

void PortSnapshot::PublishTunnel(std::string tunnelId, std::string address, std::optional<std::uint16_t> port) noexcept
{
	m_tunnelId = std::move(tunnelId);
	m_localAddress = std::move(address);
	m_localPort = port;
	m_state = EPortForwardingState::Forwarded;
}

void PortSnapshot::RecordFailure(PortForwardingError error) noexcept
{
	m_error = std::move(error);
	m_state = EPortForwardingState::Failed;
}

PortForwardingService::PortForwardingService(PortForwardingServiceLimits limits)
	: m_impl(std::make_unique<Impl>(limits))
{
}

PortForwardingService::~PortForwardingService()
{
	(void)Stop();
}

PortOperationResult PortForwardingService::Discover(const DiscoverPortRequest& request)
{
	auto fingerprint = DiscoverFingerprint(request);
	bool shouldDrain{};
	PortOperationResult result;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped) return m_impl->Current(EPortOperationStatus::Stopped, EPortOperationReason::None);
		result = m_impl->CheckOperationLocked(request.operation, fingerprint);
		if (Impl::IsFinished(result)) return result;
		if (const auto owner = m_impl->CheckOwnerForDiscoverLocked(request.owner); Impl::IsFinished(owner)) return owner;
		if (!IsValidStableId(request.portId)) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidPortId);
		if (!request.remoteEndpoint.IsValid()) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidEndpoint);
		if (!IsValidPrivacy(request.privacy)) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidPrivacy);
		if (!IsValidProtocol(request.protocol)) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidProtocol);
		if (!IsValidSource(request.source)) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidSource);
		if (request.sourceDescription.empty()
			|| !IsValidBoundedText(request.sourceDescription, kMaximumSourceDescriptionBytes)) {
			return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidSourceDescription);
		}
		if (request.label && (!IsValidBoundedText(*request.label, kMaximumLabelBytes) || request.label->empty())) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidLabel);
		if (request.processDescription && (request.processDescription->empty()
			|| !IsValidBoundedText(*request.processDescription, kMaximumProcessDescriptionBytes))) {
			return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidProcessDescription);
		}
		const auto payloadBytes = request.portId.size() + request.owner.Id().size() + request.remoteEndpoint.Host().size()
			+ request.sourceDescription.size() + request.label.value_or("").size()
			+ request.processDescription.value_or("").size();
		if (payloadBytes > m_impl->limits.maximumPayloadBytes) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::PayloadLimitExceeded);
		if (const auto existing = m_impl->ports.find(request.portId); existing != m_impl->ports.end()
			&& (existing->second.Owner().Id() != request.owner.Id() || existing->second.Owner().Generation() >= request.owner.Generation())) {
			return m_impl->Current(EPortOperationStatus::Conflict, EPortOperationReason::PortAlreadyExists);
		}
		const auto ownerRecord = m_impl->owners.find(request.owner.Id());
		if (ownerRecord == m_impl->owners.end() && m_impl->owners.size() >= m_impl->limits.maximumOwners) {
			return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::OwnerLimitExceeded);
		}
		const bool replacesOlderOwner = ownerRecord != m_impl->owners.end() && request.owner.Generation() > ownerRecord->second.Generation();
		// Most discoveries append to the current owner. Only scan the port
		// table for a replacement at capacity.
		if (m_impl->ports.size() >= m_impl->limits.maximumPorts &&
			(!replacesOlderOwner || std::none_of(m_impl->ports.begin(), m_impl->ports.end(), [&](const auto& entry) {
				return entry.second.Owner().Id() == request.owner.Id();
			}))) {
			return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::PortLimitExceeded);
		}
		if (!m_impl->CanAdvanceLocked()) return m_impl->Current(EPortOperationStatus::RevisionExhausted, EPortOperationReason::None);
		// Allocate both nodes before evicting any part of the old generation.
		decltype(m_impl->ports) added;
		added.emplace(request.portId, PortSnapshot(request));
		decltype(m_impl->owners) registration;
		if (ownerRecord == m_impl->owners.end() || replacesOlderOwner) {
			registration.try_emplace(request.owner.Id(), request.owner.Generation());
		}
		result = m_impl->CommitLocked(request.operation, std::move(fingerprint), EPortChangeKind::Discovered, request.portId,
			EPortForwardingState::Discovered, shouldDrain, [&]() noexcept {
				if (replacesOlderOwner) {
					for (auto port = m_impl->ports.begin(); port != m_impl->ports.end();) {
						if (port->second.Owner().Id() == request.owner.Id()) port = m_impl->ports.erase(port);
						else ++port;
					}
					m_impl->owners.erase(ownerRecord);
				}
				m_impl->owners.merge(registration);
				m_impl->ports.merge(added);
			});
	}
	if (shouldDrain) m_impl->DrainNotifications();
	return result;
}

PortOperationResult PortForwardingService::StartForwarding(const PortMutationRequest& request)
{
	auto fingerprint = MutationFingerprint("start", request);
	bool shouldDrain{};
	PortOperationResult result;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped) return m_impl->Current(EPortOperationStatus::Stopped, EPortOperationReason::None);
		result = m_impl->CheckOperationLocked(request.operation, fingerprint);
		if (Impl::IsFinished(result)) return result;
		if (!request.owner.IsValid()) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidOwner);
		if (!IsValidStableId(request.portId)) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidPortId);
		const auto found = m_impl->ports.find(request.portId);
		if (found == m_impl->ports.end()) return m_impl->Current(EPortOperationStatus::NotApplicable, EPortOperationReason::PortNotFound);
		if (const auto owner = m_impl->CheckPortOwnerLocked(found->second, request.owner); Impl::IsFinished(owner)) return owner;
		if (found->second.State() != EPortForwardingState::Discovered && found->second.State() != EPortForwardingState::Stopped && found->second.State() != EPortForwardingState::Failed) {
			return m_impl->Current(EPortOperationStatus::NotApplicable, EPortOperationReason::InvalidTransition);
		}
		if (!m_impl->CanAdvanceLocked()) return m_impl->Current(EPortOperationStatus::RevisionExhausted, EPortOperationReason::None);
		result = m_impl->CommitLocked(request.operation, std::move(fingerprint), EPortChangeKind::ForwardingStarted,
			request.portId, EPortForwardingState::Forwarding, shouldDrain, [&]() noexcept { found->second.BeginForwarding(); });
	}
	if (shouldDrain) m_impl->DrainNotifications();
	return result;
}

PortOperationResult PortForwardingService::CompleteForwarding(const CompletePortForwardingRequest& request)
{
	std::string fingerprint("complete-forward;");
	AppendMutation(fingerprint, request.mutation);
	AppendToken(fingerprint, request.tunnelId);
	AppendToken(fingerprint, request.localAddress);
	AppendToken(fingerprint, request.localPort ? std::to_string(*request.localPort) : "-");
	bool shouldDrain{};
	PortOperationResult result;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped) return m_impl->Current(EPortOperationStatus::Stopped, EPortOperationReason::None);
		result = m_impl->CheckOperationLocked(request.mutation.operation, fingerprint);
		if (Impl::IsFinished(result)) return result;
		if (!request.mutation.owner.IsValid()) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidOwner);
		if (!IsValidStableId(request.mutation.portId)) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidPortId);
		if (!IsValidStableId(request.tunnelId)) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidTunnelId);
		if (request.localAddress.empty() || !IsValidBoundedText(request.localAddress, kMaximumLocalAddressBytes)
			|| (request.localPort && *request.localPort == 0)) {
			return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidLocalAddress);
		}
		if (request.tunnelId.size() + request.localAddress.size() > m_impl->limits.maximumPayloadBytes) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::PayloadLimitExceeded);
		const auto found = m_impl->ports.find(request.mutation.portId);
		if (found == m_impl->ports.end()) return m_impl->Current(EPortOperationStatus::NotApplicable, EPortOperationReason::PortNotFound);
		if (const auto owner = m_impl->CheckPortOwnerLocked(found->second, request.mutation.owner); Impl::IsFinished(owner)) return owner;
		if (found->second.State() != EPortForwardingState::Forwarding) return m_impl->Current(EPortOperationStatus::NotApplicable, EPortOperationReason::InvalidTransition);
		if (!m_impl->CanAdvanceLocked()) return m_impl->Current(EPortOperationStatus::RevisionExhausted, EPortOperationReason::None);
		auto tunnel = request.tunnelId;
		auto address = request.localAddress;
		result = m_impl->CommitLocked(request.mutation.operation, std::move(fingerprint), EPortChangeKind::Forwarded,
			request.mutation.portId, EPortForwardingState::Forwarded, shouldDrain, [&]() noexcept {
				found->second.PublishTunnel(std::move(tunnel), std::move(address), request.localPort);
			});
	}
	if (shouldDrain) m_impl->DrainNotifications();
	return result;
}

PortOperationResult PortForwardingService::FailForwarding(const FailPortForwardingRequest& request)
{
	std::string fingerprint("fail-forward;");
	AppendMutation(fingerprint, request.mutation);
	AppendNumber(fingerprint, request.error.Code());
	AppendToken(fingerprint, request.error.Message());
	bool shouldDrain{};
	PortOperationResult result;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped) return m_impl->Current(EPortOperationStatus::Stopped, EPortOperationReason::None);
		result = m_impl->CheckOperationLocked(request.mutation.operation, fingerprint);
		if (Impl::IsFinished(result)) return result;
		if (!request.mutation.owner.IsValid()) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidOwner);
		if (!IsValidStableId(request.mutation.portId)) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidPortId);
		if (request.error.Code() == 0 || request.error.Message().empty() || !IsValidBoundedText(request.error.Message(), kMaximumErrorBytes)) {
			return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidError);
		}
		const auto found = m_impl->ports.find(request.mutation.portId);
		if (found == m_impl->ports.end()) return m_impl->Current(EPortOperationStatus::NotApplicable, EPortOperationReason::PortNotFound);
		if (const auto owner = m_impl->CheckPortOwnerLocked(found->second, request.mutation.owner); Impl::IsFinished(owner)) return owner;
		if (found->second.State() != EPortForwardingState::Forwarding) return m_impl->Current(EPortOperationStatus::NotApplicable, EPortOperationReason::InvalidTransition);
		if (!m_impl->CanAdvanceLocked()) return m_impl->Current(EPortOperationStatus::RevisionExhausted, EPortOperationReason::None);
		auto failure = request.error;
		result = m_impl->CommitLocked(request.mutation.operation, std::move(fingerprint), EPortChangeKind::ForwardingFailed,
			request.mutation.portId, EPortForwardingState::Failed, shouldDrain, [&]() noexcept {
				found->second.RecordFailure(std::move(failure));
			});
	}
	if (shouldDrain) m_impl->DrainNotifications();
	return result;
}

PortOperationResult PortForwardingService::RequestStop(const PortMutationRequest& request)
{
	auto fingerprint = MutationFingerprint("request-stop", request);
	bool shouldDrain{};
	PortOperationResult result;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped) return m_impl->Current(EPortOperationStatus::Stopped, EPortOperationReason::None);
		result = m_impl->CheckOperationLocked(request.operation, fingerprint);
		if (Impl::IsFinished(result)) return result;
		if (!request.owner.IsValid()) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidOwner);
		if (!IsValidStableId(request.portId)) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidPortId);
		const auto found = m_impl->ports.find(request.portId);
		if (found == m_impl->ports.end()) return m_impl->Current(EPortOperationStatus::NotApplicable, EPortOperationReason::PortNotFound);
		if (const auto owner = m_impl->CheckPortOwnerLocked(found->second, request.owner); Impl::IsFinished(owner)) return owner;
		if (found->second.State() == EPortForwardingState::Discovered || found->second.State() == EPortForwardingState::Failed) {
			if (!m_impl->CanAdvanceLocked()) return m_impl->Current(EPortOperationStatus::RevisionExhausted, EPortOperationReason::None);
			result = m_impl->CommitLocked(request.operation, std::move(fingerprint), EPortChangeKind::Stopped, request.portId,
				EPortForwardingState::Stopped, shouldDrain, [&]() noexcept { found->second.FinishStop(); });
		} else if (found->second.State() == EPortForwardingState::Forwarding || found->second.State() == EPortForwardingState::Forwarded) {
			if (!m_impl->CanAdvanceLocked()) return m_impl->Current(EPortOperationStatus::RevisionExhausted, EPortOperationReason::None);
			result = m_impl->CommitLocked(request.operation, std::move(fingerprint), EPortChangeKind::Stopping, request.portId,
				EPortForwardingState::Stopping, shouldDrain, [&]() noexcept { found->second.BeginStop(); });
		} else {
			return m_impl->Current(EPortOperationStatus::NotApplicable, EPortOperationReason::InvalidTransition);
		}
	}
	if (shouldDrain) m_impl->DrainNotifications();
	return result;
}

PortOperationResult PortForwardingService::CompleteStop(const PortMutationRequest& request)
{
	auto fingerprint = MutationFingerprint("complete-stop", request);
	bool shouldDrain{};
	PortOperationResult result;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped) return m_impl->Current(EPortOperationStatus::Stopped, EPortOperationReason::None);
		result = m_impl->CheckOperationLocked(request.operation, fingerprint);
		if (Impl::IsFinished(result)) return result;
		if (!request.owner.IsValid()) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidOwner);
		if (!IsValidStableId(request.portId)) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidPortId);
		const auto found = m_impl->ports.find(request.portId);
		if (found == m_impl->ports.end()) return m_impl->Current(EPortOperationStatus::NotApplicable, EPortOperationReason::PortNotFound);
		if (const auto owner = m_impl->CheckPortOwnerLocked(found->second, request.owner); Impl::IsFinished(owner)) return owner;
		if (found->second.State() != EPortForwardingState::Stopping) return m_impl->Current(EPortOperationStatus::NotApplicable, EPortOperationReason::InvalidTransition);
		if (!m_impl->CanAdvanceLocked()) return m_impl->Current(EPortOperationStatus::RevisionExhausted, EPortOperationReason::None);
		result = m_impl->CommitLocked(request.operation, std::move(fingerprint), EPortChangeKind::Stopped, request.portId,
			EPortForwardingState::Stopped, shouldDrain, [&]() noexcept { found->second.FinishStop(); });
	}
	if (shouldDrain) m_impl->DrainNotifications();
	return result;
}

PortOperationResult PortForwardingService::DisposeOwner(const DisposePortOwnerRequest& request)
{
	std::string fingerprint("dispose-owner;");
	AppendOperation(fingerprint, request.operation);
	AppendOwner(fingerprint, request.owner);
	bool shouldDrain{};
	PortOperationResult result;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped) return m_impl->Current(EPortOperationStatus::Stopped, EPortOperationReason::None);
		result = m_impl->CheckOperationLocked(request.operation, fingerprint);
		if (Impl::IsFinished(result)) return result;
		if (!request.owner.IsValid()) return m_impl->Current(EPortOperationStatus::Rejected, EPortOperationReason::InvalidOwner);
		const auto owner = m_impl->owners.find(request.owner.Id());
		if (owner == m_impl->owners.end() || owner->second.Generation() != request.owner.Generation() || owner->second.Disposed()) {
			return m_impl->Current(EPortOperationStatus::NotApplicable, EPortOperationReason::OwnerDisposed);
		}
		if (!m_impl->CanAdvanceLocked()) return m_impl->Current(EPortOperationStatus::RevisionExhausted, EPortOperationReason::None);
		result = m_impl->CommitLocked(request.operation, std::move(fingerprint), EPortChangeKind::OwnerDisposed, std::nullopt,
			EPortForwardingState::Stopped, shouldDrain, [&]() noexcept {
				for (auto port = m_impl->ports.begin(); port != m_impl->ports.end();) {
					if (port->second.Owner() == request.owner) port = m_impl->ports.erase(port);
					else ++port;
				}
				owner->second.Retire();
			});
	}
	if (shouldDrain) m_impl->DrainNotifications();
	return result;
}

PortOperationResult PortForwardingService::Stop() noexcept
{
	PortOperationResult result;
	{
		std::lock_guard lock(m_impl->mutex);
		if (m_impl->stopped) {
			result = m_impl->Current(EPortOperationStatus::Succeeded, EPortOperationReason::None);
		} else {
			m_impl->ports.clear();
			m_impl->owners.clear();
			m_impl->completedOperations.clear();
			m_impl->completedOperationOrder.clear();
			m_impl->pendingNotifications.clear();
			m_impl->stopped = true;
			if (m_impl->CanAdvanceLocked()) ++m_impl->revision;
			result = m_impl->Current(EPortOperationStatus::Succeeded, EPortOperationReason::None);
		}
	}
	// Stopped blocks admission and acquisition. Release captures without the model lock.
	m_impl->subscriptions->Clear();
	return { result.Status(), result.Reason(), result.Revision(), m_impl->WaitForNotificationDrain() };
}

PortForwardingServiceSnapshot PortForwardingService::Snapshot() const
{
	std::lock_guard lock(m_impl->mutex);
	std::vector<PortSnapshot> ports;
	ports.reserve(m_impl->ports.size());
	for (const auto& entry : m_impl->ports) ports.push_back(entry.second);
	return { m_impl->revision, m_impl->stopped, m_impl->droppedNotificationCount, std::move(ports) };
}

PortForwardingSubscription PortForwardingService::Observe(PortForwardingListener listener)
{
	if (!listener) return {};
	const auto target = std::make_shared<const PortForwardingListener>(std::move(listener));
	std::lock_guard lock(m_impl->mutex);
	if (m_impl->stopped || m_impl->nextSubscriptionId == 0) return {};
	auto connection = PortListenerRegistry::AttachPrepared(
		m_impl->subscriptions, m_impl->nextSubscriptionId, target, m_impl->limits.maximumSubscriptions);
	if (connection) ++m_impl->nextSubscriptionId;
	return connection;
}

bool PortForwardingService::IsValidStableId(const std::string_view value) noexcept
{
	return !value.empty() && IsValidBoundedText(value, kMaximumStableIdBytes);
}

bool PortForwardingService::IsValidOperationId(const std::string_view value) noexcept
{
	return IsValidStableId(value);
}

} // namespace workbench::ports
