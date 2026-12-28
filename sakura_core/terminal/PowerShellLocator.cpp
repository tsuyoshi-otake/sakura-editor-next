/*! @file */
#include "StdAfx.h"
#include "terminal/PowerShellLocator.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cwctype>
#include <future>
#include <iterator>
#include <ranges>
#include <system_error>
#include <unordered_set>
#include <windows.h>
#include <winver.h>

#include "platform/Windows11Platform.h"
#include "platform/process/ChildProcessLaunch.h"
#include "platform/process/InheritedHandleList.h"
#include "platform/process/WindowsExecutableResolver.h"


namespace terminal {
namespace {

constexpr std::array<EPowerShellSource, 6> kSourceOrder = {
	EPowerShellSource::UserProfile, EPowerShellSource::ProgramFiles,
	EPowerShellSource::AppPaths, EPowerShellSource::WindowsApps,
	EPowerShellSource::LegacySystem, EPowerShellSource::Path,
};

std::wstring Lower( std::wstring value )
{
	std::transform( value.begin(), value.end(), value.begin(), []( wchar_t c ) { return static_cast<wchar_t>(std::towlower(c)); } );
	return value;
}

bool IsLegacyPath( EPowerShellSource source, const std::wstring& path, const PowerShellVersion& version )
{
	if( source == EPowerShellSource::LegacySystem || version.Major() <= 5 ) return true;
	const auto lower = Lower(path);
	const auto slash = lower.find_last_of(L"\\/");
	return lower.substr(slash == std::wstring::npos ? 0 : slash + 1) == L"powershell.exe";
}

bool IsPreviewText( const std::wstring& value )
{
	const auto lower = Lower(value);
	return lower.find(L"preview") != std::wstring::npos || lower.find(L"-rc") != std::wstring::npos || lower.find(L"-beta") != std::wstring::npos || lower.find(L"-alpha") != std::wstring::npos;
}

std::wstring GetEnvironment( const wchar_t* name )
{
	const DWORD required = ::GetEnvironmentVariableW( name, nullptr, 0 );
	if( required == 0 ) return {};
	std::wstring value( required, L'\0' );
	if( ::GetEnvironmentVariableW( name, value.data(), required ) == 0 ) return {};
	value.resize( value.find(L'\0') );
	return value;
}

void AddIfPresent( std::vector<std::wstring>& paths, const std::wstring& path )
{
	if( !path.empty() && ::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES ) paths.push_back(path);
}

std::wstring ReadAppPath( HKEY hive, const wchar_t* executable )
{
	const std::wstring key = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" + std::wstring(executable);
	wchar_t value[32768]{};
	DWORD bytes = sizeof(value);
	if( ::RegGetValueW(hive, key.c_str(), nullptr, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, value, &bytes) != ERROR_SUCCESS ) return {};
	std::wstring result(value);
	if( !result.empty() && result.front() == L'\"' ) {
		const auto end = result.find(L'\"', 1);
		return end == std::wstring::npos ? std::wstring{} : result.substr(1, end - 1);
	}
	const auto exe = Lower(result).find(L".exe");
	return exe == std::wstring::npos ? result : result.substr(0, exe + 4);
}

} // namespace

std::optional<PowerShellVersion> PowerShellVersion::Parse( const std::wstring& text )
{
	const auto firstDigit = std::find_if(text.begin(), text.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
	if (firstDigit == text.end()) return std::nullopt;
	auto position = static_cast<std::size_t>(firstDigit - text.begin());
	std::array<unsigned int, 4> parts{};
	for (auto& part : parts) {
		if (position >= text.size() || !std::iswdigit(text[position])) break;
		while (position < text.size() && std::iswdigit(text[position])) {
			// Keep bounded numeric precision but always consume the whole field.
			const auto digit = static_cast<unsigned int>(text[position++] - L'0');
			if (part <= 99999999) part = part * 10 + digit;
		}
		if (position >= text.size() || text[position] != L'.') break;
		++position;
	}
	return PowerShellVersion(parts[0], parts[1], parts[2], parts[3], IsPreviewText(text));
}

PowerShellDiscoveryResult::PowerShellDiscoveryResult(std::vector<TerminalProfile> candidates)
	: m_candidates(std::move(candidates))
{
	// Group before sorting to retain the provider's input order for each
	// channel, including aliases that have already been de-duplicated.
	const auto preview = std::stable_partition(m_candidates.begin(), m_candidates.end(),
		[](const auto& profile) { return profile.Channel() == TerminalChannel::Stable; });
	const auto legacy = std::stable_partition(preview, m_candidates.end(),
		[](const auto& profile) { return profile.Channel() == TerminalChannel::Preview; });
	const auto newestFirst = [](const auto& left, const auto& right) { return right.Version() < left.Version(); };
	std::sort(m_candidates.begin(), preview, newestFirst);
	std::sort(preview, legacy, newestFirst);
	std::sort(legacy, m_candidates.end(), newestFirst);

	auto preferred = std::find_if(m_candidates.begin(), m_candidates.end(),
		[](const auto& profile) { return profile.ExplicitlyConfigured(); });
	if (preferred == m_candidates.end()) {
		preferred = preview != m_candidates.begin() ? m_candidates.begin() : legacy;
	}
	m_defaultIndex = static_cast<std::size_t>(preferred - m_candidates.begin());
}

PowerShellLocator::PowerShellLocator( IPowerShellLocatorProvider& provider ) : m_provider(provider) {}

PowerShellDiscoveryResult PowerShellLocator::Discover()
{
	class DiscoveredPath final {
	public:
		DiscoveredPath(EPowerShellSource source, const PowerShellCandidatePath& origin,
			std::wstring canonicalPath, std::wstring key, PowerShellFileStamp stamp,
			IPowerShellLocatorProvider& provider, VersionCache& cache)
			: m_source(source), m_explicit(origin.ExplicitlyConfigured()), m_path(std::move(canonicalPath)),
			  m_key(std::move(key)), m_stamp(stamp)
		{
			// A missing version means a probe is outstanding. An empty string is
			// a completed lookup with no usable version, including untrusted PATH.
			const auto cached = cache.find(m_key);
			if (cached != cache.end()) {
				if (const auto* version = cached->second.VersionAt(m_stamp)) {
					m_version = *version;
					return;
				}
			}
			auto productVersion = provider.GetProductVersion(m_path);
			if (origin.AllowsVersionProbe() && (!productVersion || productVersion->empty())) return;
			Complete(cache, std::move(productVersion));
		}

		void Complete(VersionCache& cache, std::optional<std::wstring> version)
		{
			m_version = std::move(version).value_or(L"");
			cache.insert_or_assign(m_key, CacheValue(m_stamp, *m_version));
		}

		[[nodiscard]] bool NeedsProbe() const noexcept { return !m_version.has_value(); }
		[[nodiscard]] const std::wstring& Path() const noexcept { return m_path; }
		[[nodiscard]] std::optional<TerminalProfile> Profile() &&
		{
			if (!m_version) return std::nullopt;
			const auto version = PowerShellVersion::Parse(*m_version);
			if (!version) return std::nullopt;
			const auto channel = IsLegacyPath(m_source, m_path, *version) ? TerminalChannel::Legacy
				: (version->IsPreview() || IsPreviewText(m_path) ? TerminalChannel::Preview : TerminalChannel::Stable);
			return TerminalProfile(std::move(m_path), *version, m_source, channel, m_explicit);
		}

	private:
		EPowerShellSource m_source;
		bool m_explicit;
		std::wstring m_path;
		std::wstring m_key;
		PowerShellFileStamp m_stamp;
		std::optional<std::wstring> m_version;
	};

	std::vector<DiscoveredPath> discovered;
	std::unordered_set<std::wstring> seen;
	for (const auto source : kSourceOrder) {
		for (const auto& candidate : m_provider.GetCandidatePaths(source)) {
			if (seen.size() >= kCandidateLimit) break;
			auto path = m_provider.CanonicalizePath(candidate.Path());
			auto key = Lower(path);
			if (path.empty() || seen.contains(key) || !m_provider.IsAmd64Executable(path)) continue;
			const auto stamp = m_provider.GetFileStamp(path);
			if (!stamp) continue;
			// Commit only valid paths. The explicit profile is visited before
			// any installation alias, so its priority survives de-duplication.
			seen.insert(key);
			discovered.emplace_back(source, candidate, std::move(path), std::move(key), *stamp, m_provider, m_cache);
		}
		if (seen.size() >= kCandidateLimit) break;
	}

	std::vector<std::size_t> probeIndices;
	std::ranges::copy_if(std::views::iota(std::size_t{}, discovered.size()), std::back_inserter(probeIndices),
		[&discovered](std::size_t index) { return discovered[index].NeedsProbe(); });
	for( std::size_t batch = 0; batch < probeIndices.size(); batch += kMaxConcurrentVersionProbes ) {
		const std::size_t count = std::min<std::size_t>(kMaxConcurrentVersionProbes, probeIndices.size() - batch);
		std::array<std::future<std::optional<std::wstring>>, kMaxConcurrentVersionProbes> probes;
		for( std::size_t offset = 0; offset < count; ++offset ) {
			const auto& path = discovered[probeIndices[batch + offset]].Path();
			try {
				probes[offset] = std::async(std::launch::async, [this, path] {
					return m_provider.ProbeVersion(path, kVersionProbeTimeoutMs);
				});
			} catch( const std::system_error& ) {
				// An unavailable worker leaves this slot empty for this discovery.
				continue;
			}
		}
		for( std::size_t offset = 0; offset < count; ++offset ) {
			auto& item = discovered[probeIndices[batch + offset]];
			if( !probes[offset].valid() ) continue;
			// A provider exception is transient. Do not turn it into a permanent
			// negative cache entry for this executable's unchanged file stamp.
			std::optional<std::wstring> version;
			if (!platform::foundation::CallbackBoundary::Try([&] {
				version = probes[offset].get();
			})) continue;
			item.Complete(m_cache, std::move(version));
		}
	}

	std::vector<PowerShellCandidate> candidates;
	candidates.reserve(discovered.size());
	for (auto& item : discovered) {
		if (auto profile = std::move(item).Profile()) candidates.push_back(std::move(*profile));
	}
	return PowerShellDiscoveryResult(std::move(candidates));
}

TerminalProfileCatalog::TerminalProfileCatalog( ITerminalProfileProvider& provider )
	: m_provider(provider)
{
}

void TerminalProfileCatalog::EnsureDiscovered()
{
	if( m_discovery ) return;
	m_discovery = m_provider.DiscoverProfiles();
	if( !m_selectedPath.empty() ) {
		const auto selected = Lower(m_selectedPath);
		const bool stillAvailable = std::any_of(m_discovery->Candidates().begin(), m_discovery->Candidates().end(),
			[&](const TerminalProfile& profile) { return Lower(profile.Path()) == selected; });
		if( !stillAvailable ) m_selectedPath.clear();
	}
}

std::vector<TerminalProfile> TerminalProfileCatalog::Profiles()
{
	EnsureDiscovered();
	return m_discovery->Candidates();
}

std::optional<TerminalProfile> TerminalProfileCatalog::ResolveProfile()
{
	EnsureDiscovered();
	if( !m_selectedPath.empty() ) {
		const auto selected = Lower(m_selectedPath);
		const auto found = std::find_if(m_discovery->Candidates().begin(), m_discovery->Candidates().end(),
			[&](const TerminalProfile& profile) { return Lower(profile.Path()) == selected; });
		if( found != m_discovery->Candidates().end() ) return *found;
	}
	if (const auto* preferred = m_discovery->DefaultCandidate()) return *preferred;
	return std::nullopt;
}

bool TerminalProfileCatalog::SelectProfile( std::wstring_view canonicalPath )
{
	EnsureDiscovered();
	const auto selected = Lower(std::wstring(canonicalPath));
	const auto found = std::find_if(m_discovery->Candidates().begin(), m_discovery->Candidates().end(),
		[&](const TerminalProfile& profile) { return Lower(profile.Path()) == selected; });
	if( found == m_discovery->Candidates().end() ) return false;
	m_selectedPath = found->Path();
	return true;
}

void TerminalProfileCatalog::Redetect()
{
	m_provider.InvalidateProfileCache();
	m_discovery.reset();
}

std::vector<std::wstring> NativePowerShellLocatorProvider::GetCandidates( EPowerShellSource source )
{
	std::vector<std::wstring> result;
	if( source == EPowerShellSource::UserProfile ) {
		AddIfPresent(result, GetEnvironment(L"POWERSHELL_EXE")); // Explicit user-scoped override, if configured.
	} else if( source == EPowerShellSource::ProgramFiles ) {
		const auto root = GetEnvironment(L"ProgramFiles");
		WIN32_FIND_DATAW find{};
		const auto wildcard = root + L"\\PowerShell\\*";
		HANDLE handle = ::FindFirstFileW(wildcard.c_str(), &find);
		if( handle != INVALID_HANDLE_VALUE ) {
			do {
				if( (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && wcscmp(find.cFileName, L".") != 0 && wcscmp(find.cFileName, L"..") != 0 ) {
					AddIfPresent(result, root + L"\\PowerShell\\" + find.cFileName + L"\\pwsh.exe");
				}
			} while( ::FindNextFileW(handle, &find) );
			::FindClose(handle);
		}
	} else if( source == EPowerShellSource::Path ) {
		if( const auto path = platform::ResolveWindowsExecutable(L"pwsh.exe") ) result.push_back(*path);
	} else if( source == EPowerShellSource::AppPaths ) {
		AddIfPresent(result, ReadAppPath(HKEY_CURRENT_USER, L"pwsh.exe"));
		AddIfPresent(result, ReadAppPath(HKEY_LOCAL_MACHINE, L"pwsh.exe"));
	} else if( source == EPowerShellSource::WindowsApps ) {
		const auto localAppData = GetEnvironment(L"LOCALAPPDATA");
		AddIfPresent(result, localAppData + L"\\Microsoft\\WindowsApps\\pwsh.exe");
	} else {
		const auto systemRoot = GetEnvironment(L"SystemRoot");
		AddIfPresent(result, systemRoot + L"\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
	}
	return result;
}

std::wstring NativePowerShellLocatorProvider::CanonicalizePath( const std::wstring& path )
{
	wchar_t buffer[32768]{};
	const DWORD length = ::GetFullPathNameW(path.c_str(), static_cast<DWORD>(std::size(buffer)), buffer, nullptr);
	if( length == 0 || length >= std::size(buffer) ) return {};
	HANDLE file = ::CreateFileW(buffer, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if( file == INVALID_HANDLE_VALUE ) return std::wstring(buffer, length);
	const DWORD finalLength = ::GetFinalPathNameByHandleW(file, buffer, static_cast<DWORD>(std::size(buffer)), FILE_NAME_NORMALIZED);
	::CloseHandle(file);
	if( finalLength == 0 || finalLength >= std::size(buffer) ) return {};
	std::wstring result(buffer, finalLength);
	if( result.rfind(L"\\\\?\\UNC\\", 0) == 0 ) result.replace(0, 8, L"\\\\");
	else if( result.rfind(L"\\\\?\\", 0) == 0 ) result.erase(0, 4);
	return result;
}

std::optional<PowerShellFileStamp> NativePowerShellLocatorProvider::GetFileStamp( const std::wstring& path )
{
	WIN32_FILE_ATTRIBUTE_DATA data{};
	if( !::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) ) return std::nullopt;
	ULARGE_INTEGER time{ .LowPart = data.ftLastWriteTime.dwLowDateTime, .HighPart = data.ftLastWriteTime.dwHighDateTime };
	ULARGE_INTEGER size{ .LowPart = data.nFileSizeLow, .HighPart = data.nFileSizeHigh };
	return PowerShellFileStamp{ size.QuadPart, time.QuadPart };
}

bool NativePowerShellLocatorProvider::IsAmd64Executable( const std::wstring& path )
{
	return platform::ReadPeMachineFromFile(path.c_str()) == platform::PeMachine::Amd64;
}

std::optional<std::wstring> NativePowerShellLocatorProvider::GetProductVersion( const std::wstring& path )
{
	DWORD unused = 0; const DWORD bytes = ::GetFileVersionInfoSizeW(path.c_str(), &unused);
	if( bytes == 0 ) return std::nullopt;
	std::vector<std::byte> data(bytes);
	if( !::GetFileVersionInfoW(path.c_str(), 0, bytes, data.data()) ) return std::nullopt;
	struct Translation { WORD language; WORD codePage; };
	Translation* translation = nullptr; UINT count = 0;
	if( ::VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&translation), &count) && count >= sizeof(Translation) ) {
		wchar_t key[64]{}; swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\ProductVersion", translation->language, translation->codePage);
		wchar_t* value = nullptr; UINT chars = 0;
		if( ::VerQueryValueW(data.data(), key, reinterpret_cast<void**>(&value), &chars) && value && chars > 1 ) return std::wstring(value);
	}
	VS_FIXEDFILEINFO* fixed = nullptr; UINT fixedSize = 0;
	if( ::VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&fixed), &fixedSize) && fixed && fixedSize >= sizeof(*fixed) ) {
		return std::to_wstring(HIWORD(fixed->dwProductVersionMS)) + L"." + std::to_wstring(LOWORD(fixed->dwProductVersionMS)) + L"." + std::to_wstring(HIWORD(fixed->dwProductVersionLS)) + L"." + std::to_wstring(LOWORD(fixed->dwProductVersionLS));
	}
	return std::nullopt;
}

