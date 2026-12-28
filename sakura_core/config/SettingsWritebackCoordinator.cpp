/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"

#include "config/SettingsWritebackCoordinator.h"

#include <sakura/foundation/CallbackBoundary.h>
#include <sakura/uri/UriIdentity.h>

#include <utility>

namespace config {

namespace {

bool IsSameUri(const std::optional<platform::uri::Uri>& left, const std::optional<platform::uri::Uri>& right) noexcept
{
	return left.has_value() == right.has_value()
		&& (!left || platform::uri::UriIdentityService::IsEqual(*left, *right));
}

bool IsSameBaseTarget(const ConfigurationTarget& source, const ConfigurationTarget& edit) noexcept
{
	return source.profileId == edit.profileId
		&& !source.languageId
		&& IsSameUri(source.workspaceUri, edit.workspaceUri)
		&& IsSameUri(source.folderUri, edit.folderUri);
}

bool MatchesDocumentScope(
	editing::EConfigurationDocumentScope documentScope,
	EConfigurationScope sourceScope) noexcept
{
	switch (documentScope) {
	case editing::EConfigurationDocumentScope::Profile:
	case editing::EConfigurationDocumentScope::User:
		return sourceScope == EConfigurationScope::Profile;
	case editing::EConfigurationDocumentScope::Workspace:
		return sourceScope == EConfigurationScope::Workspace;
	case editing::EConfigurationDocumentScope::Folder:
		return sourceScope == EConfigurationScope::Folder;
	case editing::EConfigurationDocumentScope::LanguageOverride:
		return sourceScope == EConfigurationScope::Profile
			|| sourceScope == EConfigurationScope::Workspace
			|| sourceScope == EConfigurationScope::Folder;
	}
	return false;
}

} // namespace

CSettingsWritebackCoordinator::CSettingsWritebackCoordinator(
	platform::filesystem::IFileService& fileService,
	CConfigurationFileSourceController& fileSources) noexcept
	: m_fileSources(fileSources)
	, m_editor(fileService)
{
}

SettingsWritebackResult CSettingsWritebackCoordinator::Result(
	ESettingsWritebackStatus status,
	std::string diagnostic)
{
	return { status, std::move(diagnostic) };
}

bool CSettingsWritebackCoordinator::IsValidRequest(const SettingsWritebackRequest& request) noexcept
{
	if (request.documentKey.empty() || request.source.sourceId.empty() || !request.edit.target.resource) return false;
	if (!IsSameBaseTarget(request.source.target, request.edit.target.target)) return false;
	return MatchesDocumentScope(request.edit.target.scope, request.source.scope);
}

SettingsWritebackResult CSettingsWritebackCoordinator::Write(const SettingsWritebackRequest& request)
{
	std::lock_guard lock(m_mutex);
	if (IsStopped()) return Result(ESettingsWritebackStatus::Stopped, "settings writeback is stopped");
	if (!IsValidRequest(request)) return Result(ESettingsWritebackStatus::InvalidRequest, "settings writeback request does not match its source owner");

	return platform::foundation::CallbackBoundary::Invoke([&] {
		for (std::size_t attempt = 1; attempt <= kMaximumAttempts; ++attempt) {
			auto edited = m_editor.Edit(request.edit);
			const bool conflict = edited.status == editing::EConfigurationDocumentEditStatus::Conflict;
			if (conflict && attempt < kMaximumAttempts) continue;

			// Capture both terminal outcomes before moving either. A rejected
			// edit must never trigger a reload, even on the replay path.
			std::optional<ConfigurationFileSourceControllerResult> snapshot;
			ESettingsWritebackStatus status;
			const char* diagnostic;
			if (!edited.Succeeded()) {
				status = conflict ? ESettingsWritebackStatus::Conflict : ESettingsWritebackStatus::EditRejected;
				diagnostic = conflict ? "settings writeback remained conflicted after bounded replay"
					: "settings document edit did not reach an accepted terminal state";
			} else {
				snapshot.emplace(m_fileSources.Reload(
					request.documentKey, request.source, *request.edit.target.resource));
				if (!snapshot->Succeeded()) {
					status = ESettingsWritebackStatus::ResnapshotRejected;
					diagnostic = "settings document was not accepted by its source owner after writeback";
				} else if (attempt > 1) {
					status = ESettingsWritebackStatus::Replayed;
					diagnostic = "settings writeback replayed after a conflict";
				} else {
					status = edited.status == editing::EConfigurationDocumentEditStatus::NoChange
						? ESettingsWritebackStatus::NoChange : ESettingsWritebackStatus::Applied;
					diagnostic = "settings writeback and resnapshot completed";
				}
			}
			return SettingsWritebackResult{ status, diagnostic, attempt, std::move(edited), std::move(snapshot) };
		}
		return Result(ESettingsWritebackStatus::Failed, "settings writeback exhausted without a terminal result");
	}, [] {
		return Result(ESettingsWritebackStatus::Failed, "settings writeback failed unexpectedly");
	});
}

SettingsWritebackResult CSettingsWritebackCoordinator::Stop() noexcept
{
	return platform::foundation::CallbackBoundary::Invoke([this] {
		{
			std::lock_guard lock(m_mutex);
			m_stopped.store(true, std::memory_order_release);
		}
		return Result(ESettingsWritebackStatus::Stopped, "settings writeback is stopped");
	}, [this]() noexcept {
		// Keep admission closed even if synchronization or diagnostic
		// allocation failed. No further callback or allocation is needed.
		m_stopped.store(true, std::memory_order_release);
		return SettingsWritebackResult{ ESettingsWritebackStatus::Stopped, {} };
	});
}

bool CSettingsWritebackCoordinator::IsStopped() const noexcept
{
	return m_stopped.load(std::memory_order_acquire);
}

} // namespace config
