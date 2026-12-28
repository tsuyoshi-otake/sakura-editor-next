/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "platform/controlipc/ControlStorageRpc.h"
#include "platform/controlipc/ControlRpcDispatch.h"

#include <algorithm>
#include <iterator>
#include <numeric>
#include <type_traits>
#include <utility>

namespace platform::controlipc {
namespace {

constexpr std::size_t kMaximumPayloadBytes = kControlIpcMaximumFrameBytes - kControlIpcHeaderBytes;

template<typename T>
void Append(std::vector<std::uint8_t>& bytes, T value)
{
	static_assert(std::is_unsigned_v<T>);
	for (std::size_t i = 0; i != sizeof(T); ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
}

template<typename T>
bool Read(std::span<const std::uint8_t> bytes, std::size_t& offset, T& value) noexcept
{
	static_assert(std::is_unsigned_v<T>);
	if (offset > bytes.size() || bytes.size() - offset < sizeof(T)) return false;
	value = 0;
	for (std::size_t i = 0; i != sizeof(T); ++i) value |= static_cast<T>(bytes[offset + i]) << (i * 8);
	offset += sizeof(T);
	return true;
}

bool IsUtf8(std::span<const std::uint8_t> bytes) noexcept
{
	for (std::size_t i = 0; i < bytes.size();) {
		const auto first = bytes[i];
		if (first <= 0x7f) { ++i; continue; }
		std::size_t tails = 0;
		std::uint32_t point = 0;
		if ((first & 0xe0) == 0xc0) { tails = 1; point = first & 0x1f; }
		else if ((first & 0xf0) == 0xe0) { tails = 2; point = first & 0x0f; }
		else if ((first & 0xf8) == 0xf0) { tails = 3; point = first & 0x07; }
		else return false;
		if (i + tails >= bytes.size()) return false;
		for (std::size_t j = 1; j <= tails; ++j) {
			const auto tail = bytes[i + j];
			if ((tail & 0xc0) != 0x80) return false;
			point = (point << 6) | (tail & 0x3f);
		}
		const auto minimum = tails == 1 ? 0x80u : tails == 2 ? 0x800u : 0x10000u;
		if (point < minimum || point > 0x10ffff || (point >= 0xd800 && point <= 0xdfff)) return false;
		i += tails + 1;
	}
	return true;
}

bool IsValidExternalIdentifier(std::string_view value) noexcept
{
	return !value.empty() && value.size() <= kControlStorageRpcMaximumStringBytes &&
		value.find('\0') == std::string_view::npos &&
		IsUtf8(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(value.data()), value.size()));
}

bool AppendString(std::vector<std::uint8_t>& bytes, std::string_view value)
{
	if (value.size() > kControlStorageRpcMaximumStringBytes ||
		!IsUtf8(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(value.data()), value.size())) ||
		bytes.size() > kMaximumPayloadBytes - sizeof(std::uint32_t) - value.size()) return false;
	Append<std::uint32_t>(bytes, static_cast<std::uint32_t>(value.size()));
	bytes.insert(bytes.end(), value.begin(), value.end());
	return bytes.size() <= kMaximumPayloadBytes;
}

bool ReadString(std::span<const std::uint8_t> bytes, std::size_t& offset, std::string& value)
{
	std::uint32_t length = 0;
	if (!Read(bytes, offset, length) || length > kControlStorageRpcMaximumStringBytes || length > bytes.size() - offset) return false;
	const auto input = bytes.subspan(offset, length);
	if (!IsUtf8(input)) return false;
	value.assign(reinterpret_cast<const char*>(input.data()), input.size());
	offset += length;
	return true;
}

bool IsScope(std::uint8_t value) noexcept { return value <= static_cast<std::uint8_t>(storage::EStorageScope::Workspace); }
bool IsTarget(std::uint8_t value) noexcept { return value <= static_cast<std::uint8_t>(storage::EStorageTarget::Machine); }
bool IsStatus(std::uint8_t value) noexcept { return value <= static_cast<std::uint8_t>(storage::EStorageMutationStatus::NotApplicable); }

bool AppendAddress(std::vector<std::uint8_t>& bytes, const storage::StorageAddress& address)
{
	if (!address.IsValid()) return false;
	Append<std::uint8_t>(bytes, static_cast<std::uint8_t>(address.Scope()));
	return AppendString(bytes, address.ScopeId()) && AppendString(bytes, address.Owner()) && AppendString(bytes, address.Key());
}

bool ReadAddress(std::span<const std::uint8_t> bytes, std::size_t& offset, storage::StorageAddress& address)
{
	std::uint8_t scope = 0;
	if (!Read(bytes, offset, scope) || !IsScope(scope)) return false;
	std::string scopeId, owner, key;
	if (!ReadString(bytes, offset, scopeId) || !ReadString(bytes, offset, owner) ||
		!ReadString(bytes, offset, key)) return false;
	storage::StorageAddress decoded{ static_cast<storage::EStorageScope>(scope), std::move(scopeId), std::move(owner), std::move(key) };
	if (!decoded.IsValid()) return false;
	address = std::move(decoded);
	return true;
}

bool AppendEntry(std::vector<std::uint8_t>& bytes, const storage::StorageEntry& entry)
{
	const auto target = static_cast<std::uint8_t>(entry.Target());
	if (!AppendAddress(bytes, entry.Address()) || !IsTarget(target)) return false;
	Append<std::uint8_t>(bytes, target);
	if (!AppendString(bytes, entry.Value())) return false;
	Append<std::uint64_t>(bytes, entry.Revision());
	return bytes.size() <= kMaximumPayloadBytes;
}

bool ReadEntry(std::span<const std::uint8_t> bytes, std::size_t& offset, storage::StorageEntry& entry)
{
	storage::StorageAddress address;
	std::uint8_t target{};
	std::string value;
	std::uint64_t revision{};
	if (!ReadAddress(bytes, offset, address) || !Read(bytes, offset, target) || !IsTarget(target) ||
		!ReadString(bytes, offset, value) || !Read(bytes, offset, revision)) return false;
	entry = { std::move(address), static_cast<storage::EStorageTarget>(target), std::move(value), revision };
	return true;
}

bool AppendBatch(std::vector<std::uint8_t>& bytes, const storage::StorageChangeBatch& batch)
{
	if (batch.Changes().size() > kControlStorageRpcMaximumItems) return false;
	Append<std::uint64_t>(bytes, batch.Generation()); Append<std::uint64_t>(bytes, batch.BaseRevision()); Append<std::uint64_t>(bytes, batch.Revision());
	Append<std::uint32_t>(bytes, static_cast<std::uint32_t>(batch.Changes().size()));
	for (const auto& change : batch.Changes()) {
		if (!AppendAddress(bytes, change.Address()) || !IsTarget(static_cast<std::uint8_t>(change.Target()))) return false;
		Append<std::uint8_t>(bytes, static_cast<std::uint8_t>(change.Target()));
		Append<std::uint8_t>(bytes, change.Entry() ? 1 : 0);
		if (change.Entry() && !AppendEntry(bytes, *change.Entry())) return false;
	}
	return bytes.size() <= kMaximumPayloadBytes;
}

bool ReadBatch(std::span<const std::uint8_t> bytes, std::size_t& offset, storage::StorageChangeBatch& batch)
{
	std::uint64_t generation{}, baseRevision{}, revision{};
	std::uint32_t count = 0;
	if (!Read(bytes, offset, generation) || !Read(bytes, offset, baseRevision) || !Read(bytes, offset, revision) ||
		!Read(bytes, offset, count) || count > kControlStorageRpcMaximumItems) return false;
	std::vector<storage::StorageChange> changes;
	changes.reserve(count);
	for (std::uint32_t i = 0; i < count; ++i) {
		storage::StorageAddress address;
		std::uint8_t target{}, hasEntry{};
		if (!ReadAddress(bytes, offset, address) || !Read(bytes, offset, target) || !IsTarget(target) ||
			!Read(bytes, offset, hasEntry) || hasEntry > 1) return false;
		const auto storageTarget = static_cast<storage::EStorageTarget>(target);
		std::optional<storage::StorageEntry> entry;
		if (hasEntry) {
			if (!ReadEntry(bytes, offset, entry.emplace())) return false;
		}
		changes.emplace_back(std::move(address), storageTarget, std::move(entry));
	}
	batch = { generation, baseRevision, revision, std::move(changes) };
	return true;
}

const ControlIpcField* FindUnique(const ControlIpcFields& fields, EControlIpcFieldTag tag)
{
	const ControlIpcField* found = nullptr;
	for (const auto& field : fields) if (field.Tag() == static_cast<std::uint16_t>(tag)) {
		if (found) return nullptr;
		found = &field;
	}
	return found;
}

bool HasDuplicate(const ControlIpcFields& fields, EControlIpcFieldTag tag) noexcept
{
	const auto matches = [tag](const auto& field) { return field.Tag() == static_cast<std::uint16_t>(tag); };
	const auto first = std::find_if(fields.begin(), fields.end(), matches);
	return first != fields.end() && std::any_of(std::next(first), fields.end(), matches);
}

bool HasSucceededTerminalStatus(const ControlIpcFields& fields)
{
	const auto* field = FindUnique(fields, EControlIpcFieldTag::TerminalStatus);
	std::size_t offset = 0;
	std::uint16_t status = 0;
	return field && field->Value().size() == sizeof(status) && Read(field->Value(), offset, status) &&
		status == static_cast<std::uint16_t>(EControlIpcTerminalStatus::Succeeded);
}

ControlIpcField SucceededTerminalStatusField()
{
	std::vector<std::uint8_t> value;
	Append<std::uint16_t>(value, static_cast<std::uint16_t>(EControlIpcTerminalStatus::Succeeded));
	return { static_cast<std::uint16_t>(EControlIpcFieldTag::TerminalStatus), std::move(value) };
}

std::optional<ControlIpcFields> DecodeFields(std::span<const std::uint8_t> payload)
{
	if (payload.size() > kMaximumPayloadBytes) return std::nullopt;
	auto decoded = DecodeControlIpcFields(payload);
	if (decoded.Outcome() != EControlIpcFieldDecodeOutcome::Decoded) return std::nullopt;
	return std::move(decoded).TakeFields();
}

std::vector<std::uint8_t> U64(std::uint64_t value) { std::vector<std::uint8_t> out; out.reserve(8); Append(out, value); return out; }

ControlIpcFrame Response(const ControlIpcFrame& request, EControlIpcKind kind, std::vector<std::uint8_t> payload, std::uint64_t generation)
{
	return { { kControlIpcMajorVersion, kControlIpcMinorVersion, kind,
		EControlIpcFlags::Response | EControlIpcFlags::Terminal, request.Header().RequestId(), generation }, std::move(payload) };
}

} // namespace

