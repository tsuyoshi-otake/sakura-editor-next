/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "remote/identity/RemoteIdentity.h"

#include <algorithm>
#include <limits>
#include <utility>
#include <variant>

namespace remote {
namespace {

template<class T>
const T* Field(const RemoteObject& object, std::wstring_view key)
{
	const auto entry = object.find(key);
	return entry == object.end() ? nullptr : std::get_if<T>(&entry->second.Value());
}

bool IsLowerHex(std::wstring_view text) noexcept
{
	return std::all_of(text.begin(), text.end(), [](wchar_t c) {
		return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f');
	});
}

// Agent v1 reserves its own temporary names. Never turn them into documents.
bool IsStagingName(std::wstring_view name) noexcept
{
	constexpr std::wstring_view prefix = L".sakura-write-";
	return name.size() == prefix.size() + 32 + 4 && name.starts_with(prefix)
		&& name.ends_with(L".tmp") && IsLowerHex(name.substr(prefix.size(), 32));
}

// Both the root after its initial slash and each request path are separately
// bounded by the agent. Reject invalid UTF-16 rather than aliasing it to U+FFFD.
constexpr int kMaximumPathBytes = 4095;

int Utf8Size(std::wstring_view text) noexcept
{
	if (text.empty() || text.size() > kMaximumPathBytes) return 0;
	return ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
		static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
}

bool IsRelativePath(std::wstring_view path) noexcept
{
	if (path.empty()) return true;
	if (path.size() > kMaximumPathBytes || std::any_of(path.begin(), path.end(), [](wchar_t c) {
		return c < 0x20 || c == 0x7f;
	})) return false;
	int total = 0;
	for (;;) {
		const auto slash = path.find(L'/');
		const auto name = path.substr(0, slash);
		if (name.empty() || name == L"." || name == L".." || IsStagingName(name)) return false;
		const int bytes = Utf8Size(name);
		total += bytes;
		if (!bytes || bytes > 255 || total > kMaximumPathBytes) return false;
		if (slash == std::wstring_view::npos) return true;
		++total;
		path.remove_prefix(slash + 1);
	}
}

// st_dev and st_ino are unsigned. The JSON reader preserves signed integers;
// the agent uses canonical decimal strings only beyond that exact range.
std::optional<std::uint64_t> RootNumber(const RemoteObject& folder, std::wstring_view key)
{
	if (const auto* number = Field<std::int64_t>(folder, key)) {
		if (*number <= 0) return std::nullopt;
		return static_cast<std::uint64_t>(*number);
	}
	const auto* text = Field<std::wstring>(folder, key);
	if (!text || text->empty() || text->size() > 20 || text->front() == L'0') return std::nullopt;
	std::uint64_t value = 0;
	for (const auto c : *text) {
		if (c < L'0' || c > L'9') return std::nullopt;
		const auto digit = static_cast<std::uint64_t>(c - L'0');
		if (value > ((std::numeric_limits<std::uint64_t>::max)() - digit) / 10) return std::nullopt;
		value = value * 10 + digit;
	}
	if (value <= static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())) return std::nullopt;
	return value;
}

} // namespace

bool IsValidRemoteTarget(RemoteKind kind, std::wstring_view target) noexcept
{
	if (kind != RemoteKind::Wsl && kind != RemoteKind::Ssh) return false;
	if (target.empty() || target.size() > 255 || target.front() == L'-' || target.front() == L'.') return false;
	return std::all_of(target.begin(), target.end(), [](wchar_t c) {
		return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
			(c >= L'0' && c <= L'9') || c == L'_' || c == L'.' || c == L'-';
	});
}

bool IsRemoteWorkspaceValid(std::wstring_view workspace) noexcept
{
	return workspace.starts_with(L'/') && IsRelativePath(workspace.substr(1));
}

std::optional<platform::uri::Uri> RemoteFileUri(
	const RemoteConnectionOptions& options, std::wstring_view workspaceRelativePath)
{
	if (!IsValidRemoteTarget(options.kind, options.target) || !IsRemoteWorkspaceValid(options.workspace)
		|| !IsRelativePath(workspaceRelativePath)) return std::nullopt;

	std::wstring authority = options.kind == RemoteKind::Wsl ? L"wsl+" : L"ssh-remote+";
	authority += options.target;
	std::wstring path = options.workspace;
	if (!workspaceRelativePath.empty()) {
		if (path != L"/") path += L'/';
		path += workspaceRelativePath;
	}
	return platform::uri::Uri::FromComponents(L"vscode-remote", std::move(authority),
		std::move(path), std::nullopt, std::nullopt, true).ToOptional();
}