std::optional<std::wstring> NativePowerShellLocatorProvider::ProbeVersion( const std::wstring& path, unsigned int timeoutMs )
{
	SECURITY_ATTRIBUTES security{ sizeof(security), nullptr, TRUE };
	HANDLE read = nullptr;
	HANDLE write = nullptr;
	if( !::CreatePipe(&read, &write, &security, 0) ) return std::nullopt;
	using Launch = platform::process::ChildProcessLaunch;
	Launch::Handle readEnd{ read };
	Launch::Handle writeEnd{ write };
	if( !::SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0) ) return std::nullopt;
	HANDLE nullInput = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if( nullInput == INVALID_HANDLE_VALUE ) return std::nullopt;
	Launch::Handle input{ nullInput };

	platform::process::InheritedHandleList handles;
	auto& startup = handles.StartupInfo();
	startup.dwFlags = STARTF_USESTDHANDLES;
	startup.hStdOutput = write;
	startup.hStdError = write;
	startup.hStdInput = nullInput;
	// Both the write end and NUL must reach the child. A partial list is
	// not a usable probe, even if building that list succeeded.
	if( !handles.Prepare() || handles.Handles().size() != 2 ) return std::nullopt;
	std::wstring command = L"\"" + path + L"\" -NoLogo -NoProfile -NonInteractive -Command \"$PSVersionTable.PSVersion.ToString()\"";
	Launch child;
	if( child.Start(path.c_str(), command.data(), handles, CREATE_NO_WINDOW, nullptr) != ERROR_SUCCESS ) {
		return std::nullopt;
	}
	input.reset(nullptr);
	writeEnd.reset(nullptr);
	const HANDLE process = child.Info().hProcess;
	const DWORD wait = ::WaitForSingleObject(process, timeoutMs);
	if( wait != WAIT_OBJECT_0 ) {
		::TerminateProcess(process, 1);
		::WaitForSingleObject(process, 250);
		return std::nullopt;
	}
	std::string bytes;
	char buffer[256];
	while( bytes.size() < 4096 ) {
		DWORD available = 0;
		if( !::PeekNamedPipe(readEnd.get(), nullptr, 0, nullptr, &available, nullptr) || available == 0 ) break;
		DWORD readCount = 0;
		const DWORD toRead = std::min<DWORD>(available, static_cast<DWORD>(sizeof(buffer)));
		if( !::ReadFile(readEnd.get(), buffer, toRead, &readCount, nullptr) || readCount == 0 ) break;
		bytes.append(buffer, readCount);
	}
	if( bytes.empty() ) return std::nullopt;
	return std::wstring(bytes.begin(), bytes.end()); // PowerShell emits ASCII digits and punctuation here.
}

} // namespace terminal
