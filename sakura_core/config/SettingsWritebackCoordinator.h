/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "config/ConfigurationFileSourceController.h"
#include "config/editing/CJsoncConfigurationEditor.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace config {

//! A writeback request binds a textual edit to the one source controller that
//! owns the post-write resnapshot.  Callers cannot publish a document without
//! immediately reconciling the semantic configuration model from the file.
struct SettingsWritebackRequest final {
	const editing::ConfigurationDocumentEditRequest edit;
	const std::string documentKey;
	const ConfigurationSource source;
};

enum class ESettingsWritebackStatus : std::uint8_t {
	Applied,
	NoChange,
	//! A conditional replace conflicted once and the requested edit was replayed
	//! against the current version before a successful resnapshot.
	Replayed,
	Conflict,
	InvalidRequest,
	EditRejected,
	ResnapshotRejected,
	Stopped,
	Failed,
};

//! Stable category-only result.  It deliberately carries the underlying typed
//! outcomes but no URI, path, key, or serialized setting value.
struct SettingsWritebackResult final {
	SettingsWritebackResult() = default;
	SettingsWritebackResult(ESettingsWritebackStatus outcome, std::string diagnostic,
		std::size_t count = 0, editing::ConfigurationDocumentEditResult edited = {},
		std::optional<ConfigurationFileSourceControllerResult> snapshot = std::nullopt) noexcept
		: status(outcome), attempts(count), m_edit(std::move(edited)),
		  m_resnapshot(std::move(snapshot)), m_diagnostic(std::move(diagnostic)) {}

	const ESettingsWritebackStatus status = ESettingsWritebackStatus::Failed;
	const std::size_t attempts = 0;
	[[nodiscard]] const editing::ConfigurationDocumentEditResult& Edit() const noexcept { return m_edit; }
	[[nodiscard]] const std::optional<ConfigurationFileSourceControllerResult>& Resnapshot() const noexcept { return m_resnapshot; }
	[[nodiscard]] const std::string& Diagnostic() const noexcept { return m_diagnostic; }

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == ESettingsWritebackStatus::Applied
			|| status == ESettingsWritebackStatus::NoChange
			|| status == ESettingsWritebackStatus::Replayed;
	}

private:
	// Callback recovery can transfer an already committed write without
	// allocating to copy either diagnostic or the nested JSONC failure.
	editing::ConfigurationDocumentEditResult m_edit;
	std::optional<ConfigurationFileSourceControllerResult> m_resnapshot;
	std::string m_diagnostic;
};

//! Serial, bounded bridge between JSONC-preserving writeback and the existing
//! file-source controller.  The same controller is also the owner used by
//! advisory file watches, so both paths resnapshot rather than applying a
//! callback body or assuming the bytes just written are still current.
class CSettingsWritebackCoordinator final {
public:
	//! One initial conditional write and at most one fresh read/replay on CAS
	//! conflict.  Further contention is reported as Conflict, never overwritten.
	static constexpr std::size_t kMaximumAttempts = 2;

	CSettingsWritebackCoordinator(
		platform::filesystem::IFileService& fileService,
		CConfigurationFileSourceController& fileSources) noexcept;

	CSettingsWritebackCoordinator(const CSettingsWritebackCoordinator&) = delete;
	CSettingsWritebackCoordinator& operator=(const CSettingsWritebackCoordinator&) = delete;

	[[nodiscard]] SettingsWritebackResult Write(const SettingsWritebackRequest& request);
	//! Stop waits for an already-running synchronous Write to reach its terminal
	//! result.  Later writes perform no filesystem operation or resnapshot.
	[[nodiscard]] SettingsWritebackResult Stop() noexcept;
	[[nodiscard]] bool IsStopped() const noexcept;

private:
	[[nodiscard]] static bool IsValidRequest(const SettingsWritebackRequest& request) noexcept;
	[[nodiscard]] static SettingsWritebackResult Result(
		ESettingsWritebackStatus status,
		std::string diagnostic);

	CConfigurationFileSourceController& m_fileSources;
	editing::CJsoncConfigurationEditor m_editor;
	// Only Write and Stop serialize. An observer invoked by the resnapshot
	// can inspect the terminal flag while the writer owns this transaction.
	std::mutex m_mutex;
	std::atomic_bool m_stopped{false};
};

} // namespace config
