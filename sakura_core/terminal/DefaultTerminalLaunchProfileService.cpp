/*! @file */
#include "StdAfx.h"
#include "terminal/DefaultTerminalLaunchProfileService.h"

#include <utility>

namespace terminal {

struct CDefaultTerminalLaunchProfileService::Impl final {
	// Only the catalog may choose profiles or invalidate the locator cache.
	TerminalProfileCatalog& Catalog() noexcept { return m_catalog; }

private:
	NativePowerShellLocatorProvider m_provider;
	PowerShellLocator m_locator{ m_provider };
	TerminalProfileCatalog m_catalog{ m_locator };
};

CDefaultTerminalLaunchProfileService::CDefaultTerminalLaunchProfileService()
	: m_impl(std::make_unique<Impl>())
{
}

CDefaultTerminalLaunchProfileService::~CDefaultTerminalLaunchProfileService() = default;

std::optional<TerminalLaunchOptions> CDefaultTerminalLaunchProfileService::Resolve(
	const TerminalSize size, const std::wstring_view workingDirectory)
{
	auto profile = m_impl->Catalog().ResolveProfile();
	if( !profile ) return std::nullopt;
	return TerminalLaunchOptions{ std::move(*profile).TakePath(), { L"-NoLogo" },
		std::wstring(workingDirectory), size };
}

void CDefaultTerminalLaunchProfileService::Redetect() noexcept
{
	m_impl->Catalog().Redetect();
}

std::vector<TerminalProfile> CDefaultTerminalLaunchProfileService::Profiles()
{
	return m_impl->Catalog().Profiles();
}

std::optional<TerminalProfile> CDefaultTerminalLaunchProfileService::SelectedProfile()
{
	return m_impl->Catalog().ResolveProfile();
}

bool CDefaultTerminalLaunchProfileService::SelectProfile(const std::wstring_view path)
{
	return m_impl->Catalog().SelectProfile(path);
}

} // namespace terminal
