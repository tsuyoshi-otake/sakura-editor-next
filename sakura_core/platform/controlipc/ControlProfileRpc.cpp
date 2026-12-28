/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "platform/controlipc/ControlProfileRpc.h"
#include "platform/controlipc/ControlRpcDispatch.h"

#include "platform/profiles/UserDataProfileRegistryCodec.h"

#include <numeric>
#include <Windows.h>

#include <limits>
#include <type_traits>
#include <utility>

namespace platform::controlipc {
namespace {
constexpr std::size_t kMaximumPayload = kControlIpcMaximumFrameBytes - kControlIpcHeaderBytes;
constexpr std::uint8_t kControlProfileRpcPayloadVersion = 1;
constexpr std::uint8_t kHasExpectedRevision = 1 << 0;
constexpr std::uint8_t kHasWorkspace = 1 << 1;
constexpr std::uint8_t kHasEmptyWindow = 1 << 2;
constexpr std::uint8_t kHasExplicitProfile = 1 << 3;

template<class T> void Put(std::vector<std::uint8_t>& bytes, T value)
{
	static_assert(std::is_unsigned_v<T>);
	for (std::size_t index = 0; index < sizeof(T); ++index) bytes.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
}
template<class T> bool Get(std::span<const std::uint8_t> bytes, std::size_t& offset, T& value) noexcept
{
	static_assert(std::is_unsigned_v<T>);
	if (offset > bytes.size() || bytes.size() - offset < sizeof(T)) return false;
	value = 0;
	for (std::size_t index = 0; index < sizeof(T); ++index) value |= static_cast<T>(bytes[offset + index]) << (index * 8);
	offset += sizeof(T); return true;
}
bool ToUtf8(std::wstring_view source, std::string& target)
{
	if (source.empty()) { target.clear(); return true; }
	if (source.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return false;
	const auto bytes = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, source.data(), static_cast<int>(source.size()), nullptr, 0, nullptr, nullptr);
	if (bytes <= 0) return false;
	target.resize(static_cast<std::size_t>(bytes));
	return ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, source.data(), static_cast<int>(source.size()), target.data(), bytes, nullptr, nullptr) == bytes;
}
bool FromUtf8(std::string_view source, std::wstring& target)
{
	if (source.empty()) { target.clear(); return true; }
	if (source.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return false;
	const auto characters = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, source.data(), static_cast<int>(source.size()), nullptr, 0);
	if (characters <= 0) return false;
	target.resize(static_cast<std::size_t>(characters));
	return ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, source.data(), static_cast<int>(source.size()), target.data(), characters) == characters;
}
bool PutUtf8(std::vector<std::uint8_t>& bytes, std::string_view value)
{
	if (value.size() > kControlIpcMaximumUtf8FieldBytes || value.find('\0') != std::string_view::npos || bytes.size() > kMaximumPayload - sizeof(std::uint32_t) - value.size()) return false;
	ControlIpcFields fields; if (!AddUtf8Field(fields, EControlIpcFieldTag::Diagnostic, value)) return false;
	Put<std::uint32_t>(bytes, static_cast<std::uint32_t>(value.size())); bytes.insert(bytes.end(), value.begin(), value.end()); return true;
}
bool GetUtf8(std::span<const std::uint8_t> bytes, std::size_t& offset, std::string& value)
{
	std::uint32_t length = 0;
	if (!Get(bytes, offset, length) || length > kControlIpcMaximumUtf8FieldBytes || length > bytes.size() - offset) return false;
	ControlIpcFields fields; if (!AddUtf8Field(fields, EControlIpcFieldTag::Diagnostic, std::string_view(reinterpret_cast<const char*>(bytes.data() + offset), length))) return false;
	value.assign(reinterpret_cast<const char*>(bytes.data() + offset), length); offset += length; return true;
}
bool PutWide(std::vector<std::uint8_t>& bytes, std::wstring_view value) { std::string utf8; return ToUtf8(value, utf8) && PutUtf8(bytes, utf8); }
bool GetWide(std::span<const std::uint8_t> bytes, std::size_t& offset, std::wstring& value) { std::string utf8; return GetUtf8(bytes, offset, utf8) && FromUtf8(utf8, value); }
bool IsOperation(std::uint8_t operation) noexcept { return operation >= static_cast<std::uint8_t>(EControlProfileRpcOperation::Snapshot) && operation <= static_cast<std::uint8_t>(EControlProfileRpcOperation::Export); }
bool IsKind(std::uint8_t kind) noexcept { return kind <= static_cast<std::uint8_t>(profiles::UserDataProfileKind::Transient); }
bool IsRegistryStatus(std::uint8_t status) noexcept { return status <= static_cast<std::uint8_t>(profiles::ControlUserDataProfileRegistryStatus::ProfileNotFound); }
bool IsTerminal(std::uint16_t status) noexcept { return status <= static_cast<std::uint16_t>(EControlIpcTerminalStatus::ProtocolError); }

