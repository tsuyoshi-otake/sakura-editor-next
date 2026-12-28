/*! @file */
#include <sakura/harnessbridge/HarnessBridgeEndpoint.h>

#include <sakura/harnessbridge/HarnessBridgeSecurity.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace platform::harnessbridge {
namespace {

constexpr std::size_t kProfileCapacity = 128;
constexpr std::size_t kPipeCapacity = 256;
constexpr std::uint32_t kSharedMagic = 0x44425048u; // HPBD

//! The mapped ABI contains no process-local pointers. Keep all writes between
//! the odd/even sequence updates and decode strings only from a stable copy.
class WireBlock final {
	std::uint32_t magic{};
	std::uint16_t version{};
	volatile LONG sequence{};
	std::uint32_t lifecycle{};
	std::uint64_t profileGeneration{};
	std::uint64_t bridgeEpoch{};
	std::uint64_t runtimeGeneration{};
	std::uint32_t serverPid{};
	std::uint64_t serverProcessCreationTime{};
	std::uint16_t protocolMajor{};
	std::uint16_t protocolMinor{};
	std::uint8_t editorId[16]{};
	std::uint8_t bridgeId[16]{};
	wchar_t endpointHash[65]{};
	wchar_t profileId[kProfileCapacity]{};
	wchar_t pipeName[kPipeCapacity]{};

public:
	[[nodiscard]] bool Publish(const HarnessEditorEndpointDescriptor& descriptor, EHarnessBridgeLifecycle state) noexcept;
	[[nodiscard]] std::optional<HarnessEditorEndpointDescriptor> Snapshot() const;
};
static_assert(std::is_standard_layout_v<WireBlock> && std::is_trivially_copyable_v<WireBlock>);
static_assert(std::is_nothrow_default_constructible_v<WireBlock> && std::is_trivially_destructible_v<WireBlock>);
static_assert(sizeof(WireBlock) == 992, "Harness Bridge descriptor v1 ABI");

template<std::size_t N>
bool CopyString(wchar_t (&destination)[N], const std::wstring& value) noexcept
{
	if (value.empty() || value.size() >= N) return false;
	std::fill(std::begin(destination), std::end(destination), L'\0');
	std::copy(value.begin(), value.end(), destination);
	return true;
}

template<std::size_t N>
bool ReadString(const wchar_t (&source)[N], std::wstring& value)
{
	const auto* end = std::find(std::begin(source), std::end(source), L'\0');
	if (end == std::end(source)) return false;
	value.assign(source, end);
	return !value.empty();
}

bool IsLive(const std::uint32_t pid) noexcept
{
	if (!pid) return false;
	HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
	if (!process) return false;
	DWORD exitCode = STILL_ACTIVE;
	const bool ok = ::GetExitCodeProcess(process, &exitCode) != FALSE && exitCode == STILL_ACTIVE;
	::CloseHandle(process);
	return ok;
}

bool MatchesCreationTime(const std::uint32_t pid, const std::uint64_t expected) noexcept
{
	if (!expected) return false;
	HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!process) return false;
	FILETIME creation{}, exitTime{}, kernel{}, user{};
	const bool ok = ::GetProcessTimes(process, &creation, &exitTime, &kernel, &user) != FALSE;
	::CloseHandle(process);
	if (!ok) return false;
	ULARGE_INTEGER value{};
	value.LowPart = creation.dwLowDateTime;
	value.HighPart = creation.dwHighDateTime;
	return value.QuadPart == expected;
}

bool IsKnownLifecycle(const EHarnessBridgeLifecycle lifecycle) noexcept
{
	return lifecycle == EHarnessBridgeLifecycle::Starting || lifecycle == EHarnessBridgeLifecycle::Accepting
		|| lifecycle == EHarnessBridgeLifecycle::Stopping || lifecycle == EHarnessBridgeLifecycle::Stopped;
}

bool WireBlock::Publish(const HarnessEditorEndpointDescriptor& descriptor, EHarnessBridgeLifecycle state) noexcept
{
	if (::InterlockedIncrement(&sequence) % 2 == 0) ::InterlockedIncrement(&sequence);
	magic = kSharedMagic;
	version = kHarnessBridgeEndpointDescriptorVersion;
	lifecycle = static_cast<std::uint32_t>(state);
	profileGeneration = descriptor.profileGeneration;
	bridgeEpoch = descriptor.bridgeEpoch;
	runtimeGeneration = descriptor.runtimeGeneration;
	serverPid = descriptor.serverPid;
	serverProcessCreationTime = descriptor.serverProcessCreationTime;
	protocolMajor = descriptor.protocolMajor;
	protocolMinor = descriptor.protocolMinor;
	std::copy(descriptor.editorId.begin(), descriptor.editorId.end(), std::begin(editorId));
	std::copy(descriptor.bridgeId.begin(), descriptor.bridgeId.end(), std::begin(bridgeId));
	const bool copied = CopyString(endpointHash, descriptor.endpointHash)
		&& CopyString(profileId, descriptor.profileId) && CopyString(pipeName, descriptor.pipeName);
	::MemoryBarrier();
	::InterlockedIncrement(&sequence);
	return copied;
}

