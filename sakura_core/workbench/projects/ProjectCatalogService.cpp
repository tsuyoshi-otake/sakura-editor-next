/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "workbench/projects/ProjectCatalogService.h"
#include "workbench/projects/RemoteProjectCatalogIdentity.h"

#include <sakura/serialization/JsoncDocument.h>

#include <algorithm>
#include <cwctype>
#include <string_view>
#include <variant>

namespace workbench::projects {
namespace {

using platform::serialization::JsoncValue;

constexpr std::size_t kMaximumPayloadBytes = 64U * 1024U;
constexpr std::size_t kMaximumLabelCharacters = 256;

bool IsWellFormedUtf16(const std::wstring_view value) noexcept
{
	for (std::size_t index = 0; index < value.size(); ++index) {
		const auto unit = static_cast<std::uint32_t>(value[index]);
		if (unit >= 0xd800U && unit <= 0xdbffU) {
			if (++index == value.size()) return false;
			const auto low = static_cast<std::uint32_t>(value[index]);
			if (low < 0xdc00U || low > 0xdfffU) return false;
		} else if (unit >= 0xdc00U && unit <= 0xdfffU) {
			return false;
		}
	}
	return true;
}

bool AppendUtf8(std::string& target, const std::uint32_t codePoint)
{
	if (codePoint > 0x10ffffU || (codePoint >= 0xd800U && codePoint <= 0xdfffU)) return false;
	if (codePoint <= 0x7fU) target.push_back(static_cast<char>(codePoint));
	else if (codePoint <= 0x7ffU) {
		target.push_back(static_cast<char>(0xc0U | (codePoint >> 6U)));
		target.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
	} else if (codePoint <= 0xffffU) {
		target.push_back(static_cast<char>(0xe0U | (codePoint >> 12U)));
		target.push_back(static_cast<char>(0x80U | ((codePoint >> 6U) & 0x3fU)));
		target.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
	} else {
		target.push_back(static_cast<char>(0xf0U | (codePoint >> 18U)));
		target.push_back(static_cast<char>(0x80U | ((codePoint >> 12U) & 0x3fU)));
		target.push_back(static_cast<char>(0x80U | ((codePoint >> 6U) & 0x3fU)));
		target.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
	}
	return true;
}

std::optional<std::string> QuoteJson(const std::wstring_view value)
{
	if (!IsWellFormedUtf16(value)) return std::nullopt;
	std::string result(1, '"');
	for (std::size_t index = 0; index < value.size(); ++index) {
		const auto unit = static_cast<std::uint32_t>(value[index]);
		if (unit == L'"' || unit == L'\\') {
			result.push_back('\\');
			result.push_back(static_cast<char>(unit));
		} else if (unit == L'\b') result += "\\b";
		else if (unit == L'\f') result += "\\f";
		else if (unit == L'\n') result += "\\n";
		else if (unit == L'\r') result += "\\r";
		else if (unit == L'\t') result += "\\t";
		else if (unit <= 0x1fU) {
			static constexpr char hex[] = "0123456789abcdef";
			result += "\\u00";
			result.push_back(hex[(unit >> 4U) & 0xfU]);
			result.push_back(hex[unit & 0xfU]);
		} else if (unit >= 0xd800U && unit <= 0xdbffU) {
			const auto low = static_cast<std::uint32_t>(value[++index]);
			if (!AppendUtf8(result, 0x10000U + ((unit - 0xd800U) << 10U) + (low - 0xdc00U))) return std::nullopt;
		} else if (!AppendUtf8(result, unit)) return std::nullopt;
	}
	result.push_back('"');
	return result;
}

std::optional<std::wstring> StringMember(const JsoncValue::Object& object,
	const std::wstring_view key)
{
	const auto found = object.find(key);
	if (found == object.end()) return std::nullopt;
	if (const auto* value = std::get_if<std::wstring>(&found->second.Value())) return *value;
	return std::nullopt;
}

std::optional<platform::uri::Uri> CanonicalizeUri(const platform::uri::Uri& uri)
{
	if (_wcsicmp(uri.Scheme().c_str(), L"file") == 0) {
		const auto windowsPath = uri.ToWindowsPath();
		if (!windowsPath.Value()) return std::nullopt;
		auto path = *windowsPath.Value();
		std::ranges::replace(path, L'/', L'\\');
		if (path.size() >= 2U && path[1] == L':' && path[0] >= L'a' && path[0] <= L'z') {
			path[0] = static_cast<wchar_t>(path[0] - L'a' + L'A');
		}
		auto reparsed = platform::uri::Uri::FromWindowsPath(path);
		if (!reparsed) return std::nullopt;
		return std::move(reparsed).TakeValue();
	}
	auto reparsed = platform::uri::Uri::Parse(uri.ToString());
	if (!reparsed) return std::nullopt;
	return std::move(reparsed).TakeValue();
}

bool IsWorkspaceUri(const platform::uri::Uri& uri) noexcept
{
	constexpr std::wstring_view extension = L".code-workspace";
	const auto& path = uri.Path();
	return path.size() >= extension.size()
		&& _wcsicmp(path.c_str() + path.size() - extension.size(), extension.data()) == 0;
}

const char* KindText(const EProjectKind kind) noexcept
{
	return kind == EProjectKind::Folder ? "folder" : "workspace";
}

std::optional<EProjectKind> ParseKind(const std::wstring_view value) noexcept
{
	if (value == L"folder") return EProjectKind::Folder;
	if (value == L"workspace") return EProjectKind::Workspace;
	return std::nullopt;
}

ProjectEntry UriTarget(const platform::uri::Uri& uri)
{
	return { EProjectKind::Folder, uri, std::nullopt, std::nullopt };
}

std::optional<ProjectEntry> BeforeTarget(const std::optional<platform::uri::Uri>& uri)
{
	if (!uri) return std::nullopt;
	return UriTarget(*uri);
}

bool IsTarget(const ProjectEntry& current, const ProjectEntry& target)
{
	return current.RemoteIdentity() == target.RemoteIdentity()
		&& project_catalog::SameAccount(current, target);
}

} // namespace

std::wstring ProjectComparisonKey(const ProjectEntry& project)
{
	if (!project.RemoteIdentity()) return platform::uri::UriIdentityService::MakeComparisonKey(project.Uri());
	const auto& saved = *project.RemoteIdentity();
	return saved.uri + L'\0' + saved.user + L'\0' + std::to_wstring(saved.uid) + L':'
		+ saved.machineId + L':' + std::to_wstring(saved.device) + L':' + std::to_wstring(saved.inode);
}

ProjectMoveResult MoveProjectEntry(const std::vector<ProjectEntry>& entries,
	const platform::uri::Uri& project, const std::optional<platform::uri::Uri>& before)
{
	return MoveProjectEntry(entries, UriTarget(project), BeforeTarget(before));
}

ProjectMoveResult MoveProjectEntry(const std::vector<ProjectEntry>& entries,
	const ProjectEntry& project, const std::optional<ProjectEntry>& before)
{
	const auto same = [](const ProjectEntry& target) {
		return [&target](const ProjectEntry& entry) {
			return IsTarget(entry, target);
		};
	};
	const auto source = std::ranges::find_if(entries, same(project));
	if (source == entries.end()) return { EProjectMoveStatus::UnknownProject, entries };
	const auto sourceIndex = static_cast<std::size_t>(source - entries.begin());
	std::size_t targetIndex = entries.size();
	if (before) {
		const auto target = std::ranges::find_if(entries, same(*before));
		if (target == entries.end()) return { EProjectMoveStatus::UnknownTarget, entries };
		targetIndex = static_cast<std::size_t>(target - entries.begin());
	}
	// Before itself, or before the entry that already follows it, is where it is.
	if (targetIndex == sourceIndex || targetIndex == sourceIndex + 1U) {
		return { EProjectMoveStatus::Unchanged, entries };
	}
	auto next = entries;
	auto moved = std::move(next[sourceIndex]);
	next.erase(next.begin() + static_cast<std::ptrdiff_t>(sourceIndex));
	// A move downwards accounts for its own removal (upstream openEditorsView drop).
	const auto insertAt = targetIndex > sourceIndex ? targetIndex - 1U : targetIndex;
	next.insert(next.begin() + static_cast<std::ptrdiff_t>(insertAt), std::move(moved));
	return { EProjectMoveStatus::Moved, std::move(next) };
}

CProjectCatalogService::CProjectCatalogService(std::unique_ptr<IProjectCatalogStore> store) noexcept :
	m_store(std::move(store))
{
}

ProjectCatalogResult CProjectCatalogService::Load()
{
	m_state = EProjectCatalogState::Unavailable;
	if (!m_store) return { EProjectCatalogOutcome::Failed, "project catalog store is not configured" };
	const auto loaded = m_store->Load();
	if (loaded.status == EProjectCatalogStoreLoadStatus::NotFound) {
		m_entries.clear();
		m_state = EProjectCatalogState::Ready;
		return { EProjectCatalogOutcome::Succeeded, {} };
	}
	if (loaded.status != EProjectCatalogStoreLoadStatus::Succeeded || !loaded.payload) {
		return { EProjectCatalogOutcome::Failed,
			loaded.diagnostic.empty() ? "project catalog store read failed" : loaded.diagnostic };
	}
	std::string diagnostic;
	auto decoded = Decode(*loaded.payload, diagnostic);
	if (!decoded) return { EProjectCatalogOutcome::Failed, std::move(diagnostic) };
	m_entries = std::move(*decoded);
	m_state = EProjectCatalogState::Ready;
	return { EProjectCatalogOutcome::Succeeded, {} };
}

std::vector<ProjectEntry> CProjectCatalogService::Snapshot() const
{
	return m_entries;
}

ProjectCatalogResult CProjectCatalogService::RecordSuccessfulOpen(ProjectEntry entry)
{
	if (m_state != EProjectCatalogState::Ready) {
		return { EProjectCatalogOutcome::Failed,
			"project catalog writes require a successful coherent load" };
	}
	const auto normalized = Normalize(std::move(entry));
	if (!normalized) return { EProjectCatalogOutcome::Failed, "project entry is invalid" };
	for (int attempt = 0; attempt < 2; ++attempt) {
		auto next = m_entries;
		const auto found = std::ranges::find_if(next, [&normalized](const auto& current) {
			return project_catalog::SameAccount(current, *normalized);
		});
		if (found == next.end()) {
			if (next.size() >= kMaximumProjects) {
				return { EProjectCatalogOutcome::Failed, "project catalog capacity was reached" };
			}
			next.push_back(*normalized);
		} else if (found->RemoteIdentity() != normalized->RemoteIdentity()) {
			return { EProjectCatalogOutcome::Failed, "project binding changed" };
		} else {
			*found = normalized->WithFallbackLabel(found->Label());
		}
		const auto saved = SaveEntries(next);
		if (saved.status == EProjectCatalogStoreSaveStatus::Succeeded) {
			m_entries = std::move(next);
			return { EProjectCatalogOutcome::Succeeded, {} };
		}
		if (saved.status != EProjectCatalogStoreSaveStatus::Conflict || attempt != 0) {
			return { EProjectCatalogOutcome::Failed,
				saved.diagnostic.empty() ? "project catalog store write failed" : saved.diagnostic };
		}
		const auto reloaded = Load();
		if (reloaded.outcome != EProjectCatalogOutcome::Succeeded) return reloaded;
	}
	return { EProjectCatalogOutcome::Failed, "project catalog conflict retry was exhausted" };
}

ProjectCatalogResult IProjectCatalogService::Remove(const platform::uri::Uri& uri)
{
	return Remove(UriTarget(uri));
}

ProjectCatalogResult CProjectCatalogService::Remove(const ProjectEntry& project)
{
	if (m_state != EProjectCatalogState::Ready) {
		return { EProjectCatalogOutcome::Failed,
			"project catalog writes require a successful coherent load" };
	}
	const auto canonical = Normalize(project);
	if (!canonical) return { EProjectCatalogOutcome::Failed, "project URI is invalid" };
	for (int attempt = 0; attempt < 2; ++attempt) {
		auto next = m_entries;
		const auto found = std::ranges::find_if(next, [&canonical](const auto& current) {
			return project_catalog::SameAccount(current, *canonical);
		});
		if (found == next.end()) return { EProjectCatalogOutcome::Succeeded, {} };
		if (found->RemoteIdentity() != canonical->RemoteIdentity()) {
			return { EProjectCatalogOutcome::Failed, "project binding changed" };
		}
		next.erase(found);
		const auto saved = SaveEntries(next);
		if (saved.status == EProjectCatalogStoreSaveStatus::Succeeded) {
			m_entries = std::move(next);
			return { EProjectCatalogOutcome::Succeeded, {} };
		}
		if (saved.status != EProjectCatalogStoreSaveStatus::Conflict || attempt != 0) {
			return { EProjectCatalogOutcome::Failed,
				saved.diagnostic.empty() ? "project catalog store write failed" : saved.diagnostic };
		}
		const auto reloaded = Load();
		if (reloaded.outcome != EProjectCatalogOutcome::Succeeded) return reloaded;
	}
	return { EProjectCatalogOutcome::Failed, "project catalog conflict retry was exhausted" };
}

ProjectCatalogResult IProjectCatalogService::Move(const platform::uri::Uri& project,
	const std::optional<platform::uri::Uri>& before)
{
	return Move(UriTarget(project), BeforeTarget(before));
}

ProjectCatalogResult CProjectCatalogService::Move(const ProjectEntry& project,
	const std::optional<ProjectEntry>& before)
{
	if (m_state != EProjectCatalogState::Ready) {
		return { EProjectCatalogOutcome::Failed,
			"project catalog writes require a successful coherent load" };
	}
	const auto canonicalProject = Normalize(project);
	if (!canonicalProject) return { EProjectCatalogOutcome::Failed, "project URI is invalid" };
	std::optional<ProjectEntry> canonicalBefore;
	if (before) {
		canonicalBefore = Normalize(*before);
		if (!canonicalBefore) return { EProjectCatalogOutcome::Failed, "target project URI is invalid" };
	}
	for (int attempt = 0; attempt < 2; ++attempt) {
		auto moved = MoveProjectEntry(m_entries, *canonicalProject, canonicalBefore);
		switch (moved.status) {
		case EProjectMoveStatus::Unchanged:
			return { EProjectCatalogOutcome::Succeeded, {} };
		case EProjectMoveStatus::UnknownProject:
			return { EProjectCatalogOutcome::Failed, "project is not in the catalog" };
		case EProjectMoveStatus::UnknownTarget:
			return { EProjectCatalogOutcome::Failed, "target project is not in the catalog" };
		case EProjectMoveStatus::Moved:
			break;
		}
		const auto saved = SaveEntries(moved.entries);
		if (saved.status == EProjectCatalogStoreSaveStatus::Succeeded) {
			m_entries = std::move(moved.entries);
			return { EProjectCatalogOutcome::Succeeded, {} };
		}
		if (saved.status != EProjectCatalogStoreSaveStatus::Conflict || attempt != 0) {
			return { EProjectCatalogOutcome::Failed,
				saved.diagnostic.empty() ? "project catalog store write failed" : saved.diagnostic };
		}
		const auto reloaded = Load();
		if (reloaded.outcome != EProjectCatalogOutcome::Succeeded) return reloaded;
	}
	return { EProjectCatalogOutcome::Failed, "project catalog conflict retry was exhausted" };
}

std::optional<ProjectEntry> CProjectCatalogService::Normalize(ProjectEntry entry)
{
	if (entry.Label() && (entry.Label()->empty() || entry.Label()->size() > kMaximumLabelCharacters
		|| !IsWellFormedUtf16(*entry.Label()))) return std::nullopt;
	auto uri = CanonicalizeUri(entry.Uri());
	if (!uri || uri->Path().empty() || uri->Query() || uri->Fragment()) return std::nullopt;
	if (!project_catalog::ValidBinding(*uri, entry.RemoteIdentity(), entry.Kind() == EProjectKind::Workspace)) {
		return std::nullopt;
	}
	if (entry.Kind() == EProjectKind::Workspace && !IsWorkspaceUri(*uri)) return std::nullopt;
	return std::move(entry).WithCanonicalUri(std::move(*uri));
}

std::optional<std::vector<ProjectEntry>> CProjectCatalogService::Decode(
	const std::string_view payload, std::string& diagnostic)
{
	if (payload.empty() || payload.size() > kMaximumPayloadBytes) {
		diagnostic = "project catalog payload is empty or exceeds the byte limit";
		return std::nullopt;
	}
	const auto parsed = platform::serialization::CJsoncDocument::Parse(payload);
	if (!parsed.Succeeded()) {
		diagnostic = "project catalog payload is malformed";
		return std::nullopt;
	}
	const auto* root = std::get_if<JsoncValue::Object>(&parsed.Document()->Value());
	if (!root) { diagnostic = "project catalog root is not an object"; return std::nullopt; }
	const auto version = root->find(L"version");
	const auto entries = root->find(L"entries");
	if (version == root->end() || entries == root->end()) {
		diagnostic = "project catalog payload is incomplete";
		return std::nullopt;
	}
	const auto* versionValue = std::get_if<std::int64_t>(&version->second.Value());
	const auto* array = std::get_if<JsoncValue::Array>(&entries->second.Value());
	if (!versionValue || (*versionValue != 1 && *versionValue != kProjectCatalogSchemaVersion) || !array
		|| array->size() > kMaximumProjects) {
		diagnostic = "project catalog payload has an unsupported schema or entry count";
		return std::nullopt;
	}
	std::vector<ProjectEntry> result;
	result.reserve(array->size());
	for (const auto& value : *array) {
		const auto* object = std::get_if<JsoncValue::Object>(&value.Value());
		if (!object) { diagnostic = "project catalog contains an invalid entry"; return std::nullopt; }
		const auto kind = StringMember(*object, L"kind");
		const auto uriText = StringMember(*object, L"uri");
		if (!kind || !uriText) { diagnostic = "project catalog entry is incomplete"; return std::nullopt; }
		const auto parsedKind = ParseKind(*kind);
		auto parsedUri = platform::uri::Uri::Parse(*uriText);
		std::optional<std::wstring> label;
		if (object->contains(L"label")) label = StringMember(*object, L"label");
		if (!parsedKind || !parsedUri || (object->contains(L"label") && !label)) {
			diagnostic = "project catalog entry has an invalid type";
			return std::nullopt;
		}
		std::optional<remote::RemoteProjectIdentity> binding;
		if (!project_catalog::DecodeBinding(*versionValue, *object, *parsedUri.Value(), *uriText, binding)) {
			diagnostic = "project catalog binding is invalid";
			return std::nullopt;
		}
		auto entry = Normalize({ *parsedKind, std::move(parsedUri).TakeValue(), std::move(label), std::move(binding) });
		if (!entry || std::ranges::any_of(result, [&entry](const auto& existing) {
			return project_catalog::SameAccount(existing, *entry);
		})) {
			diagnostic = "project catalog entry is invalid or duplicated";
			return std::nullopt;
		}
		result.push_back(std::move(*entry));
	}
	return result;
}

std::optional<std::string> CProjectCatalogService::RemoteLaunchEvidence(const ProjectEntry& entry)
{
	if (entry.Kind() != EProjectKind::Folder || !entry.RemoteIdentity()
		|| entry.Uri().Scheme() != L"vscode-remote") return std::nullopt;
	return Encode({ entry });
}

std::optional<remote::RemoteProjectIdentity> CProjectCatalogService::ResolveRemoteLaunch(
	const std::vector<ProjectEntry>& registered, std::string_view evidence)
{
	if (evidence.empty() || registered.size() > kMaximumProjects) return std::nullopt;
	std::string diagnostic;
	const auto decoded = Decode(evidence, diagnostic);
	if (!decoded || decoded->size() != 1) return std::nullopt;
	const auto& wanted = decoded->front();
	if (!wanted.RemoteIdentity() || wanted.Kind() != EProjectKind::Folder) return std::nullopt;
	const ProjectEntry* selected = nullptr;
	for (const auto& item : registered) {
		if (!project_catalog::SameAccount(item, wanted)) continue;
		if (selected || item.RemoteIdentity() != wanted.RemoteIdentity()
			|| item.Label() != wanted.Label()) return std::nullopt;
		selected = &item;
	}
	// Reject extra data, alternate encodings and catalog entries that can
	// no longer pass the exact same validation used by the publisher.
	if (!selected || RemoteLaunchEvidence(*selected) != evidence) return std::nullopt;
	return selected->RemoteIdentity();
}

std::optional<std::string> CProjectCatalogService::Encode(
	const std::vector<ProjectEntry>& entries)
{
	if (entries.size() > kMaximumProjects) return std::nullopt;
	const bool hasRemote = std::ranges::any_of(entries, [](const auto& entry) {
		return entry.RemoteIdentity().has_value();
	});
	std::string result = hasRemote ? "{\"version\":2,\"entries\":[" : "{\"version\":1,\"entries\":[";
	for (std::size_t index = 0; index < entries.size(); ++index) {
		const auto normalized = Normalize(entries[index]);
		if (!normalized) return std::nullopt;
		const auto uri = QuoteJson(normalized->Uri().ToString());
		if (!uri) return std::nullopt;
		if (index != 0) result.push_back(',');
		result += "{\"kind\":\"";
		result += KindText(normalized->Kind());
		result += "\",\"uri\":" + *uri;
		if (normalized->Label()) {
			const auto label = QuoteJson(*normalized->Label());
			if (!label) return std::nullopt;
			result += ",\"label\":" + *label;
		}
		if (normalized->RemoteIdentity()
			&& !project_catalog::AppendBinding(result, *normalized->RemoteIdentity(), QuoteJson)) return std::nullopt;
		result.push_back('}');
		if (result.size() > kMaximumPayloadBytes) return std::nullopt;
	}
	result += "]}";
	return result.size() <= kMaximumPayloadBytes
		? std::optional<std::string>(std::move(result)) : std::nullopt;
}

ProjectCatalogStoreSaveResult CProjectCatalogService::SaveEntries(
	const std::vector<ProjectEntry>& entries)
{
	if (!m_store) return { EProjectCatalogStoreSaveStatus::Failed, "project catalog store is not configured" };
	const auto payload = Encode(entries);
	if (!payload) return { EProjectCatalogStoreSaveStatus::Failed, "project catalog serialization failed" };
	return m_store->Save(*payload);
}

} // namespace workbench::projects