std::optional<std::vector<std::uint8_t>> EncodeControlStorageHello(std::string_view profileId)
{
	if (!IsValidExternalIdentifier(profileId)) return std::nullopt;
	ControlIpcFields fields;
	if (!AddUtf8Field(fields, EControlIpcFieldTag::ProfileId, profileId)) return std::nullopt;
	return EncodeControlIpcFields(fields);
}

std::optional<std::string> DecodeControlStorageHello(std::span<const std::uint8_t> payload)
{
	auto fields = DecodeFields(payload);
	if (!fields || !FindUnique(*fields, EControlIpcFieldTag::ProfileId)) return std::nullopt;
	EControlIpcFieldDecodeOutcome failure;
	auto profileId = GetUtf8Field(*fields, EControlIpcFieldTag::ProfileId, &failure);
	if (!profileId || !IsValidExternalIdentifier(*profileId)) return std::nullopt;
	return profileId;
}

std::optional<std::vector<std::uint8_t>> EncodeControlStorageSnapshotResponse(const storage::StorageSnapshot& snapshot)
{
	if (snapshot.Entries().size() > kControlStorageRpcMaximumItems) return std::nullopt;
	std::vector<std::uint8_t> nested;
	nested.reserve(20);
	Append<std::uint64_t>(nested, snapshot.Generation()); Append<std::uint64_t>(nested, snapshot.Revision());
	Append<std::uint32_t>(nested, static_cast<std::uint32_t>(snapshot.Entries().size()));
	const auto& entries = snapshot.Entries();
	const bool encoded = std::accumulate(entries.begin(), entries.end(), true,
		[&nested](bool ok, const auto& entry) { return ok && AppendEntry(nested, entry); });
	if (!encoded) return std::nullopt;
	ControlIpcFields fields{ SucceededTerminalStatusField(),
		{ static_cast<std::uint16_t>(EControlIpcFieldTag::StorageSnapshot), std::move(nested) } };
	return EncodeControlIpcFields(fields);
}

