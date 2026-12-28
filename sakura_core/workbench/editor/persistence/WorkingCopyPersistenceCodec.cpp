/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/editor/persistence/WorkingCopyPersistenceCodec.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <sakura/storage/StorageTypes.h>

#include <picojson/picojson.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <utility>

namespace workbench::editor::persistence {
namespace {

using platform::foundation::CallbackBoundary;
using JsonArray = picojson::array;
using JsonObject = picojson::object;
using JsonValue = picojson::value;

constexpr std::size_t kMaximumPayloadBytes = platform::storage::kMaximumStorageSnapshotPayloadBytes;
constexpr std::size_t kMaximumJsonDepth = 16;

bool IsValidUtf8(std::string_view value, bool allowEmpty, std::size_t maximum) noexcept
{
	if ((!allowEmpty && value.empty()) || value.size() > maximum
		|| value.find('\0') != std::string_view::npos) {
		return false;
	}
	const auto* bytes = reinterpret_cast<const unsigned char*>(value.data());
	for (std::size_t index = 0; index < value.size();) {
		const auto first = bytes[index];
		if (first <= 0x7f) {
			++index;
			continue;
		}
		std::size_t tails = 0;
		std::uint32_t point = 0;
		if ((first & 0xe0) == 0xc0) {
			tails = 1;
			point = first & 0x1f;
		} else if ((first & 0xf0) == 0xe0) {
			tails = 2;
			point = first & 0x0f;
		} else if ((first & 0xf8) == 0xf0) {
			tails = 3;
			point = first & 0x07;
		} else {
			return false;
		}
		if (index + tails >= value.size()) return false;
		for (std::size_t tail = 1; tail <= tails; ++tail) {
			const auto byte = bytes[index + tail];
			if ((byte & 0xc0) != 0x80) return false;
			point = (point << 6) | (byte & 0x3f);
		}
		const auto minimum = tails == 1 ? 0x80u : tails == 2 ? 0x800u : 0x10000u;
		if (point < minimum || point > 0x10ffff || (point >= 0xd800 && point <= 0xdfff)) {
			return false;
		}
		index += tails + 1;
	}
	return true;
}

// A failed transformation must never publish a partial record. The empty
// result already carries its encode/decode failure status, even if allocating
// the path-free diagnostic also fails.
template<class Result, class Transform>
Result TransformRecord(const char* diagnostic, Transform&& transform) noexcept
{
	return CallbackBoundary::Invoke(transform, [diagnostic]() noexcept {
		std::string message;
		if (!CallbackBoundary::Try([&] { message = diagnostic; })) return Result{};
		return Result{ Result{}.status, {}, std::move(message) };
	});
}

template <class Result>
Result EncodeFailure(EWorkingCopyPersistenceCodecStatus status, std::string diagnostic)
{
	return { status, {}, std::move(diagnostic) };
}

template <class Result>
Result DecodeFailure(EWorkingCopyPersistenceCodecStatus status, std::string diagnostic)
{
	return { status, {}, std::move(diagnostic) };
}

bool IsValidUtf8Id(std::string_view value, std::size_t maximum = kMaximumWorkingCopyPersistenceIdBytes) noexcept
{
	return IsValidWorkingCopyPersistenceId(value, maximum)
		&& IsValidUtf8(value, false, maximum);
}

bool IsKnownInputType(std::string_view typeId) noexcept
{
	return typeId == kWorkingCopyTextInputTypeId;
}

const char* EncodingText(EWorkingCopyTextEncoding value) noexcept
{
	switch (value) {
	case EWorkingCopyTextEncoding::Utf8: return "utf8";
	case EWorkingCopyTextEncoding::Utf8WithBom: return "utf8bom";
	case EWorkingCopyTextEncoding::Utf16Le: return "utf16le";
	case EWorkingCopyTextEncoding::Utf16Be: return "utf16be";
	case EWorkingCopyTextEncoding::Windows1252: return "windows1252";
	case EWorkingCopyTextEncoding::Unknown: return "unknown";
	}
	return "";
}

std::optional<EWorkingCopyTextEncoding> ParseEncoding(std::string_view value) noexcept
{
	if (value == "utf8") return EWorkingCopyTextEncoding::Utf8;
	if (value == "utf8bom") return EWorkingCopyTextEncoding::Utf8WithBom;
	if (value == "utf16le") return EWorkingCopyTextEncoding::Utf16Le;
	if (value == "utf16be") return EWorkingCopyTextEncoding::Utf16Be;
	if (value == "windows1252") return EWorkingCopyTextEncoding::Windows1252;
	if (value == "unknown") return EWorkingCopyTextEncoding::Unknown;
	return std::nullopt;
}

const char* EolText(EWorkingCopyEol value) noexcept
{
	switch (value) {
	case EWorkingCopyEol::Lf: return "lf";
	case EWorkingCopyEol::CrLf: return "crlf";
	case EWorkingCopyEol::Cr: return "cr";
	case EWorkingCopyEol::Unknown: return "unknown";
	}
	return "";
}

std::optional<EWorkingCopyEol> ParseEol(std::string_view value) noexcept
{
	if (value == "lf") return EWorkingCopyEol::Lf;
	if (value == "crlf") return EWorkingCopyEol::CrLf;
	if (value == "cr") return EWorkingCopyEol::Cr;
	if (value == "unknown") return EWorkingCopyEol::Unknown;
	return std::nullopt;
}

const JsonValue* Find(const JsonObject& object, std::string_view key)
{
	const auto found = object.find(std::string(key));
	return found == object.end() ? nullptr : &found->second;
}

bool ReadRequiredString(const JsonObject& object, std::string_view key, std::string& value,
	std::size_t maximum = kMaximumWorkingCopyPersistenceIdBytes)
{
	const auto* field = Find(object, key);
	if (field == nullptr || !field->is<std::string>()) return false;
	const auto& text = field->get<std::string>();
	if (!IsValidUtf8Id(text, maximum)) return false;
	value = text;
	return true;
}

bool ReadRequiredUtf8String(const JsonObject& object, std::string_view key, std::string& value,
	std::size_t maximum)
{
	const auto* field = Find(object, key);
	if (field == nullptr || !field->is<std::string>()) return false;
	const auto& text = field->get<std::string>();
	if (!IsValidUtf8(text, true, maximum)) return false;
	value = text;
	return true;
}

bool ReadRequiredBoolean(const JsonObject& object, std::string_view key, bool& value)
{
	const auto* field = Find(object, key);
	if (field == nullptr || !field->is<bool>()) return false;
	value = field->get<bool>();
	return true;
}

// Only the bounded arithmetic conversion is non-throwing. JSON access
// belongs to the record transformation, which owns parse and type errors.
bool ConvertGeneration(double number, std::uint64_t& value) noexcept
{
	if (!std::isfinite(number) || number < 0.0
		|| number > static_cast<double>(kMaximumWorkingCopyPersistenceGeneration)
		|| std::floor(number) != number) {
		return false;
	}
	value = static_cast<std::uint64_t>(number);
	return true;
}

bool ReadRequiredUnsigned(const JsonObject& object, std::string_view key, std::uint64_t& value)
{
	const auto* field = Find(object, key);
	return field && field->is<double>() && ConvertGeneration(field->get<double>(), value);
}

bool ReadRequiredUInt32(const JsonObject& object, std::string_view key, std::uint32_t& value)
{
	std::uint64_t raw = 0;
	if (!ReadRequiredUnsigned(object, key, raw) || raw > (std::numeric_limits<std::uint32_t>::max)()) return false;
	value = static_cast<std::uint32_t>(raw);
	return true;
}

bool ReadOptionalUnsigned(const JsonObject& object, std::string_view key, std::optional<std::uint64_t>& value)
{
	const auto* field = Find(object, key);
	if (field == nullptr || field->is<picojson::null>()) {
		value.reset();
		return true;
	}
	std::uint64_t result = 0;
	if (!field->is<double>() || !ConvertGeneration(field->get<double>(), result)) return false;
	value = result;
	return true;
}

bool ReadOptionalString(const JsonObject& object, std::string_view key, std::optional<std::string>& value,
	std::size_t maximum = kMaximumWorkingCopyPersistenceIdBytes)
{
	const auto* field = Find(object, key);
	if (field == nullptr || field->is<picojson::null>()) {
		value.reset();
		return true;
	}
	if (!field->is<std::string>() || !IsValidUtf8Id(field->get<std::string>(), maximum)) return false;
	value = field->get<std::string>();
	return true;
}

bool HasBoundedJsonNesting(std::string_view payload) noexcept
{
	std::size_t depth = 0;
	bool inString = false;
	bool escaped = false;
	for (const char character : payload) {
		if (inString) {
			if (escaped) escaped = false;
			else if (character == '\\') escaped = true;
			else if (character == '"') inString = false;
			continue;
		}
		if (character == '"') inString = true;
		else if (character == '{' || character == '[') {
			if (++depth > kMaximumJsonDepth) return false;
		} else if (character == '}' || character == ']') {
			if (depth == 0) return false;
			--depth;
		}
	}
	return !inString && !escaped && depth == 0;
}

bool IsJsonWhitespace(char character) noexcept
{
	return character == ' ' || character == '\t' || character == '\r' || character == '\n';
}

bool ParseRoot(std::string_view payload, JsonObject& root)
{
	if (!IsValidUtf8(payload, false, kMaximumPayloadBytes)
		|| !HasBoundedJsonNesting(payload)) return false;
	JsonValue rootValue;
	std::string parseError;
	auto position = picojson::parse(rootValue, payload.begin(), payload.end(), &parseError);
	while (position != payload.end() && IsJsonWhitespace(*position)) ++position;
	if (!parseError.empty() || position != payload.end() || !rootValue.is<JsonObject>()) return false;
	root = std::move(rootValue.get<JsonObject>());
	return true;
}

JsonObject EncodeScope(const WorkingCopyPersistenceScope& scope)
{
	JsonObject result;
	result["profileId"] = JsonValue(scope.ProfileId());
	if (scope.WorkspaceId()) result["workspaceId"] = JsonValue(*scope.WorkspaceId());
	return result;
}

JsonObject EncodeIdentity(const WorkingCopyPersistenceIdentity& identity)
{
	JsonObject result;
	if (identity.CanonicalResource()) result["resource"] = JsonValue(*identity.CanonicalResource());
	if (identity.OpaqueId()) result["opaqueId"] = JsonValue(*identity.OpaqueId());
	result["typeId"] = JsonValue(identity.TypeId());
	return result;
}

bool ReadScope(const JsonValue* field, WorkingCopyPersistenceScope& scope)
{
	if (field == nullptr || !field->is<JsonObject>()) return false;
	const auto& object = field->get<JsonObject>();
	std::string profile;
	std::optional<std::string> workspace;
	if (!ReadRequiredString(object, "profileId", profile)
		|| !ReadOptionalString(object, "workspaceId", workspace)) return false;
	WorkingCopyPersistenceScope decoded(std::move(profile), std::move(workspace));
	if (!decoded.IsValid()) return false;
	scope = std::move(decoded);
	return true;
}

bool ReadIdentity(const JsonValue* field, WorkingCopyPersistenceIdentity& identity)
{
	if (field == nullptr || !field->is<JsonObject>()) return false;
	const auto& object = field->get<JsonObject>();
	std::string type;
	std::optional<std::string> resource;
	std::optional<std::string> opaque;
	if (!ReadRequiredString(object, "typeId", type)
		|| !ReadOptionalString(object, "resource", resource, kMaximumWorkingCopyPersistenceResourceBytes)
		|| !ReadOptionalString(object, "opaqueId", opaque)) return false;
	WorkingCopyPersistenceIdentity decoded(std::move(type), std::move(resource), std::move(opaque));
	if (!decoded.IsValid()) return false;
	identity = std::move(decoded);
	return true;
}

bool HasUniqueInputIds(const std::vector<EditorSessionInputDescriptor>& inputs) noexcept
{
	if (inputs.size() < 2) return true;
	if (inputs.size() > kMaximumEditorSessionInputs) return false;
	// Sort bounded indices instead of allocating a tree of copied input IDs
	// inside the no-throw manifest validator. Persisted order stays intact.
	static_assert(kMaximumEditorSessionInputs <= (std::numeric_limits<std::uint16_t>::max)());
	std::array<std::uint16_t, kMaximumEditorSessionInputs> indices;
	const auto end = indices.begin() + static_cast<std::ptrdiff_t>(inputs.size());
	std::iota(indices.begin(), end, std::uint16_t{ 0 });
	std::sort(indices.begin(), end, [&inputs](auto left, auto right) {
		return inputs[left].inputId < inputs[right].inputId;
	});
	return std::adjacent_find(indices.begin(), end, [&inputs](auto left, auto right) {
		return inputs[left].inputId == inputs[right].inputId;
	}) == end;
}

bool IsChecksumText(std::string_view value) noexcept
{
	if (value.size() != 16) return false;
	return std::all_of(value.begin(), value.end(), [](char character) {
		return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
	});
}

std::array<char, 16> ChecksumDigits(std::string_view content) noexcept
{
	std::uint64_t value = UINT64_C(14695981039346656037);
	for (const unsigned char byte : content) {
		value ^= byte;
		value *= UINT64_C(1099511628211);
	}
	std::array<char, 16> result{};
	constexpr char kHex[] = "0123456789abcdef";
	for (std::size_t index = 0; index < result.size(); ++index) {
		const auto shift = static_cast<unsigned>((15 - index) * 4);
		result[index] = kHex[(value >> shift) & 0x0fU];
	}
	return result;
}

bool MatchesChecksum(const WorkingCopyBackup& backup) noexcept
{
	const auto digits = ChecksumDigits(backup.content);
	return backup.checksum == std::string_view(digits.data(), digits.size());
}

bool ValidBackupMetadata(const WorkingCopyBackup& backup) noexcept
{
	return backup.scope.IsValid() && backup.identity.IsValid() && backup.dirty
		&& backup.generation != 0 && backup.generation <= kMaximumWorkingCopyPersistenceGeneration
		&& backup.contentVersion != 0 && backup.contentVersion <= kMaximumWorkingCopyPersistenceGeneration
		&& *EncodingText(backup.encoding) != '\0' && *EolText(backup.eol) != '\0' && IsChecksumText(backup.checksum);
}

} // namespace

bool IsValidWorkingCopyPersistenceUtf8(
	std::string_view value, bool allowEmpty, std::size_t maximumLength) noexcept
{
	return IsValidUtf8(value, allowEmpty, maximumLength);
}

bool WorkingCopyPersistenceScope::IsValid() const noexcept
{
	return IsValidUtf8Id(m_profile) && (!m_workspace || IsValidUtf8Id(*m_workspace));
}

bool WorkingCopyPersistenceIdentity::IsValid() const noexcept
{
	return IsValidUtf8Id(m_type) && (m_resource.has_value() != m_opaque.has_value())
		&& (!m_resource || IsValidUtf8Id(*m_resource, kMaximumWorkingCopyPersistenceResourceBytes))
		&& (!m_opaque || IsValidUtf8Id(*m_opaque));
}

bool WorkingCopyBackup::IsValid() const noexcept
{
	return ValidBackupMetadata(*this)
		&& IsValidUtf8(content, true, kMaximumWorkingCopyPersistenceContentBytes)
		&& MatchesChecksum(*this);
}

bool EditorSessionInputDescriptor::IsValid() const noexcept
{
	return IsValidUtf8Id(inputId) && IsValidUtf8Id(inputTypeId) && workingCopyIdentity.IsValid() && stateVersion != 0
		&& (!backupGeneration || (*backupGeneration != 0 && *backupGeneration <= kMaximumWorkingCopyPersistenceGeneration))
		&& IsValidUtf8(state, true, kMaximumEditorSessionUntypedStateBytes);
}

bool EditorSessionManifest::IsValid() const noexcept
{
	if (!scope.IsValid() || generation == 0 || generation > kMaximumWorkingCopyPersistenceGeneration || !IsValidUtf8Id(logicalGroupId)
		|| inputs.size() > kMaximumEditorSessionInputs
		|| !std::ranges::all_of(inputs, [](const EditorSessionInputDescriptor& input) { return input.IsValid(); })
		|| !HasUniqueInputIds(inputs)) return false;
	if (!activeInputId) return true;
	return IsValidUtf8Id(*activeInputId) && std::ranges::any_of(inputs,
		[this](const EditorSessionInputDescriptor& input) { return input.inputId == *activeInputId; });
}

std::string CWorkingCopyPersistenceCodec::ComputeContentChecksum(std::string_view content) noexcept
{
	const auto digits = ChecksumDigits(content);
	return CallbackBoundary::Invoke([&] { return std::string(digits.data(), digits.size()); },
		[]() noexcept { return std::string{}; });
}

WorkingCopyBackupEncodeResult CWorkingCopyPersistenceCodec::EncodeBackup(const WorkingCopyBackup& backup) noexcept
{
	return TransformRecord<WorkingCopyBackupEncodeResult>("working-copy backup encoding failed", [&]() -> WorkingCopyBackupEncodeResult {
		if (!backup.IsValid()) return EncodeFailure<WorkingCopyBackupEncodeResult>(
			EWorkingCopyPersistenceCodecStatus::InvalidRecord, "working-copy backup validation failed");
		JsonObject root;
		root["checksum"] = JsonValue(backup.checksum);
		root["content"] = JsonValue(backup.content);
		root["contentVersion"] = JsonValue(static_cast<double>(backup.contentVersion));
		root["dirty"] = JsonValue(backup.dirty);
		root["encoding"] = JsonValue(EncodingText(backup.encoding));
		root["eol"] = JsonValue(EolText(backup.eol));
		root["formatVersion"] = JsonValue(static_cast<double>(kWorkingCopyBackupFormatVersion));
		root["generation"] = JsonValue(static_cast<double>(backup.generation));
		root["identity"] = JsonValue(EncodeIdentity(backup.identity));
		root["scope"] = JsonValue(EncodeScope(backup.scope));
		auto payload = JsonValue(std::move(root)).serialize(false);
		if (payload.size() > kMaximumPayloadBytes) return EncodeFailure<WorkingCopyBackupEncodeResult>(
			EWorkingCopyPersistenceCodecStatus::PayloadTooLarge, "working-copy backup exceeds the persistence payload limit");
		return { EWorkingCopyPersistenceCodecStatus::Succeeded, std::move(payload), {} };
	});
}

namespace {

// Keep the parsed content and candidate backup inside the same operation
// until both checksum and metadata validation have succeeded.
struct WorkingCopyBackupReader final {
	const std::string_view payload;