// A creation command and an optional resolved profile have identical wire
// representations. Decode all fields and aliases before exposing a descriptor.
bool PutDescriptor(std::vector<std::uint8_t>& bytes, const profiles::UserDataProfileDescriptor& profile)
{
	if (!PutWide(bytes, profile.ProfileId()) || !PutWide(bytes, profile.DisplayName())
		|| !IsKind(static_cast<std::uint8_t>(profile.Kind())) || profile.LegacyAliases().size() > 256) return false;
	Put<std::uint8_t>(bytes, static_cast<std::uint8_t>(profile.Kind()));
	Put<std::uint8_t>(bytes, profile.ResourceInheritance().Flags());
	Put<std::uint32_t>(bytes, static_cast<std::uint32_t>(profile.LegacyAliases().size()));
	const auto& aliases = profile.LegacyAliases();
	return std::accumulate(aliases.begin(), aliases.end(), true,
		[&bytes](bool ok, const auto& alias) { return ok && PutWide(bytes, alias); });
}

std::optional<profiles::UserDataProfileDescriptor> GetDescriptor(std::span<const std::uint8_t> bytes, std::size_t& offset)
{
	profiles::UserDataProfileId profileId;
	std::wstring displayName;
	std::uint8_t kind{}, inheritance{};
	std::uint32_t count{};
	if (!GetWide(bytes, offset, profileId) || !GetWide(bytes, offset, displayName)
		|| !Get(bytes, offset, kind) || !IsKind(kind) || !Get(bytes, offset, inheritance) || inheritance > 63
		|| !Get(bytes, offset, count) || count > 256) return std::nullopt;
	std::vector<std::wstring> aliases(count);
	for (auto& alias : aliases) if (!GetWide(bytes, offset, alias)) return std::nullopt;
	return profiles::UserDataProfileDescriptor{ std::move(profileId), std::move(displayName),
		static_cast<profiles::UserDataProfileKind>(kind), std::move(aliases),
		profiles::UserDataProfileResourceInheritance::FromFlags(inheritance) };
}

ControlProfileRpcResponse Failure(EControlIpcTerminalStatus terminal) noexcept { return { terminal, {} , {} }; }
ControlIpcFrame Frame(const ControlIpcFrame& request, EControlIpcKind kind, std::vector<std::uint8_t> payload) noexcept
{
	return { { kControlIpcMajorVersion, kControlIpcMinorVersion, kind, EControlIpcFlags::Response | EControlIpcFlags::Terminal,
		request.Header().RequestId(), request.Header().Generation() }, std::move(payload) };
}
ControlProfileRpcResponse Invoke(profiles::ControlUserDataProfileRegistry& registry, const ControlProfileRpcRequest& request)
{
	using Status = profiles::ControlUserDataProfileRegistryStatus;
	profiles::ControlUserDataProfileRegistryResult result;
	switch (request.Operation()) {
	case EControlProfileRpcOperation::Snapshot:
	case EControlProfileRpcOperation::List: result = registry.Snapshot(); break;
	case EControlProfileRpcOperation::Current: result = registry.Resolve({}); break;
	case EControlProfileRpcOperation::Resolve: result = registry.Resolve(request.Selection()); break;
	case EControlProfileRpcOperation::CreateNamed: result = registry.CreateNamed(request.Create(), request.Mutation()); break;
	case EControlProfileRpcOperation::CreateTransient: result = registry.CreateTransient(request.Create(), request.Mutation()); break;
	case EControlProfileRpcOperation::Rename: result = registry.Rename(request.ProfileId(), request.DisplayName(), request.Mutation()); break;
	case EControlProfileRpcOperation::Delete: result = registry.Delete(request.ProfileId(), request.Mutation()); break;
	case EControlProfileRpcOperation::AssociateWorkspace: result = request.Workspace() ? registry.AssociateWorkspace(request.ProfileId(), *request.Workspace(), request.Mutation()) : profiles::ControlUserDataProfileRegistryResult{ Status::OperationRejected }; break;
	case EControlProfileRpcOperation::AssociateEmptyWindow: result = request.EmptyWindow() ? registry.AssociateEmptyWindow(request.ProfileId(), *request.EmptyWindow(), request.Mutation()) : profiles::ControlUserDataProfileRegistryResult{ Status::OperationRejected }; break;
	case EControlProfileRpcOperation::Import: result = registry.ImportPortableDocument(request.Document(), request.Mutation()); break;
	case EControlProfileRpcOperation::Export:
		result = { Status::Resolved, registry.StorageRevision() };
		return { EControlIpcTerminalStatus::Succeeded, std::move(result), registry.ExportPortableDocument() };
	default:
		return Failure(EControlIpcTerminalStatus::InvalidRequest);
	}
	const auto terminal = result.Succeeded() ? EControlIpcTerminalStatus::Succeeded : EControlIpcTerminalStatus::InvalidRequest;
	auto document = result.Snapshot() ? profiles::EncodeUserDataProfileRegistryDocument(*result.Snapshot()) : std::string{};
	return { terminal, std::move(result), std::move(document) };
}
} // namespace

