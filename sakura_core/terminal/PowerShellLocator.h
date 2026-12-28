/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terminal {

enum class EPowerShellSource {
	UserProfile,
	ProgramFiles,
	Path,
	AppPaths,
	WindowsApps,
	LegacySystem,
};

// Candidate origin is intentionally separate from discovery source.  An
// executable found through PATH is not trusted to be launched just to obtain
// version metadata, while an explicit setting and known installation remain
// eligible for the existing bounded probe fallback.
enum class EPowerShellCandidateTrust {
	ExplicitConfiguration,
	KnownInstallation,
	AutoDiscoveredPath,
};

class PowerShellCandidatePath final {
public:
	PowerShellCandidatePath(std::wstring path, EPowerShellCandidateTrust trust)
		: m_path(std::move(path)), m_trust(trust) {}

	[[nodiscard]] const std::wstring& Path() const noexcept { return m_path; }
	[[nodiscard]] bool ExplicitlyConfigured() const noexcept
	{
		return m_trust == EPowerShellCandidateTrust::ExplicitConfiguration;
	}
	[[nodiscard]] bool AllowsVersionProbe() const noexcept
	{
		return m_trust != EPowerShellCandidateTrust::AutoDiscoveredPath;
	}

private:
	std::wstring m_path;
	EPowerShellCandidateTrust m_trust;
};

enum class TerminalChannel {
	Stable,
	Preview,
	Legacy,
};

using EPowerShellChannel = TerminalChannel;

class PowerShellVersion final {
public:
	constexpr PowerShellVersion() noexcept : PowerShellVersion(0) {}
	explicit constexpr PowerShellVersion(unsigned int major) noexcept : PowerShellVersion(major, 0) {}
	constexpr PowerShellVersion(unsigned int major, unsigned int minor, unsigned int patch = 0,
		unsigned int revision = 0, bool preview = false) noexcept
		: m_parts{ major, minor, patch, revision }, m_preview(preview) {}

	static std::optional<PowerShellVersion> Parse( const std::wstring& text );
	[[nodiscard]] unsigned int Major() const noexcept { return m_parts[0]; }
	[[nodiscard]] unsigned int Minor() const noexcept { return m_parts[1]; }
	[[nodiscard]] unsigned int Patch() const noexcept { return m_parts[2]; }
	[[nodiscard]] unsigned int Revision() const noexcept { return m_parts[3]; }
	[[nodiscard]] bool IsPreview() const noexcept { return m_preview; }
	bool operator<(const PowerShellVersion& other) const noexcept { return m_parts < other.m_parts; }

private:
	std::array<unsigned int, 4> m_parts;
	bool m_preview;
};

class PowerShellFileStamp final {
public:
	constexpr PowerShellFileStamp(std::uint64_t size, std::uint64_t lastWriteTime) noexcept
		: m_size(size), m_lastWriteTime(lastWriteTime) {}
	friend bool operator==(const PowerShellFileStamp&, const PowerShellFileStamp&) = default;

private:
	std::uint64_t m_size;
	std::uint64_t m_lastWriteTime;
};

class TerminalProfile final {
public:
	explicit TerminalProfile(std::wstring path) : TerminalProfile(std::move(path), {}) {}
	TerminalProfile(std::wstring path, PowerShellVersion version, EPowerShellSource source = EPowerShellSource::Path,
		TerminalChannel channel = TerminalChannel::Stable, bool explicitlyConfigured = false)
		: m_path(std::move(path)), m_version(version), m_source(source),
		  m_channel(channel), m_explicitlyConfigured(explicitlyConfigured) {}

	[[nodiscard]] const std::wstring& Path() const noexcept { return m_path; }
	[[nodiscard]] std::wstring TakePath() && noexcept { return std::move(m_path); }
	[[nodiscard]] const PowerShellVersion& Version() const noexcept { return m_version; }
	[[nodiscard]] EPowerShellSource Source() const noexcept { return m_source; }
	[[nodiscard]] TerminalChannel Channel() const noexcept { return m_channel; }
	// Keep explicit selection distinct from ordering and canonical aliasing.
	[[nodiscard]] bool ExplicitlyConfigured() const noexcept { return m_explicitlyConfigured; }

private:
	std::wstring m_path;
	PowerShellVersion m_version;
	EPowerShellSource m_source;
	TerminalChannel m_channel;
	bool m_explicitlyConfigured;
};

using PowerShellCandidate = TerminalProfile;

// A verified explicit profile wins. Otherwise use the newest Stable, falling
// back to Legacy. The default always refers to one of the ranked candidates.
class PowerShellDiscoveryResult final {
public:
	PowerShellDiscoveryResult() = default;
	explicit PowerShellDiscoveryResult(std::vector<TerminalProfile> candidates);
	[[nodiscard]] const std::vector<TerminalProfile>& Candidates() const noexcept { return m_candidates; }
	[[nodiscard]] const TerminalProfile* DefaultCandidate() const & noexcept
	{
		return m_defaultIndex < m_candidates.size() ? &m_candidates[m_defaultIndex] : nullptr;
	}
	const TerminalProfile* DefaultCandidate() const && = delete;
	[[nodiscard]] std::optional<TerminalProfile> TakeDefaultCandidate() && noexcept
	{
		if (!DefaultCandidate()) return std::nullopt;
		auto profiles = std::move(m_candidates);
		return std::move(profiles[m_defaultIndex]);
	}

private:
	std::vector<TerminalProfile> m_candidates;
	std::size_t m_defaultIndex = 0;
};

class ITerminalProfileProvider {
public:
	virtual ~ITerminalProfileProvider() = default;
	virtual PowerShellDiscoveryResult DiscoverProfiles() = 0;
	virtual void InvalidateProfileCache() noexcept = 0;
};

// All operating-system interaction is behind this interface so discovery can be
// tested without depending on the PowerShell installations of the test machine.
class IPowerShellLocatorProvider {
public:
	virtual ~IPowerShellLocatorProvider() = default;
	virtual std::vector<std::wstring> GetCandidates( EPowerShellSource source ) = 0;
	// The legacy string API remains the provider boundary.  This typed adapter
	// keeps source trust explicit without forcing existing test providers or
	// future adapters to duplicate candidate classification.
	virtual std::vector<PowerShellCandidatePath> GetCandidatePaths( EPowerShellSource source )
	{
		const auto trust = source == EPowerShellSource::UserProfile
			? EPowerShellCandidateTrust::ExplicitConfiguration
			: (source == EPowerShellSource::Path
				? EPowerShellCandidateTrust::AutoDiscoveredPath
				: EPowerShellCandidateTrust::KnownInstallation);
		auto candidates = GetCandidates(source);
		std::vector<PowerShellCandidatePath> result;
		result.reserve(candidates.size());
		std::ranges::for_each(candidates, [&result, trust](std::wstring& path) {
			result.push_back({ std::move(path), trust });
		});
		return result;
	}
	virtual std::wstring CanonicalizePath( const std::wstring& path ) = 0;
	virtual std::optional<PowerShellFileStamp> GetFileStamp( const std::wstring& canonicalPath ) = 0;
	virtual bool IsAmd64Executable( const std::wstring& canonicalPath ) = 0;
	virtual std::optional<std::wstring> GetProductVersion( const std::wstring& canonicalPath ) = 0;
	// timeoutMs is always 2000. Implementations must terminate a timed-out probe
	// and accept up to two concurrent calls for different canonical paths.
	virtual std::optional<std::wstring> ProbeVersion( const std::wstring& canonicalPath, unsigned int timeoutMs ) = 0;
};

class PowerShellLocator final : public ITerminalProfileProvider {
public:
	explicit PowerShellLocator( IPowerShellLocatorProvider& provider );
	PowerShellDiscoveryResult Discover();
	void InvalidateCache() noexcept { m_cache.clear(); }
	PowerShellDiscoveryResult DiscoverProfiles() override { return Discover(); }
	void InvalidateProfileCache() noexcept override { InvalidateCache(); }

	static constexpr unsigned int kCandidateLimit = 32;
	static constexpr unsigned int kVersionProbeTimeoutMs = 2000;
	static constexpr unsigned int kMaxConcurrentVersionProbes = 2;

private:
	class CacheValue final {
	public:
		CacheValue(PowerShellFileStamp stamp, std::wstring version)
			: m_stamp(stamp), m_version(std::move(version)) {}
		[[nodiscard]] const std::wstring* VersionAt(PowerShellFileStamp stamp) const noexcept
		{
			return m_stamp == stamp ? &m_version : nullptr;
		}

	private:
		PowerShellFileStamp m_stamp;
		std::wstring m_version;
	};
	using VersionCache = std::unordered_map<std::wstring, CacheValue>;

	IPowerShellLocatorProvider& m_provider;
	VersionCache m_cache;
};

//! Keeps explicit Preview/Legacy selections local to one editor process while
//! retaining the highest Stable profile as the automatic default.
class TerminalProfileCatalog {
public:
	explicit TerminalProfileCatalog( ITerminalProfileProvider& provider );
	[[nodiscard]] std::vector<TerminalProfile> Profiles();
	[[nodiscard]] std::optional<TerminalProfile> ResolveProfile();
	[[nodiscard]] bool SelectProfile( std::wstring_view canonicalPath );
	void Redetect();

private:
	void EnsureDiscovered();
	ITerminalProfileProvider& m_provider;
	std::optional<PowerShellDiscoveryResult> m_discovery;
	std::wstring m_selectedPath;
};

// Creates the Windows implementation. Callers own the returned provider.
class NativePowerShellLocatorProvider final : public IPowerShellLocatorProvider {
public:
	std::vector<std::wstring> GetCandidates( EPowerShellSource source ) override;
	std::wstring CanonicalizePath( const std::wstring& path ) override;
	std::optional<PowerShellFileStamp> GetFileStamp( const std::wstring& canonicalPath ) override;
	bool IsAmd64Executable( const std::wstring& canonicalPath ) override;
	std::optional<std::wstring> GetProductVersion( const std::wstring& canonicalPath ) override;
	std::optional<std::wstring> ProbeVersion( const std::wstring& canonicalPath, unsigned int timeoutMs ) override;
};

} // namespace terminal
