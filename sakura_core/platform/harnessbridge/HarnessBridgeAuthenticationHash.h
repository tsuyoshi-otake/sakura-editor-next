/*! @file */
#pragma once

#include <sakura/foundation/CallbackBoundary.h>

#include <Windows.h>
#include <bcrypt.h>

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace platform::harnessbridge::detail {

//! Wipe decoded capability bytes on every early return, and as soon as the
//! provider has finished using them on the normal path.
class SecretGuard final {
public:
	explicit SecretGuard(std::span<std::uint8_t> bytes) noexcept : m_bytes(bytes) {}
	SecretGuard(const SecretGuard&) = delete;
	SecretGuard& operator=(const SecretGuard&) = delete;
	~SecretGuard() { Clear(); }

	void Clear() noexcept
	{
		if( m_bytes.empty() ) return;
		::SecureZeroMemory(m_bytes.data(), m_bytes.size());
		m_bytes = {};
	}

private:
	std::span<std::uint8_t> m_bytes;
};

//! CNG owns the contents of the hash workspace until BCryptDestroyHash.
class AuthenticationHash final {
public:
	AuthenticationHash() = default;
	AuthenticationHash(const AuthenticationHash&) = delete;
	AuthenticationHash& operator=(const AuthenticationHash&) = delete;
	~AuthenticationHash()
	{
		if( m_hash ) ::BCryptDestroyHash(m_hash);
		if( !m_object.empty() ) ::SecureZeroMemory(m_object.data(), m_object.size());
		if( m_algorithm ) ::BCryptCloseAlgorithmProvider(m_algorithm, 0);
	}

	[[nodiscard]] std::optional<std::array<std::uint8_t, 32>> Compute(
		const std::array<std::uint8_t, 32>& key, const std::span<const std::uint8_t> input) && noexcept
	{
		if( input.size() > static_cast<std::size_t>((std::numeric_limits<ULONG>::max)()) ) return std::nullopt;
		DWORD objectBytes = 0;
		DWORD resultBytes = 0;
		if( !BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(
			&m_algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG))
			|| !BCRYPT_SUCCESS(::BCryptGetProperty(m_algorithm, BCRYPT_OBJECT_LENGTH,
				reinterpret_cast<PUCHAR>(&objectBytes), sizeof(objectBytes), &resultBytes, 0))
			|| !foundation::CallbackBoundary::Try([&] { m_object.resize(objectBytes); }) ) {
			return std::nullopt;
		}
		std::array<std::uint8_t, 32> result{};
		if( !BCRYPT_SUCCESS(::BCryptCreateHash(m_algorithm, &m_hash, m_object.data(), objectBytes,
			const_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()), 0))
			|| (!input.empty() && !BCRYPT_SUCCESS(::BCryptHashData(m_hash, const_cast<PUCHAR>(input.data()),
				static_cast<ULONG>(input.size()), 0)))
			|| !BCRYPT_SUCCESS(::BCryptFinishHash(m_hash, result.data(),
				static_cast<ULONG>(result.size()), 0)) ) return std::nullopt;
		return result;
	}

private:
	BCRYPT_ALG_HANDLE m_algorithm = nullptr;
	BCRYPT_HASH_HANDLE m_hash = nullptr;
	std::vector<std::uint8_t> m_object;
};

} // namespace platform::harnessbridge::detail
