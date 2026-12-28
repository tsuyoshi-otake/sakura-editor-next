/*! @file
 * @brief Pure, bounded launch-configuration catalog.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include <sakura/serialization/JsoncDocument.h>
#include "workbench/workspace/WorkspaceArtifactDocumentService.h"
#include "platform/foundation/LockedModel.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace debug::launch {

//! Catalog-specific limits are deliberately derived from the shared bounded
//! JSONC contract. They keep one accepted launch artifact inexpensive to copy
//! without introducing a second, incompatible JSON limit policy.
struct LaunchConfigurationCatalogLimits final {
	static constexpr std::size_t kMaximumConfigurations =
		platform::serialization::CJsoncDocument::kMaximumNodes / 256U;
	static constexpr std::size_t kMaximumCompounds =
		platform::serialization::CJsoncDocument::kMaximumNodes / 256U;
	static constexpr std::size_t kMaximumCompoundReferences =
		platform::serialization::CJsoncDocument::kMaximumNodes / 256U;
	static constexpr std::size_t kMaximumIdentifierLength =
		platform::serialization::CJsoncDocument::kMaximumObjectKeyLength / 256U;
};

enum class ELaunchConfigurationCatalogStatus : std::uint8_t {
	Applied,
	Cleared,
	StaleGeneration,
	StaleRevision,
	Stopped,
	InvalidSnapshot,
	InvalidDocument,
	InvalidResource,
	InvalidSchema,
	ConfigurationsMustBeArray,
	CompoundsMustBeArray,
	MaximumConfigurationsExceeded,
	MaximumCompoundsExceeded,
	MaximumCompoundReferencesExceeded,
	InvalidConfiguration,
	InvalidCompound,
	DuplicateName,
	DuplicateCompoundReference,
	UnknownCompoundReference,
};

enum class ELaunchConfigurationCatalogState : std::uint8_t {
	Empty,
	Ready,
	Stopped,
};

class LaunchConfigurationCatalogResult final {
public:
	LaunchConfigurationCatalogResult(ELaunchConfigurationCatalogStatus status, std::string diagnostic)
		: m_status(status), m_diagnostic(std::move(diagnostic)) {}

	[[nodiscard]] ELaunchConfigurationCatalogStatus Status() const noexcept { return m_status; }
	[[nodiscard]] const std::string& Diagnostic() const noexcept { return m_diagnostic; }
	[[nodiscard]] bool Succeeded() const noexcept
	{
		return m_status == ELaunchConfigurationCatalogStatus::Applied
			|| m_status == ELaunchConfigurationCatalogStatus::Cleared;
	}

private:
	ELaunchConfigurationCatalogStatus m_status;
	std::string m_diagnostic;
};

//! Adapter-specific launch fields stay opaque. This catalog validates and
//! preserves them but does not interpret them as DAP requests or processes.
class LaunchConfiguration final {
public:
	LaunchConfiguration(std::wstring name, std::wstring type, std::wstring request,
		platform::serialization::JsoncValue::Object raw)
		: m_name(std::move(name)), m_type(std::move(type)), m_request(std::move(request)), m_raw(std::move(raw)) {}

	[[nodiscard]] const std::wstring& Name() const noexcept { return m_name; }
	[[nodiscard]] const std::wstring& Type() const noexcept { return m_type; }
	[[nodiscard]] const std::wstring& Request() const noexcept { return m_request; }
	[[nodiscard]] const auto& Raw() const noexcept { return m_raw; }

private:
	std::wstring m_name;
	std::wstring m_type;
	std::wstring m_request;
	platform::serialization::JsoncValue::Object m_raw;
};

class LaunchCompound final {
public:
	LaunchCompound(std::wstring name, std::vector<std::wstring> configurations,
		platform::serialization::JsoncValue::Object raw)
		: m_name(std::move(name)), m_configurations(std::move(configurations)), m_raw(std::move(raw)) {}
	[[nodiscard]] const std::wstring& Name() const noexcept { return m_name; }
	[[nodiscard]] const auto& Configurations() const noexcept { return m_configurations; }
	[[nodiscard]] const auto& Raw() const noexcept { return m_raw; }

private:
	std::wstring m_name;
	std::vector<std::wstring> m_configurations;
	platform::serialization::JsoncValue::Object m_raw;
};

//! A candidate is writable only while its owning catalog validates it. The
//! published value retains the exact source revision and document order.
class LaunchConfigurationCatalog final {
public:
	[[nodiscard]] const auto& Source() const noexcept { return m_source; }
	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] const auto& Configurations() const noexcept { return m_configurations; }
	[[nodiscard]] const auto& Compounds() const noexcept { return m_compounds; }

private:
	friend class CLaunchConfigurationCatalog;
	LaunchConfigurationCatalog(platform::uri::Uri source, std::uint64_t generation, std::uint64_t revision)
		: m_source(std::move(source)), m_generation(generation), m_revision(revision) {}

	platform::uri::Uri m_source;
	std::uint64_t m_generation;
	std::uint64_t m_revision;
	std::vector<LaunchConfiguration> m_configurations;
	std::vector<LaunchCompound> m_compounds;
};

//! A reader can keep a verified generation after the next Apply, Clear or Stop.
//! Snapshot acquisition never copies opaque JSON under the publication lock.
class LaunchConfigurationCatalogSnapshot final {
public:
	LaunchConfigurationCatalogSnapshot() noexcept = default;
	[[nodiscard]] ELaunchConfigurationCatalogState State() const noexcept
	{
		if (m_catalog) return ELaunchConfigurationCatalogState::Ready;
		return m_stopped ? ELaunchConfigurationCatalogState::Stopped : ELaunchConfigurationCatalogState::Empty;
	}
	[[nodiscard]] std::shared_ptr<const LaunchConfigurationCatalog> Catalog() const noexcept { return m_catalog; }

private:
	friend class CLaunchConfigurationCatalog;
	explicit LaunchConfigurationCatalogSnapshot(std::shared_ptr<const LaunchConfigurationCatalog> catalog) noexcept
		: m_catalog(std::move(catalog)) {}

	std::shared_ptr<const LaunchConfigurationCatalog> m_catalog;
	bool m_stopped = false;
};

//! Pure semantic catalog over accepted workspace Launch documents. It owns no
//! I/O, window, adapter transport, session, or process lifetime. Every mutator
//! returns exactly one terminal result and commits only a fully validated value.
class CLaunchConfigurationCatalog final {
public:
	[[nodiscard]] LaunchConfigurationCatalogResult Apply(
		const workbench::workspace::LaunchDocumentSnapshot& snapshot);
	//! Clears the retained catalog under the same monotonic source fence used by
	//! Apply. A missing document is never an implicit clear operation.
	[[nodiscard]] LaunchConfigurationCatalogResult Clear(std::uint64_t generation, std::uint64_t revision) noexcept;
	[[nodiscard]] LaunchConfigurationCatalogResult Stop() noexcept;
	[[nodiscard]] LaunchConfigurationCatalogResult Dispose() noexcept { return Stop(); }

	[[nodiscard]] LaunchConfigurationCatalogSnapshot Snapshot() const;
	[[nodiscard]] std::optional<LaunchConfiguration> FindConfiguration(std::wstring_view name) const;
	[[nodiscard]] std::optional<LaunchCompound> FindCompound(std::wstring_view name) const;

private:
	[[nodiscard]] static LaunchConfigurationCatalogResult BuildCatalog(
		const workbench::workspace::WorkspaceArtifactDocument& document, LaunchConfigurationCatalog& catalog);
	[[nodiscard]] static bool IsValidResource(const platform::uri::Uri& resource) noexcept;

	// An explicit Clear advances both source fences even though the published
	// catalog is now empty. Check the same fences before and after validation.
	class Publication final {
		friend class CLaunchConfigurationCatalog;
		[[nodiscard]] std::optional<LaunchConfigurationCatalogResult> Rejection(
			std::uint64_t generation, std::uint64_t revision, bool clear) const;
		LaunchConfigurationCatalogSnapshot snapshot;
		std::uint64_t generation = 0;
		std::uint64_t revision = 0;
	};
	platform::foundation::LockedModel<Publication> m_publication;
};

} // namespace debug::launch
