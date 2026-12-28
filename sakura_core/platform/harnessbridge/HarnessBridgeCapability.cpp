/*! @file */
#include <sakura/harnessbridge/HarnessBridgeCapability.h>

#include "platform/harnessbridge/HarnessBridgeAuthenticationHash.h"

#include <Windows.h>
#include <bcrypt.h>

#pragma comment(lib, "bcrypt.lib")

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace platform::harnessbridge {
namespace {

bool ValidContext(const HarnessCapabilityContext& context) noexcept
{
	return context.bridgeEpoch != 0 && context.runtimeGeneration != 0 && context.sessionId != 0
		&& context.paneId != 0
		&& ((context.processId == 0 && context.processCreationTime == 0)
			|| (context.processId != 0 && context.processCreationTime != 0));
}

bool FillRandom(std::span<std::uint8_t> bytes) noexcept
{
	return BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

bool ConstantTimeEqual(const std::span<const std::uint8_t> left, const std::span<const std::uint8_t> right) noexcept
{
	if (left.size() != right.size()) return false;
	std::uint8_t difference = 0;
	for (std::size_t i = 0; i < left.size(); ++i) difference |= left[i] ^ right[i];
	return difference == 0;
}

bool HasNonzero(const std::array<std::uint8_t, 16>& bytes) noexcept
{
	return std::any_of(bytes.begin(), bytes.end(), [](const std::uint8_t value) { return value != 0; });
}

constexpr std::uint32_t kKnownGrants = static_cast<std::uint32_t>(EHarnessGrant::Message)
	| static_cast<std::uint32_t>(EHarnessGrant::ConsoleRead)
	| static_cast<std::uint32_t>(EHarnessGrant::SendInput)
	| static_cast<std::uint32_t>(EHarnessGrant::ManageTerminal);

bool SameOptionalTarget(const HarnessCapabilityContext& left,
	const HarnessCapabilityContext& right) noexcept
{
	if (!left.profileId.empty() && left.profileId != right.profileId) return false;
	if (left.profileGeneration != 0 && left.profileGeneration != right.profileGeneration) return false;
	if (HasNonzero(left.editorId) && left.editorId != right.editorId) return false;
	if (left.instanceGeneration != 0 && left.instanceGeneration != right.instanceGeneration) return false;
	if (left.windowId != 0 && left.windowId != right.windowId) return false;
	if (left.instanceId != 0 && left.instanceId != right.instanceId) return false;
	return true;
}

} // namespace

HarnessCapabilityContext HarnessCapabilityContext::ForTerminalJob(const HarnessBridgeTargetDescriptor& target)
{
	return ForProcess(target, 0, 0);
}

HarnessCapabilityContext HarnessCapabilityContext::ForProcess(const HarnessBridgeTargetDescriptor& target,
	const std::uint32_t pid, const std::uint64_t creationTime)
{
	return { target.bridgeEpoch, target.runtimeGeneration, target.sessionId, target.paneId, pid, creationTime,
		target.profileId, target.profileGeneration, target.editorId, target.instanceGeneration,
		target.windowId, target.instanceId };
}

HarnessCapabilityCredential::~HarnessCapabilityCredential() { ClearSecret(); }
void HarnessCapabilityCredential::ClearSecret() noexcept
{
	::SecureZeroMemory(m_secret.data(), m_secret.size());
}

//! Every access to a grant and its credential is serialized with revocation.
//! Erasure and destruction of the registry both wipe the owned secret.
class CHarnessBridgeCapabilityStore::Registry final {
	friend class CHarnessBridgeCapabilityStore;

	class Record final {
		friend class CHarnessBridgeCapabilityStore;
		HarnessCapabilityContext context;
		HarnessCapabilityCredential credential;
		std::chrono::steady_clock::time_point expiresAt;
	public:
		Record(const HarnessCapabilityContext& scope, const HarnessCapabilityCredential& issued,
			std::chrono::steady_clock::time_point expiry)
			: context(scope), credential(issued), expiresAt(expiry) {}
		Record(const Record&) = delete;
		Record& operator=(const Record&) = delete;
	};

	std::mutex mutex;
	std::map<HarnessOpaqueId, Record> records;
};

CHarnessBridgeCapabilityStore::CHarnessBridgeCapabilityStore() : m_registry(std::make_unique<Registry>()) {}
CHarnessBridgeCapabilityStore::~CHarnessBridgeCapabilityStore() = default;

std::optional<HarnessCapabilityCredential> CHarnessBridgeCapabilityStore::Issue(
	const HarnessCapabilityContext& context, const EHarnessGrant grants,
	const std::chrono::steady_clock::time_point expiresAt)
{
	if (!ValidContext(context) || grants == EHarnessGrant::None
		|| (static_cast<std::uint32_t>(grants) & ~kKnownGrants) != 0) return std::nullopt;
	std::lock_guard lock(m_registry->mutex);
	if (m_registry->records.size() >= 1024) return std::nullopt;
	HarnessOpaqueId id;
	std::array<std::uint8_t, 32> secret{};
	detail::SecretGuard clearLocal{ secret };
	if (!FillRandom(id.value) || !id.IsValid() || !FillRandom(secret)) return std::nullopt;
	const HarnessCapabilityCredential credential{ id, secret, grants };
	const auto expiry = expiresAt == std::chrono::steady_clock::time_point{}
		? std::chrono::steady_clock::now() + std::chrono::minutes(5) : expiresAt;
	if (!m_registry->records.try_emplace(credential.id, context, credential, expiry).second) return std::nullopt;
	return credential;
}

void CHarnessBridgeCapabilityStore::Revoke(const HarnessOpaqueId& id) noexcept
{
	std::lock_guard lock(m_registry->mutex);
	m_registry->records.erase(id);
}

void CHarnessBridgeCapabilityStore::RevokeAll() noexcept
{
	std::lock_guard lock(m_registry->mutex);
	m_registry->records.clear();
}

EHarnessCapabilityCheck CHarnessBridgeCapabilityStore::Check(
	const HarnessCapabilityCredential& credential, const HarnessCapabilityContext& context,
	const EHarnessGrant required, const std::chrono::steady_clock::time_point now) const noexcept
{
	std::lock_guard lock(m_registry->mutex);
	const auto it = m_registry->records.find(credential.id);
	if (it == m_registry->records.end() || !credential.id.IsValid()) return EHarnessCapabilityCheck::Invalid;
	const auto& record = it->second;
	if (record.expiresAt != std::chrono::steady_clock::time_point{} && now >= record.expiresAt) return EHarnessCapabilityCheck::Expired;
	if (record.context.bridgeEpoch != context.bridgeEpoch || record.context.runtimeGeneration != context.runtimeGeneration) return EHarnessCapabilityCheck::WrongEpoch;
	if (record.context.sessionId != context.sessionId || record.context.paneId != context.paneId
		|| !SameOptionalTarget(record.context, context)) return EHarnessCapabilityCheck::WrongTarget;
	// The direct credential check has no OS job-membership proof and therefore
	// must never authorize a terminal-job-scoped record.
	if (record.context.processId == 0 || record.context.processCreationTime == 0) {
		return EHarnessCapabilityCheck::WrongProcess;
	}
	if (record.context.processId != context.processId || record.context.processCreationTime != context.processCreationTime) return EHarnessCapabilityCheck::WrongProcess;
	if (!HasGrant(record.credential.grants, required) || !HasGrant(credential.grants, required)) return EHarnessCapabilityCheck::MissingGrant;
	if (!ConstantTimeEqual(record.credential.Secret(), credential.Secret())) return EHarnessCapabilityCheck::Invalid;
	return EHarnessCapabilityCheck::Granted;
}

std::optional<std::array<std::uint8_t, 32>> CHarnessBridgeCapabilityStore::ComputeAuthenticationDigest(
	const HarnessOpaqueId& id, const std::span<const std::uint8_t> transcript,
	const std::chrono::steady_clock::time_point now) const noexcept
{
	std::lock_guard lock(m_registry->mutex);
	const auto it = m_registry->records.find(id);
	if (it == m_registry->records.end() || !id.IsValid()
		|| (it->second.expiresAt != std::chrono::steady_clock::time_point{} && now >= it->second.expiresAt)) {
		return std::nullopt;
	}
	return detail::AuthenticationHash{}.Compute(it->second.credential.Secret(), transcript);
}

EHarnessCapabilityCheck CHarnessBridgeCapabilityStore::CheckAuthentication(
	const HarnessOpaqueId& id, const EHarnessGrant presentedGrants,
	const HarnessCapabilityContext& context, const EHarnessGrant required,
	const std::span<const std::uint8_t> transcript, const std::span<const std::uint8_t> digest,
	const std::chrono::steady_clock::time_point now) const noexcept
{
	std::lock_guard lock(m_registry->mutex);
	const auto it = m_registry->records.find(id);
	if (it == m_registry->records.end() || !id.IsValid()) return EHarnessCapabilityCheck::Invalid;
	const auto& record = it->second;
	if (record.expiresAt != std::chrono::steady_clock::time_point{} && now >= record.expiresAt) return EHarnessCapabilityCheck::Expired;
	if (record.context.bridgeEpoch != context.bridgeEpoch || record.context.runtimeGeneration != context.runtimeGeneration) return EHarnessCapabilityCheck::WrongEpoch;
	if (record.context.sessionId != context.sessionId || record.context.paneId != context.paneId
		|| !SameOptionalTarget(record.context, context)) return EHarnessCapabilityCheck::WrongTarget;
	const bool terminalJobScoped = record.context.processId == 0
		&& record.context.processCreationTime == 0;
	if (!terminalJobScoped && (record.context.processId != context.processId
		|| record.context.processCreationTime != context.processCreationTime)) {
		return EHarnessCapabilityCheck::WrongProcess;
	}
	if (context.processId == 0 || context.processCreationTime == 0) {
		return EHarnessCapabilityCheck::WrongProcess;
	}
	if (!HasGrant(record.credential.grants, required) || !HasGrant(record.credential.grants, presentedGrants)) return EHarnessCapabilityCheck::MissingGrant;
	if (digest.size() != 32) return EHarnessCapabilityCheck::Invalid;
	const auto expected = detail::AuthenticationHash{}.Compute(record.credential.Secret(), transcript);
	if (!expected || !ConstantTimeEqual(*expected, digest)) return EHarnessCapabilityCheck::Invalid;
	return EHarnessCapabilityCheck::Granted;
}

std::size_t CHarnessBridgeCapabilityStore::Size() const noexcept
{
	std::lock_guard lock(m_registry->mutex);
	return m_registry->records.size();
}

} // namespace platform::harnessbridge
