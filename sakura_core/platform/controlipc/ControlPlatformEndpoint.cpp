/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include <sakura/controlipc/ControlPlatformEndpoint.h>

#include <sakura/controlipc/ControlIpcSecurity.h>
#include <sakura/security/CurrentUserSecurityAttributes.h>
#include <sakura/controlipc/ProfileAuthorityIdentity.h>

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <type_traits>
#include <utility>

namespace platform::controlipc {
namespace {

using ::platform::security::CurrentUserSecurityAttributes;

constexpr std::uint32_t kEndpointMagic = 0x50494353; // SCIP
//! Bump whenever the fixed shared-memory payload changes. Readers never
//! interpret a prior payload as this ABI.
constexpr std::uint32_t kEndpointVersion = 2;
constexpr std::size_t kProfileHashCharacters = 64;
constexpr std::size_t kPipeNameCharacters = 128;
constexpr std::wstring_view kControlPipePrefix = L"\\\\.\\pipe\\SakuraControl-";

class UniqueHandle final {
public:
	explicit UniqueHandle(HANDLE value = nullptr) noexcept : m_value(value) {}
	~UniqueHandle() { Reset(); }
	void Reset(HANDLE value = nullptr) noexcept
	{
		if (m_value && m_value != INVALID_HANDLE_VALUE) {
			::CloseHandle(m_value);
		}
		m_value = value;
	}
	UniqueHandle(const UniqueHandle&) = delete;
	UniqueHandle& operator=(const UniqueHandle&) = delete;
	[[nodiscard]] HANDLE Get() const noexcept { return m_value; }
	[[nodiscard]] HANDLE Release() noexcept { return std::exchange(m_value, nullptr); }

private:
	HANDLE m_value = nullptr;
};

template <std::size_t Count>
bool CopyExact(std::array<wchar_t, Count>& destination, std::wstring_view source) noexcept
{
	if (source.empty() || source.size() >= Count) {
		return false;
	}
	std::copy(source.begin(), source.end(), destination.begin());
	destination[source.size()] = L'\0';
	return true;
}

template <std::size_t Count>
std::optional<std::wstring> ReadExact(const std::array<wchar_t, Count>& source)
{
	const auto terminator = std::find(source.begin(), source.end(), L'\0');
	if (terminator == source.end() || terminator == source.begin() ||
		!std::all_of(std::next(terminator), source.end(), [](wchar_t character) { return character == L'\0'; })) {
		return std::nullopt;
	}
	return std::wstring(source.begin(), terminator);
}

template <std::size_t Count>
bool CopyExact(std::array<char, Count>& destination, std::string_view source) noexcept
{
	if (source.empty() || source.size() >= Count) {
		return false;
	}
	std::copy(source.begin(), source.end(), destination.begin());
	destination[source.size()] = '\0';
	return true;
}

template <std::size_t Count>
std::optional<std::string> ReadExact(const std::array<char, Count>& source)
{
	const auto terminator = std::find(source.begin(), source.end(), '\0');
	if (terminator == source.end() || terminator == source.begin() ||
		!std::all_of(std::next(terminator), source.end(), [](char character) { return character == '\0'; })) {
		return std::nullopt;
	}
	return std::string(source.begin(), terminator);
}

bool IsKnownLifecycle(ControlPlatformEndpointLifecycle lifecycle) noexcept
{
	return lifecycle == ControlPlatformEndpointLifecycle::Starting ||
		lifecycle == ControlPlatformEndpointLifecycle::Accepting ||
		lifecycle == ControlPlatformEndpointLifecycle::Stopping ||
		lifecycle == ControlPlatformEndpointLifecycle::Stopped;
}

bool IsLiveProcess(std::uint32_t processId) noexcept
{
	if (processId == 0) {
		return false;
	}
	UniqueHandle process(::OpenProcess(SYNCHRONIZE, FALSE, processId));
	if (!process.Get()) {
		return false;
	}
	return ::WaitForSingleObject(process.Get(), 0) == WAIT_TIMEOUT;
}

bool HasExpectedEndpointIdentity(
	const ControlPlatformEndpointSnapshot& snapshot,
	std::wstring_view expectedProfileHash) noexcept
{
	return !expectedProfileHash.empty() && snapshot.ProfileHash() == expectedProfileHash &&
		profiles::IsCanonicalProfileAuthorityId(snapshot.ProfileId()) && snapshot.ControlProcessId() != 0 &&
		snapshot.Generation() != 0 && IsKnownLifecycle(snapshot.Lifecycle()) &&
		IsSafeControlPipeName(snapshot.PipeName()) &&
		snapshot.PipeName().size() == kControlPipePrefix.size() + expectedProfileHash.size() &&
		snapshot.PipeName().starts_with(kControlPipePrefix) &&
		std::wstring_view(snapshot.PipeName()).substr(kControlPipePrefix.size()) == expectedProfileHash;
}

} // namespace

bool ControlPlatformEndpointSnapshot::MatchesAuthority(std::string_view expectedProfileId) const noexcept
{
	return profiles::IsCanonicalProfileAuthorityId(m_profileId) && m_profileId == expectedProfileId;
}

struct CControlPlatformEndpoint::SharedBlock {
	// Keep the ABI layout fixed. Publication only accepts a fully encoded
	// payload, and interpretation only happens on a stable seqlock copy.
	class Payload final {
	public:
		[[nodiscard]] static std::optional<Payload> Encode(const ControlPlatformEndpointSnapshot& snapshot) noexcept
		{
			Payload payload{};
			payload.magic = kEndpointMagic;
			payload.version = kEndpointVersion;
			payload.controlProcessId = snapshot.ControlProcessId();
			payload.lifecycle = static_cast<std::uint32_t>(snapshot.Lifecycle());
			payload.generation = snapshot.Generation();
			if (!CopyExact(payload.profileId, snapshot.ProfileId()) || !CopyExact(payload.profileHash, snapshot.ProfileHash())
				|| !CopyExact(payload.pipeName, snapshot.PipeName())) return std::nullopt;
			return payload;
		}

