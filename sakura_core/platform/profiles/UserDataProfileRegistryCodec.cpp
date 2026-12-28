/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "platform/profiles/UserDataProfileRegistryCodec.h"

#include <numeric>
#include <array>
#include <limits>

namespace platform::profiles {
namespace {

constexpr std::string_view kMagic = "sakura-profile-registry";
constexpr std::uint32_t kVersion = 1;
// IStorageService accepts UTF-8 values up to 64 KiB.  The binary payload is
// Base64 encoded at the boundary, so keep its worst-case textual form bounded.
constexpr std::size_t kMaximumDocumentBytes = 48 * 1024;
constexpr std::size_t kMaximumTextDocumentBytes = 64 * 1024;
constexpr std::uint32_t kMaximumProfiles = 256;
constexpr std::uint32_t kMaximumAssociations = 1024;
constexpr std::uint32_t kMaximumStringBytes = 16 * 1024;

void PutU32(std::string& out, std::uint32_t value)
{
	for (int shift = 0; shift != 32; shift += 8) out.push_back(static_cast<char>((value >> shift) & 0xff));
}
void PutU64(std::string& out, std::uint64_t value)
{
	for (int shift = 0; shift != 64; shift += 8) out.push_back(static_cast<char>((value >> shift) & 0xff));
}
// The view always denotes the remaining bytes. No cursor can advance past
// the end, and a truncated field is rejected before reading any of its bytes.
template<class UInt>
bool ReadLittleEndian(std::string_view& input, UInt& value)
{
	if (input.size() < sizeof(UInt)) return false;
	UInt decoded = 0;
	unsigned int shift = 0;
	for (const unsigned char byte : input.substr(0, sizeof(UInt))) {
		decoded |= static_cast<UInt>(byte) << shift;
		shift += 8;
	}
	input.remove_prefix(sizeof(UInt));
	value = decoded;
	return true;
}
bool ToUtf8(std::wstring_view value, std::string& output)
{
	const int bytes = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
	if (bytes < 0 || (bytes == 0 && !value.empty()) || static_cast<std::uint32_t>(bytes) > kMaximumStringBytes) return false;
	output.resize(static_cast<std::size_t>(bytes));
	return bytes == 0 || ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), output.data(), bytes, nullptr, nullptr) == bytes;
}
bool FromUtf8(std::string_view value, std::wstring& output)
{
	if (value.size() > kMaximumStringBytes) return false;
	const int characters = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
	if (characters < 0 || (characters == 0 && !value.empty())) return false;
	output.resize(static_cast<std::size_t>(characters));
	return characters == 0 || ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), output.data(), characters) == characters;
}
char ToBase64Char(unsigned char value)
{
	constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	return alphabet[value];
}
int FromBase64Char(char value)
{
	if (value >= 'A' && value <= 'Z') return value - 'A';
	if (value >= 'a' && value <= 'z') return value - 'a' + 26;
	if (value >= '0' && value <= '9') return value - '0' + 52;
	if (value == '+') return 62;
	if (value == '/') return 63;
	return -1;
}
std::string EncodeBase64(std::string_view input)
{
	std::string output;
	output.reserve(((input.size() + 2) / 3) * 4);
	for (std::size_t offset = 0; offset < input.size(); offset += 3) {
		const auto first = static_cast<unsigned char>(input[offset]);
		const bool hasSecond = offset + 1 < input.size();
		const bool hasThird = offset + 2 < input.size();
		const auto second = hasSecond ? static_cast<unsigned char>(input[offset + 1]) : 0;
		const auto third = hasThird ? static_cast<unsigned char>(input[offset + 2]) : 0;
		output.push_back(ToBase64Char(first >> 2));
		output.push_back(ToBase64Char(static_cast<unsigned char>(((first & 0x03) << 4) | (second >> 4))));
		output.push_back(hasSecond ? ToBase64Char(static_cast<unsigned char>(((second & 0x0f) << 2) | (third >> 6))) : '=');
		output.push_back(hasThird ? ToBase64Char(third & 0x3f) : '=');
	}
	return output;
}
bool DecodeBase64(std::string_view input, std::string& output)
{
	if (input.empty() || input.size() > kMaximumTextDocumentBytes || input.size() % 4 != 0) return false;
	output.clear();
	output.reserve(input.size() / 4 * 3);
	for (std::size_t offset = 0; offset < input.size(); offset += 4) {
		const int first = FromBase64Char(input[offset]);
		const int second = FromBase64Char(input[offset + 1]);
		const bool paddedThird = input[offset + 2] == '=';
		const bool paddedFourth = input[offset + 3] == '=';
		const int third = paddedThird ? 0 : FromBase64Char(input[offset + 2]);
		const int fourth = paddedFourth ? 0 : FromBase64Char(input[offset + 3]);
		if (first < 0 || second < 0 || third < 0 || fourth < 0 || (paddedThird && !paddedFourth)
			|| ((paddedThird || paddedFourth) && offset + 4 != input.size())
			|| (paddedThird && (second & 0x0f) != 0) || (paddedFourth && !paddedThird && (third & 0x03) != 0)) return false;
		output.push_back(static_cast<char>((first << 2) | (second >> 4)));
		if (!paddedThird) output.push_back(static_cast<char>((second << 4) | (third >> 2)));
		if (!paddedFourth) output.push_back(static_cast<char>((third << 6) | fourth));
	}
	return output.size() <= kMaximumDocumentBytes;
}
bool PutString(std::string& output, std::wstring_view value)
{
	std::string utf8;
	if (!ToUtf8(value, utf8)) return false;
	PutU32(output, static_cast<std::uint32_t>(utf8.size()));
	output.append(utf8);
	return output.size() <= kMaximumDocumentBytes;
}
bool GetString(std::string_view& input, std::wstring& value)
{
	std::uint32_t bytes = 0;
	if (!ReadLittleEndian(input, bytes) || bytes > kMaximumStringBytes || input.size() < bytes) return false;
	if (!FromUtf8(input.substr(0, bytes), value)) return false;
	input.remove_prefix(bytes);
	return true;
}
bool PutProfile(std::string& output, const UserDataProfileDescriptor& profile)
{
	if (!PutString(output, profile.ProfileId()) || !PutString(output, profile.DisplayName())) return false;
	output.push_back(static_cast<char>(profile.Kind()));
	output.push_back(static_cast<char>(profile.ResourceInheritance().Flags()));
	if (profile.LegacyAliases().size() > kMaximumAssociations) return false;
	PutU32(output, static_cast<std::uint32_t>(profile.LegacyAliases().size()));
	const auto& aliases = profile.LegacyAliases();
	return std::accumulate(aliases.begin(), aliases.end(), true,
		[&output](bool ok, const auto& alias) { return ok && PutString(output, alias); });
}
bool GetProfile(std::string_view& input, UserDataProfileDescriptor& profile)
{
	UserDataProfileId id;
	std::wstring name;
	if (!GetString(input, id) || !GetString(input, name) || input.size() < 2) return false;
	const auto kind = static_cast<unsigned char>(input[0]);
	const auto inheritance = static_cast<unsigned char>(input[1]);
	input.remove_prefix(2);
	if (kind > static_cast<unsigned char>(UserDataProfileKind::Transient) || (inheritance & ~0x3f) != 0) return false;
	std::uint32_t aliases{};
	if (!ReadLittleEndian(input, aliases) || aliases > kMaximumAssociations) return false;
	std::vector<std::wstring> names(aliases);
	for (auto& alias : names) if (!GetString(input, alias)) return false;
	profile = { std::move(id), std::move(name), static_cast<UserDataProfileKind>(kind),
		std::move(names), UserDataProfileResourceInheritance::FromFlags(inheritance) };
	return true;
}

} // namespace

