/*! @file */
#include "pch.h"
#include "platform/process/WindowsExecutableResolver.h"
#include "terminal/PowerShellLocator.h"

#include <map>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <utility>

namespace {

class FakeProvider final : public terminal::IPowerShellLocatorProvider {
public:
	void AddCandidate(terminal::EPowerShellSource source, std::wstring path)
	{
		candidates[source].push_back(std::move(path));
	}
	void Install(terminal::EPowerShellSource source, const std::wstring& path, std::wstring version)
	{
		AddCandidate(source, path);
		productVersions[path] = std::move(version);
	}
	void ReplaceFile(const std::wstring& path, terminal::PowerShellFileStamp stamp, std::wstring version)
	{
		stamps.insert_or_assign(path, stamp);
		productVersions[path] = std::move(version);
	}
	void RejectArchitecture(const std::wstring& path) { amd64[path] = false; }
	void Alias(const std::wstring& path, const std::wstring& destination) { canonicalPaths[path] = destination; }
	void ProbeReturns(const std::wstring& path, std::wstring version)
	{
		std::lock_guard lock(probeMutex);
		probeVersions[path] = std::move(version);
	}
	void DelayProbes(unsigned int milliseconds) { probeDelayMs = milliseconds; }
	[[nodiscard]] unsigned int MetadataCalls() const noexcept { return metadataCalls; }
	[[nodiscard]] unsigned int ActiveProbes() const noexcept { return activeProbes.load(); }
	[[nodiscard]] unsigned int PeakProbes() const noexcept { return maxActiveProbes.load(); }
	[[nodiscard]] std::vector<unsigned int> ProbeTimeouts()
	{
		std::lock_guard lock(probeMutex);
		return probeTimeouts;
	}
	void FailNextProbe()
	{
		std::lock_guard lock(probeMutex);
		failNextProbe = true;
	}

	std::vector<std::wstring> GetCandidates( terminal::EPowerShellSource source ) override { return candidates[source]; }
	std::wstring CanonicalizePath( const std::wstring& path ) override {
		const auto it = canonicalPaths.find(path);
		return it == canonicalPaths.end() ? path : it->second;
	}
	std::optional<terminal::PowerShellFileStamp> GetFileStamp( const std::wstring& path ) override {
		const auto it = stamps.find(path);
		return it == stamps.end() ? std::optional<terminal::PowerShellFileStamp>{ terminal::PowerShellFileStamp{ static_cast<std::uint64_t>(path.size()), 1 } } : it->second;
	}
	bool IsAmd64Executable( const std::wstring& path ) override { const auto it = amd64.find(path); return it == amd64.end() || it->second; }
	std::optional<std::wstring> GetProductVersion( const std::wstring& path ) override { ++metadataCalls; const auto it = productVersions.find(path); return it == productVersions.end() ? std::nullopt : std::optional<std::wstring>(it->second); }
	std::optional<std::wstring> ProbeVersion( const std::wstring& path, unsigned int timeoutMs ) override {
		const auto active = activeProbes.fetch_add(1) + 1;
		auto observed = maxActiveProbes.load();
		while( observed < active && !maxActiveProbes.compare_exchange_weak(observed, active) ) {}
		struct ProbeLease final {
			explicit ProbeLease(std::atomic<unsigned int>& count) : active(count) {}
			~ProbeLease() { active.fetch_sub(1); }
		private:
			std::atomic<unsigned int>& active;
		} lease(activeProbes);
		const auto [result, failed] = [&] {
			std::lock_guard lock(probeMutex);
			const bool fail = std::exchange(failNextProbe, false);
			probeTimeouts.push_back(timeoutMs);
			const auto it = probeVersions.find(path);
			return std::pair{ it == probeVersions.end() ? std::nullopt : std::optional(it->second), fail };
		}();
		if( probeDelayMs != 0 ) std::this_thread::sleep_for(std::chrono::milliseconds(probeDelayMs));
		if( failed ) throw 1;
		return result;
	}

private:
	std::map<terminal::EPowerShellSource, std::vector<std::wstring>> candidates;
	std::map<std::wstring, std::wstring> productVersions;
	std::map<std::wstring, std::wstring> probeVersions;
	std::map<std::wstring, terminal::PowerShellFileStamp> stamps;
	std::map<std::wstring, std::wstring> canonicalPaths;
	std::vector<unsigned int> probeTimeouts;
	std::map<std::wstring, bool> amd64;
	unsigned int metadataCalls = 0;
	std::atomic<unsigned int> activeProbes = 0;
	std::atomic<unsigned int> maxActiveProbes = 0;
	unsigned int probeDelayMs = 0;
	std::mutex probeMutex;
	bool failNextProbe = false;
};

class ScopedTestFile final {
public:
	explicit ScopedTestFile( std::wstring path ) : m_path(std::move(path))
	{
		m_handle = ::CreateFileW(m_path.c_str(), GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
			FILE_ATTRIBUTE_NORMAL, nullptr);
	}
	~ScopedTestFile()
	{
		if( m_handle != INVALID_HANDLE_VALUE ) ::CloseHandle(m_handle);
		::DeleteFileW(m_path.c_str());
	}

