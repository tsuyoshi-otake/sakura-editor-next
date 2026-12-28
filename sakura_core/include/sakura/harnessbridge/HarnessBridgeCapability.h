/*! @file
    @brief Scoped, revocable Harness Bridge capability grants.
*/
#pragma once

#include <sakura/harnessbridge/HarnessBridgeBroker.h>

#include <array>
#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace platform::harnessbridge {

struct HarnessCapabilityContext final {
	const std::uint64_t bridgeEpoch = 0;
	const std::uint64_t runtimeGeneration = 0;
	const std::uint64_t sessionId = 0;
	const std::uint64_t paneId = 0;
	//! A zero/zero process pair creates a terminal-job-scoped credential. Such a
	//! credential is accepted only by the authenticated-session path after its
	//! OS callback has proven the connecting PID and creation time belong to the
	//! target instance's job. A nonzero pair pins one exact process identity.
	const std::uint32_t processId = 0;
	const std::uint64_t processCreationTime = 0;
	// Optional target identity fields. They are populated for full Harness
	// sessions while the original six-field context remains source-compatible.
	const std::string profileId;
	const std::uint64_t profileGeneration = 0;
	const std::array<std::uint8_t, 16> editorId{};
	const std::uint64_t instanceGeneration = 0;
	const std::uint64_t windowId = 0;
	const std::uint64_t instanceId = 0;

	[[nodiscard]] static HarnessCapabilityContext ForTerminalJob(const HarnessBridgeTargetDescriptor& target);
	[[nodiscard]] static HarnessCapabilityContext ForProcess(const HarnessBridgeTargetDescriptor& target,
		std::uint32_t pid, std::uint64_t creationTime);
};

//! Every copy owns and clears its secret. The immutable ID and grant mask
//! remain available to finish the handshake after the key has been erased.
struct HarnessCapabilityCredential final {
	HarnessCapabilityCredential() = default;
	HarnessCapabilityCredential(HarnessOpaqueId identity, const std::array<std::uint8_t, 32>& bytes,
		EHarnessGrant allowed) noexcept : id(identity), grants(allowed), m_secret(bytes) {}
	HarnessCapabilityCredential(const HarnessCapabilityCredential&) = default;
	HarnessCapabilityCredential& operator=(const HarnessCapabilityCredential&) = delete;
	~HarnessCapabilityCredential();
	[[nodiscard]] const auto& Secret() const noexcept { return m_secret; }
	void ClearSecret() noexcept;

	const HarnessOpaqueId id{};
	const EHarnessGrant grants{ EHarnessGrant::None };
private:
	std::array<std::uint8_t, 32> m_secret{};
};

enum class EHarnessCapabilityCheck : std::uint8_t {
	Granted,
	Invalid,
	Expired,
	Revoked,
	WrongEpoch,
	WrongTarget,
	WrongProcess,
	MissingGrant,
};

//! Stores only bounded capability records. Secrets are never serialized by this class.
class CHarnessBridgeCapabilityStore final {
public:
	CHarnessBridgeCapabilityStore();
	~CHarnessBridgeCapabilityStore();
	CHarnessBridgeCapabilityStore(const CHarnessBridgeCapabilityStore&) = delete;
	CHarnessBridgeCapabilityStore& operator=(const CHarnessBridgeCapabilityStore&) = delete;

	//! A zero time point chooses the five-minute default. Terminal jobs
	//! explicitly pass the maximum time point and revoke on retirement.
	[[nodiscard]] std::optional<HarnessCapabilityCredential> Issue(
		const HarnessCapabilityContext& context, EHarnessGrant grants,
		std::chrono::steady_clock::time_point expiresAt);
	void Revoke(const HarnessOpaqueId& id) noexcept;
	void RevokeAll() noexcept;
	[[nodiscard]] EHarnessCapabilityCheck Check(const HarnessCapabilityCredential& credential,
		const HarnessCapabilityContext& context, EHarnessGrant required,
		std::chrono::steady_clock::time_point now) const noexcept;
	//! Computes a challenge response without exposing the stored secret.
	[[nodiscard]] std::optional<std::array<std::uint8_t, 32>> ComputeAuthenticationDigest(
		const HarnessOpaqueId& id, std::span<const std::uint8_t> transcript,
		std::chrono::steady_clock::time_point now) const noexcept;
	//! Checks identity, grants, expiry, and the transcript HMAC in one operation.
	[[nodiscard]] EHarnessCapabilityCheck CheckAuthentication(
		const HarnessOpaqueId& id, EHarnessGrant presentedGrants,
		const HarnessCapabilityContext& context, EHarnessGrant required,
		std::span<const std::uint8_t> transcript, std::span<const std::uint8_t> digest,
		std::chrono::steady_clock::time_point now) const noexcept;
	[[nodiscard]] std::size_t Size() const noexcept;

private:
	class Registry;
	const std::unique_ptr<Registry> m_registry;
};

} // namespace platform::harnessbridge