		[[nodiscard]] ControlPlatformEndpointDiscoveryResult Decode(std::wstring_view expectedProfileHash,
			const ControlPlatformEndpointReadRequirements& requirements) const
		{
			if (magic != kEndpointMagic || version != kEndpointVersion) {
				return { magic == 0 && version == 0
					? EControlPlatformEndpointDiscoveryDisposition::NotPublished
					: EControlPlatformEndpointDiscoveryDisposition::UnsupportedOrMalformedAbi,
					std::nullopt, ERROR_INVALID_DATA, L"Control IPC endpoint ABI is not published or unsupported" };
			}
			auto decodedHash = ReadExact(profileHash);
			auto decodedPipe = ReadExact(pipeName);
			auto decodedId = ReadExact(profileId);
			if (!decodedId || !decodedHash || !decodedPipe) {
				return { EControlPlatformEndpointDiscoveryDisposition::UnsupportedOrMalformedAbi,
					std::nullopt, ERROR_INVALID_DATA, L"Control IPC endpoint ABI strings are malformed" };
			}
			ControlPlatformEndpointSnapshot snapshot{ controlProcessId, generation,
				static_cast<ControlPlatformEndpointLifecycle>(lifecycle), std::move(*decodedHash),
				std::move(*decodedPipe), std::move(*decodedId) };
			const auto disposition = ClassifySnapshot(snapshot, expectedProfileHash, requirements);
			if (disposition != EControlPlatformEndpointDiscoveryDisposition::Discovered) {
				return { disposition, std::nullopt, ERROR_INVALID_DATA, L"Control IPC endpoint snapshot is not usable" };
			}
			return { disposition, std::optional<ControlPlatformEndpointSnapshot>(std::move(snapshot)), ERROR_SUCCESS, {} };
		}

	private:
		std::uint32_t magic = 0;
		std::uint32_t version = 0;
		std::uint32_t controlProcessId = 0;
		std::uint32_t lifecycle = 0;
		std::uint64_t generation = 0;
		std::array<char, profiles::kCanonicalProfileAuthorityIdCharacters + 1> profileId{};
		std::array<wchar_t, kProfileHashCharacters + 1> profileHash{};
		std::array<wchar_t, kPipeNameCharacters> pipeName{};
	};

	static_assert(std::is_standard_layout_v<Payload> && std::is_trivially_copyable_v<Payload>);

	alignas(4) volatile LONG sequence = 0;
	Payload payload{};

	// A read-only mapping cannot use a read-modify-write operation to sample
	// the writer's sequence. Fence the payload copy before the second load.
	[[nodiscard]] bool PublicationUnchanged(LONG before) const noexcept
	{
		::MemoryBarrier();
		const LONG after = sequence;
		return before == after && (after & 1) == 0;
	}
};

class CControlPlatformEndpoint::Mapping final {
	friend class CControlPlatformEndpoint;

	// Caller owns the exclusive lock, including during replacement. Readers
	// must never observe a new identity beside an old or partially mapped view.
	void Reset() noexcept
	{
		block.reset();
		handle.Reset();
		writer = false;
		name.clear();
		profileHash.clear();
	}

	void Attach(UniqueHandle& source, SharedBlock* view, bool writable,
		std::wstring mappingName, std::wstring identity) noexcept
	{
		handle.Reset(source.Release());
		block.reset(view);
		writer = writable;
		name = std::move(mappingName);
		profileHash = std::move(identity);
	}

