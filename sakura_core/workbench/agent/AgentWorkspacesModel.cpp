/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <exception>

#include "workbench/agent/AgentWorkspacesModel.h"
#include "cxx/ResourceHolder.hpp"

#include <Windows.h>

#include <algorithm>
#include <filesystem>
#include <utility>
#include <vector>

namespace workbench::agent {
namespace {

constexpr std::size_t kMaximumPhysicalFallbackRecords = 128;

std::wstring Utf8ToWide(std::string_view value)
{
	if (value.empty()) return {};
	const int length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		value.data(), static_cast<int>(value.size()), nullptr, 0);
	if (length <= 0) return {};
	std::wstring result(static_cast<std::size_t>(length), L'\0');
	if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		value.data(), static_cast<int>(value.size()), result.data(), length) != length) {
		return {};
	}
	return result;
}

std::wstring DisplayName(const worktree::GitWorktreeRecord& record)
{
	const std::filesystem::path path(record.Path());
	auto name = path.filename().wstring();
	if (name.empty()) name = path.root_name().wstring();
	return name.empty() ? record.Path() : name;
}

std::wstring BranchLabel(const worktree::GitWorktreeRecord& record)
{
	if (record.Bare()) return L"Bare";
	if (record.Detached() || !record.Branch()) return L"Detached";
	constexpr std::string_view prefix = "refs/heads/";
	const std::string_view branch = *record.Branch();
	return Utf8ToWide(branch.starts_with(prefix) ? branch.substr(prefix.size()) : branch);
}

std::wstring HeadLabel(std::string_view head)
{
	constexpr std::size_t abbreviatedLength = 7;
	return Utf8ToWide(head.substr(0, std::min(head.size(), abbreviatedLength)));
}

} // namespace

bool IsWorktreeIdentityAtOrBelow(const std::wstring_view candidateIdentity,
	const std::wstring_view worktreeIdentity) noexcept
{
	if (candidateIdentity.empty() || worktreeIdentity.empty()) return false;
	if (candidateIdentity == worktreeIdentity) return true;
	if (!candidateIdentity.starts_with(worktreeIdentity)) return false;
	if (worktreeIdentity.back() == L'\\') return true;
	return candidateIdentity.size() > worktreeIdentity.size()
		&& candidateIdentity[worktreeIdentity.size()] == L'\\';
}