std::optional<HarnessEditorEndpointDescriptor> WireBlock::Snapshot() const
{
	for (int read = 0; read < 16; ++read) {
		const LONG before = sequence;
		if (before & 1) continue;
		WireBlock copy{};
		std::memcpy(&copy, this, sizeof(copy));
		::MemoryBarrier();
		if (before != sequence || (copy.sequence & 1) || copy.magic != kSharedMagic) continue;
		std::wstring hash, profile, pipe;
		if (!ReadString(copy.endpointHash, hash) || !ReadString(copy.profileId, profile)
			|| !ReadString(copy.pipeName, pipe)) return std::nullopt;
		return HarnessEditorEndpointDescriptor{
			.descriptorVersion = copy.version, .endpointHash = std::move(hash), .profileId = std::move(profile),
			.editorId = std::to_array(copy.editorId), .bridgeId = std::to_array(copy.bridgeId),
			.profileGeneration = copy.profileGeneration, .bridgeEpoch = copy.bridgeEpoch,
			.runtimeGeneration = copy.runtimeGeneration, .lifecycle = static_cast<EHarnessBridgeLifecycle>(copy.lifecycle),
			.serverPid = copy.serverPid, .serverProcessCreationTime = copy.serverProcessCreationTime,
			.pipeName = std::move(pipe), .protocolMajor = copy.protocolMajor, .protocolMinor = copy.protocolMinor,
		};
	}
	return std::nullopt;
}

} // namespace

bool ValidateHarnessBridgeEndpointDescriptor(const HarnessEditorEndpointDescriptor& descriptor,
	const HarnessBridgeEndpointReadRequirements& requirements) noexcept
{
	if (descriptor.descriptorVersion != kHarnessBridgeEndpointDescriptorVersion
		|| descriptor.endpointHash.size() != 64
		|| !IsKnownLifecycle(descriptor.lifecycle)
		|| !IsSafeHarnessPipeName(descriptor.pipeName) || !descriptor.pipeName.ends_with(descriptor.endpointHash)
		|| descriptor.profileId.empty() || descriptor.profileId.size() >= kProfileCapacity
		|| descriptor.profileId.find(L'\0') != std::wstring::npos
		|| descriptor.serverPid == 0 || descriptor.bridgeEpoch == 0 || descriptor.runtimeGeneration == 0
		|| descriptor.profileGeneration == 0 || descriptor.protocolMajor == 0) return false;
	if (std::all_of(descriptor.editorId.begin(), descriptor.editorId.end(), [](const auto b) { return b == 0; })
		|| std::all_of(descriptor.bridgeId.begin(), descriptor.bridgeId.end(), [](const auto b) { return b == 0; })) return false;
	if (!requirements.expectedEndpointHash.empty() && descriptor.endpointHash != requirements.expectedEndpointHash) return false;
	if (descriptor.bridgeEpoch < requirements.minimumBridgeEpoch) return false;
	return true;
}

CHarnessBridgeEndpointPublisher::~CHarnessBridgeEndpointPublisher()
{
	Close();
}

bool CHarnessBridgeEndpointPublisher::Create(const HarnessEditorEndpointDescriptor& descriptor,
	std::wstring& diagnostic)
{
	Close();
	HarnessBridgeEndpointReadRequirements requirements{ descriptor.endpointHash, 0, false };
	if (!ValidateHarnessBridgeEndpointDescriptor(descriptor, requirements)
		|| descriptor.lifecycle != EHarnessBridgeLifecycle::Starting) {
		diagnostic = L"Invalid Harness Bridge endpoint descriptor";
		return false;
	}
	const auto mappingName = BuildHarnessEndpointMappingName(descriptor.endpointHash);
	if (mappingName.empty()) { diagnostic = L"Invalid endpoint hash"; return false; }
	HarnessBridgeSecurityAttributes security;
	if (!security.Initialize(diagnostic)) return false;
	// Allocate the immutable descriptor before acquiring any mapping handle.
	m_descriptor.emplace(descriptor);
	m_mapping = ::CreateFileMappingW(INVALID_HANDLE_VALUE, security.Attributes(), PAGE_READWRITE,
		0, static_cast<DWORD>(sizeof(WireBlock)), mappingName.c_str());
	if (!m_mapping) { Close(); diagnostic = L"CreateFileMapping failed"; return false; }
	if (::GetLastError() == ERROR_ALREADY_EXISTS) {
		Close();
		diagnostic = L"Harness Bridge endpoint already exists";
		return false;
	}
	m_block = ::MapViewOfFile(m_mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(WireBlock));
	if (!m_block) { Close(); diagnostic = L"MapViewOfFile failed"; return false; }
	// Only the publisher starts the zero-initialized block's lifetime.
	// Readers map a live descriptor and must never reset its sequence.
	(void)std::construct_at(static_cast<WireBlock*>(m_block));
	if (!Publish(EHarnessBridgeLifecycle::Starting, diagnostic)) { Close(); return false; }
	diagnostic.clear();
	return true;
}