	std::shared_mutex access;
	UniqueHandle handle;
	std::unique_ptr<SharedBlock, decltype(&::UnmapViewOfFile)> block{ nullptr, &::UnmapViewOfFile };
	bool writer = false;
	std::wstring name;
	std::wstring profileHash;
};

CControlPlatformEndpoint::CControlPlatformEndpoint()
	: m_mapping(std::make_unique<Mapping>())
{
}

CControlPlatformEndpoint::~CControlPlatformEndpoint()
{
	Close();
}

const std::wstring& CControlPlatformEndpoint::MappingName() const noexcept { return m_mapping->name; }
const std::wstring& CControlPlatformEndpoint::ProfileHash() const noexcept { return m_mapping->profileHash; }

bool CControlPlatformEndpoint::CreateForControl(const std::filesystem::path& profileDirectory, std::wstring& diagnostic)
{
	std::unique_lock lock(m_mapping->access);
	m_mapping->Reset();
	auto profileHash = ComputeCanonicalProfileHash(profileDirectory);
	auto mappingName = BuildControlEndpointMappingName(profileHash);
	if (profileHash.empty() || mappingName.empty()) {
		diagnostic = L"Cannot derive control IPC endpoint identity from profile";
		return false;
	}
	CurrentUserSecurityAttributes security;
	if (!security.Initialize(diagnostic)) {
		return false;
	}
	static_assert(sizeof(SharedBlock) <= (std::numeric_limits<DWORD>::max)());
	UniqueHandle mapping(::CreateFileMappingW(
		INVALID_HANDLE_VALUE,
		security.Attributes(),
		PAGE_READWRITE,
		0,
		static_cast<DWORD>(sizeof(SharedBlock)),
		mappingName.c_str()));
	if (!mapping.Get()) {
		diagnostic = L"Create control IPC endpoint mapping failed (error " + std::to_wstring(::GetLastError()) + L")";
		return false;
	}
	if (::GetLastError() == ERROR_ALREADY_EXISTS) {
		diagnostic = L"Control IPC endpoint mapping is already owned";
		return false;
	}
	auto* block = static_cast<SharedBlock*>(::MapViewOfFile(
		mapping.Get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(SharedBlock)));
	if (!block) {
		diagnostic = L"Map control IPC endpoint failed (error " + std::to_wstring(::GetLastError()) + L")";
		return false;
	}
	std::memset(block, 0, sizeof(*block));
	m_mapping->Attach(mapping, block, true, std::move(mappingName), std::move(profileHash));
	diagnostic.clear();
	return true;
}

bool CControlPlatformEndpoint::OpenForEditor(const std::filesystem::path& profileDirectory, std::wstring& diagnostic)
{
	auto result = OpenForEditorDetailed(profileDirectory);
	diagnostic = std::move(result).TakeDiagnostic();
	return result.Disposition() == EControlPlatformEndpointDiscoveryDisposition::Discovered;
}

ControlPlatformEndpointDiscoveryResult CControlPlatformEndpoint::OpenForEditorDetailed(
	const std::filesystem::path& profileDirectory)
{
	std::unique_lock lock(m_mapping->access);
	m_mapping->Reset();
	auto profileHash = ComputeCanonicalProfileHash(profileDirectory);
	auto mappingName = BuildControlEndpointMappingName(profileHash);
	if (profileHash.empty() || mappingName.empty()) {
		return { EControlPlatformEndpointDiscoveryDisposition::InvalidDescriptor, std::nullopt, 0,
			L"Cannot derive control IPC endpoint identity from profile" };
	}
	UniqueHandle mapping(::OpenFileMappingW(FILE_MAP_READ | READ_CONTROL, FALSE, mappingName.c_str()));
	if (!mapping.Get()) {
		const DWORD error = ::GetLastError();
		const auto disposition = error == ERROR_FILE_NOT_FOUND
			? EControlPlatformEndpointDiscoveryDisposition::NotPublished
			: error == ERROR_ACCESS_DENIED
				? EControlPlatformEndpointDiscoveryDisposition::AccessDenied
				: EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure;
		return { disposition, std::nullopt, error, L"Open control IPC endpoint mapping failed (error " + std::to_wstring(error) + L")" };
	}
	std::wstring diagnostic;
	if (!VerifyCurrentUserOnlyDacl(mapping.Get(), diagnostic)) {
		return { EControlPlatformEndpointDiscoveryDisposition::SecurityRejected, std::nullopt, 0, std::move(diagnostic) };
	}
	auto* block = static_cast<SharedBlock*>(::MapViewOfFile(mapping.Get(), FILE_MAP_READ, 0, 0, sizeof(SharedBlock)));
	if (!block) {
		const DWORD error = ::GetLastError();
		const auto disposition = error == ERROR_ACCESS_DENIED
			? EControlPlatformEndpointDiscoveryDisposition::AccessDenied
			: EControlPlatformEndpointDiscoveryDisposition::ResourceOrIoFailure;
		return { disposition, std::nullopt, error, L"Map control IPC endpoint failed (error " + std::to_wstring(error) + L")" };
	}
	m_mapping->Attach(mapping, block, false, std::move(mappingName), std::move(profileHash));
	return { EControlPlatformEndpointDiscoveryDisposition::Discovered, std::nullopt, ERROR_SUCCESS, {} };
}

void CControlPlatformEndpoint::Close() noexcept
{
	std::unique_lock lock(m_mapping->access);
	m_mapping->Reset();
}

bool CControlPlatformEndpoint::Publish(const ControlPlatformEndpointSnapshot& snapshot, std::wstring& diagnostic)
{
	std::unique_lock lock(m_mapping->access);
	auto* const block = m_mapping->block.get();
	if (!m_mapping->writer || !block) {
		diagnostic = L"Control IPC endpoint is not owned by this process";
		return false;
	}
	if (snapshot.ControlProcessId() != ::GetCurrentProcessId() ||
		!HasExpectedEndpointIdentity(snapshot, m_mapping->profileHash)) {
		diagnostic = L"Control IPC endpoint snapshot is invalid";
		return false;
	}
	const auto payload = SharedBlock::Payload::Encode(snapshot);
	if (!payload) {
		diagnostic = L"Control IPC endpoint snapshot exceeds ABI bounds";
		return false;
	}
	::InterlockedIncrement(&block->sequence);
	::MemoryBarrier();
	block->payload = *payload;
	::MemoryBarrier();
	::InterlockedIncrement(&block->sequence);
	diagnostic.clear();
	return true;
}

std::optional<ControlPlatformEndpointSnapshot> CControlPlatformEndpoint::Read(
	const ControlPlatformEndpointReadRequirements& requirements) const
{
	auto result = ReadDetailed(requirements);
	return std::move(result).TakeSnapshot();
}

ControlPlatformEndpointDiscoveryResult CControlPlatformEndpoint::ReadDetailed(
	const ControlPlatformEndpointReadRequirements& requirements) const
{
	std::shared_lock lock(m_mapping->access);
	const auto* const block = m_mapping->block.get();
	if (!block) {
		return { EControlPlatformEndpointDiscoveryDisposition::Closed, std::nullopt, ERROR_INVALID_HANDLE,
			L"Control IPC endpoint mapping is closed" };
	}
	for (int attempt = 0; attempt < 16; ++attempt) {
		const LONG before = block->sequence;
		if ((before & 1) != 0) {
			::SwitchToThread();
			continue;
		}
		::MemoryBarrier();
		const auto payload = block->payload;
		if (!block->PublicationUnchanged(before)) {
			continue;
		}
		return payload.Decode(m_mapping->profileHash, requirements);
	}
	return { EControlPlatformEndpointDiscoveryDisposition::Busy, std::nullopt, ERROR_RETRY,
		L"Control IPC endpoint publication remained busy" };
}

bool CControlPlatformEndpoint::IsSnapshotUsable(
	const ControlPlatformEndpointSnapshot& snapshot,
	std::wstring_view expectedProfileHash,
	const ControlPlatformEndpointReadRequirements& requirements) noexcept
{
	return ClassifySnapshot(snapshot, expectedProfileHash, requirements) ==
		EControlPlatformEndpointDiscoveryDisposition::Discovered;
}

EControlPlatformEndpointDiscoveryDisposition CControlPlatformEndpoint::ClassifySnapshot(
	const ControlPlatformEndpointSnapshot& snapshot,
	std::wstring_view expectedProfileHash,
	const ControlPlatformEndpointReadRequirements& requirements) noexcept
{
	if (!HasExpectedEndpointIdentity(snapshot, expectedProfileHash)) {
		return EControlPlatformEndpointDiscoveryDisposition::UnsupportedOrMalformedAbi;
	}
	if (snapshot.Lifecycle() != ControlPlatformEndpointLifecycle::Accepting) {
		return EControlPlatformEndpointDiscoveryDisposition::NotAccepting;
	}
	if (snapshot.Generation() < requirements.minimumGeneration ||
		(requirements.requireLiveControlProcess && !IsLiveProcess(snapshot.ControlProcessId()))) {
		return EControlPlatformEndpointDiscoveryDisposition::DeadOrStale;
	}
	return EControlPlatformEndpointDiscoveryDisposition::Discovered;
}

} // namespace platform::controlipc