std::string EncodeUserDataProfileRegistryDocument(const UserDataProfileRegistrySnapshot& snapshot)
{
	if (snapshot.Profiles().size() > kMaximumProfiles || snapshot.WorkspaceAssociations().size() > kMaximumAssociations
		|| snapshot.EmptyWindowAssociations().size() > kMaximumAssociations) return {};
	std::string output(kMagic);
	PutU32(output, kVersion);
	PutU64(output, snapshot.Revision());
	if (!PutString(output, snapshot.DefaultProfileId())) return {};
	PutU32(output, static_cast<std::uint32_t>(snapshot.Profiles().size()));
	// The binary format requires left-to-right writes in snapshot order.
	const auto& profiles = snapshot.Profiles();
	const bool profilesEncoded = std::accumulate(profiles.begin(), profiles.end(), true,
		[&output](bool ok, const auto& profile) { return ok && PutProfile(output, profile); });
	if (!profilesEncoded) return {};
	PutU32(output, static_cast<std::uint32_t>(snapshot.WorkspaceAssociations().size()));
	for (const auto& [uri, profileId] : snapshot.WorkspaceAssociations()) {
		if (!PutString(output, uri.ToString()) || !PutString(output, profileId)) return {};
	}
	PutU32(output, static_cast<std::uint32_t>(snapshot.EmptyWindowAssociations().size()));
	for (const auto& [windowId, profileId] : snapshot.EmptyWindowAssociations()) {
		if (!PutString(output, windowId) || !PutString(output, profileId)) return {};
	}
	if (output.size() > kMaximumDocumentBytes) return {};
	const auto encoded = EncodeBase64(output);
	return encoded.size() <= kMaximumTextDocumentBytes ? encoded : std::string{};
}