std::optional<std::wstring> RemoteWorkspaceRelativePath(
	const RemoteConnectionOptions& options, std::wstring_view resourceUri)
{
	const auto root = RemoteFileUri(options);
	if (!root) return std::nullopt;
	auto prefix = root->ToString();
	if (!prefix.ends_with(L'/')) prefix += L'/';
	// Exact authority and workspace spelling, including the slash boundary.
	// One escaped UTF-8 byte occupies at most three URI characters.
	if (!resourceUri.starts_with(prefix) || resourceUri.size() == prefix.size()
		|| resourceUri.size() - prefix.size() > 3 * kMaximumPathBytes) return std::nullopt;

	const auto parsed = platform::uri::Uri::Parse(resourceUri);
	if (!parsed || parsed.Value()->Query() || parsed.Value()->Fragment()) return std::nullopt;
	const std::wstring_view path = parsed.Value()->Path();
	const auto offset = options.workspace.size() + (options.workspace == L"/" ? 0 : 1);
	if (path.size() <= offset) return std::nullopt;
	const auto relative = path.substr(offset);
	// Uri::Parse already decoded the path. The forward mapping rejects
	// separators encoded as %2F, dot segments and alternate spellings.
	const auto canonical = RemoteFileUri(options, relative);
	if (!canonical || canonical->ToString() != resourceUri) return std::nullopt;
	return std::wstring(relative);
}

bool operator==(const RemoteProjectIdentity& left, const RemoteProjectIdentity& right) noexcept
{
	return left.options.kind == right.options.kind && left.options.target == right.options.target
		&& left.options.workspace == right.options.workspace && left.uri == right.uri
		&& left.user == right.user && left.uid == right.uid && left.machineId == right.machineId
		&& left.device == right.device && left.inode == right.inode;
}

bool IsValidRemoteProjectIdentity(const RemoteProjectIdentity& identity)
{
	const auto uri = RemoteFileUri(identity.options);
	if (!uri || uri->ToString() != identity.uri) return false;
	if (!Utf8Size(identity.user) || identity.user.find_first_not_of(L' ') == std::wstring::npos ||
		std::any_of(identity.user.begin(), identity.user.end(), [](wchar_t c) {
			return c < 0x20 || c == 0x7f || c == L'/' || c == L':';
		})) return false;
	return identity.uid != (std::numeric_limits<std::uint32_t>::max)()
		&& identity.machineId.size() == 64 && IsLowerHex(identity.machineId)
		&& identity.machineId.find_first_not_of(L'0') != std::wstring::npos
		&& identity.device != 0 && identity.inode != 0;
}

namespace {

std::optional<RemoteProjectIdentity> ReadBinding(const RemoteConnectionOptions& options,
	const platform::uri::Uri& uri, const RemoteObject& hello, const RemoteObject& folder)
{
	const auto* user = Field<std::wstring>(hello, L"user");
	const auto* uid = Field<std::int64_t>(hello, L"uid");
	const auto* machine = Field<std::wstring>(hello, L"machineId");
	if (!user || !machine) return std::nullopt;
	if (!uid || *uid < 0 || *uid >= (std::numeric_limits<std::uint32_t>::max)()) return std::nullopt;
	const auto device = RootNumber(folder, L"device");
	const auto inode = RootNumber(folder, L"inode");
	if (!device || !inode) return std::nullopt;
	RemoteProjectIdentity identity{ options, uri.ToString(), *user,
		static_cast<std::uint32_t>(*uid), *machine, *device, *inode };
	if (!IsValidRemoteProjectIdentity(identity)) return std::nullopt;
	return identity;
}

} // namespace

std::optional<RemoteProjectIdentity> BuildRemoteProjectIdentity(const RemoteSessionSnapshot& snapshot)
{
	if (snapshot.state != RemoteSessionState::Ready || snapshot.browsing
		|| snapshot.options.workspace != snapshot.canonicalPath)
		return std::nullopt;
	const auto* root = Field<std::wstring>(snapshot.folder, L"path");
	if (!root || *root != snapshot.canonicalPath) return std::nullopt;
	const auto uri = RemoteFileUri(snapshot.options);
	if (!uri) return std::nullopt;
	return ReadBinding(snapshot.options, *uri, snapshot.hello, snapshot.folder);
}

std::optional<RemoteProjectIdentity> RestoreRemoteProjectIdentity(
	const platform::uri::Uri& uri, const RemoteObject& binding)
{
	if (uri.Scheme() != L"vscode-remote" || !uri.HasAuthority() || uri.Query() || uri.Fragment()
		|| binding.size() != 5) return std::nullopt;
	const std::wstring_view authority = uri.Authority();
	constexpr std::wstring_view wsl = L"wsl+";
	constexpr std::wstring_view ssh = L"ssh-remote+";
	RemoteConnectionOptions options;
	if (authority.starts_with(wsl)) {
		options.kind = RemoteKind::Wsl;
		options.target = authority.substr(wsl.size());
	} else if (authority.starts_with(ssh)) {
		options.kind = RemoteKind::Ssh;
		options.target = authority.substr(ssh.size());
	} else return std::nullopt;
	options.workspace = uri.Path();
	return ReadBinding(options, uri, binding, binding);
}

bool MatchesRemoteReconnect(const RemoteProjectIdentity& saved, const RemoteSessionSnapshot& current)
{
	const auto actual = BuildRemoteProjectIdentity(current);
	return actual && saved == *actual;
}

} // namespace remote
