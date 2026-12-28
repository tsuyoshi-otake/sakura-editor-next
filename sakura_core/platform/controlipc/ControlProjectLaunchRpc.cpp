/*! @file @brief Payload v1 for an explicitly requested Project in a new process. */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "platform/controlipc/ControlProjectLaunchRpc.h"

#include "platform/profiles/UserDataProfileIdentity.h"

#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

namespace platform::controlipc {
namespace {

using Bytes = std::vector<std::uint8_t>;
using Input = std::span<const std::uint8_t>;

constexpr std::uint8_t kVersion = 1;
constexpr auto kPayloadTag = static_cast<std::uint16_t>(EControlIpcFieldTag::ProjectLaunchPayload);
constexpr auto kResponseFlags = EControlIpcFlags::Response | EControlIpcFlags::Terminal;
// Publish has the largest fixed portion: version, op, pid, creation time,
// profile byte count, identity byte count. Both counts exclude terminators.
constexpr std::size_t kMaximumRecordBytes = 2 + 4 + 8 + 4 + 4
	+ profiles::kMaximumUserDataProfileIdCharacters + kControlIpcMaximumUtf8FieldBytes;
static_assert(kMaximumRecordBytes + 6 <= kControlIpcMaximumFrameBytes - kControlIpcHeaderBytes);

template<class UInt>
void Append(Bytes& bytes, UInt value)
{
	static_assert(std::is_unsigned_v<UInt>);
	for (std::size_t i = 0; i < sizeof(UInt); ++i) {
		bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
	}
}

template<class UInt>
bool Read(Input& bytes, UInt& value) noexcept
{
	static_assert(std::is_unsigned_v<UInt> && sizeof(UInt) <= sizeof(std::uint64_t));
	if (bytes.size() < sizeof(UInt)) return false;
	std::uint64_t decoded = 0;
	for (std::size_t i = 0; i < sizeof(UInt); ++i) {
		decoded |= static_cast<std::uint64_t>(bytes[i]) << (8 * i);
	}
	bytes = bytes.subspan(sizeof(UInt));
	value = static_cast<UInt>(decoded);
	return true;
}

std::optional<ControlIpcFrame> Frame(EControlIpcKind kind, EControlIpcFlags flags,
	std::uint64_t requestId, std::uint64_t generation, Bytes record)
{
	ControlIpcFields fields;
	fields.emplace_back(kPayloadTag, std::move(record));
	auto payload = EncodeControlIpcFields(fields);
	if (!payload) return std::nullopt;
	return ControlIpcFrame{ { kControlIpcMajorVersion, kControlIpcMinorVersion,
		kind, flags, requestId, generation }, std::move(*payload) };
}

//! A single TLV of the exact advertised size. Read its prefix in place so
//! extra fields and oversized lengths fail before allocating field values.
std::optional<Input> Record(const ControlIpcFrame& frame, EControlIpcKind kind, EControlIpcFlags flags)
{
	const auto& header = frame.Header();
	if (header.MajorVersion() != kControlIpcMajorVersion || header.MinorVersion() != kControlIpcMinorVersion
		|| header.Kind() != kind || header.Flags() != flags
		|| header.RequestId() == 0 || header.Generation() == 0) return std::nullopt;
	Input bytes{ frame.Payload() };
	std::uint16_t tag{};
	std::uint32_t length{};
	std::uint8_t version{};
	if (!Read(bytes, tag) || tag != kPayloadTag || !Read(bytes, length)
		|| length > kMaximumRecordBytes || length != bytes.size()
		|| !Read(bytes, version) || version != kVersion) return std::nullopt;
	return bytes;
}

bool ValidIdentity(std::string_view value)
{
	if (value.empty() || value.size() > kControlIpcMaximumUtf8FieldBytes
		|| value.find('\0') != std::string_view::npos) return false;
	// Share the protocol's strict scalar validation. JSON semantics belong
	// to the saved-project reader in the child, not the transport.
	ControlIpcFields checked;
	return AddUtf8Field(checked, EControlIpcFieldTag::ProjectLaunchPayload, value);
}

bool AppendTarget(Bytes& bytes, const ProjectLaunchTarget& target)
{
	const auto& profile = target.SelectedProfileId();
	const auto& identity = target.IdentityJson();
	if (!profiles::IsOpaqueUserDataProfileId(profile) || !ValidIdentity(identity)) return false;
	Append(bytes, static_cast<std::uint32_t>(profile.size()));
	// The shared selected-profile predicate guarantees an ASCII subset.
	for (const auto character : profile) bytes.push_back(static_cast<std::uint8_t>(character));
	Append(bytes, static_cast<std::uint32_t>(identity.size()));
	bytes.insert(bytes.end(), identity.begin(), identity.end());
	return true;
}

//! Target is always the tail. Requiring an exact remaining length rejects
//! duplicate records, trailing fields, and truncated text alike.
std::optional<ProjectLaunchTarget> ReadTarget(Input bytes)
{
	std::uint32_t size{};
	if (!Read(bytes, size) || size == 0 || size > profiles::kMaximumUserDataProfileIdCharacters
		|| size > bytes.size()) return std::nullopt;
	const auto selected = bytes.first(size);
	bytes = bytes.subspan(size);
	if (!Read(bytes, size) || size == 0 || size > kControlIpcMaximumUtf8FieldBytes
		|| size != bytes.size()) return std::nullopt;
	std::wstring profile(selected.begin(), selected.end());
	if (!profiles::IsOpaqueUserDataProfileId(profile)) return std::nullopt;
	const std::string_view identity(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	if (!ValidIdentity(identity)) return std::nullopt;
	return ProjectLaunchTarget{ std::move(profile), std::string(identity) };
}

bool ValidResponse(EControlIpcTerminalStatus status, bool hasTarget) noexcept
{
	// Payload v1 admits exactly the contiguous terminal statuses 0 through 11.
	return status <= EControlIpcTerminalStatus::ProtocolError
		&& (!hasTarget || status == EControlIpcTerminalStatus::Succeeded);
}

} // namespace

std::optional<ControlIpcFrame> EncodeProjectLaunchRequest(
	const ProjectLaunchRequest& request, std::uint64_t requestId, std::uint64_t generation)
{
	if (requestId == 0 || generation == 0) return std::nullopt;
	const auto op = request.Operation();
	Bytes bytes{ kVersion, static_cast<std::uint8_t>(op) };
	switch (op) {
	case EProjectLaunchOperation::Take:
		if (request.ChildPid() || request.CreationTicks() || request.Target()) return std::nullopt;
		break;
	case EProjectLaunchOperation::Publish:
	case EProjectLaunchOperation::Revoke:
		if (!request.ChildPid() || !request.CreationTicks()
			|| request.Target().has_value() != (op == EProjectLaunchOperation::Publish)) return std::nullopt;
		Append(bytes, request.ChildPid());
		Append(bytes, request.CreationTicks());
		if (request.Target() && !AppendTarget(bytes, *request.Target())) return std::nullopt;
		break;
	default:
		return std::nullopt;
	}
	return Frame(EControlIpcKind::ProjectLaunchRequest, EControlIpcFlags::Request,
		requestId, generation, std::move(bytes));
}

std::optional<ProjectLaunchRequest> DecodeProjectLaunchRequest(const ControlIpcFrame& frame)
{
	auto body = Record(frame, EControlIpcKind::ProjectLaunchRequest, EControlIpcFlags::Request);
	std::uint8_t rawOp{};
	if (!body || !Read(*body, rawOp)) return std::nullopt;
	const auto op = static_cast<EProjectLaunchOperation>(rawOp);
	if (op == EProjectLaunchOperation::Take) {
		if (!body->empty()) return std::nullopt;
		return ProjectLaunchRequest{ op };
	}
	if (op != EProjectLaunchOperation::Publish && op != EProjectLaunchOperation::Revoke) return std::nullopt;
	std::uint32_t pid{};
	std::uint64_t ticks{};
	if (!Read(*body, pid) || pid == 0 || !Read(*body, ticks) || ticks == 0) return std::nullopt;
	if (op == EProjectLaunchOperation::Revoke) {
		if (!body->empty()) return std::nullopt;
		return ProjectLaunchRequest{ op, pid, ticks };
	}
	auto target = ReadTarget(*body);
	if (!target) return std::nullopt;
	return ProjectLaunchRequest{ op, pid, ticks, std::move(target) };
}

std::optional<ControlIpcFrame> EncodeProjectLaunchResponse(
	const ProjectLaunchResponse& response, std::uint64_t requestId, std::uint64_t generation)
{
	if (requestId == 0 || generation == 0
		|| !ValidResponse(response.Status(), response.Target().has_value())) return std::nullopt;
	Bytes bytes{ kVersion };
	Append(bytes, static_cast<std::uint16_t>(response.Status()));
	bytes.push_back(static_cast<std::uint8_t>(response.Target().has_value()));
	if (response.Target() && !AppendTarget(bytes, *response.Target())) return std::nullopt;
	return Frame(EControlIpcKind::ProjectLaunchResponse, kResponseFlags, requestId, generation, std::move(bytes));
}

std::optional<ProjectLaunchResponse> DecodeProjectLaunchResponse(const ControlIpcFrame& frame)
{
	auto body = Record(frame, EControlIpcKind::ProjectLaunchResponse, kResponseFlags);
	std::uint16_t rawStatus{};
	std::uint8_t present{};
	if (!body || !Read(*body, rawStatus) || !Read(*body, present) || present > 1) return std::nullopt;
	const auto status = static_cast<EControlIpcTerminalStatus>(rawStatus);
	if (!ValidResponse(status, present != 0)) return std::nullopt;
	if (!present) {
		if (!body->empty()) return std::nullopt;
		return ProjectLaunchResponse{ status };
	}
	auto target = ReadTarget(*body);
	if (!target) return std::nullopt;
	return ProjectLaunchResponse{ status, std::move(target) };
}

} // namespace platform::controlipc
