/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "config/JsoncConfigurationSource.h"
#include <sakura/filesystem/IFileService.h>

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <string_view>

namespace config {

//! Terminal outcome of one file-backed configuration document operation.  The
//! controller deliberately distinguishes a rejected external edit from a CAS
//! conflict: neither may replace the last accepted source model.
enum class EConfigurationFileSourceControllerStatus : std::uint8_t {
	Applied,
	NoChange,
	Replayed,
	ReadFailed,
	ParseFailed,
	IdentityConflict,
	Conflict,
	OperationIdConflict,
	ConfigurationRejected,
	OperationIdExhausted,
	NotTracked,
};

//! File-backed document result. Diagnostics are stable categories/messages only:
//! they never echo a resource URI or local filesystem path.
struct ConfigurationFileSourceControllerResult final {
	ConfigurationFileSourceControllerResult() = default;
	ConfigurationFileSourceControllerResult(EConfigurationFileSourceControllerStatus outcome,
		std::optional<platform::filesystem::EFileResultStatus> file, std::string diagnostic,
		std::optional<JsoncConfigurationDiagnostic> jsonc = std::nullopt,
		EConfigurationOutcome configuration = EConfigurationOutcome::Unsupported, bool missing = false) noexcept
		: status(outcome), fileStatus(file), configurationOutcome(configuration), resourceWasMissing(missing),
		  m_jsoncDiagnostic(std::move(jsonc)), m_diagnostic(std::move(diagnostic)) {}

	const EConfigurationFileSourceControllerStatus status = EConfigurationFileSourceControllerStatus::ReadFailed;
	const std::optional<platform::filesystem::EFileResultStatus> fileStatus;
	const EConfigurationOutcome configurationOutcome = EConfigurationOutcome::Unsupported;
	const bool resourceWasMissing = false;
	[[nodiscard]] const std::optional<JsoncConfigurationDiagnostic>& JsoncDiagnostic() const noexcept { return m_jsoncDiagnostic; }
	[[nodiscard]] const std::string& Diagnostic() const noexcept { return m_diagnostic; }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == EConfigurationFileSourceControllerStatus::Applied
			|| status == EConfigurationFileSourceControllerStatus::NoChange
			|| status == EConfigurationFileSourceControllerStatus::Replayed;
	}

private:
	std::optional<JsoncConfigurationDiagnostic> m_jsoncDiagnostic;
	std::string m_diagnostic;
};

//! Synchronous, bounded bridge from a single URI resource to one semantic
//! configuration source.  It borrows its filesystem and configuration service;
//! callers own their lifetimes and choose when to invoke Reload after a watch.
class CConfigurationFileSourceController final {
public:
	CConfigurationFileSourceController(
		platform::filesystem::IFileService& fileService,
		IConfigurationService& configurationService) noexcept;

	CConfigurationFileSourceController(const CConfigurationFileSourceController&) = delete;
	CConfigurationFileSourceController& operator=(const CConfigurationFileSourceController&) = delete;

	//! Loads (or reloads) `resource` under `documentKey`. A missing resource is
	//! an empty JSON object and therefore atomically clears earlier base and
	//! language contributions. Other read and parse failures retain the accepted
	//! revisions/model and never call IConfigurationService.
	[[nodiscard]] ConfigurationFileSourceControllerResult Reload(
		std::string_view documentKey,
		const ConfigurationSource& source,
		const platform::uri::Uri& resource);

	//! Atomically removes the tracked source contributions. Tracking disappears
	//! only after an Applied/NoChange/Replayed terminal result.
	[[nodiscard]] ConfigurationFileSourceControllerResult Remove(std::string_view documentKey);
	[[nodiscard]] ConfigurationFileSourceControllerResult Deactivate(std::string_view documentKey)
	{
		return Remove(documentKey);
	}

private:
	struct TrackedDocument final {
		const ConfigurationSource source;
		const std::wstring resourceIdentity;
		JsoncConfigurationSourceRevisions revisions {};
	};

	[[nodiscard]] static std::optional<std::string> NextOperationId();
	[[nodiscard]] ConfigurationFileSourceControllerResult ApplyDocument(
		TrackedDocument& tracked,
		std::string_view utf8,
		bool resourceWasMissing);
	static bool IsSameIdentity(
		const TrackedDocument& tracked,
		const ConfigurationSource& source,
		const platform::uri::Uri& resource) noexcept;
	static void RememberAcceptedRevisions(
		TrackedDocument& tracked,
		const ConfigurationBatchResult& result);

	platform::filesystem::IFileService& m_fileService;
	IConfigurationService& m_configurationService;
	//! Runtime watch callbacks and workspace transitions can request a reload at
	//! the same time. Keep document identity/CAS bookkeeping serial here rather
	//! than asking every composition owner to duplicate that exclusion.
	std::mutex m_mutex;
	std::map<std::string, TrackedDocument, std::less<>> m_documents;
};

} // namespace config
