/*! @file
 * @brief Shared remote entry rules for the stable catalog and Open Recent.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/identity/RemoteIdentity.h"
#include <sakura/uri/UriIdentity.h>

#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace workbench::project_catalog {

//! A catalog and its MRU both store this navigation value. Their kind types
//! stay distinct and neither service can edit the URI, label or remote proof
//! inside another owner's snapshot. Local entries have no remote proof.
template<class TKind>
class SavedWorkspaceEntry final {
public:
	SavedWorkspaceEntry(TKind kind, platform::uri::Uri uri, std::optional<std::wstring> label = {},
		std::optional<remote::RemoteProjectIdentity> binding = {})
		: m_kind(kind), m_uri(std::move(uri)), m_label(std::move(label)), m_remoteIdentity(std::move(binding)) {}

	[[nodiscard]] TKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] const platform::uri::Uri& Uri() const noexcept { return m_uri; }
	[[nodiscard]] const std::optional<std::wstring>& Label() const noexcept { return m_label; }
	[[nodiscard]] const std::optional<remote::RemoteProjectIdentity>& RemoteIdentity() const noexcept { return m_remoteIdentity; }

	//! Consume an input only after the service has validated its canonical path.
	[[nodiscard]] SavedWorkspaceEntry WithCanonicalUri(platform::uri::Uri uri) &&
	{
		return { m_kind, std::move(uri), std::move(m_label), std::move(m_remoteIdentity) };
	}

	//! A successful reopen with no new label retains the existing display name.
	[[nodiscard]] SavedWorkspaceEntry WithFallbackLabel(const std::optional<std::wstring>& fallback) const
	{
		return { m_kind, m_uri, m_label ? m_label : fallback, m_remoteIdentity };
	}

private:
	TKind m_kind;
	platform::uri::Uri m_uri;
	std::optional<std::wstring> m_label;
	std::optional<remote::RemoteProjectIdentity> m_remoteIdentity;
};

//! Different users may share an authority. A replacement machine, UID or
//! folder for the same user requires explicit removal of the old binding.
template<class Entry>
bool SameAccount(const Entry& left, const Entry& right)
{
	if (left.RemoteIdentity() || right.RemoteIdentity()) {
		return left.RemoteIdentity() && right.RemoteIdentity()
			&& left.RemoteIdentity()->uri == right.RemoteIdentity()->uri
			&& left.RemoteIdentity()->user == right.RemoteIdentity()->user;
	}
	return platform::uri::UriIdentityService::IsEqual(left.Uri(), right.Uri());
}

inline bool ValidBinding(const platform::uri::Uri& uri,
	const std::optional<remote::RemoteProjectIdentity>& identity, bool workspace)
{
	if (uri.Scheme() != L"vscode-remote") return !identity;
	return identity && identity->uri == uri.ToString() && remote::IsValidRemoteProjectIdentity(*identity)
		&& (!workspace || uri.Path().ends_with(L".code-workspace"));
}

//! Version 1 is the original local format. Never accept a remote URI
//! without a complete proof or downgrade a damaged remote entry to local.
inline bool DecodeBinding(std::int64_t version, const remote::RemoteObject& entry,
	const platform::uri::Uri& uri, std::wstring_view serializedUri,
	std::optional<remote::RemoteProjectIdentity>& identity)
{
	const auto found = entry.find(L"binding");
	if (uri.Scheme() != L"vscode-remote") return found == entry.end();
	if (version != 2 || found == entry.end() || serializedUri != uri.ToString()
		|| entry.size() != (entry.contains(L"label") ? 4U : 3U)) return false;
	const auto* proof = std::get_if<remote::RemoteObject>(&found->second.Value());
	if (!proof) return false;
	identity = remote::RestoreRemoteProjectIdentity(uri, *proof);
	return identity.has_value();
}

// Match the agent's exact representation of unsigned root identifiers.
inline std::string RootNumber(std::uint64_t value)
{
	auto text = std::to_string(value);
	if (value > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())) {
		return "\"" + text + "\"";
	}
	return text;
}

//! Allowlist only reconnect evidence. No option bag, session or version
//! tokens. The URI already names the authority, kind and absolute path.
inline bool AppendBinding(std::string& payload, const remote::RemoteProjectIdentity& identity,
	std::optional<std::string> (*quote)(std::wstring_view))
{
	const auto user = quote(identity.user);
	const auto machine = quote(identity.machineId);
	if (!user || !machine) return false;
	payload += ",\"binding\":{\"user\":" + *user + ",\"uid\":" + std::to_string(identity.uid)
		+ ",\"machineId\":" + *machine + ",\"device\":" + RootNumber(identity.device)
		+ ",\"inode\":" + RootNumber(identity.inode) + "}";
	return true;
}

inline std::wstring RemoteLabel(std::wstring label, const remote::RemoteProjectIdentity& identity)
{
	label += identity.options.kind == remote::RemoteKind::Wsl ? L" \u2014 WSL: " : L" \u2014 SSH: ";
	label += identity.options.target;
	label += L" (" + identity.user + L")";
	return label;
}

} // namespace workbench::project_catalog