std::optional<storage::StorageSnapshot> DecodeControlStorageSnapshotResponse(std::span<const std::uint8_t> payload)
{
	auto fields = DecodeFields(payload); if (!fields) return std::nullopt;
	const auto* nested = FindUnique(*fields, EControlIpcFieldTag::StorageSnapshot);
	if (!nested || !HasSucceededTerminalStatus(*fields) || nested->Value().size() > kMaximumPayloadBytes) return std::nullopt;
	std::size_t offset{};
	std::uint32_t count{};
	std::uint64_t generation{}, revision{};
	if (!Read(nested->Value(), offset, generation) || !Read(nested->Value(), offset, revision)
		|| !Read(nested->Value(), offset, count) || count > kControlStorageRpcMaximumItems) return std::nullopt;
	std::vector<storage::StorageEntry> entries;
	entries.reserve(count);
	for (std::uint32_t i = 0; i < count; ++i) {
		if (!ReadEntry(nested->Value(), offset, entries.emplace_back())) return std::nullopt;
	}
	if (offset != nested->Value().size()) return std::nullopt;
	return storage::StorageSnapshot{ generation, revision, std::move(entries) };
}

std::optional<std::vector<std::uint8_t>> EncodeControlStorageApplyRequest(const storage::StorageMutationRequest& request)
{
	if (!IsValidExternalIdentifier(request.OperationId()) || request.Mutations().empty() ||
		request.Mutations().size() > kControlStorageRpcMaximumItems) return std::nullopt;
	std::vector<std::uint8_t> nested; Append<std::uint32_t>(nested, static_cast<std::uint32_t>(request.Mutations().size()));
	for (const auto& mutation : request.Mutations()) {
		if (!AppendAddress(nested, mutation.Address()) || !IsTarget(static_cast<std::uint8_t>(mutation.Target()))) return std::nullopt;
		Append<std::uint8_t>(nested, static_cast<std::uint8_t>(mutation.Target())); Append<std::uint8_t>(nested, mutation.Value() ? 1 : 0);
		if (mutation.Value() && !AppendString(nested, *mutation.Value())) return std::nullopt;
	}
	ControlIpcFields fields{ { static_cast<std::uint16_t>(EControlIpcFieldTag::StorageMutation), std::move(nested) } };
	if (!AddUtf8Field(fields, EControlIpcFieldTag::OperationId, request.OperationId())) return std::nullopt;
	if (request.ExpectedRevision()) fields.push_back({ static_cast<std::uint16_t>(EControlIpcFieldTag::ExpectedRevision), U64(*request.ExpectedRevision()) });
	return EncodeControlIpcFields(fields);
}

