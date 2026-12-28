/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include <sakura/uri/UriIdentity.h>

#include <cstddef>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace config {

//! Configuration scope precedence is the declaration order below.
enum class EConfigurationScope : std::uint8_t {
	Default,
	Application,
	Profile,
	Workspace,
	Folder,
	LanguageOverride,
};

//! Result of a state-changing configuration request.
enum class EConfigurationOutcome : std::uint8_t {
	Applied,
	NoChange,
	Replayed,
	// The operation identifier was already used for a different request.
	OperationIdConflict,
	Conflict,
	InvalidKey,
	InvalidScope,
	InvalidValue,
	InvalidSource,
	Unsupported,
};

//! A recursive, JSON-compatible configuration value. Null is represented by
//! std::monostate. Object member order is stable for deterministic comparison.
class ConfigurationValue final {
public:
	using Array = std::vector<ConfigurationValue>;
	using Object = std::map<std::wstring, ConfigurationValue, std::less<>>;
	using Storage = std::variant<std::monostate, bool, std::int64_t, double, std::wstring, Array, Object>;

	ConfigurationValue() = default;
	explicit ConfigurationValue(std::nullptr_t) noexcept : m_value(std::monostate{}) {}
	explicit ConfigurationValue(bool value) : m_value(value) {}
	explicit ConfigurationValue(std::int64_t value) : m_value(value) {}
	explicit ConfigurationValue(int value) : m_value(static_cast<std::int64_t>(value)) {}
	explicit ConfigurationValue(double value) : m_value(value) {}
	explicit ConfigurationValue(const wchar_t* value) : m_value(std::wstring(value)) {}
	explicit ConfigurationValue(std::wstring value) : m_value(std::move(value)) {}
	explicit ConfigurationValue(Array value) : m_value(std::move(value)) {}
	explicit ConfigurationValue(Object value) : m_value(std::move(value)) {}

	const Storage& Value() const noexcept { return m_value; }
	bool IsValid() const noexcept;

	friend bool operator==(const ConfigurationValue& left, const ConfigurationValue& right) noexcept;
	friend bool operator!=(const ConfigurationValue& left, const ConfigurationValue& right) noexcept { return !(left == right); }

private:
	Storage m_value;
};

//! Public target identity. URI values deliberately remain URI values, rather
//! than filesystem paths, so non-file workspaces are supported as well.
struct ConfigurationTarget final {
	const std::wstring profileId;
	const std::optional<platform::uri::Uri> workspaceUri;
	const std::optional<platform::uri::Uri> folderUri;
	const std::optional<std::wstring> languageId;
};

//! A schema entry. Keys are canonical dotted ASCII identifiers.
enum class EConfigurationValueKind : std::uint8_t {
	Any,
	Null,
	Boolean,
	Integer,
	Number,
	String,
	Array,
	Object,
};

//! Declarative value contract attached to a descriptor.  This deliberately
//! contains data only: configuration writes never invoke provider or UI code
//! while the service lock is held.  The array fields describe a bounded array
//! whose members are strings when arrayItemsMustBeStrings is set.
struct ConfigurationValueConstraint final {
	const EConfigurationValueKind kind = EConfigurationValueKind::Any;
	const std::optional<std::size_t> maximumStringLength;
	const std::vector<std::wstring> allowedStringValues;
	const std::optional<std::int64_t> minimumInteger;
	const std::optional<std::int64_t> maximumInteger;
	const std::optional<std::size_t> maximumArrayLength;
	const bool arrayItemsMustBeStrings = false;
	const std::optional<std::size_t> maximumArrayItemStringLength;
};

struct ConfigurationDescriptor final {
	const std::string key;
	const ConfigurationValue defaultValue;
	const std::vector<EConfigurationScope> permittedScopes;
	const ConfigurationValueConstraint valueConstraint;
};

//! Identifies one replaceable source at a configuration scope.
struct ConfigurationSource final {
	const EConfigurationScope scope = EConfigurationScope::Application;
	const ConfigurationTarget target;
	const std::string sourceId;
	// Higher values win within one scope/layer. Equal priorities are ordered by
	// sourceId, so writes never alter layer precedence as a side effect.
	const std::int32_t priority = 0;
};

struct ConfigurationEntry final {
	const std::string key;
	const ConfigurationValue value;
};