std::optional<std::vector<std::uint8_t>> EncodeControlProfileRpcRequest(const ControlProfileRpcRequest& request)
{
	if (!IsOperation(static_cast<std::uint8_t>(request.Operation()))) return std::nullopt;
	std::vector<std::uint8_t> bytes;
	std::uint8_t flags = request.Mutation().ExpectedStorageRevision() ? kHasExpectedRevision : 0;
	if (request.Workspace()) flags |= kHasWorkspace;
	if (request.EmptyWindow()) flags |= kHasEmptyWindow;
	if (!request.ProfileId().empty()) flags |= kHasExplicitProfile;
	Put<std::uint8_t>(bytes, kControlProfileRpcPayloadVersion); Put<std::uint8_t>(bytes, static_cast<std::uint8_t>(request.Operation())); Put<std::uint8_t>(bytes, flags);
	if (flags & kHasExpectedRevision) Put<std::uint64_t>(bytes, *request.Mutation().ExpectedStorageRevision());
	if (!PutUtf8(bytes, request.Mutation().OperationId()) || !PutWide(bytes, request.ProfileId())
		|| !PutWide(bytes, request.DisplayName()) || !PutDescriptor(bytes, request.Create())) return std::nullopt;
	if ((request.Workspace() && !PutWide(bytes, request.Workspace()->ToString())) || (request.EmptyWindow() && !PutWide(bytes, *request.EmptyWindow())) || !PutUtf8(bytes, request.Document())) return std::nullopt;
	return bytes;
}

std::optional<ControlProfileRpcRequest> DecodeControlProfileRpcRequest(std::span<const std::uint8_t> bytes)
{
	std::size_t offset{};
	std::uint8_t version{}, operation{}, flags{};
	if (!Get(bytes, offset, version) || version != kControlProfileRpcPayloadVersion
		|| !Get(bytes, offset, operation) || !Get(bytes, offset, flags) || !IsOperation(operation)
		|| (flags & ~(kHasExpectedRevision | kHasWorkspace | kHasEmptyWindow | kHasExplicitProfile))) return std::nullopt;
	std::optional<std::uint64_t> expected;
	if ((flags & kHasExpectedRevision) && !Get(bytes, offset, expected.emplace())) return std::nullopt;
	std::string operationId;
	profiles::UserDataProfileId profileId;
	std::wstring displayName;
	if (!GetUtf8(bytes, offset, operationId) || !GetWide(bytes, offset, profileId)
		|| !GetWide(bytes, offset, displayName)) return std::nullopt;
	auto create = GetDescriptor(bytes, offset);
	if (!create) return std::nullopt;
	std::optional<profiles::WorkspaceUri> workspace;
	if (flags & kHasWorkspace) {
		std::wstring text;
		if (!GetWide(bytes, offset, text)) return std::nullopt;
		auto uri = profiles::WorkspaceUri::Parse(text);
		if (!uri) return std::nullopt;
		workspace = std::move(uri).TakeValue();
	}
	std::optional<profiles::EmptyWindowId> window;
	if ((flags & kHasEmptyWindow) && !GetWide(bytes, offset, window.emplace())) return std::nullopt;
	std::string document;
	if (!GetUtf8(bytes, offset, document) || offset != bytes.size()) return std::nullopt;
	return ControlProfileRpcRequest{ static_cast<EControlProfileRpcOperation>(operation),
		{ std::move(operationId), expected }, std::move(*create), std::move(profileId), std::move(displayName),
		std::move(workspace), std::move(window), std::move(document) };
}

