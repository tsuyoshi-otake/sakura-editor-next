/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"

#include "debug/launch/LaunchConfigurationCatalog.h"

#include <sakura/uri/UriIdentity.h>

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace debug::launch {
namespace {

using JsoncValue = platform::serialization::JsoncValue;
using EArtifactKind = workbench::workspace::EWorkspaceArtifactDocumentKind;

LaunchConfigurationCatalogResult Failure(ELaunchConfigurationCatalogStatus status, const char* diagnostic)
{
	return { status, diagnostic };
}

bool IsValidIdentifier(std::wstring_view value) noexcept
{
	return !value.empty() && value.size() <= LaunchConfigurationCatalogLimits::kMaximumIdentifierLength
		&& std::none_of(value.begin(), value.end(), [](wchar_t character) {
			return character <= 0x1f || character == 0x7f;
		});
}

const std::wstring* RequiredIdentifier(const JsoncValue::Object& object, const wchar_t* name) noexcept
{
	const auto found = object.find(name);
	if (found == object.end()) return nullptr;
	const auto* value = std::get_if<std::wstring>(&found->second.Value());
	return value && IsValidIdentifier(*value) ? value : nullptr;
}

bool IsBoundedValue(const JsoncValue& value, std::size_t depth, std::size_t& nodes) noexcept;

bool IsBoundedObject(const JsoncValue::Object& object, std::size_t depth, std::size_t& nodes) noexcept
{
	if (depth > platform::serialization::CJsoncDocument::kMaximumDepth || ++nodes > platform::serialization::CJsoncDocument::kMaximumNodes) return false;
	for (const auto& [key, member] : object) {
		if (key.size() > platform::serialization::CJsoncDocument::kMaximumObjectKeyLength
			|| !IsBoundedValue(member, depth + 1U, nodes)) return false;
	}
	return true;
}

bool IsBoundedValue(const JsoncValue& value, std::size_t depth, std::size_t& nodes) noexcept
{
	if (const auto* object = std::get_if<JsoncValue::Object>(&value.Value())) {
		return IsBoundedObject(*object, depth, nodes);
	}
	if (depth > platform::serialization::CJsoncDocument::kMaximumDepth || ++nodes > platform::serialization::CJsoncDocument::kMaximumNodes) return false;
	if (const auto* string = std::get_if<std::wstring>(&value.Value())) {
		return string->size() <= platform::serialization::CJsoncDocument::kMaximumStringLength;
	}
	if (const auto* array = std::get_if<JsoncValue::Array>(&value.Value())) {
		return std::all_of(array->begin(), array->end(), [depth, &nodes](const JsoncValue& member) {
			return IsBoundedValue(member, depth + 1U, nodes);
		});
	}
	return true;
}

bool IsBoundedObject(const JsoncValue::Object& object) noexcept
{
	std::size_t nodes = 0;
	return IsBoundedObject(object, 0U, nodes);
}

} // namespace

bool CLaunchConfigurationCatalog::IsValidResource(const platform::uri::Uri& resource) noexcept
{
	return !resource.Scheme().empty() && !resource.Path().empty()
		&& !resource.Query() && !resource.Fragment()
		&& !platform::uri::UriIdentityService::MakeComparisonKey(resource).empty();
}

LaunchConfigurationCatalogResult CLaunchConfigurationCatalog::BuildCatalog(
	const workbench::workspace::WorkspaceArtifactDocument& document, LaunchConfigurationCatalog& catalog)
{
	if (document.kind != EArtifactKind::Launch) return Failure(ELaunchConfigurationCatalogStatus::InvalidDocument, "workspace artifact is not a launch document");
	if (document.generation == 0 || document.revision == 0) return Failure(ELaunchConfigurationCatalogStatus::InvalidDocument, "launch document generation and revision are required");
	if (!IsValidResource(document.resource)) return Failure(ELaunchConfigurationCatalogStatus::InvalidResource, "launch document resource is invalid");
	if (!IsBoundedObject(document.artifact)) return Failure(ELaunchConfigurationCatalogStatus::InvalidSchema, "launch document exceeds the JSONC bounds");

	// These keys borrow the input JSON only during validation. The accepted
	// entries own their strings and opaque fields independently of the source.
	std::unordered_set<std::wstring_view> configurationNames;
	const auto configurations = document.artifact.find(L"configurations");
	if (configurations != document.artifact.end()) {
		const auto* entries = std::get_if<JsoncValue::Array>(&configurations->second.Value());
		if (!entries) return Failure(ELaunchConfigurationCatalogStatus::ConfigurationsMustBeArray, "launch configurations must be an array");
		if (entries->size() > LaunchConfigurationCatalogLimits::kMaximumConfigurations) return Failure(ELaunchConfigurationCatalogStatus::MaximumConfigurationsExceeded, "launch configuration limit exceeded");
		catalog.m_configurations.reserve(entries->size());
		configurationNames.reserve(entries->size());
		for (const auto& entry : *entries) {
			const auto* object = std::get_if<JsoncValue::Object>(&entry.Value());
			if (!object) return Failure(ELaunchConfigurationCatalogStatus::InvalidConfiguration, "launch configuration must be an object");
			const auto* name = RequiredIdentifier(*object, L"name");
			const auto* type = RequiredIdentifier(*object, L"type");
			const auto* request = RequiredIdentifier(*object, L"request");
			if (!name || !type || !request) return Failure(ELaunchConfigurationCatalogStatus::InvalidConfiguration, "launch configuration requires bounded name, type, and request strings");
			if (!configurationNames.emplace(*name).second) return Failure(ELaunchConfigurationCatalogStatus::DuplicateName, "duplicate launch configuration name");
			catalog.m_configurations.emplace_back(*name, *type, *request, *object);
		}
	}

	const auto compounds = document.artifact.find(L"compounds");
	if (compounds != document.artifact.end()) {
		const auto* compoundEntries = std::get_if<JsoncValue::Array>(&compounds->second.Value());
		if (!compoundEntries) return Failure(ELaunchConfigurationCatalogStatus::CompoundsMustBeArray, "launch compounds must be an array");
		if (compoundEntries->size() > LaunchConfigurationCatalogLimits::kMaximumCompounds) return Failure(ELaunchConfigurationCatalogStatus::MaximumCompoundsExceeded, "launch compound limit exceeded");
		catalog.m_compounds.reserve(compoundEntries->size());
		std::unordered_set<std::wstring_view> compoundNames;
		compoundNames.reserve(compoundEntries->size());
		for (const auto& entry : *compoundEntries) {
			const auto* object = std::get_if<JsoncValue::Object>(&entry.Value());
			if (!object) return Failure(ELaunchConfigurationCatalogStatus::InvalidCompound, "launch compound must be an object");
			const auto* name = RequiredIdentifier(*object, L"name");
			const auto references = object->find(L"configurations");
			if (!name || references == object->end()) return Failure(ELaunchConfigurationCatalogStatus::InvalidCompound, "launch compound requires a bounded name and configurations array");
			const auto* referenceEntries = std::get_if<JsoncValue::Array>(&references->second.Value());
			if (!referenceEntries) return Failure(ELaunchConfigurationCatalogStatus::InvalidCompound, "launch compound configurations must be an array");
			if (referenceEntries->size() > LaunchConfigurationCatalogLimits::kMaximumCompoundReferences) return Failure(ELaunchConfigurationCatalogStatus::MaximumCompoundReferencesExceeded, "launch compound reference limit exceeded");
			if (configurationNames.contains(*name) || !compoundNames.emplace(*name).second) return Failure(ELaunchConfigurationCatalogStatus::DuplicateName, "duplicate launch configuration or compound name");
			std::vector<std::wstring> targets;
			targets.reserve(referenceEntries->size());
			std::unordered_set<std::wstring_view> referencesSeen;
			referencesSeen.reserve(referenceEntries->size());
			for (const auto& reference : *referenceEntries) {
				const auto* target = std::get_if<std::wstring>(&reference.Value());
				if (!target || !IsValidIdentifier(*target)) return Failure(ELaunchConfigurationCatalogStatus::InvalidCompound, "launch compound reference must be a bounded string");
				if (!referencesSeen.emplace(*target).second) return Failure(ELaunchConfigurationCatalogStatus::DuplicateCompoundReference, "duplicate launch compound reference");
				if (!configurationNames.contains(*target)) {
					return Failure(ELaunchConfigurationCatalogStatus::UnknownCompoundReference, "launch compound references an unknown configuration");
				}
				targets.push_back(*target);
			}
			catalog.m_compounds.emplace_back(*name, std::move(targets), *object);
		}
	}

	return { ELaunchConfigurationCatalogStatus::Applied, "launch catalog applied" };
}

std::optional<LaunchConfigurationCatalogResult> CLaunchConfigurationCatalog::Publication::Rejection(
	std::uint64_t proposedGeneration, std::uint64_t proposedRevision, bool clear) const
{
	if (snapshot.State() == ELaunchConfigurationCatalogState::Stopped)
		return Failure(ELaunchConfigurationCatalogStatus::Stopped, "launch catalog is stopped");
	if (proposedGeneration < generation)
		return Failure(ELaunchConfigurationCatalogStatus::StaleGeneration,
			clear ? "launch clear belongs to an older generation" : "launch document belongs to an older generation");
	if (proposedGeneration == generation && proposedRevision <= revision)
		return Failure(ELaunchConfigurationCatalogStatus::StaleRevision,
			clear ? "launch clear revision is not newer" : "launch document revision is not newer");
	return std::nullopt;
}

LaunchConfigurationCatalogResult CLaunchConfigurationCatalog::Apply(
	const workbench::workspace::LaunchDocumentSnapshot& snapshot)
{
	if (!snapshot.document) return Failure(ELaunchConfigurationCatalogStatus::InvalidSnapshot, "launch document snapshot is empty; clear must be explicit");
	const auto& document = *snapshot.document;
	const auto check = [&](const Publication& current) {
		return current.Rejection(document.generation, document.revision, false);
	};
	if (auto rejected = m_publication.Read(check)) return std::move(*rejected);

	LaunchConfigurationCatalog candidate{ document.resource, document.generation, document.revision };
	auto result = BuildCatalog(document, candidate);
	if (!result.Succeeded()) return result;
	LaunchConfigurationCatalogSnapshot next(std::make_shared<const LaunchConfigurationCatalog>(std::move(candidate)));
	return m_publication.Write([&](Publication& current) {
		if (auto rejected = check(current)) return std::move(*rejected);
		std::swap(current.snapshot, next);
		current.generation = document.generation;
		current.revision = document.revision;
		return std::move(result);
	});
}

LaunchConfigurationCatalogResult CLaunchConfigurationCatalog::Clear(std::uint64_t generation, std::uint64_t revision) noexcept
{
	if (generation == 0 || revision == 0) return Failure(ELaunchConfigurationCatalogStatus::InvalidDocument, "launch clear generation and revision are required");
	LaunchConfigurationCatalogSnapshot empty;
	return m_publication.Write([&](Publication& current) -> LaunchConfigurationCatalogResult {
		if (auto rejected = current.Rejection(generation, revision, true)) return std::move(*rejected);
		std::swap(current.snapshot, empty);
		current.generation = generation;
		current.revision = revision;
		return { ELaunchConfigurationCatalogStatus::Cleared, "launch catalog cleared" };
	});
}

LaunchConfigurationCatalogResult CLaunchConfigurationCatalog::Stop() noexcept
{
	LaunchConfigurationCatalogSnapshot stopped;
	stopped.m_stopped = true;
	return m_publication.Write([&](Publication& current) -> LaunchConfigurationCatalogResult {
		if (current.snapshot.State() == ELaunchConfigurationCatalogState::Stopped)
			return Failure(ELaunchConfigurationCatalogStatus::Stopped, "launch catalog is stopped");
		std::swap(current.snapshot, stopped);
		return { ELaunchConfigurationCatalogStatus::Cleared, "launch catalog stopped" };
	});
}

LaunchConfigurationCatalogSnapshot CLaunchConfigurationCatalog::Snapshot() const
{
	return m_publication.Read([](const Publication& current) { return current.snapshot; });
}

std::optional<LaunchConfiguration> CLaunchConfigurationCatalog::FindConfiguration(std::wstring_view name) const
{
	const auto catalog = Snapshot().Catalog();
	if (!catalog) return std::nullopt;
	const auto& entries = catalog->Configurations();
	const auto found = std::ranges::find(entries, name, &LaunchConfiguration::Name);
	return found == entries.end() ? std::nullopt : std::optional(*found);
}

std::optional<LaunchCompound> CLaunchConfigurationCatalog::FindCompound(std::wstring_view name) const
{
	const auto catalog = Snapshot().Catalog();
	if (!catalog) return std::nullopt;
	const auto& entries = catalog->Compounds();
	const auto found = std::ranges::find(entries, name, &LaunchCompound::Name);
	return found == entries.end() ? std::nullopt : std::optional(*found);
}

} // namespace debug::launch