std::optional<storage::StorageMutationRequest> DecodeControlStorageApplyRequest(std::span<const std::uint8_t> payload)
{
	auto fields = DecodeFields(payload); if (!fields) return std::nullopt;
	const auto* nested = FindUnique(*fields, EControlIpcFieldTag::StorageMutation);
	const auto* operation = FindUnique(*fields, EControlIpcFieldTag::OperationId);
	const auto* expected = FindUnique(*fields, EControlIpcFieldTag::ExpectedRevision);
	if (!nested || !operation || HasDuplicate(*fields, EControlIpcFieldTag::ExpectedRevision) || nested->Value().size() > kMaximumPayloadBytes) return std::nullopt;
	EControlIpcFieldDecodeOutcome failure; auto operationId = GetUtf8Field(*fields, EControlIpcFieldTag::OperationId, &failure);
	if (!operationId || !IsValidExternalIdentifier(*operationId)) return std::nullopt;
	std::optional<std::uint64_t> revision;
	if (expected) {
		std::size_t expectedOffset{};
		if (expected->Value().size() != sizeof(std::uint64_t)
			|| !Read(expected->Value(), expectedOffset, revision.emplace())) return std::nullopt;
	}
	std::size_t offset{};
	std::uint32_t count{};
	if (!Read(nested->Value(), offset, count) || count == 0 || count > kControlStorageRpcMaximumItems) return std::nullopt;
	std::vector<storage::StorageMutation> mutations;
	mutations.reserve(count);
	for (std::uint32_t i = 0; i < count; ++i) {
		storage::StorageAddress address;
		std::uint8_t target{}, hasValue{};
		if (!ReadAddress(nested->Value(), offset, address) || !Read(nested->Value(), offset, target) || !IsTarget(target)
			|| !Read(nested->Value(), offset, hasValue) || hasValue > 1) return std::nullopt;
		std::optional<std::string> value;
		if (hasValue && !ReadString(nested->Value(), offset, value.emplace())) return std::nullopt;
		mutations.emplace_back(std::move(address), static_cast<storage::EStorageTarget>(target), std::move(value));
	}
	if (offset != nested->Value().size()) return std::nullopt;
	return storage::StorageMutationRequest{ std::move(*operationId), revision, std::move(mutations) };
}