	ScopedTestFile( const ScopedTestFile& ) = delete;
	ScopedTestFile& operator=( const ScopedTestFile& ) = delete;

	[[nodiscard]] bool IsOpen() const { return m_handle != INVALID_HANDLE_VALUE; }
	[[nodiscard]] const std::wstring& Path() const { return m_path; }

private:
	std::wstring m_path;
	HANDLE m_handle = INVALID_HANDLE_VALUE;
};

std::wstring TempDirectoryPath()
{
	wchar_t tempPath[MAX_PATH]{};
	const DWORD tempLength = ::GetTempPathW(static_cast<DWORD>(std::size(tempPath)), tempPath);
	if( tempLength == 0 || tempLength >= std::size(tempPath) ) return {};
	wchar_t uniquePath[MAX_PATH]{};
	if( ::GetTempFileNameW(tempPath, L"sen", 0, uniquePath) == 0 ) return {};
	::DeleteFileW(uniquePath);
	return ::CreateDirectoryW(uniquePath, nullptr) ? std::wstring(uniquePath) : std::wstring{};
}

class ScopedTestDirectory final {
public:
	ScopedTestDirectory() : m_path(TempDirectoryPath()) {}
	~ScopedTestDirectory()
	{
		if( !m_path.empty() ) ::RemoveDirectoryW(m_path.c_str());
	}

	ScopedTestDirectory( const ScopedTestDirectory& ) = delete;
	ScopedTestDirectory& operator=( const ScopedTestDirectory& ) = delete;

	[[nodiscard]] bool IsValid() const { return !m_path.empty(); }
	[[nodiscard]] const std::wstring& Path() const { return m_path; }

private:
	std::wstring m_path;
};

class FakeProfileProvider final : public terminal::ITerminalProfileProvider {
public:
	void Offer(std::vector<terminal::TerminalProfile> profiles)
	{
		m_discovery = terminal::PowerShellDiscoveryResult(std::move(profiles));
	}
	[[nodiscard]] int DiscoverCalls() const noexcept { return m_discoverCalls; }
	[[nodiscard]] int Invalidations() const noexcept { return m_invalidations; }

