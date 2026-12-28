/*! @file */
#include <sakura/harnessbridge/HarnessBridgeClientSession.h>

#include <sakura/harnessbridge/HarnessBridgeAuthenticatedSession.h>
#include <sakura/harnessbridge/HarnessBridgeSecurity.h>

#include <sakura/foundation/CallbackBoundary.h>
#include "platform/harnessbridge/HarnessBridgeAuthenticationHash.h"

#include <Windows.h>
#include <bcrypt.h>

// Windows SDK convenience macros collide with protocol operation names.
#pragma comment(lib, "bcrypt.lib")

#include <algorithm>
#include <array>
#include <limits>
#include <mutex>
#include <utility>

namespace platform::harnessbridge {
namespace {

constexpr std::size_t kNonceBytes = 16;
constexpr std::uint32_t kMaximumWireTimeoutMs = 30000;

bool FillRandom(std::span<std::uint8_t> output) noexcept
{
	return output.size() <= static_cast<std::size_t>((std::numeric_limits<ULONG>::max)())
		&& BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, output.data(),
			static_cast<ULONG>(output.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

std::vector<std::uint8_t> U16(const std::uint16_t value)
{
	return { static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8) };
}

std::vector<std::uint8_t> U32(const std::uint32_t value)
{
	return {
		static_cast<std::uint8_t>(value),
		static_cast<std::uint8_t>(value >> 8),
		static_cast<std::uint8_t>(value >> 16),
		static_cast<std::uint8_t>(value >> 24),
	};
}

std::optional<std::uint16_t> ReadU16(const HarnessBridgeFields& fields,
	const EHarnessBridgeFieldTag tag) noexcept
{
	const auto* field = FindHarnessBridgeField(fields, tag);
	if( !field || field->Value().size() != 2 ) return std::nullopt;
	return static_cast<std::uint16_t>(field->Value()[0]
		| static_cast<std::uint16_t>(field->Value()[1]) << 8);
}

std::optional<std::uint32_t> ReadU32(const HarnessBridgeFields& fields,
	const EHarnessBridgeFieldTag tag) noexcept
{
	const auto* field = FindHarnessBridgeField(fields, tag);
	if( !field || field->Value().size() != 4 ) return std::nullopt;
	return static_cast<std::uint32_t>(field->Value()[0])
		| static_cast<std::uint32_t>(field->Value()[1]) << 8
		| static_cast<std::uint32_t>(field->Value()[2]) << 16
		| static_cast<std::uint32_t>(field->Value()[3]) << 24;
}

HarnessBridgeClientConnectResult ConnectFailure(
	const EHarnessTerminalStatus status, const std::uint32_t errorCode = 0) noexcept
{
	return { false, status, errorCode };
}

std::optional<std::wstring> Utf8ToWide(const std::string_view value)
{
	if( value.empty() || value.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()) ) {
		return std::nullopt;
	}
	const int required = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		value.data(), static_cast<int>(value.size()), nullptr, 0);
	if( required <= 0 ) return std::nullopt;
	std::wstring result(static_cast<std::size_t>(required), L'\0');
	if( ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
		static_cast<int>(value.size()), result.data(), required) != required ) return std::nullopt;
	return result;
}

HarnessBridgeClientSessionOptions NormalizeOptions(HarnessBridgeClientSessionOptions options) noexcept
{
	constexpr auto minimum = std::chrono::milliseconds(1);
	constexpr auto maximum = std::chrono::milliseconds(kMaximumWireTimeoutMs);
	const auto operation = options.maximumOperationTimeout;
	return {
		(std::max)(options.connectTimeout, minimum),
		(std::max)(options.handshakeTimeout, minimum),
		operation < minimum || operation > maximum ? maximum : operation,
	};
}

} // namespace

struct CHarnessBridgeClientSession::Impl final {
	explicit Impl(HarnessBridgeClientSessionOptions value) : options(NormalizeOptions(value)) {}

private:
	friend class CHarnessBridgeClientSession;

	void Close() noexcept
	{
		pipe.Close();
		authenticatedEpoch.reset();
		nextRequestId = 2;
	}

	[[nodiscard]] HarnessBridgeClientOperationResult Disconnect(
		EHarnessTerminalStatus status, std::uint32_t error) noexcept
	{
		Close();
		return { status, {}, error };
	}

	const HarnessBridgeClientSessionOptions options;
	CHarnessBridgeNamedPipeClient pipe;
	// An epoch is published only after the server has returned Ready with the
	// requested grants. No endpoint or target strings need to outlive Connect.
	std::optional<std::uint64_t> authenticatedEpoch;
	std::uint64_t nextRequestId = 2;
	std::mutex mutex;
};

