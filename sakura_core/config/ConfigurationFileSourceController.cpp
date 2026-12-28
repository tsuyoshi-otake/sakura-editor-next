/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"

#include "config/ConfigurationFileSourceController.h"

#include <sakura/uri/UriIdentity.h>

#include <atomic>
#include <limits>
#include <utility>

namespace config {

namespace {

using EStatus = EConfigurationFileSourceControllerStatus;
using platform::filesystem::EFileResultStatus;

std::atomic<std::uint64_t> g_nextFileSourceOperation { 1 };

std::optional<std::uint64_t> NextProcessOperationSequence() noexcept
{
	auto current = g_nextFileSourceOperation.load(std::memory_order_relaxed);
	while (current != (std::numeric_limits<std::uint64_t>::max)()) {
		if (g_nextFileSourceOperation.compare_exchange_weak(
			current, current + 1, std::memory_order_relaxed, std::memory_order_relaxed)) {
			return current;
		}
	}
	return std::nullopt;
}

ConfigurationFileSourceControllerResult Failure(
	EStatus status,
	std::string diagnostic,
	std::optional<EFileResultStatus> fileStatus = std::nullopt)
{
	return { status, fileStatus, std::move(diagnostic) };
}

EStatus StatusFor(EConfigurationOutcome outcome) noexcept
{
	switch (outcome) {
	case EConfigurationOutcome::Applied: return EStatus::Applied;
	case EConfigurationOutcome::NoChange: return EStatus::NoChange;
	case EConfigurationOutcome::Replayed: return EStatus::Replayed;
	case EConfigurationOutcome::Conflict: return EStatus::Conflict;
	case EConfigurationOutcome::OperationIdConflict: return EStatus::OperationIdConflict;
	default: return EStatus::ConfigurationRejected;
	}
}

bool IsSameTarget(const ConfigurationTarget& left, const ConfigurationTarget& right) noexcept
{
	if (left.profileId != right.profileId || left.languageId != right.languageId
		|| left.workspaceUri.has_value() != right.workspaceUri.has_value()
		|| left.folderUri.has_value() != right.folderUri.has_value()) {
		return false;
	}
	if (left.workspaceUri && !platform::uri::UriIdentityService::IsEqual(*left.workspaceUri, *right.workspaceUri)) {
		return false;
	}
	return !left.folderUri || platform::uri::UriIdentityService::IsEqual(*left.folderUri, *right.folderUri);
}

} // namespace

CConfigurationFileSourceController::CConfigurationFileSourceController(
	platform::filesystem::IFileService& fileService,
	IConfigurationService& configurationService) noexcept
	: m_fileService(fileService)
	, m_configurationService(configurationService)
{
}

std::optional<std::string> CConfigurationFileSourceController::NextOperationId()
{
	const auto sequence = NextProcessOperationSequence();
	if (!sequence) return std::nullopt;
	// IConfigurationService deduplicates operation IDs across every source and
	// controller bound to the service. A process-global sequence therefore keeps
	// independently composed controllers from colliding in that replay ledger.
	return "sakura.config.file-source-controller.v1/" + std::to_string(*sequence);
}

bool CConfigurationFileSourceController::IsSameIdentity(
	const TrackedDocument& tracked,
	const ConfigurationSource& source,
	const platform::uri::Uri& resource) noexcept
{
	return tracked.source.scope == source.scope
		&& tracked.source.sourceId == source.sourceId
		&& tracked.source.priority == source.priority
		&& IsSameTarget(tracked.source.target, source.target)
		&& tracked.resourceIdentity == platform::uri::UriIdentityService::MakeComparisonKey(resource);
}

void CConfigurationFileSourceController::RememberAcceptedRevisions(
	TrackedDocument& tracked,
	const ConfigurationBatchResult& result)
{
	tracked.revisions = JsoncConfigurationSourceRevisions::FromAccepted(result, [&](const auto& source) {
		return source.scope == tracked.source.scope && source.sourceId == tracked.source.sourceId
			&& IsSameTarget(source.target, tracked.source.target);
	});
}

ConfigurationFileSourceControllerResult CConfigurationFileSourceController::ApplyDocument(
	TrackedDocument& tracked,
	std::string_view utf8,
	bool resourceWasMissing)
{
	const auto fileStatus = resourceWasMissing ? std::optional(EFileResultStatus::NotFound) : std::nullopt;
	auto operationId = NextOperationId();
	if (!operationId) {
		return Failure(EStatus::OperationIdExhausted, "configuration file operation identifier space is exhausted", fileStatus);
	}

	auto applied = CJsoncConfigurationSource::Apply(
		m_configurationService, utf8, tracked.source, std::move(*operationId), tracked.revisions);
	if (!applied.Parsed()) {
		return { EStatus::ParseFailed, fileStatus, "configuration document could not be parsed", applied.diagnostic };
	}

	const auto status = StatusFor(applied.result.outcome);
	const auto message = status == EStatus::Conflict ? "configuration document changed concurrently"
		: status == EStatus::OperationIdConflict ? "configuration operation identifier was reused for a different request"
		: status == EStatus::ConfigurationRejected ? "configuration service rejected the document replacement" : "";
	ConfigurationFileSourceControllerResult result{
		status, fileStatus, message, std::nullopt, applied.result.outcome, resourceWasMissing
	};
	if (result.Succeeded()) RememberAcceptedRevisions(tracked, applied.result);
	return result;
}

ConfigurationFileSourceControllerResult CConfigurationFileSourceController::Reload(
	std::string_view documentKey,
	const ConfigurationSource& source,
	const platform::uri::Uri& resource)
{
	std::lock_guard lock(m_mutex);
	if (documentKey.empty()) {
		return Failure(EStatus::IdentityConflict, "configuration document key is required");
	}

	const std::string key(documentKey);
	auto found = m_documents.find(key);
	if (found != m_documents.end() && !IsSameIdentity(found->second, source, resource)) {
		return Failure(EStatus::IdentityConflict, "configuration document identity changed for a tracked key");
	}

	const auto read = m_fileService.Read(resource, { .maximumBytes = CJsoncConfigurationSource::kMaximumInputBytes });
	if (!read.Succeeded() && read.Status() != EFileResultStatus::NotFound) {
		return Failure(EStatus::ReadFailed, "configuration document could not be read", read.Status());
	}
	if (read.Succeeded() && !read.Value()) {
		return Failure(EStatus::ReadFailed, "configuration document read returned no bytes", read.Status());
	}

	const bool isNew = found == m_documents.end();
	std::optional<TrackedDocument> candidate;
	if (isNew) candidate.emplace(source, platform::uri::UriIdentityService::MakeComparisonKey(resource));
	auto* tracked = isNew ? &*candidate : &found->second;

	if (read.Status() == EFileResultStatus::NotFound) {
		auto result = ApplyDocument(*tracked, "{}", true);
		if (result.Succeeded() && isNew) {
			m_documents.emplace(key, std::move(*candidate));
		}
		return result;
	}

	const auto* bytes = &*read.Value();
	const std::string utf8(bytes->begin(), bytes->end());
	auto result = ApplyDocument(*tracked, utf8, false);
	if (result.Succeeded() && isNew) {
		m_documents.emplace(key, std::move(*candidate));
	}
	return result;
}

ConfigurationFileSourceControllerResult CConfigurationFileSourceController::Remove(std::string_view documentKey)
{
	std::lock_guard lock(m_mutex);
	if (documentKey.empty()) {
		return Failure(EStatus::NotTracked, "configuration document key is not tracked");
	}
	auto found = m_documents.find(std::string(documentKey));
	if (found == m_documents.end()) {
		return Failure(EStatus::NotTracked, "configuration document key is not tracked");
	}
	auto result = ApplyDocument(found->second, "{}", false);
	if (result.Succeeded()) {
		m_documents.erase(found);
	}
	return result;
}

} // namespace config