bool CHarnessBridgeEndpointPublisher::Publish(const EHarnessBridgeLifecycle lifecycle, std::wstring& diagnostic)
{
	if (!m_block || !m_mapping || !m_descriptor) { diagnostic = L"Endpoint is closed"; return false; }
	if (!IsKnownLifecycle(lifecycle)) {
		diagnostic = L"Invalid endpoint lifecycle";
		return false;
	}
	if (!static_cast<WireBlock*>(m_block)->Publish(*m_descriptor, lifecycle)) {
		diagnostic = L"Endpoint descriptor string is too long";
		return false;
	}
	diagnostic.clear();
	return true;
}

void CHarnessBridgeEndpointPublisher::Close() noexcept
{
	if (m_block) ::UnmapViewOfFile(m_block);
	if (m_mapping) ::CloseHandle(m_mapping);
	m_block = nullptr;
	m_mapping = nullptr;
	m_descriptor.reset();
}

CHarnessBridgeEndpointReader::~CHarnessBridgeEndpointReader()
{
	Close();
}

HarnessBridgeEndpointReadResult CHarnessBridgeEndpointReader::Read(
	const std::wstring& mappingName, const HarnessBridgeEndpointReadRequirements& requirements)
{
	using Disposition = EHarnessBridgeEndpointDisposition;
	if (!IsSafeHarnessEndpointMappingName(mappingName)) return { Disposition::InvalidDescriptor, {} };
	for (int attempt = 0; attempt < 2; ++attempt) {
		if (!m_mapping) {
			m_mapping = ::OpenFileMappingW(FILE_MAP_READ | READ_CONTROL, FALSE, mappingName.c_str());
			if (!m_mapping) {
				const auto error = ::GetLastError();
				return { error == ERROR_FILE_NOT_FOUND ? Disposition::NotPublished
					: error == ERROR_ACCESS_DENIED ? Disposition::AccessDenied
					: Disposition::ResourceOrIoFailure, {} };
			}
			std::wstring diagnostic;
			if (!VerifyHarnessCurrentUserOnlyDacl(m_mapping, diagnostic)) {
				Close();
				return { Disposition::SecurityRejected, {} };
			}
			m_view = ::MapViewOfFile(m_mapping, FILE_MAP_READ, 0, 0, sizeof(WireBlock));
			if (!m_view) { Close(); return { Disposition::ResourceOrIoFailure, {} }; }
		}
		try {
			const auto descriptor = static_cast<const WireBlock*>(m_view)->Snapshot();
			if (!descriptor) return { Disposition::Busy, {} };
			if (!ValidateHarnessBridgeEndpointDescriptor(*descriptor, requirements)) {
				Close();
				if (attempt == 0) continue;
				return { Disposition::InvalidDescriptor, {} };
			}
			if (descriptor->lifecycle != EHarnessBridgeLifecycle::Accepting)
				return { descriptor->lifecycle == EHarnessBridgeLifecycle::Stopped
					? Disposition::Closed : Disposition::NotAccepting, {} };
			if (requirements.requireLiveServer && (!IsLive(descriptor->serverPid)
				|| !MatchesCreationTime(descriptor->serverPid, descriptor->serverProcessCreationTime))) {
				Close();
				return { Disposition::DeadOrStale, {} };
			}
			return { Disposition::Discovered, descriptor };
		} catch (const std::bad_alloc&) {
			Close();
			return { Disposition::ResourceOrIoFailure, {} };
		}
	}
	return { Disposition::InvalidDescriptor, {} };
}

void CHarnessBridgeEndpointReader::Close() noexcept
{
	if (m_view) ::UnmapViewOfFile(m_view);
	if (m_mapping) ::CloseHandle(m_mapping);
	m_view = nullptr;
	m_mapping = nullptr;
}

} // namespace platform::harnessbridge
