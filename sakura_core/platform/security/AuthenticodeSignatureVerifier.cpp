/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include <sakura/security/AuthenticodeSignatureVerifier.h>

#include <Windows.h>
#include <Softpub.h>
#include <wintrust.h>
#include <wincrypt.h>

#include <new>
#include <stdexcept>

namespace platform::security {

namespace {

// Own the provider state until the leaf name has been copied. WinVerifyTrust can
// return a state handle even when trust evaluation fails.
class OfflineFileTrust final {
public:
	explicit OfflineFileTrust(const std::wstring& path) noexcept
	{
		m_file.cbStruct = sizeof(m_file);
		m_file.pcwszFilePath = path.c_str();
		m_data.cbStruct = sizeof(m_data);
		m_data.dwUIChoice = WTD_UI_NONE;
		m_data.fdwRevocationChecks = WTD_REVOKE_NONE;
		m_data.dwUnionChoice = WTD_CHOICE_FILE;
		m_data.pFile = &m_file;
		m_data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
		m_verified = Evaluate(WTD_STATEACTION_VERIFY) == ERROR_SUCCESS;
	}

	OfflineFileTrust(const OfflineFileTrust&) = delete;
	OfflineFileTrust& operator=(const OfflineFileTrust&) = delete;
	~OfflineFileTrust()
	{
		if (m_data.hWVTStateData != nullptr) {
			(void)Evaluate(WTD_STATEACTION_CLOSE);
		}
	}

	[[nodiscard]] std::optional<std::wstring> Organization() const
	{
		if (!m_verified || m_data.hWVTStateData == nullptr) return std::nullopt;
		auto* provider = ::WTHelperProvDataFromStateData(m_data.hWVTStateData);
		if (!provider) return std::nullopt;
		auto* signer = ::WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0);
		if (!signer) return std::nullopt;
		const auto* chain = ::WTHelperGetProvCertFromChain(signer, 0);
		if (!chain || !chain->pCert) return std::nullopt;
		const auto readName = [&](wchar_t* buffer, DWORD capacity) {
			return ::CertGetNameStringW(chain->pCert, CERT_NAME_ATTR_TYPE, 0,
				const_cast<char*>(szOID_ORGANIZATION_NAME), buffer, capacity);
		};
		const DWORD length = readName(nullptr, 0);
		if (length <= 1) return std::nullopt;
		std::wstring organization(length, L'\0');
		if (readName(organization.data(), length) != length) return std::nullopt;
		organization.resize(length - 1);
		return organization;
	}

private:
	LONG Evaluate(DWORD stateAction) noexcept
	{
		// The noninteractive sentinel also applies when releasing the provider.
		const auto noUi = static_cast<decltype(HWND_DESKTOP)>(INVALID_HANDLE_VALUE);
		m_data.dwStateAction = stateAction;
		return ::WinVerifyTrust(noUi, &m_action, &m_data);
	}

	GUID m_action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
	WINTRUST_FILE_INFO m_file{};
	WINTRUST_DATA m_data{};
	bool m_verified = false;
};

} // namespace

std::optional<std::wstring> VerifiedSignerOrganization( const std::wstring_view filePath ) noexcept
{
	if( filePath.empty() || filePath.size() >= 32768 ) return std::nullopt;
	try {
		const std::wstring path(filePath);
		const OfflineFileTrust trust(path);
		return trust.Organization();
	}
	catch (const std::bad_alloc&) {
		return std::nullopt;
	}
	catch (const std::length_error&) {
		return std::nullopt;
	}
}

bool VerifyGitHubCliTrust( const std::wstring_view filePath ) noexcept
{
	const auto organization = VerifiedSignerOrganization(filePath);
	return organization.has_value() && *organization == L"GitHub, Inc.";
}

} // namespace platform::security