std::optional<std::vector<std::uint8_t>> EncodeControlStorageApplyResponse(const storage::StorageMutationResult& result)
{
	if (!IsStatus(static_cast<std::uint8_t>(result.Status()))) return std::nullopt;
	std::vector<std::uint8_t> nested; Append<std::uint8_t>(nested, static_cast<std::uint8_t>(result.Status())); Append<std::uint8_t>(nested, result.Replayed() ? 1 : 0); Append<std::uint64_t>(nested, result.Revision());
	if (!AppendString(nested, result.Diagnostic())) return std::nullopt;
	Append<std::uint8_t>(nested, result.ChangeBatch() ? 1 : 0);
	if (result.ChangeBatch() && !AppendBatch(nested, *result.ChangeBatch())) return std::nullopt;
	ControlIpcFields fields{ SucceededTerminalStatusField(),
		{ static_cast<std::uint16_t>(EControlIpcFieldTag::StorageMutation), std::move(nested) } };
	return EncodeControlIpcFields(fields);
}

std::optional<storage::StorageMutationResult> DecodeControlStorageApplyResponse(std::span<const std::uint8_t> payload)
{
	auto fields = DecodeFields(payload); if (!fields) return std::nullopt;
	const auto* nested = FindUnique(*fields, EControlIpcFieldTag::StorageMutation);
	if (!nested || !HasSucceededTerminalStatus(*fields) || nested->Value().size() > kMaximumPayloadBytes) return std::nullopt;
	std::size_t offset{};
	std::uint8_t status{}, replayed{}, hasBatch{};
	std::uint64_t revision{};
	std::string diagnostic;
	if (!Read(nested->Value(), offset, status) || !IsStatus(status)
		|| !Read(nested->Value(), offset, replayed) || replayed > 1 || !Read(nested->Value(), offset, revision)
		|| !ReadString(nested->Value(), offset, diagnostic) || !Read(nested->Value(), offset, hasBatch) || hasBatch > 1) {
		return std::nullopt;
	}
	std::optional<storage::StorageChangeBatch> batch;
	if (hasBatch && !ReadBatch(nested->Value(), offset, batch.emplace())) return std::nullopt;
	if (offset != nested->Value().size()) return std::nullopt;
	return storage::StorageMutationResult{ static_cast<storage::EStorageMutationStatus>(status), revision,
		replayed != 0, std::move(diagnostic), std::move(batch) };
}

std::optional<std::vector<std::uint8_t>> EncodeControlStorageCancelRequest(std::uint64_t requestId)
{
	if (requestId == 0) return std::nullopt;
	return EncodeControlIpcFields({ { static_cast<std::uint16_t>(EControlIpcFieldTag::CancelRequestId), U64(requestId) } });
}

std::optional<std::uint64_t> DecodeControlStorageCancelRequest(std::span<const std::uint8_t> payload)
{
	auto fields = DecodeFields(payload); if (!fields) return std::nullopt;
	const auto* field = FindUnique(*fields, EControlIpcFieldTag::CancelRequestId);
	std::size_t offset = 0; std::uint64_t requestId = 0;
	if (!field || field->Value().size() != 8 || !Read(field->Value(), offset, requestId) || requestId == 0) return std::nullopt;
	return requestId;
}

CControlStorageRpcSession::CControlStorageRpcSession(ControlStorageRpcSessionIdentity identity, storage::IStorageService& storage) noexcept
	: m_identity(std::move(identity)), m_storage(storage)
{
}

bool CControlStorageRpcSession::HasValidIdentity() const noexcept
{
	return m_identity.Generation() != 0 && IsValidExternalIdentifier(m_identity.ProfileId());
}

std::uint64_t CControlStorageRpcSession::ResponseGeneration() const noexcept
{
	// An invalid local identity must still produce a syntactically valid terminal frame.
	return m_identity.Generation() == 0 ? 1 : m_identity.Generation();
}

ControlIpcFrame CControlStorageRpcSession::ErrorFor(const ControlIpcFrame& request, EControlIpcTerminalStatus status, std::string_view diagnostic) const noexcept
{
	return ControlRpcError(request, status, ResponseGeneration(), diagnostic);
}