UserDataProfileRegistryDecodeResult DecodeUserDataProfileRegistryDocument(std::string_view input)
{
	if (input.size() > kMaximumTextDocumentBytes) return { UserDataProfileRegistryCodecStatus::TooLarge, {} };
	std::string decodedInput;
	if (!DecodeBase64(input, decodedInput)) return {};
	input = decodedInput;
	if (!input.starts_with(kMagic)) return {};
	input.remove_prefix(kMagic.size());
	std::uint32_t version = 0;
	if (!ReadLittleEndian(input, version)) return {};
	if (version != kVersion) return { UserDataProfileRegistryCodecStatus::UnsupportedVersion, {} };
	std::uint64_t revision{};
	UserDataProfileId defaultProfileId;
	if (!ReadLittleEndian(input, revision) || !GetString(input, defaultProfileId)) return {};
	std::uint32_t profileCount{};
	if (!ReadLittleEndian(input, profileCount) || profileCount == 0 || profileCount > kMaximumProfiles) return {};
	std::vector<UserDataProfileDescriptor> profiles(profileCount);
	for (auto& profile : profiles) if (!GetProfile(input, profile)) return {};
	std::uint32_t workspaces = 0;
	if (!ReadLittleEndian(input, workspaces) || workspaces > kMaximumAssociations) return {};
	std::vector<std::pair<WorkspaceUri, UserDataProfileId>> workspaceAssociations;
	workspaceAssociations.reserve(workspaces);
	for (std::uint32_t index = 0; index < workspaces; ++index) {
		std::wstring uri; UserDataProfileId profileId;
		if (!GetString(input, uri) || !GetString(input, profileId)) return {};
		auto parsed = ::platform::uri::Uri::Parse(uri);
		if (!parsed) return {};
		workspaceAssociations.emplace_back(std::move(parsed).TakeValue(), std::move(profileId));
	}
	std::uint32_t emptyWindows = 0;
	if (!ReadLittleEndian(input, emptyWindows) || emptyWindows > kMaximumAssociations) return {};
	std::vector<std::pair<EmptyWindowId, UserDataProfileId>> emptyWindowAssociations;
	emptyWindowAssociations.reserve(emptyWindows);
	for (std::uint32_t index = 0; index < emptyWindows; ++index) {
		EmptyWindowId windowId; UserDataProfileId profileId;
		if (!GetString(input, windowId) || !GetString(input, profileId)) return {};
		emptyWindowAssociations.emplace_back(std::move(windowId), std::move(profileId));
	}
	if (!input.empty()) return {};
	UserDataProfileRegistrySnapshot snapshot{ revision, std::move(defaultProfileId), std::move(profiles),
		std::move(workspaceAssociations), std::move(emptyWindowAssociations) };
	UserDataProfileRegistry validator;
	if (validator.ReplaceSnapshot(snapshot) != UserDataProfileSnapshotStatus::Applied) return {};
	return { UserDataProfileRegistryCodecStatus::Decoded, std::move(snapshot) };
}

} // namespace platform::profiles