CHarnessBridgeClientSession::CHarnessBridgeClientSession(HarnessBridgeClientSessionOptions options)
	: m_impl(std::make_unique<Impl>(options))
{
}

CHarnessBridgeClientSession::~CHarnessBridgeClientSession()
{
	Close();
}

HarnessBridgeClientConnectResult CHarnessBridgeClientSession::Connect(
	const std::wstring_view endpointEnvironment,
	const std::wstring_view targetEnvironment,
	const std::wstring_view capabilityEnvironment)
{
	std::lock_guard lock(m_impl->mutex);
	m_impl->Close();
	const auto result = foundation::CallbackBoundary::Invoke([&]() -> HarnessBridgeClientConnectResult {
		const auto endpointHash = DecodeHarnessEndpointEnvironment(endpointEnvironment);
		const auto target = DecodeHarnessTargetEnvironment(targetEnvironment);
		if( !endpointHash || !target ) {
			return ConnectFailure(EHarnessTerminalStatus::InvalidRequest, ERROR_INVALID_DATA);
		}
		auto credential = DecodeHarnessCapabilityEnvironment(capabilityEnvironment);
		if( !credential ) {
			return ConnectFailure(EHarnessTerminalStatus::InvalidRequest, ERROR_INVALID_DATA);
		}
		CHarnessBridgeEndpointReader reader;
		const auto endpoint = reader.Read(BuildHarnessEndpointMappingName(*endpointHash), {
			.expectedEndpointHash = *endpointHash,
			.minimumBridgeEpoch = target->bridgeEpoch,
			.requireLiveServer = true,
		});
		if( endpoint.disposition != EHarnessBridgeEndpointDisposition::Discovered || !endpoint.descriptor ) {
			return ConnectFailure(EHarnessTerminalStatus::AccessDenied, ERROR_NOT_FOUND);
		}
		const auto& descriptor = *endpoint.descriptor;
		const auto targetProfileId = Utf8ToWide(target->profileId);
		if( !targetProfileId || descriptor.profileId != *targetProfileId
			|| descriptor.profileGeneration != target->profileGeneration
			|| descriptor.editorId != target->editorId
			|| descriptor.bridgeEpoch != target->bridgeEpoch
			|| descriptor.runtimeGeneration != target->runtimeGeneration) {
			return ConnectFailure(EHarnessTerminalStatus::GenerationMismatch, ERROR_INVALID_DATA);
		}
		const auto connected = m_impl->pipe.Connect(descriptor.pipeName,
			descriptor.serverPid, m_impl->options.connectTimeout);
		if( !connected.success ) {
			return ConnectFailure(EHarnessTerminalStatus::AccessDenied, connected.errorCode);
		}

		std::array<std::uint8_t, kNonceBytes> clientNonce{};
		if( !FillRandom(clientNonce) ) {
			return ConnectFailure(EHarnessTerminalStatus::InternalError, ERROR_GEN_FAILURE);
		}
		const auto encodedTarget = EncodeHarnessTargetEnvironment(*target);
		if( !encodedTarget ) {
			return ConnectFailure(EHarnessTerminalStatus::InvalidRequest, ERROR_INVALID_DATA);
		}
		std::vector<std::uint8_t> targetBytes;
		targetBytes.reserve(encodedTarget->size());
		for( const auto value : *encodedTarget ) {
			if( value > 0x7f ) {
				return ConnectFailure(EHarnessTerminalStatus::InvalidRequest, ERROR_INVALID_DATA);
			}
			targetBytes.push_back(static_cast<std::uint8_t>(value));
		}
		HarnessBridgeFields helloFields{
			{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::Payload),
				std::vector<std::uint8_t>(credential->id.value.begin(), credential->id.value.end()) },
			{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::CurrentTarget), std::move(targetBytes) },
			{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::Grants),
				U32(static_cast<std::uint32_t>(credential->grants)) },
			{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::ClientNonce),
				std::vector<std::uint8_t>(clientNonce.begin(), clientNonce.end()) },
		};
		auto encodedHello = EncodeHarnessBridgeFields(helloFields);
		if( !encodedHello ) {
			return ConnectFailure(EHarnessTerminalStatus::InvalidRequest, ERROR_INVALID_DATA);
		}
		const auto hello = HarnessBridgeFrame::Request(EHarnessBridgeFrameKind::Hello,
			1, 0, std::move(*encodedHello));
		std::vector<HarnessBridgeFrame> responses;
		const auto exchanged = m_impl->pipe.Exchange(hello, responses, m_impl->options.handshakeTimeout);
		if( !exchanged.success || responses.size() != 1
			|| responses[0].Header().Kind() != EHarnessBridgeFrameKind::Challenge
			|| responses[0].Header().RequestId() != 1
			|| responses[0].Header().BridgeEpoch() != target->bridgeEpoch ) {
			return ConnectFailure(EHarnessTerminalStatus::ProtocolError, exchanged.errorCode);
		}
		const auto challenge = DecodeHarnessBridgeFields(responses[0].Payload());
		if( challenge.outcome != EHarnessBridgeFieldDecodeOutcome::Decoded ) {
			return ConnectFailure(EHarnessTerminalStatus::ProtocolError, ERROR_INVALID_DATA);
		}
		const auto* nonceField = FindHarnessBridgeField(challenge.Fields(), EHarnessBridgeFieldTag::ServerNonce);
		const auto* bridgeField = FindHarnessBridgeField(challenge.Fields(), EHarnessBridgeFieldTag::ConnectionLease);
		if( !nonceField || nonceField->Value().size() != kNonceBytes || !bridgeField
			|| bridgeField->Value().size() != descriptor.bridgeId.size()
			|| !std::equal(bridgeField->Value().begin(), bridgeField->Value().end(), descriptor.bridgeId.begin()) ) {
			return ConnectFailure(EHarnessTerminalStatus::ProtocolError, ERROR_INVALID_DATA);
		}
		std::array<std::uint8_t, kNonceBytes> serverNonce{};
		std::copy(nonceField->Value().begin(), nonceField->Value().end(), serverNonce.begin());
		const auto transcript = BuildHarnessBridgeAuthenticationTranscript(
			1, ::GetCurrentProcessId(), descriptor.bridgeId, *target,
			clientNonce, serverNonce, credential->grants);
		const auto digest = detail::AuthenticationHash{}.Compute(credential->Secret(), transcript);
		credential->ClearSecret();
		if( !digest ) {
			return ConnectFailure(EHarnessTerminalStatus::InternalError, ERROR_GEN_FAILURE);
		}
		const HarnessBridgeFields authenticateFields{
			{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::AuthenticationDigest),
				std::vector<std::uint8_t>(digest->begin(), digest->end()) },
		};
		auto encodedAuthentication = EncodeHarnessBridgeFields(authenticateFields);
		if( !encodedAuthentication ) {
			return ConnectFailure(EHarnessTerminalStatus::InternalError, ERROR_INVALID_DATA);
		}
		const auto authentication = HarnessBridgeFrame::Request(EHarnessBridgeFrameKind::Authenticate,
			1, target->bridgeEpoch, std::move(*encodedAuthentication));
		responses.clear();
		const auto authenticated = m_impl->pipe.Exchange(authentication, responses, m_impl->options.handshakeTimeout);
		if( !authenticated.success || responses.size() != 1
			|| responses[0].Header().Kind() != EHarnessBridgeFrameKind::Ready
			|| responses[0].Header().RequestId() != 1
			|| responses[0].Header().BridgeEpoch() != target->bridgeEpoch ) {
			return ConnectFailure(EHarnessTerminalStatus::AccessDenied, authenticated.errorCode);
		}
		const auto ready = DecodeHarnessBridgeFields(responses[0].Payload());
		const auto readyGrants = ready.outcome == EHarnessBridgeFieldDecodeOutcome::Decoded
			? ReadU32(ready.Fields(), EHarnessBridgeFieldTag::Grants) : std::nullopt;
		if( !readyGrants || *readyGrants != static_cast<std::uint32_t>(credential->grants) ) {
			return ConnectFailure(EHarnessTerminalStatus::AccessDenied, ERROR_ACCESS_DENIED);
		}
		m_impl->authenticatedEpoch = target->bridgeEpoch;
		return { true, EHarnessTerminalStatus::Succeeded, ERROR_SUCCESS };
	}, []() noexcept {
		return ConnectFailure(EHarnessTerminalStatus::InternalError, ERROR_NOT_ENOUGH_MEMORY);
	});
	if( !result.succeeded ) m_impl->Close();
	return result;
}