std::optional<std::vector<std::uint8_t>> EncodeControlProfileRpcResponse(const ControlProfileRpcResponse& response)
{
	if (!IsTerminal(static_cast<std::uint16_t>(response.TerminalStatus()))
		|| !IsRegistryStatus(static_cast<std::uint8_t>(response.Result().Status()))) return std::nullopt;
	std::vector<std::uint8_t> bytes;
	Put<std::uint16_t>(bytes, static_cast<std::uint16_t>(response.TerminalStatus()));
	Put<std::uint8_t>(bytes, static_cast<std::uint8_t>(response.Result().Status()));
	Put<std::uint64_t>(bytes, response.Result().StorageRevision());
	const auto& resolved = response.Result().Resolution();
	const bool hasProfile = resolved && resolved->Profile().has_value();
	Put<std::uint8_t>(bytes, hasProfile ? 1 : 0);
	if (hasProfile && !PutDescriptor(bytes, *resolved->Profile())) return std::nullopt;
	if (!PutUtf8(bytes, response.SnapshotDocument())) return std::nullopt;
	return bytes;
}
std::optional<ControlProfileRpcResponse> DecodeControlProfileRpcResponse(std::span<const std::uint8_t> bytes)
{
	std::size_t offset{};
	std::uint16_t terminal{};
	std::uint8_t status{}, hasProfile{};
	std::uint64_t storageRevision{};
	if (!Get(bytes, offset, terminal) || !Get(bytes, offset, status) || !IsTerminal(terminal)
		|| !IsRegistryStatus(status) || !Get(bytes, offset, storageRevision)
		|| !Get(bytes, offset, hasProfile) || hasProfile > 1) return std::nullopt;
	std::optional<profiles::UserDataProfileResolveResult> resolved;
	if (hasProfile) {
		auto descriptor = GetDescriptor(bytes, offset);
		if (!descriptor) return std::nullopt;
		resolved.emplace(profiles::UserDataProfileResolveStatus::Resolved, 0,
			profiles::UserDataProfileResolveSource::ExplicitProfile, std::move(descriptor));
	}
	std::string document;
	if (!GetUtf8(bytes, offset, document) || offset != bytes.size()) return std::nullopt;
	return ControlProfileRpcResponse{ static_cast<EControlIpcTerminalStatus>(terminal),
		{ static_cast<profiles::ControlUserDataProfileRegistryStatus>(status), storageRevision,
			std::nullopt, std::nullopt, std::move(resolved) }, std::move(document) };
}

CControlProfileRpcSession::CControlProfileRpcSession(ControlStorageRpcSessionIdentity identity, std::shared_ptr<profiles::ControlUserDataProfileRegistry> registry) noexcept : m_identity(std::move(identity)), m_registry(std::move(registry)) {}
ControlIpcFrame CControlProfileRpcSession::ErrorFor(const ControlIpcFrame& request, EControlIpcTerminalStatus status) const noexcept
{
	return ControlRpcError(request, status, m_identity.Generation());
}
ControlIpcFrame CControlProfileRpcSession::Process(const ControlIpcFrame& request) noexcept
{
	if (request.Header().Generation() != m_identity.Generation()) {
		return ErrorFor(request, EControlIpcTerminalStatus::GenerationMismatch);
	}
	if (!m_registry || request.Header().Kind() != EControlIpcKind::ProfileRequest) {
		return ErrorFor(request, EControlIpcTerminalStatus::InvalidRequest);
	}
	return foundation::CallbackBoundary::Invoke([&] {
		auto fields = DecodeControlIpcFields(request.Payload());
		if (fields.Outcome() != EControlIpcFieldDecodeOutcome::Decoded || fields.Fields().size() != 1
			|| fields.Fields().front().Tag() != static_cast<std::uint16_t>(EControlIpcFieldTag::ProfilePayload)) {
			return ErrorFor(request, EControlIpcTerminalStatus::InvalidRequest);
		}
		auto decoded = DecodeControlProfileRpcRequest(fields.Fields().front().Value());
		if (!decoded) return ErrorFor(request, EControlIpcTerminalStatus::InvalidRequest);
		auto response = Invoke(*m_registry, *decoded);
		auto payload = EncodeControlProfileRpcResponse(response); if (!payload) return ErrorFor(request, EControlIpcTerminalStatus::InternalError);
		ControlIpcFields responseFields{ { static_cast<std::uint16_t>(EControlIpcFieldTag::ProfilePayload), std::move(*payload) } }; auto outer = EncodeControlIpcFields(responseFields); if (!outer) return ErrorFor(request, EControlIpcTerminalStatus::InternalError);
		return Frame(request, EControlIpcKind::ProfileResponse, std::move(*outer));
	}, [&]() noexcept {
		return ErrorFor(request, EControlIpcTerminalStatus::InternalError);
	});
}

} // namespace platform::controlipc