	[[nodiscard]] WorkingCopyBackupDecodeResult operator()() const
	{
		if (payload.size() > kMaximumPayloadBytes) return DecodeFailure<WorkingCopyBackupDecodeResult>(
			EWorkingCopyPersistenceCodecStatus::PayloadTooLarge, "working-copy backup exceeds the persistence payload limit");
		JsonObject root;
		if (!ParseRoot(payload, root)) return DecodeFailure<WorkingCopyBackupDecodeResult>(
			EWorkingCopyPersistenceCodecStatus::CorruptPayload, "working-copy backup JSON is malformed");
		std::uint32_t version = 0;
		if (!ReadRequiredUInt32(root, "formatVersion", version)) return DecodeFailure<WorkingCopyBackupDecodeResult>(
			EWorkingCopyPersistenceCodecStatus::CorruptPayload, "working-copy backup format version is invalid");
		if (version != kWorkingCopyBackupFormatVersion) return DecodeFailure<WorkingCopyBackupDecodeResult>(
			EWorkingCopyPersistenceCodecStatus::UnsupportedSchema, "working-copy backup format version is unsupported");

		WorkingCopyPersistenceScope scope;
		WorkingCopyPersistenceIdentity identity;
		std::uint64_t generation{}, contentVersion{};
		std::string checksum, encoding, eol;
		bool dirty{};
		if (!ReadScope(Find(root, "scope"), scope) || !ReadIdentity(Find(root, "identity"), identity)
			|| !ReadRequiredUnsigned(root, "generation", generation)
			|| !ReadRequiredUnsigned(root, "contentVersion", contentVersion)
			|| !ReadRequiredString(root, "checksum", checksum, 16)
			|| !ReadRequiredString(root, "encoding", encoding, 32)
			|| !ReadRequiredString(root, "eol", eol, 32)
			|| !ReadRequiredBoolean(root, "dirty", dirty)) return DecodeFailure<WorkingCopyBackupDecodeResult>(
				EWorkingCopyPersistenceCodecStatus::CorruptPayload, "working-copy backup metadata is invalid");
		const auto* content = Find(root, "content");
		if (content == nullptr || !content->is<std::string>()
			|| !IsValidUtf8(content->get<std::string>(), true, kMaximumWorkingCopyPersistenceContentBytes)) return DecodeFailure<WorkingCopyBackupDecodeResult>(
				EWorkingCopyPersistenceCodecStatus::CorruptPayload, "working-copy backup content is invalid");
		const auto parsedEncoding = ParseEncoding(encoding);
		const auto parsedEol = ParseEol(eol);
		if (!parsedEncoding || !parsedEol || !IsChecksumText(checksum)) return DecodeFailure<WorkingCopyBackupDecodeResult>(
			EWorkingCopyPersistenceCodecStatus::CorruptPayload, "working-copy backup text metadata is invalid");
		// One immutable allocation is retained through load, adoption and Commit.
		auto backup = std::make_shared<const WorkingCopyBackup>(std::move(scope), std::move(identity),
			generation, contentVersion, std::move(checksum), *parsedEncoding, *parsedEol, dirty, content->get<std::string>());
		if (!MatchesChecksum(*backup)) return DecodeFailure<WorkingCopyBackupDecodeResult>(
			EWorkingCopyPersistenceCodecStatus::ChecksumMismatch, "working-copy backup checksum does not match content");
		if (!ValidBackupMetadata(*backup)) return DecodeFailure<WorkingCopyBackupDecodeResult>(
			EWorkingCopyPersistenceCodecStatus::CorruptPayload, "working-copy backup record is invalid");
		return { EWorkingCopyPersistenceCodecStatus::Succeeded, std::move(backup), {} };
	}
};

} // namespace

WorkingCopyBackupDecodeResult CWorkingCopyPersistenceCodec::DecodeBackup(std::string_view payload) noexcept
{
	return TransformRecord<WorkingCopyBackupDecodeResult>(
		"working-copy backup decoding failed", WorkingCopyBackupReader{ payload });
}

EditorSessionManifestEncodeResult CWorkingCopyPersistenceCodec::EncodeSession(const EditorSessionManifest& manifest) noexcept
{
	return TransformRecord<EditorSessionManifestEncodeResult>("editor session manifest encoding failed", [&]() -> EditorSessionManifestEncodeResult {
		if (!manifest.IsValid()) return EncodeFailure<EditorSessionManifestEncodeResult>(
			EWorkingCopyPersistenceCodecStatus::InvalidRecord, "editor session manifest validation failed");
		JsonArray inputs;
		inputs.reserve(manifest.inputs.size());
		for (const auto& input : manifest.inputs) {
			if (!IsKnownInputType(input.inputTypeId)) return EncodeFailure<EditorSessionManifestEncodeResult>(
				EWorkingCopyPersistenceCodecStatus::UnknownInputType, "editor session input type is not registered");
			JsonObject item;
			if (input.backupGeneration) item["backupGeneration"] = JsonValue(static_cast<double>(*input.backupGeneration));
			item["identity"] = JsonValue(EncodeIdentity(input.workingCopyIdentity));
			item["inputId"] = JsonValue(input.inputId);
			item["inputTypeId"] = JsonValue(input.inputTypeId);
			item["state"] = JsonValue(input.state);
			item["stateVersion"] = JsonValue(static_cast<double>(input.stateVersion));
			inputs.emplace_back(std::move(item));
		}
		JsonObject root;
		if (manifest.activeInputId) root["activeInputId"] = JsonValue(*manifest.activeInputId);
		root["formatVersion"] = JsonValue(static_cast<double>(kEditorSessionManifestFormatVersion));
		root["generation"] = JsonValue(static_cast<double>(manifest.generation));
		root["inputs"] = JsonValue(std::move(inputs));
		root["logicalGroupId"] = JsonValue(manifest.logicalGroupId);
		root["scope"] = JsonValue(EncodeScope(manifest.scope));
		auto payload = JsonValue(std::move(root)).serialize(false);
		if (payload.size() > kMaximumPayloadBytes) return EncodeFailure<EditorSessionManifestEncodeResult>(
			EWorkingCopyPersistenceCodecStatus::PayloadTooLarge, "editor session manifest exceeds the persistence payload limit");
		return { EWorkingCopyPersistenceCodecStatus::Succeeded, std::move(payload), {} };
	});
}

namespace {

// Accumulate inputs only inside this operation. An exception unwinds the
// entire candidate before TransformRecord supplies the failed result.
struct EditorSessionManifestReader final {
	const std::string_view payload;