HarnessBridgeClientOperationResult CHarnessBridgeClientSession::Execute(
	const EHarnessOperationKind operation,
	const std::span<const std::uint8_t> payload,
	std::chrono::milliseconds timeout)
{
	std::lock_guard lock(m_impl->mutex);
	if( !m_impl->authenticatedEpoch ) return { EHarnessTerminalStatus::AccessDenied, {}, ERROR_INVALID_STATE };
	if( payload.size() > kHarnessBridgeMaximumPayloadBytes ) {
		return { EHarnessTerminalStatus::ResourceExhausted, {}, ERROR_BUFFER_OVERFLOW };
	}
	timeout = (std::min)(timeout, m_impl->options.maximumOperationTimeout);
	if( timeout <= std::chrono::milliseconds::zero() ) {
		return { EHarnessTerminalStatus::InvalidRequest, {}, ERROR_INVALID_PARAMETER };
	}
	bool exchangeStarted = false;
	return foundation::CallbackBoundary::Invoke([&]() -> HarnessBridgeClientOperationResult {
		HarnessOpaqueId operationId;
		if( !FillRandom(operationId.value) ) {
			return { EHarnessTerminalStatus::InternalError, {}, ERROR_GEN_FAILURE };
		}
		if( m_impl->nextRequestId == (std::numeric_limits<std::uint64_t>::max)() ) {
			return m_impl->Disconnect(EHarnessTerminalStatus::ResourceExhausted, ERROR_ARITHMETIC_OVERFLOW);
		}
		const auto requestId = m_impl->nextRequestId++;
		const auto timeoutMs = static_cast<std::uint32_t>(timeout.count());
		HarnessBridgeFields fields{
			{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::OperationKind),
				U16(static_cast<std::uint16_t>(operation)) },
			{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::OperationId),
				std::vector<std::uint8_t>(operationId.value.begin(), operationId.value.end()) },
			{ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::TimeoutMs), U32(timeoutMs) },
		};
		if( !payload.empty() ) {
			fields.push_back({ static_cast<std::uint16_t>(EHarnessBridgeFieldTag::Payload),
				std::vector<std::uint8_t>(payload.begin(), payload.end()) });
		}
		auto encoded = EncodeHarnessBridgeFields(fields);
		if( !encoded ) return { EHarnessTerminalStatus::InvalidRequest, {}, ERROR_INVALID_DATA };
		const auto request = HarnessBridgeFrame::Request(EHarnessBridgeFrameKind::OperationRequest,
			requestId, *m_impl->authenticatedEpoch, std::move(*encoded));
		std::vector<HarnessBridgeFrame> responses;
		exchangeStarted = true;
		const auto exchanged = m_impl->pipe.Exchange(request, responses,
			timeout + std::chrono::milliseconds(250));
		if( !exchanged.success || responses.empty() ) {
			return m_impl->Disconnect(EHarnessTerminalStatus::Ambiguous, exchanged.errorCode);
		}
		const auto& response = responses.back();
		if( response.Header().RequestId() != requestId
			|| response.Header().BridgeEpoch() != *m_impl->authenticatedEpoch
			|| (response.Header().Kind() != EHarnessBridgeFrameKind::OperationResponse
				&& response.Header().Kind() != EHarnessBridgeFrameKind::Error) ) {
			return m_impl->Disconnect(EHarnessTerminalStatus::ProtocolError, ERROR_INVALID_DATA);
		}
		const auto decoded = DecodeHarnessBridgeFields(response.Payload());
		if( decoded.outcome != EHarnessBridgeFieldDecodeOutcome::Decoded ) {
			return m_impl->Disconnect(EHarnessTerminalStatus::ProtocolError, ERROR_INVALID_DATA);
		}
		const auto statusValue = ReadU16(decoded.Fields(), EHarnessBridgeFieldTag::TerminalStatus);
		if( !statusValue || *statusValue > static_cast<std::uint16_t>(EHarnessTerminalStatus::InternalError) ) {
			return m_impl->Disconnect(EHarnessTerminalStatus::ProtocolError, ERROR_INVALID_DATA);
		}
		std::vector<std::uint8_t> output;
		if( const auto* resultPayload = FindHarnessBridgeField(decoded.Fields(), EHarnessBridgeFieldTag::Payload) ) {
			output = resultPayload->Value();
		}
		if( response.Header().Kind() == EHarnessBridgeFrameKind::Error ) m_impl->Close();
		return { static_cast<EHarnessTerminalStatus>(*statusValue), std::move(output), ERROR_SUCCESS };
	}, [&]() noexcept -> HarnessBridgeClientOperationResult {
		// Once Exchange starts, execution may have completed on the server.
		// Drop the connection and never resend an unconfirmed operation.
		if( exchangeStarted ) return m_impl->Disconnect(EHarnessTerminalStatus::Ambiguous, ERROR_NOT_ENOUGH_MEMORY);
		return { EHarnessTerminalStatus::InternalError, {}, ERROR_NOT_ENOUGH_MEMORY };
	});
}

void CHarnessBridgeClientSession::Close() noexcept
{
	if( !m_impl ) return;
	std::lock_guard lock(m_impl->mutex);
	m_impl->Close();
}

bool CHarnessBridgeClientSession::IsReady() const noexcept
{
	std::lock_guard lock(m_impl->mutex);
	return m_impl->authenticatedEpoch.has_value();
}

} // namespace platform::harnessbridge