ControlIpcFrame CControlStorageRpcSession::HandleHello(const ControlIpcFrame& request)
{
	if (m_handshaken) return ErrorFor(request, EControlIpcTerminalStatus::InvalidRequest, "hello already completed");
	if (request.Header().Generation() != 0) return ErrorFor(request, EControlIpcTerminalStatus::GenerationMismatch, "hello generation must be zero");
	const auto profileId = DecodeControlStorageHello(request.Payload());
	if (!profileId) return ErrorFor(request, EControlIpcTerminalStatus::InvalidRequest, "invalid hello payload");
	if (*profileId != m_identity.ProfileId()) return ErrorFor(request, EControlIpcTerminalStatus::ProfileMismatch, "profile mismatch");
	ControlIpcFields fields;
	fields.push_back(SucceededTerminalStatusField());
	if (!AddUtf8Field(fields, EControlIpcFieldTag::ProfileId, m_identity.ProfileId())) return ErrorFor(request, EControlIpcTerminalStatus::InternalError, "hello acknowledgement failed");
	auto payload = EncodeControlIpcFields(fields);
	if (!payload) return ErrorFor(request, EControlIpcTerminalStatus::InternalError, "hello acknowledgement failed");
	m_handshaken = true;
	return Response(request, EControlIpcKind::HelloAck, std::move(*payload), ResponseGeneration());
}

ControlIpcFrame CControlStorageRpcSession::HandleSnapshot(const ControlIpcFrame& request)
{
	if (!request.Payload().empty()) return ErrorFor(request, EControlIpcTerminalStatus::InvalidRequest, "snapshot request payload must be empty");
	auto payload = EncodeControlStorageSnapshotResponse(m_storage.Snapshot());
	if (!payload) return ErrorFor(request, EControlIpcTerminalStatus::InternalError, "snapshot response exceeds limits");
	return Response(request, EControlIpcKind::StorageSnapshotResponse, std::move(*payload), ResponseGeneration());
}

ControlIpcFrame CControlStorageRpcSession::HandleApply(const ControlIpcFrame& request)
{
	const auto apply = DecodeControlStorageApplyRequest(request.Payload());
	if (!apply) return ErrorFor(request, EControlIpcTerminalStatus::InvalidRequest, "invalid storage apply payload");
	auto payload = EncodeControlStorageApplyResponse(m_storage.Apply(*apply));
	if (!payload) return ErrorFor(request, EControlIpcTerminalStatus::InternalError, "storage response exceeds limits");
	return Response(request, EControlIpcKind::StorageApplyResponse, std::move(*payload), ResponseGeneration());
}

ControlIpcFrame CControlStorageRpcSession::Process(const ControlIpcFrame& request) noexcept
{
	// An invalid frame cannot enter a service or affect the handshake.
	if (request.Header().Flags() != EControlIpcFlags::Request || request.Header().RequestId() == 0) return ErrorFor(request, EControlIpcTerminalStatus::InvalidRequest, "invalid request header");
	if (request.Header().MajorVersion() != kControlIpcMajorVersion) return ErrorFor(request, EControlIpcTerminalStatus::UnsupportedVersion, "unsupported major version");
	if (!HasValidIdentity()) return ErrorFor(request, EControlIpcTerminalStatus::InternalError, "invalid session identity");
	return foundation::CallbackBoundary::Invoke([&] {
		if (request.Header().Kind() == EControlIpcKind::Hello) return HandleHello(request);
		if (!m_handshaken) return ErrorFor(request, EControlIpcTerminalStatus::InvalidRequest, "hello required");
		if (request.Header().Generation() != m_identity.Generation()) return ErrorFor(request, EControlIpcTerminalStatus::GenerationMismatch, "generation mismatch");
		switch (request.Header().Kind()) {
		case EControlIpcKind::StorageSnapshotRequest: return HandleSnapshot(request);
		case EControlIpcKind::StorageApplyRequest: return HandleApply(request);
		case EControlIpcKind::CancelRequest:
			if (!DecodeControlStorageCancelRequest(request.Payload())) return ErrorFor(request, EControlIpcTerminalStatus::InvalidRequest, "invalid cancel payload");
			return ErrorFor(request, EControlIpcTerminalStatus::InvalidRequest, "synchronous session has no pending request");
		default: return ErrorFor(request, EControlIpcTerminalStatus::InvalidRequest, "unexpected request kind");
		}
	}, [&]() noexcept {
		// Apply may already have committed. Return exactly one terminal
		// failure without repeating the operation or serializing exceptions.
		return ErrorFor(request, EControlIpcTerminalStatus::InternalError, "storage service failure");
	});
}

} // namespace platform::controlipc