	[[nodiscard]] EditorSessionManifestDecodeResult operator()() const
	{
		if (payload.size() > kMaximumPayloadBytes) return DecodeFailure<EditorSessionManifestDecodeResult>(
			EWorkingCopyPersistenceCodecStatus::PayloadTooLarge, "editor session manifest exceeds the persistence payload limit");
		JsonObject root;
		if (!ParseRoot(payload, root)) return DecodeFailure<EditorSessionManifestDecodeResult>(
			EWorkingCopyPersistenceCodecStatus::CorruptPayload, "editor session manifest JSON is malformed");
		std::uint32_t version = 0;
		if (!ReadRequiredUInt32(root, "formatVersion", version)) return DecodeFailure<EditorSessionManifestDecodeResult>(
			EWorkingCopyPersistenceCodecStatus::CorruptPayload, "editor session manifest format version is invalid");
		if (version != kEditorSessionManifestFormatVersion) return DecodeFailure<EditorSessionManifestDecodeResult>(
			EWorkingCopyPersistenceCodecStatus::UnsupportedSchema, "editor session manifest format version is unsupported");
		const auto* inputsValue = Find(root, "inputs");
		if (inputsValue == nullptr || !inputsValue->is<JsonArray>()
			|| inputsValue->get<JsonArray>().size() > kMaximumEditorSessionInputs) return DecodeFailure<EditorSessionManifestDecodeResult>(
				EWorkingCopyPersistenceCodecStatus::CorruptPayload, "editor session input collection is invalid");

		WorkingCopyPersistenceScope scope;
		std::uint64_t generation{};
		std::string group;
		std::optional<std::string> active;
		if (!ReadScope(Find(root, "scope"), scope)
			|| !ReadRequiredUnsigned(root, "generation", generation)
			|| !ReadRequiredString(root, "logicalGroupId", group)
			|| !ReadOptionalString(root, "activeInputId", active)) return DecodeFailure<EditorSessionManifestDecodeResult>(
				EWorkingCopyPersistenceCodecStatus::CorruptPayload, "editor session manifest metadata is invalid");
		std::vector<EditorSessionInputDescriptor> inputs;
		inputs.reserve(inputsValue->get<JsonArray>().size());
		for (const auto& value : inputsValue->get<JsonArray>()) {
			if (!value.is<JsonObject>()) return DecodeFailure<EditorSessionManifestDecodeResult>(
				EWorkingCopyPersistenceCodecStatus::CorruptPayload, "editor session input is invalid");
			const auto& object = value.get<JsonObject>();
			std::string id, type, state;
			WorkingCopyPersistenceIdentity identity;
			std::uint32_t stateVersion{};
			std::optional<std::uint64_t> backupGeneration;
			if (!ReadRequiredString(object, "inputId", id)
				|| !ReadRequiredString(object, "inputTypeId", type)
				|| !ReadIdentity(Find(object, "identity"), identity)
				|| !ReadRequiredUInt32(object, "stateVersion", stateVersion)
				|| !ReadRequiredUtf8String(object, "state", state, kMaximumEditorSessionUntypedStateBytes)
				|| !ReadOptionalUnsigned(object, "backupGeneration", backupGeneration)) return DecodeFailure<EditorSessionManifestDecodeResult>(
					EWorkingCopyPersistenceCodecStatus::CorruptPayload, "editor session input metadata is invalid");
			if (!IsKnownInputType(type)) return DecodeFailure<EditorSessionManifestDecodeResult>(
				EWorkingCopyPersistenceCodecStatus::UnknownInputType, "editor session input type is not registered");
			inputs.emplace_back(std::move(id), std::move(type), std::move(identity), stateVersion,
				std::move(state), backupGeneration);
		}
		auto manifest = std::make_shared<const EditorSessionManifest>(std::move(scope), generation,
			std::move(group), std::move(active), std::move(inputs));
		if (!manifest->IsValid()) return DecodeFailure<EditorSessionManifestDecodeResult>(
			EWorkingCopyPersistenceCodecStatus::CorruptPayload, "editor session manifest record is invalid");
		return { EWorkingCopyPersistenceCodecStatus::Succeeded, std::move(manifest), {} };
	}
};

} // namespace

EditorSessionManifestDecodeResult CWorkingCopyPersistenceCodec::DecodeSession(std::string_view payload) noexcept
{
	return TransformRecord<EditorSessionManifestDecodeResult>(
		"editor session manifest decoding failed", EditorSessionManifestReader{ payload });
}

} // namespace workbench::editor::persistence