std::optional<std::wstring> ResolvePhysicalDirectoryIdentity(
	const std::wstring_view path) noexcept
{
	if (path.empty() || path.size() > 32766) return std::nullopt;
	try {
		const std::wstring owned(path);
		const HANDLE handle = ::CreateFileW(owned.c_str(), FILE_READ_ATTRIBUTES,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS, nullptr);
		if (handle == INVALID_HANDLE_VALUE) return std::nullopt;
		const cxx::ResourceHolder<&::CloseHandle> directory{ handle };
		DWORD required = ::GetFinalPathNameByHandleW(directory.get(), nullptr, 0,
			FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
		if (required == 0 || required > 32767) return std::nullopt;
		std::vector<wchar_t> buffer(static_cast<std::size_t>(required) + 1U, L'\0');
		const DWORD written = ::GetFinalPathNameByHandleW(directory.get(), buffer.data(),
			static_cast<DWORD>(buffer.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
		if (written == 0 || written >= buffer.size()) return std::nullopt;
		std::wstring result(buffer.data(), written);
		std::ranges::replace(result, L'/', L'\\');
		constexpr std::wstring_view uncPrefix = L"\\\\?\\UNC\\";
		constexpr std::wstring_view devicePrefix = L"\\\\?\\";
		if (result.starts_with(uncPrefix)) {
			result = L"\\\\" + result.substr(uncPrefix.size());
		} else if (result.starts_with(devicePrefix)) {
			result.erase(0, devicePrefix.size());
		}
		std::wstring normalized(result.size(), L'\0');
		const int lowered = ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
			result.data(), static_cast<int>(result.size()), normalized.data(),
			static_cast<int>(normalized.size()), nullptr, nullptr, 0);
		if (lowered != static_cast<int>(normalized.size())) return std::nullopt;
		result = std::move(normalized);
		while (result.size() > 4 && result.back() == L'\\') result.pop_back();
		return result;
	} catch (const std::exception&) {
		return std::nullopt;
	}
}

AgentWorkspacesProjectionResult::AgentWorkspacesProjectionResult(
	std::vector<AgentWorktreeRow> rows, std::wstring_view selectedIdentity)
	: m_status(EAgentWorkspacesProjectionStatus::CurrentWorktreeUnavailable)
{
	std::optional<std::size_t> current;
	std::optional<std::size_t> selected;
	for (std::size_t index = 0; index < rows.size(); ++index) {
		if (rows[index].windowState == EAgentWorktreeWindowState::ThisWindow) {
			if (current) {
				m_status = EAgentWorkspacesProjectionStatus::AmbiguousCurrentWorktree;
				return;
			}
			current = index;
		}
		if (!selected && !selectedIdentity.empty() && rows[index].identity == selectedIdentity) selected = index;
	}
	if (!current) return;
	m_rows = std::move(rows);
	m_currentIndex = current;
	m_selectedIndex = selected.value_or(*current);
	m_status = EAgentWorkspacesProjectionStatus::Succeeded;
}

AgentWorkspacesProjectionResult ProjectAgentWorkspaces(
	const std::span<const worktree::GitWorktreeRecord> records,
	const std::wstring_view workspacePath,
	const std::wstring_view selectedIdentity,
	const AgentDirectoryIdentityResolver& identityResolver)
{
	if (workspacePath.empty()) {
		return AgentWorkspacesProjectionResult(EAgentWorkspacesProjectionStatus::NoWorkspace);
	}
	if (!identityResolver) {
		return AgentWorkspacesProjectionResult(EAgentWorkspacesProjectionStatus::InvalidWorkspacePath);
	}
	const auto physicalWorkspace = identityResolver(workspacePath);
	if (!physicalWorkspace) {
		return AgentWorkspacesProjectionResult(EAgentWorkspacesProjectionStatus::InvalidWorkspacePath);
	}

	std::optional<std::size_t> currentIndex;
	std::size_t currentSpecificity = 0;
	bool ambiguous = false;
	auto consider = [&](const std::size_t index, const std::wstring_view physicalWorktree) {
		if (!IsWorktreeIdentityAtOrBelow(*physicalWorkspace, physicalWorktree)) return;
		if (!currentIndex || physicalWorktree.size() > currentSpecificity) {
			currentIndex = index;
			currentSpecificity = physicalWorktree.size();
			ambiguous = false;
		} else if (physicalWorktree.size() == currentSpecificity
			&& records[index].Identity() != records[*currentIndex].Identity()) {
			ambiguous = true;
		}
	};
	// Git normally reports the final DOS path it registered. This fast path is
	// O(N) string work and keeps directory handles off the UI path.
	for (std::size_t index = 0; index < records.size(); ++index) {
		consider(index, records[index].Identity());
	}
	// A junction, symlink, or SUBST alias may make the registered lexical path
	// differ from the opened folder's final path. Resolve a bounded fallback set;
	// a repository with more records fails closed instead of doing unbounded I/O.
	if (!currentIndex && records.size() <= kMaximumPhysicalFallbackRecords) {
		for (std::size_t index = 0; index < records.size(); ++index) {
			const auto physicalWorktree = identityResolver(records[index].Path());
			if (physicalWorktree) consider(index, *physicalWorktree);
		}
	}
	if (ambiguous) {
		return AgentWorkspacesProjectionResult(EAgentWorkspacesProjectionStatus::AmbiguousCurrentWorktree);
	}
	if (!currentIndex) {
		return AgentWorkspacesProjectionResult(EAgentWorkspacesProjectionStatus::CurrentWorktreeUnavailable);
	}

	std::vector<AgentWorktreeRow> rows;
	rows.reserve(records.size());
	for (std::size_t index = 0; index < records.size(); ++index) {
		const auto& record = records[index];
		rows.emplace_back(record.Path(), record.Identity(), DisplayName(record), BranchLabel(record), HeadLabel(record.Head()),
			*currentIndex == index ? EAgentWorktreeWindowState::ThisWindow : EAgentWorktreeWindowState::OpenInNewWindow,
			record.Detached(), record.Bare(), record.Locked(), record.Prunable());
	}
	return AgentWorkspacesProjectionResult(std::move(rows), selectedIdentity);
}

} // namespace workbench::agent