	terminal::PowerShellDiscoveryResult DiscoverProfiles() override { ++m_discoverCalls; return m_discovery; }
	void InvalidateProfileCache() noexcept override { ++m_invalidations; }

private:
	terminal::PowerShellDiscoveryResult m_discovery;
	int m_discoverCalls = 0;
	int m_invalidations = 0;
};

TEST(PowerShellLocator, LongVersionFieldsStillAdvanceToTheNextComponent)
{
	const auto version = terminal::PowerShellVersion::Parse(L"7.123456789123456789.3.4-preview");
	ASSERT_TRUE(version);
	EXPECT_EQ(7u, version->Major());
	EXPECT_EQ(123456789u, version->Minor());
	EXPECT_EQ(3u, version->Patch());
	EXPECT_EQ(4u, version->Revision());
	EXPECT_TRUE(version->IsPreview());
}

TEST(PowerShellLocator, ExplicitOlderProfileWinsOverNewerStable)
{
	FakeProvider provider;
	provider.Install(terminal::EPowerShellSource::UserProfile, L"C:\\Users\\A Name\\pwsh.exe", L"7.4.0");
	provider.Install(terminal::EPowerShellSource::ProgramFiles, L"C:\\Program Files\\PowerShell\\7\\pwsh.exe", L"7.5.0");
	provider.AddCandidate(terminal::EPowerShellSource::ProgramFiles, L"c:\\users\\a name\\PWSH.exe");
	terminal::PowerShellLocator locator(provider);
	const auto result = locator.Discover();
	ASSERT_EQ(2u, result.Candidates().size());
	ASSERT_TRUE(result.DefaultCandidate());
	EXPECT_EQ(L"C:\\Users\\A Name\\pwsh.exe", result.DefaultCandidate()->Path());
	EXPECT_TRUE(result.DefaultCandidate()->ExplicitlyConfigured());
}

TEST(PowerShellLocator, CanonicalDuplicateRetainsExplicitProfilePriority)
{
	FakeProvider provider;
	const std::wstring explicitAlias = L"C:\\Tools\\pwsh.exe";
	const std::wstring installedPath = L"C:\\Program Files\\PowerShell\\7\\pwsh.exe";
	provider.AddCandidate(terminal::EPowerShellSource::UserProfile, explicitAlias);
	provider.Alias(explicitAlias, installedPath);
	provider.Install(terminal::EPowerShellSource::ProgramFiles, installedPath, L"7.6.3");

	terminal::PowerShellLocator locator(provider);
	const auto result = locator.Discover();
	ASSERT_EQ(1u, result.Candidates().size());
	EXPECT_EQ(installedPath, result.Candidates().front().Path());
	EXPECT_TRUE(result.Candidates().front().ExplicitlyConfigured());
	EXPECT_EQ(terminal::EPowerShellSource::UserProfile, result.Candidates().front().Source());
	ASSERT_TRUE(result.DefaultCandidate());
	EXPECT_EQ(installedPath, result.DefaultCandidate()->Path());
}

TEST(PowerShellLocator, InvalidExplicitProfileFallsBackToHighestStable)
{
	FakeProvider provider;
	provider.AddCandidate(terminal::EPowerShellSource::UserProfile, L"x86-explicit.exe");
	provider.RejectArchitecture(L"x86-explicit.exe");
	provider.Install(terminal::EPowerShellSource::ProgramFiles, L"stable.exe", L"7.6.3");

	terminal::PowerShellLocator locator(provider);
	const auto result = locator.Discover();
	ASSERT_TRUE(result.DefaultCandidate());
	EXPECT_EQ(L"stable.exe", result.DefaultCandidate()->Path());
	EXPECT_FALSE(result.DefaultCandidate()->ExplicitlyConfigured());
}

TEST(PowerShellLocator, PicksHighestStableWhileLeavingPreviewSelectable)
{
	FakeProvider provider;
	provider.Install(terminal::EPowerShellSource::ProgramFiles, L"stable.exe", L"PowerShell 7.4.2");
	provider.Install(terminal::EPowerShellSource::ProgramFiles, L"preview.exe", L"7.5.0-preview.3");
	terminal::PowerShellLocator locator(provider);
	const auto result = locator.Discover();
	ASSERT_TRUE(result.DefaultCandidate());
	EXPECT_EQ(L"stable.exe", result.DefaultCandidate()->Path());
	ASSERT_EQ(2u, result.Candidates().size());
	EXPECT_EQ(terminal::EPowerShellChannel::Preview, result.Candidates()[1].Channel());
}

TEST(PowerShellLocator, UsesLegacyOnlyWhenNoStableExists)
{
	FakeProvider provider;
	provider.Install(terminal::EPowerShellSource::ProgramFiles, L"preview.exe", L"7.5.0-preview.1");
	provider.Install(terminal::EPowerShellSource::LegacySystem, L"legacy.exe", L"5.1.19041.1");
	terminal::PowerShellLocator locator(provider);
	const auto result = locator.Discover();
	ASSERT_TRUE(result.DefaultCandidate());
	EXPECT_EQ(L"legacy.exe", result.DefaultCandidate()->Path());
	EXPECT_EQ(terminal::EPowerShellChannel::Legacy, result.DefaultCandidate()->Channel());
}

TEST(PowerShellLocator, NeverTreatsWindowsPowerShellAsPowerShell7Stable)
{
	FakeProvider provider;
	provider.Install(terminal::EPowerShellSource::UserProfile,
		L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe", L"10.0.26100.1");
	terminal::PowerShellLocator locator(provider);
	const auto result = locator.Discover();
	ASSERT_TRUE(result.DefaultCandidate());
	EXPECT_EQ(terminal::EPowerShellChannel::Legacy, result.DefaultCandidate()->Channel());
}

TEST(PowerShellLocator, RecognizesPreviewFromInstallPathWhenMetadataLacksSuffix)
{
	FakeProvider provider;
	provider.Install(terminal::EPowerShellSource::ProgramFiles,
		L"C:\\Program Files\\PowerShell\\7-preview\\pwsh.exe", L"7.7.0.0");
	terminal::PowerShellLocator locator(provider);
	const auto result = locator.Discover();
	ASSERT_EQ(1u, result.Candidates().size());
	EXPECT_EQ(terminal::EPowerShellChannel::Preview, result.Candidates().front().Channel());
	EXPECT_FALSE(result.DefaultCandidate());
}

TEST(PowerShellLocator, RejectsNonAmd64Executables)
{
	FakeProvider provider;
	provider.AddCandidate(terminal::EPowerShellSource::ProgramFiles, L"arm64.exe");
	provider.RejectArchitecture(L"arm64.exe");
	provider.Install(terminal::EPowerShellSource::ProgramFiles, L"amd64.exe", L"7.4.0");
	terminal::PowerShellLocator locator(provider);
	const auto result = locator.Discover();
	ASSERT_EQ(1u, result.Candidates().size());
	EXPECT_EQ(L"amd64.exe", result.Candidates().front().Path());
}

TEST(PowerShellLocator, CapsCandidatesAndBoundsUnknownVersionProbe)
{
	FakeProvider provider;
	for( int i = 0; i != 40; ++i ) provider.AddCandidate(terminal::EPowerShellSource::ProgramFiles, L"candidate" + std::to_wstring(i) + L".exe");
	provider.ProbeReturns(L"candidate0.exe", L"7.4.0");
	terminal::PowerShellLocator locator(provider);
	const auto result = locator.Discover();
	EXPECT_LE(provider.MetadataCalls(), terminal::PowerShellLocator::kCandidateLimit);
	ASSERT_FALSE(provider.ProbeTimeouts().empty());
	for( const auto timeout : provider.ProbeTimeouts() ) EXPECT_EQ(2000u, timeout);
}

TEST(PowerShellLocator, ProbeExceptionDoesNotPoisonTheFileStampCache)
{
	FakeProvider provider;
	provider.AddCandidate(terminal::EPowerShellSource::ProgramFiles, L"probe.exe");
	provider.ProbeReturns(L"probe.exe", L"7.6.2");
	provider.FailNextProbe();
	terminal::PowerShellLocator locator(provider);
	EXPECT_TRUE(locator.Discover().Candidates().empty());
	EXPECT_EQ(1u, locator.Discover().Candidates().size());
	EXPECT_EQ(1u, locator.Discover().Candidates().size());
	EXPECT_EQ(2u, provider.ProbeTimeouts().size());
	EXPECT_EQ(0u, provider.ActiveProbes());
}

TEST(PowerShellLocator, RunsAtMostTwoUnknownVersionProbesConcurrently)
{
	FakeProvider provider;
	provider.DelayProbes(20);
	for( int i = 0; i != 6; ++i ) {
		const auto path = L"probe" + std::to_wstring(i) + L".exe";
		provider.AddCandidate(terminal::EPowerShellSource::ProgramFiles, path);
		provider.ProbeReturns(path, L"7.6." + std::to_wstring(i));
	}
	terminal::PowerShellLocator locator(provider);
	const auto result = locator.Discover();
	EXPECT_EQ(6u, result.Candidates().size());
	EXPECT_GE(provider.PeakProbes(), 1u);
	EXPECT_LE(provider.PeakProbes(), terminal::PowerShellLocator::kMaxConcurrentVersionProbes);
}

TEST(PowerShellLocator, DoesNotProbeUntrustedPathCandidateWithoutMetadata)
{
	FakeProvider provider;
	provider.AddCandidate(terminal::EPowerShellSource::Path, L"untrusted-path.exe");
	provider.ProbeReturns(L"untrusted-path.exe", L"7.6.3");
	terminal::PowerShellLocator locator(provider);

	const auto result = locator.Discover();
	EXPECT_TRUE(result.Candidates().empty());
	EXPECT_TRUE(provider.ProbeTimeouts().empty());
}

TEST(WindowsExecutableResolver, RejectsEmptyPathEntryInsteadOfCurrentDirectory)
{
	std::vector<std::wstring> candidates;
	const auto candidateResolver = [&candidates]( std::wstring_view candidate ) -> std::optional<std::wstring> {
		candidates.emplace_back(candidate);
		return std::nullopt;
	};

	const auto result = platform::ResolveWindowsExecutableFromPath(
		L"pwsh.exe", L";C:\\path-that-does-not-exist", candidateResolver);
	EXPECT_FALSE(result.has_value());
	ASSERT_EQ(1u, candidates.size());
	EXPECT_EQ(L"C:\\path-that-does-not-exist\\pwsh.exe", candidates.front());
}

TEST(WindowsExecutableResolver, RejectsRelativePathEntry)
{
	std::vector<std::wstring> candidates;
	const auto candidateResolver = [&candidates]( std::wstring_view candidate ) -> std::optional<std::wstring> {
		candidates.emplace_back(candidate);
		return std::nullopt;
	};

	const auto result = platform::ResolveWindowsExecutableFromPath(
		L"pwsh.exe", L".;C:\\path-that-does-not-exist", candidateResolver);
	EXPECT_FALSE(result.has_value());
	ASSERT_EQ(1u, candidates.size());
	EXPECT_EQ(L"C:\\path-that-does-not-exist\\pwsh.exe", candidates.front());
}

TEST(WindowsExecutableResolver, AcceptsQuotedAbsolutePathEntryWithoutUsingCurrentDirectory)
{
	std::vector<std::wstring> candidates;
	const auto candidateResolver = [&candidates]( std::wstring_view candidate ) -> std::optional<std::wstring> {
		candidates.emplace_back(candidate);
		return std::wstring(candidate);
	};

	const auto result = platform::ResolveWindowsExecutableFromPath(
		L"pwsh.exe", L"\"C:\\Program Files\\PowerShell\\7\"", candidateResolver);
	ASSERT_TRUE(result.has_value());
	EXPECT_EQ(L"C:\\Program Files\\PowerShell\\7\\pwsh.exe", *result);
	ASSERT_EQ(1u, candidates.size());
}

TEST(WindowsExecutableResolver, FindsExistingAbsolutePathCandidate)
{
	ScopedTestDirectory directory;
	ASSERT_TRUE(directory.IsValid());
	const auto executableName = L"pwsh.exe";
	ScopedTestFile executable(directory.Path() + L"\\" + executableName);
	ASSERT_TRUE(executable.IsOpen());

	const auto result = platform::ResolveWindowsExecutableFromPath(executableName, directory.Path());
	ASSERT_TRUE(result.has_value());
	EXPECT_TRUE(platform::IsAbsoluteWindowsPath(*result));
	wchar_t longPath[32768]{};
	const DWORD longPathLength = ::GetLongPathNameW(executable.Path().c_str(), longPath, static_cast<DWORD>(std::size(longPath)));
	ASSERT_GT(longPathLength, 0u);
	ASSERT_LT(longPathLength, std::size(longPath));
	EXPECT_EQ(0, _wcsicmp(result->c_str(), std::wstring(longPath, longPathLength).c_str()));
}

TEST(PowerShellLocator, CachesVersionByPathStampAndVersion)
{
	FakeProvider provider;
	provider.Install(terminal::EPowerShellSource::Path, L"cached.exe", L"7.4.0");
	terminal::PowerShellLocator locator(provider);
	locator.Discover(); locator.Discover();
	EXPECT_EQ(1u, provider.MetadataCalls());
}

TEST(PowerShellLocator, RefreshesCachedVersionWhenFileStampChanges)
{
	FakeProvider provider;
	provider.AddCandidate(terminal::EPowerShellSource::Path, L"cached.exe");
	provider.ReplaceFile(L"cached.exe", { 100, 1 }, L"7.4.0");
	terminal::PowerShellLocator locator(provider);
	locator.Discover();
	provider.ReplaceFile(L"cached.exe", { 101, 2 }, L"7.6.3");
	const auto refreshed = locator.Discover();
	EXPECT_EQ(2u, provider.MetadataCalls());
	ASSERT_TRUE(refreshed.DefaultCandidate());
	EXPECT_EQ(7u, refreshed.DefaultCandidate()->Version().Major());
	EXPECT_EQ(6u, refreshed.DefaultCandidate()->Version().Minor());
	EXPECT_EQ(3u, refreshed.DefaultCandidate()->Version().Patch());
}

TEST(TerminalProfileCatalog, UsesStableByDefaultAndAllowsExplicitPreviewSelection)
{
	FakeProfileProvider provider;
	const terminal::TerminalProfile stable{ L"stable.exe", { 7, 6, 3 }, terminal::EPowerShellSource::ProgramFiles,
		terminal::TerminalChannel::Stable };
	const terminal::TerminalProfile preview{ L"preview.exe", { 7, 7, 0, 0, true }, terminal::EPowerShellSource::ProgramFiles,
		terminal::TerminalChannel::Preview };
	provider.Offer({ stable, preview });
	terminal::TerminalProfileCatalog catalog(provider);

	ASSERT_EQ(L"stable.exe", catalog.ResolveProfile()->Path());
	EXPECT_TRUE(catalog.SelectProfile(L"PREVIEW.EXE"));
	ASSERT_EQ(L"preview.exe", catalog.ResolveProfile()->Path());
	EXPECT_EQ(1, provider.DiscoverCalls());
}

TEST(TerminalProfileCatalog, RedetectPreservesAvailableSelectionAndFallsBackWhenRemoved)
{
	FakeProfileProvider provider;
	const terminal::TerminalProfile stable{ L"stable.exe", { 7, 6, 3 }, terminal::EPowerShellSource::ProgramFiles,
		terminal::TerminalChannel::Stable };
	const terminal::TerminalProfile preview{ L"preview.exe", { 7, 7, 0, 0, true }, terminal::EPowerShellSource::ProgramFiles,
		terminal::TerminalChannel::Preview };
	provider.Offer({ stable, preview });
	terminal::TerminalProfileCatalog catalog(provider);
	ASSERT_TRUE(catalog.SelectProfile(preview.Path()));

	catalog.Redetect();
	ASSERT_EQ(preview.Path(), catalog.ResolveProfile()->Path());
	provider.Offer({ stable });
	catalog.Redetect();
	ASSERT_EQ(stable.Path(), catalog.ResolveProfile()->Path());
	EXPECT_EQ(2, provider.Invalidations());
}

} // namespace