//! The write request removes the key when value is empty.
struct ConfigurationUpdate final {
	const ConfigurationSource source;
	const std::string key;
	const std::optional<ConfigurationValue> value;
	const std::string operationId;
	const std::optional<std::uint64_t> expectedRevision;
};

struct ConfigurationReplaceSource final {
	const ConfigurationSource source;
	const std::vector<ConfigurationEntry> entries;
	const std::string operationId;
	const std::optional<std::uint64_t> expectedRevision;
};

//! One source replacement within an atomic multi-source transaction. A
//! settings.json document uses this to commit its base layer and every
//! language override as one semantic change.
class ConfigurationSourceReplacement final {
public:
	ConfigurationSourceReplacement(const ConfigurationSource& origin, std::vector<ConfigurationEntry> entries,
		std::optional<std::uint64_t> expected = {})
		: source(origin), expectedRevision(expected), m_entries(std::move(entries)) {}

	const ConfigurationSource source;
	const std::optional<std::uint64_t> expectedRevision;
	[[nodiscard]] const auto& Entries() const noexcept { return m_entries; }

private:
	// Keep the vector movable when a parser collects multiple override layers.
	std::vector<ConfigurationEntry> m_entries;
};

struct ConfigurationReplaceSources final {
	const std::vector<ConfigurationSourceReplacement> replacements;
	const std::string operationId;
};

struct ConfigurationResult final {
	const EConfigurationOutcome outcome = EConfigurationOutcome::Unsupported;
	const std::uint64_t revision = 0;
	const std::string diagnostic;
};

struct ConfigurationSourceRevision final {
	const ConfigurationSource source;
	const std::uint64_t revision = 0;
};

//! Terminal result for an all-or-nothing multi-source replacement. Revisions
//! are returned in request order, including unchanged sources.
struct ConfigurationBatchResult final {
	const EConfigurationOutcome outcome = EConfigurationOutcome::Unsupported;
	const std::vector<ConfigurationSourceRevision> revisions;
	const std::string diagnostic;
};

struct ConfigurationLookupResult final {
	const EConfigurationOutcome outcome = EConfigurationOutcome::Unsupported;
	const std::optional<ConfigurationValue> value;
	const std::string diagnostic;
};

//! A coherent set of effective values from one committed service revision.
//! Values retain the caller's request order, including duplicate keys.
struct ConfigurationReadSnapshot final {
	const std::uint64_t revision = 0;
	const std::vector<ConfigurationValue> values;
};

//! Result of an all-or-nothing multi-key configuration read. A failed read
//! never returns a partial snapshot.
struct ConfigurationReadSnapshotResult final {
	const EConfigurationOutcome outcome = EConfigurationOutcome::Unsupported;
	const std::shared_ptr<const ConfigurationReadSnapshot> snapshot;
	const std::string diagnostic;
};

//! One contribution considered by Inspect, in low-to-high precedence order.
struct ConfigurationProvenance final {
	const EConfigurationScope scope = EConfigurationScope::Default;
	const std::string sourceId;
	const std::uint64_t revision = 0;
	const ConfigurationValue value;
	const std::int32_t priority = 0;
};

struct ConfigurationInspection final {
	const EConfigurationOutcome outcome = EConfigurationOutcome::Unsupported;
	const std::optional<ConfigurationValue> effectiveValue;
	const std::vector<ConfigurationProvenance> provenance;
	const std::string diagnostic;
};

struct ConfigurationChange final {
	const std::string key;
	const ConfigurationTarget target;
	const ConfigurationValue previousValue;
	const ConfigurationValue effectiveValue;
};

using ConfigurationListener = std::function<void(const std::vector<ConfigurationChange>&)>;

//! Move-only RAII subscription. Destroying it unregisters the listener.
class ConfigurationSubscription final {
public:
	ConfigurationSubscription() = default;
	explicit ConfigurationSubscription(std::function<void()> unsubscribe) : m_unsubscribe(std::move(unsubscribe)) {}
	~ConfigurationSubscription() { Reset(); }
	ConfigurationSubscription(const ConfigurationSubscription&) = delete;
	ConfigurationSubscription& operator=(const ConfigurationSubscription&) = delete;
	ConfigurationSubscription(ConfigurationSubscription&& other) noexcept;
	ConfigurationSubscription& operator=(ConfigurationSubscription&& other) noexcept;

	void Reset() noexcept;
	bool IsActive() const noexcept { return static_cast<bool>(m_unsubscribe); }

private:
	std::function<void()> m_unsubscribe;
};

} // namespace config
