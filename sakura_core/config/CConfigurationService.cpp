/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"

#include "config/CConfigurationService.h"
#include "config/ChangeListeners.h"

#include <iterator>
#include <algorithm>
#include <bit>
#include <cassert>
#include <cctype>
#include <array>
#include <type_traits>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <utility>

namespace config {
namespace {

bool IsCanonicalKey(const std::string& key)
{
	if (key.empty() || key.front() == '.' || key.back() == '.') {
		return false;
	}
	bool needsSegmentStart = true;
	bool hasDot = false;
	for (const unsigned char character : key) {
		if (character == '.') {
			if (needsSegmentStart) {
				return false;
			}
			needsSegmentStart = true;
			hasDot = true;
			continue;
		}
		if (needsSegmentStart) {
			if (!std::isalpha(character)) {
				return false;
			}
			needsSegmentStart = false;
		} else if (!std::isalnum(character) && character != '-') {
			return false;
		}
	}
	return hasDot && !needsSegmentStart;
}

std::wstring UriKey(const std::optional<platform::uri::Uri>& uri)
{
	return uri ? platform::uri::UriIdentityService::MakeComparisonKey(*uri) : std::wstring{};
}

void AppendIdentityComponent(std::wstring& identity, std::wstring_view component)
{
	identity += std::to_wstring(component.size());
	identity += L':';
	identity += component;
}

std::wstring SourceIdKey(std::string_view sourceId)
{
	std::wstring result;
	result.reserve(sourceId.size());
	std::transform(sourceId.begin(), sourceId.end(), std::back_inserter(result),
		[](unsigned char character) { return static_cast<wchar_t>(character); });
	return result;
}

std::wstring TargetIdentity(const ConfigurationTarget& target, bool includeLanguage = true)
{
	std::wstring identity;
	AppendIdentityComponent(identity, target.profileId);
	AppendIdentityComponent(identity, UriKey(target.workspaceUri));
	AppendIdentityComponent(identity, UriKey(target.folderUri));
	AppendIdentityComponent(identity, includeLanguage && target.languageId ? *target.languageId : std::wstring{});
	return identity;
}

bool IsContextValid(const ConfigurationTarget& target)
{
	if (target.folderUri && !target.workspaceUri) {
		return false;
	}
	if ((target.workspaceUri || target.folderUri || target.languageId) && target.profileId.empty()) {
		return false;
	}
	return !target.languageId || !target.languageId->empty();
}

bool IsSourceTargetValid(const ConfigurationSource& source, std::string& diagnostic)
{
	if (source.sourceId.empty()) {
		diagnostic = "sourceId is required";
		return false;
	}
	if (!IsContextValid(source.target)) {
		diagnostic = "target has an invalid URI/profile/language combination";
		return false;
	}
	const auto& target = source.target;
	switch (source.scope) {
	case EConfigurationScope::Default:
		diagnostic = "default values are descriptor-owned and cannot be written";
		return false;
	case EConfigurationScope::Application:
		if (!target.profileId.empty() || target.workspaceUri || target.folderUri || target.languageId) {
			diagnostic = "application scope does not accept profile, workspace, folder, or language fields";
			return false;
		}
		return true;
	case EConfigurationScope::Profile:
		if (target.profileId.empty()) {
			diagnostic = "profile scope requires profileId";
			return false;
		}
		if (target.workspaceUri || target.folderUri || target.languageId) {
			diagnostic = "profile scope does not accept workspace, folder, or language fields";
			return false;
		}
		return true;
	case EConfigurationScope::Workspace:
		if (target.profileId.empty() || !target.workspaceUri) {
			diagnostic = "workspace scope requires profileId and workspaceUri";
			return false;
		}
		if (target.folderUri || target.languageId) {
			diagnostic = "workspace scope does not accept folder or language fields";
			return false;
		}
		return true;
	case EConfigurationScope::Folder:
		if (target.profileId.empty() || !target.workspaceUri || !target.folderUri) {
			diagnostic = "folder scope requires profileId, workspaceUri, and folderUri";
			return false;
		}
		if (target.languageId) {
			diagnostic = "folder scope does not accept a language field";
			return false;
		}
		return true;
	case EConfigurationScope::LanguageOverride:
		if (target.profileId.empty() || !target.languageId || target.languageId->empty()) {
			diagnostic = "language override requires profileId and languageId";
			return false;
		}
		return true;
	}
	diagnostic = "unsupported configuration scope";
	return false;
}

bool IsScopePermitted(const ConfigurationDescriptor& descriptor, EConfigurationScope scope)
{
	return std::find(descriptor.permittedScopes.begin(), descriptor.permittedScopes.end(), scope) != descriptor.permittedScopes.end();
}

bool HasExpectedKind(const ConfigurationValue& value, EConfigurationValueKind kind)
{
	const auto& storage = value.Value();
	switch (kind) {
	case EConfigurationValueKind::Any:
		return true;
	case EConfigurationValueKind::Null:
		return std::holds_alternative<std::monostate>(storage);
	case EConfigurationValueKind::Boolean:
		return std::holds_alternative<bool>(storage);
	case EConfigurationValueKind::Integer:
		return std::holds_alternative<std::int64_t>(storage);
	case EConfigurationValueKind::Number:
		return std::holds_alternative<double>(storage);
	case EConfigurationValueKind::String:
		return std::holds_alternative<std::wstring>(storage);
	case EConfigurationValueKind::Array:
		return std::holds_alternative<ConfigurationValue::Array>(storage);
	case EConfigurationValueKind::Object:
		return std::holds_alternative<ConfigurationValue::Object>(storage);
	}
	return false;
}

bool IsConstraintWellFormed(const ConfigurationValueConstraint& constraint)
{
	if (constraint.minimumInteger && constraint.maximumInteger
		&& *constraint.minimumInteger > *constraint.maximumInteger) {
		return false;
	}
	if ((constraint.minimumInteger || constraint.maximumInteger)
		&& constraint.kind != EConfigurationValueKind::Integer) {
		return false;
	}
	if ((constraint.maximumStringLength || !constraint.allowedStringValues.empty())
		&& constraint.kind != EConfigurationValueKind::String) {
		return false;
	}
	if ((constraint.maximumArrayLength || constraint.arrayItemsMustBeStrings
		|| constraint.maximumArrayItemStringLength)
		&& constraint.kind != EConfigurationValueKind::Array) {
		return false;
	}
	if (constraint.maximumArrayItemStringLength && !constraint.arrayItemsMustBeStrings) {
		return false;
	}
	return true;
}

bool SatisfiesConstraint(const ConfigurationValue& value, const ConfigurationValueConstraint& constraint)
{
	if (!value.IsValid() || !HasExpectedKind(value, constraint.kind)) {
		return false;
	}
	const auto& storage = value.Value();
	if (const auto string = std::get_if<std::wstring>(&storage)) {
		if (constraint.maximumStringLength && string->size() > *constraint.maximumStringLength) {
			return false;
		}
		if (!constraint.allowedStringValues.empty()
			&& std::find(constraint.allowedStringValues.begin(), constraint.allowedStringValues.end(), *string)
				== constraint.allowedStringValues.end()) {
			return false;
		}
	}
	if (const auto integer = std::get_if<std::int64_t>(&storage)) {
		if ((constraint.minimumInteger && *integer < *constraint.minimumInteger)
			|| (constraint.maximumInteger && *integer > *constraint.maximumInteger)) {
			return false;
		}
	}
	if (const auto array = std::get_if<ConfigurationValue::Array>(&storage)) {
		if (constraint.maximumArrayLength && array->size() > *constraint.maximumArrayLength) {
			return false;
		}
		if (constraint.arrayItemsMustBeStrings) {
			return std::all_of(array->begin(), array->end(), [&constraint](const auto& item) {
				const auto* text = std::get_if<std::wstring>(&item.Value());
				return text && (!constraint.maximumArrayItemStringLength
					|| text->size() <= *constraint.maximumArrayItemStringLength);
			});
		}
	}
	return true;
}

std::wstring LayerIdentity(EConfigurationScope scope, const ConfigurationTarget& target)
{
	std::wstring identity;
	auto append = [&identity](std::wstring_view component) { AppendIdentityComponent(identity, component); };
	switch (scope) {
	case EConfigurationScope::Application:
		append(L"application");
		return identity;
	case EConfigurationScope::Profile:
		append(L"profile");
		append(target.profileId);
		return identity;
	case EConfigurationScope::Workspace:
		append(L"workspace");
		append(target.profileId);
		append(UriKey(target.workspaceUri));
		return identity;
	case EConfigurationScope::Folder:
		append(L"folder");
		append(target.profileId);
		append(UriKey(target.workspaceUri));
		append(UriKey(target.folderUri));
		return identity;
	case EConfigurationScope::LanguageOverride:
		append(L"language");
		identity += TargetIdentity(target);
		return identity;
	case EConfigurationScope::Default:
		append(L"default");
		return identity;
	}
	return {};
}

std::wstring SourceIdentity(const ConfigurationSource& source)
{
	const auto layer = LayerIdentity(source.scope, source.target);
	std::wstring key = layer;
	AppendIdentityComponent(key, SourceIdKey(source.sourceId));
	return key;
}

void AppendValueIdentity(std::wstring& identity, const ConfigurationValue& value)
{
	const auto& storage = value.Value();
	if (std::holds_alternative<std::monostate>(storage)) {
		AppendIdentityComponent(identity, L"null");
		return;
	}
	if (const auto boolean = std::get_if<bool>(&storage)) {
		AppendIdentityComponent(identity, *boolean ? L"true" : L"false");
		return;
	}
	if (const auto integer = std::get_if<std::int64_t>(&storage)) {
		AppendIdentityComponent(identity, L"integer");
		AppendIdentityComponent(identity, std::to_wstring(*integer));
		return;
	}
	if (const auto real = std::get_if<double>(&storage)) {
		AppendIdentityComponent(identity, L"double");
		const auto bits = *real == 0.0 ? std::uint64_t{} : std::bit_cast<std::uint64_t>(*real);
		AppendIdentityComponent(identity, std::to_wstring(bits));
		return;
	}
	if (const auto string = std::get_if<std::wstring>(&storage)) {
		AppendIdentityComponent(identity, L"string");
		AppendIdentityComponent(identity, *string);
		return;
	}
	if (const auto array = std::get_if<ConfigurationValue::Array>(&storage)) {
		AppendIdentityComponent(identity, L"array");
		AppendIdentityComponent(identity, std::to_wstring(array->size()));
		for (const auto& item : *array) {
			AppendValueIdentity(identity, item);
		}
		return;
	}
	const auto& object = std::get<ConfigurationValue::Object>(storage);
	AppendIdentityComponent(identity, L"object");
	AppendIdentityComponent(identity, std::to_wstring(object.size()));
	for (const auto& [key, item] : object) {
		AppendIdentityComponent(identity, key);
		AppendValueIdentity(identity, item);
	}
}

std::wstring UpdateRequestIdentity(const ConfigurationUpdate& request)
{
	std::wstring identity;
	AppendIdentityComponent(identity, L"update");
	AppendIdentityComponent(identity, SourceIdKey(request.key));
	AppendIdentityComponent(identity, std::to_wstring(request.source.priority));
	AppendIdentityComponent(identity, request.expectedRevision ? std::to_wstring(*request.expectedRevision) : L"none");
	AppendIdentityComponent(identity, request.value ? L"set" : L"remove");
	if (request.value) {
		AppendValueIdentity(identity, *request.value);
	}
	return identity;
}

std::wstring ReplaceRequestIdentity(
	const ConfigurationReplaceSource& request,
	const std::map<std::string, ConfigurationValue, std::less<>>& replacement
)
{
	std::wstring identity;
	AppendIdentityComponent(identity, L"replace");
	AppendIdentityComponent(identity, std::to_wstring(request.source.priority));
	AppendIdentityComponent(identity, request.expectedRevision ? std::to_wstring(*request.expectedRevision) : L"none");
	AppendIdentityComponent(identity, std::to_wstring(replacement.size()));
	for (const auto& [key, value] : replacement) {
		AppendIdentityComponent(identity, SourceIdKey(key));
		AppendValueIdentity(identity, value);
	}
	return identity;
}

using EntryMap = std::map<std::string, ConfigurationValue, std::less<>>;

// Keep a validated replacement movable until its owner commits the batch.
// Sources are borrowed only for this synchronous ReplaceSources call.
class PreparedBatchReplacement final {
public:
	PreparedBatchReplacement(const ConfigurationSourceReplacement& input, std::wstring identity, EntryMap entries)
		: source(input.source), expectedRevision(input.expectedRevision),
		  sourceIdentity(std::move(identity)), m_entries(std::move(entries)) {}

	const ConfigurationSource& source;
	const std::optional<std::uint64_t> expectedRevision;
	const std::wstring sourceIdentity;
	[[nodiscard]] const auto& Entries() const noexcept { return m_entries; }
	[[nodiscard]] EntryMap TakeEntries() && noexcept { return std::move(m_entries); }

private:
	EntryMap m_entries;
};

std::wstring ReplaceSourcesRequestIdentity(const std::vector<PreparedBatchReplacement>& replacements)
{
	std::vector<const PreparedBatchReplacement*> ordered;
	ordered.reserve(replacements.size());
	std::transform(replacements.begin(), replacements.end(), std::back_inserter(ordered),
		[](const auto& replacement) { return &replacement; });
	std::sort(ordered.begin(), ordered.end(), [](const auto* left, const auto* right) {
		return left->sourceIdentity < right->sourceIdentity;
	});

	std::wstring identity;
	AppendIdentityComponent(identity, L"replace-sources");
	AppendIdentityComponent(identity, std::to_wstring(ordered.size()));
	for (const auto* replacement : ordered) {
		AppendIdentityComponent(identity, replacement->sourceIdentity);
		AppendIdentityComponent(identity, std::to_wstring(replacement->source.priority));
		AppendIdentityComponent(identity,
			replacement->expectedRevision ? std::to_wstring(*replacement->expectedRevision) : L"none");
		AppendIdentityComponent(identity, std::to_wstring(replacement->Entries().size()));
		for (const auto& [key, value] : replacement->Entries()) {
			AppendIdentityComponent(identity, SourceIdKey(key));
			AppendValueIdentity(identity, value);
		}
	}
	return identity;
}

std::wstring CompletedOperationIdentity(const std::wstring& sourceIdentity, std::string_view operationId)
{
	std::wstring identity = sourceIdentity;
	AppendIdentityComponent(identity, SourceIdKey(operationId));
	return identity;
}

ConfigurationResult Invalid(EConfigurationOutcome outcome, std::string diagnostic)
{
	return { outcome, 0, std::move(diagnostic) };
}

ConfigurationBatchResult InvalidBatch(EConfigurationOutcome outcome, std::string diagnostic)
{
	return { outcome, {}, std::move(diagnostic) };
}

std::wstring BatchCompletedOperationIdentity(std::string_view operationId)
{
	std::wstring identity;
	AppendIdentityComponent(identity, L"batch");
	AppendIdentityComponent(identity, SourceIdKey(operationId));
	return identity;
}

// Called while the service transaction owns the model lock. A completed
// request and its eviction order share one owner. Only map insertion can
// allocate; publishing the key into the fixed FIFO cannot fail afterwards.
template<class Result>
class CompletionLog final {
	struct Record final {
		const std::wstring fingerprint;
		const Result result;
	};

public:
	[[nodiscard]] std::optional<Result> Replay(const std::wstring& key, const std::wstring& fingerprint) const
	{
		const auto found = m_records.find(key);
		if (found == m_records.end()) return std::nullopt;
		const bool same = found->second.fingerprint == fingerprint;
		const auto outcome = same ? EConfigurationOutcome::Replayed : EConfigurationOutcome::OperationIdConflict;
		if constexpr (std::is_same_v<Result, ConfigurationResult>) {
			return std::optional<Result>(std::in_place, outcome, found->second.result.revision,
				same ? "operationId was already completed" : "operationId was already used for a different request");
		} else {
			return std::optional<Result>(std::in_place, outcome, found->second.result.revisions,
				same ? "operationId was already completed" : "operationId was already used for a different batch request");
		}
	}

	void Remember(const std::wstring& key, const std::wstring& fingerprint, const Result& result)
	{
		if (result.outcome != EConfigurationOutcome::Applied && result.outcome != EConfigurationOutcome::NoChange
			&& result.outcome != EConfigurationOutcome::Conflict) return;
		const auto [entry, added] = m_records.try_emplace(key, fingerprint, result);
		if (!added) return;
		// A map key has a stable address until its own eviction.
		if (const auto* oldest = m_fifo[m_next]) m_records.erase(m_records.find(*oldest));
		m_fifo[m_next] = &entry->first;
		m_next = (m_next + 1) % m_fifo.size();
	}

private:
	std::map<std::wstring, Record, std::less<>> m_records;
	std::array<const std::wstring*, 1024> m_fifo{};
	std::size_t m_next = 0;
};

} // namespace

struct CConfigurationService::State final {
	class SourceRecord final {
	public:
		explicit SourceRecord(const ConfigurationSource& origin)
			: source(origin), layerIdentity(LayerIdentity(source.scope, source.target)) {}

		const ConfigurationSource source;
		const std::wstring layerIdentity;
		[[nodiscard]] const auto& Entries() const noexcept { return m_entries; }
		[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }

		void Update(const std::string& key, const std::optional<ConfigurationValue>& value)
		{
			if (value) m_entries.insert_or_assign(key, *value);
			else m_entries.erase(key);
			++m_revision;
		}
		void Replace(EntryMap entries) noexcept
		{
			m_entries.swap(entries);
			++m_revision;
		}

	private:
		EntryMap m_entries;
		std::uint64_t m_revision = 0;
	};

	// A transaction holds the model lock until its snapshot or queued
	// change is complete. Notification delivery begins after the guard dies.
	[[nodiscard]] std::lock_guard<std::mutex> Lock() { return std::lock_guard(m_mutex); }
	[[nodiscard]] const auto& Descriptors() const noexcept { return descriptors; }
	[[nodiscard]] const auto& Sources() const noexcept { return sources; }

private:
	friend class CConfigurationService;
	using Observers = detail::ChangeListeners<std::vector<ConfigurationChange>, ConfigurationListener, ConfigurationSubscription>;
	const std::shared_ptr<Observers> observers = std::make_shared<Observers>();
	std::mutex m_mutex;
	std::map<std::string, ConfigurationDescriptor, std::less<>> descriptors;
	std::map<std::wstring, SourceRecord, std::less<>> sources;
	CompletionLog<ConfigurationResult> completedOperations;
	CompletionLog<ConfigurationBatchResult> completedBatchOperations;
	// One revision per committed transaction, independently of per-source CAS.
	std::uint64_t committedRevision = 0;
};

namespace {

using State = CConfigurationService::State;

bool HasMatchingSourcePriority(const State::SourceRecord& record, const ConfigurationSource& source)
{
	return record.source.priority == source.priority;
}

std::vector<ConfigurationProvenance> CollectProvenanceLocked(
	const State& state,
	const std::string& key,
	const ConfigurationTarget& target
)
{
	std::vector<ConfigurationProvenance> result;
	const auto descriptor = state.Descriptors().find(key);
	if (descriptor == state.Descriptors().end()) {
		return result;
	}
	result.emplace_back(EConfigurationScope::Default, "descriptor", 0, descriptor->second.defaultValue);
	for (const auto scope : { EConfigurationScope::Application, EConfigurationScope::Profile, EConfigurationScope::Workspace, EConfigurationScope::Folder, EConfigurationScope::LanguageOverride }) {
		const auto targetLayer = LayerIdentity(scope, target);
		std::vector<const State::SourceRecord*> candidates;
		for (const auto& [identity, source] : state.Sources()) {
			(void)identity;
			if (source.source.scope != scope || source.layerIdentity != targetLayer) {
				continue;
			}
			if (source.Entries().find(key) != source.Entries().end()) {
				candidates.push_back(&source);
			}
		}
		std::sort(candidates.begin(), candidates.end(), [](const auto* left, const auto* right) {
			return left->source.priority == right->source.priority
				? left->source.sourceId < right->source.sourceId
				: left->source.priority < right->source.priority;
		});
		std::for_each(candidates.begin(), candidates.end(), [&](const auto* source) {
			result.emplace_back(scope, source->source.sourceId, source->Revision(),
				source->Entries().find(key)->second, source->source.priority);
		});
	}
	return result;
}

const ConfigurationValue& SelectEffectiveValueLocked(const std::vector<ConfigurationProvenance>& provenance)
{
	assert(!provenance.empty());
	return provenance.back().value;
}

ConfigurationValue EffectiveLocked(const State& state, const std::string& key, const ConfigurationTarget& target)
{
	auto provenance = CollectProvenanceLocked(state, key, target);
	return SelectEffectiveValueLocked(provenance);
}

} // namespace

CConfigurationService::CConfigurationService(const std::vector<ConfigurationDescriptor>& descriptors)
	: m_state(std::make_shared<State>())
{
	for (const auto& descriptor : descriptors) {
		if (!IsCanonicalKey(descriptor.key) || !descriptor.defaultValue.IsValid()
			|| !IsConstraintWellFormed(descriptor.valueConstraint)
			|| !SatisfiesConstraint(descriptor.defaultValue, descriptor.valueConstraint)
			|| descriptor.permittedScopes.empty()) {
			continue;
		}
		auto scopes = descriptor.permittedScopes;
		std::erase(scopes, EConfigurationScope::Default);
		if (!scopes.empty()) {
			m_state->descriptors.try_emplace(descriptor.key, descriptor.key, descriptor.defaultValue,
				std::move(scopes), descriptor.valueConstraint);
		}
	}
}

CConfigurationService::~CConfigurationService()
{
	m_state->observers->Close();
}

ConfigurationLookupResult CConfigurationService::GetValue(const std::string& key, const ConfigurationTarget& target) const
{
	const auto inspected = Inspect(key, target);
	return { inspected.outcome, inspected.effectiveValue, inspected.diagnostic };
}

ConfigurationReadSnapshotResult CConfigurationService::ReadSnapshot(
	const std::vector<std::string>& keys,
	const ConfigurationTarget& target
) const
{
	if (!IsContextValid(target)) {
		return { EConfigurationOutcome::InvalidScope, {},
			"target has an invalid URI/profile/language combination" };
	}
	if (!std::all_of(keys.begin(), keys.end(), IsCanonicalKey)) {
		return { EConfigurationOutcome::InvalidKey, {},
			"every key must be a canonical dotted identifier" };
	}

	const auto lock = m_state->Lock();
	const State& model = *m_state;
	if (std::any_of(keys.begin(), keys.end(), [&](const auto& key) {
		return !model.descriptors.contains(key);
	})) {
		return { EConfigurationOutcome::InvalidKey, {},
			"every key must be registered by a descriptor" };
	}

	std::vector<ConfigurationValue> values;
	values.reserve(keys.size());
	std::transform(keys.begin(), keys.end(), std::back_inserter(values),
		[&](const auto& key) { return EffectiveLocked(model, key, target); });
	return { EConfigurationOutcome::Applied,
		std::make_shared<const ConfigurationReadSnapshot>(model.committedRevision, std::move(values)), {} };
}

ConfigurationInspection CConfigurationService::Inspect(const std::string& key, const ConfigurationTarget& target) const
{
	if (!IsCanonicalKey(key)) {
		return { EConfigurationOutcome::InvalidKey, std::nullopt, {}, "key must be a canonical dotted identifier" };
	}
	if (!IsContextValid(target)) {
		return { EConfigurationOutcome::InvalidScope, std::nullopt, {}, "target has an invalid URI/profile/language combination" };
	}
	const auto lock = m_state->Lock();
	const State& model = *m_state;
	if (model.descriptors.find(key) == model.descriptors.end()) {
		return { EConfigurationOutcome::InvalidKey, std::nullopt, {}, "key is not registered by a descriptor" };
	}
	auto provenance = CollectProvenanceLocked(model, key, target);
	auto effectiveValue = SelectEffectiveValueLocked(provenance);
	return { EConfigurationOutcome::Applied, std::move(effectiveValue), std::move(provenance), {} };
}

ConfigurationResult CConfigurationService::Update(const ConfigurationUpdate& request)
{
	if (request.source.scope == EConfigurationScope::Default) {
		return Invalid(EConfigurationOutcome::InvalidScope, "default values are descriptor-owned and cannot be written");
	}
	std::string sourceDiagnostic;
	if (!IsSourceTargetValid(request.source, sourceDiagnostic) || request.operationId.empty()) {
		return Invalid(EConfigurationOutcome::InvalidSource, request.operationId.empty() ? "operationId is required" : std::move(sourceDiagnostic));
	}
	if (!IsCanonicalKey(request.key)) {
		return Invalid(EConfigurationOutcome::InvalidKey, "key must be a canonical dotted identifier");
	}
	if (request.value && !request.value->IsValid()) {
		return Invalid(EConfigurationOutcome::InvalidValue, "configuration value is not finite JSON-compatible data");
	}

	std::vector<ConfigurationChange> changes;
	bool shouldDrain = false;
	const auto answer = [&]() -> ConfigurationResult {
		const auto lock = m_state->Lock();
		const auto descriptor = m_state->descriptors.find(request.key);
		if (descriptor == m_state->descriptors.end()) {
			return Invalid(EConfigurationOutcome::InvalidKey, "key is not registered by a descriptor");
		}
		if (!IsScopePermitted(descriptor->second, request.source.scope)) {
			return Invalid(EConfigurationOutcome::InvalidScope, "descriptor does not permit this scope");
		}
		if (request.value && !SatisfiesConstraint(*request.value, descriptor->second.valueConstraint)) {
			return Invalid(EConfigurationOutcome::InvalidValue, "value does not satisfy the descriptor constraint");
		}

		const auto sourceId = SourceIdentity(request.source);
		const auto requestIdentity = UpdateRequestIdentity(request);
		const auto completedId = CompletedOperationIdentity(sourceId, request.operationId);
		if (const auto replayed = m_state->completedOperations.Replay(completedId, requestIdentity)) {
			return *replayed;
		}
		auto source = m_state->sources.find(sourceId);
		if (source != m_state->sources.end()) {
			if (!HasMatchingSourcePriority(source->second, request.source)) {
				return Invalid(EConfigurationOutcome::InvalidSource, "source priority cannot change after the source is created");
			}
		}
		const auto currentRevision = source == m_state->sources.end() ? 0 : source->second.Revision();
		if (request.expectedRevision && *request.expectedRevision != currentRevision) {
			const ConfigurationResult result{ EConfigurationOutcome::Conflict, currentRevision, "expectedRevision does not match source revision" };
			m_state->completedOperations.Remember(completedId, requestIdentity, result);
			return result;
		}

		auto before = EffectiveLocked(*m_state, request.key, request.source.target);
		if (source == m_state->sources.end()) {
			if (!request.value) {
				const ConfigurationResult result{ EConfigurationOutcome::NoChange, 0, "key is absent from source" };
				m_state->completedOperations.Remember(completedId, requestIdentity, result);
				return result;
			}
			source = m_state->sources.try_emplace(sourceId, request.source).first;
		}
		auto existing = source->second.Entries().find(request.key);
		if ((!request.value && existing == source->second.Entries().end()) || (request.value && existing != source->second.Entries().end() && existing->second == *request.value)) {
			const ConfigurationResult result{ EConfigurationOutcome::NoChange, source->second.Revision(), "source already has the requested value" };
			m_state->completedOperations.Remember(completedId, requestIdentity, result);
			return result;
		}
		source->second.Update(request.key, request.value);
		++m_state->committedRevision;
		const ConfigurationResult result{ EConfigurationOutcome::Applied, source->second.Revision(), {} };
		m_state->completedOperations.Remember(completedId, requestIdentity, result);
		auto after = EffectiveLocked(*m_state, request.key, request.source.target);
		if (before != after) {
			changes.emplace_back(request.key, request.source.target, std::move(before), std::move(after));
		}
		shouldDrain = !changes.empty() && m_state->observers->Enqueue(std::move(changes));
		return result;
	}();
	if (shouldDrain) State::Observers::Drain(m_state->observers);
	return answer;
}

ConfigurationResult CConfigurationService::ReplaceSource(const ConfigurationReplaceSource& request)
{
	if (request.source.scope == EConfigurationScope::Default) {
		return Invalid(EConfigurationOutcome::InvalidScope, "default values are descriptor-owned and cannot be replaced");
	}
	std::string sourceDiagnostic;
	if (!IsSourceTargetValid(request.source, sourceDiagnostic) || request.operationId.empty()) {
		return Invalid(EConfigurationOutcome::InvalidSource, request.operationId.empty() ? "operationId is required" : std::move(sourceDiagnostic));
	}

	std::map<std::string, ConfigurationValue, std::less<>> replacement;
	for (const auto& entry : request.entries) {
		if (!IsCanonicalKey(entry.key)) {
			return Invalid(EConfigurationOutcome::InvalidKey, "replacement contains a non-canonical key");
		}
		if (!entry.value.IsValid()) {
			return Invalid(EConfigurationOutcome::InvalidValue, "replacement contains a non-finite value");
		}
		if (!replacement.emplace(entry.key, entry.value).second) {
			return Invalid(EConfigurationOutcome::InvalidSource, "replacement contains a duplicate key");
		}
	}

	std::vector<ConfigurationChange> changes;
	bool shouldDrain = false;
	const auto answer = [&]() -> ConfigurationResult {
		const auto lock = m_state->Lock();
		for (const auto& [key, value] : replacement) {
			(void)value;
			const auto descriptor = m_state->descriptors.find(key);
			if (descriptor == m_state->descriptors.end()) {
				// File-backed sources retain canonical JSON values for descriptors that
				// are registered later by another configuration source. These latent
				// entries are storage only: this service has no descriptor activation
				// API, so they cannot take part in lookup, precedence, or notification.
				continue;
			}
			if (!IsScopePermitted(descriptor->second, request.source.scope)) {
				return Invalid(EConfigurationOutcome::InvalidScope, "replacement contains a key not permitted at this scope");
			}
			if (!SatisfiesConstraint(value, descriptor->second.valueConstraint)) {
				return Invalid(EConfigurationOutcome::InvalidValue,
					"replacement contains a value that does not satisfy its descriptor constraint");
			}
		}
		const auto sourceId = SourceIdentity(request.source);
		const auto requestIdentity = ReplaceRequestIdentity(request, replacement);
		const auto completedId = CompletedOperationIdentity(sourceId, request.operationId);
		if (const auto replayed = m_state->completedOperations.Replay(completedId, requestIdentity)) {
			return *replayed;
		}
		auto source = m_state->sources.find(sourceId);
		if (source != m_state->sources.end()) {
			if (!HasMatchingSourcePriority(source->second, request.source)) {
				return Invalid(EConfigurationOutcome::InvalidSource, "source priority cannot change after the source is created");
			}
		}
		const auto currentRevision = source == m_state->sources.end() ? 0 : source->second.Revision();
		if (request.expectedRevision && *request.expectedRevision != currentRevision) {
			const ConfigurationResult result{ EConfigurationOutcome::Conflict, currentRevision, "expectedRevision does not match source revision" };
			m_state->completedOperations.Remember(completedId, requestIdentity, result);
			return result;
		}
		if (source == m_state->sources.end() && replacement.empty()) {
			const ConfigurationResult result{ EConfigurationOutcome::NoChange, 0, "source is already empty" };
			m_state->completedOperations.Remember(completedId, requestIdentity, result);
			return result;
		}
		if (source != m_state->sources.end() && source->second.Entries() == replacement) {
			const ConfigurationResult result{ EConfigurationOutcome::NoChange, source->second.Revision(), "source already has the replacement model" };
			m_state->completedOperations.Remember(completedId, requestIdentity, result);
			return result;
		}

		std::set<std::string, std::less<>> affectedKeys;
		if (source != m_state->sources.end()) {
			for (const auto& [key, value] : source->second.Entries()) {
				(void)value;
				if (m_state->descriptors.find(key) != m_state->descriptors.end()) {
					affectedKeys.insert(key);
				}
			}
		}
		for (const auto& [key, value] : replacement) {
			(void)value;
			if (m_state->descriptors.find(key) != m_state->descriptors.end()) {
				affectedKeys.insert(key);
			}
		}
		// The set has already deduplicated and ordered the notification keys.
		// Keep that order across replacement without another per-key lookup.
		std::vector<std::pair<std::string, ConfigurationValue>> before;
		before.reserve(affectedKeys.size());
		std::transform(affectedKeys.begin(), affectedKeys.end(), std::back_inserter(before),
			[&](const auto& key) {
				return std::pair{ key, EffectiveLocked(*m_state, key, request.source.target) };
			});
		if (source == m_state->sources.end()) {
			source = m_state->sources.try_emplace(sourceId, request.source).first;
		}
		source->second.Replace(std::move(replacement));
		++m_state->committedRevision;
		const ConfigurationResult result{ EConfigurationOutcome::Applied, source->second.Revision(), {} };
		m_state->completedOperations.Remember(completedId, requestIdentity, result);
		for (auto& [key, previous] : before) {
			auto after = EffectiveLocked(*m_state, key, request.source.target);
			if (previous != after) {
				changes.emplace_back(std::move(key), request.source.target, std::move(previous), std::move(after));
			}
		}
		shouldDrain = !changes.empty() && m_state->observers->Enqueue(std::move(changes));
		return result;
	}();
	if (shouldDrain) State::Observers::Drain(m_state->observers);
	return answer;
}

ConfigurationBatchResult CConfigurationService::ReplaceSources(const ConfigurationReplaceSources& request)
{
	if (request.operationId.empty()) {
		return InvalidBatch(EConfigurationOutcome::InvalidSource, "operationId is required");
	}
	if (request.replacements.empty()) {
		return InvalidBatch(EConfigurationOutcome::InvalidSource, "at least one source replacement is required");
	}

	std::vector<PreparedBatchReplacement> prepared;
	prepared.reserve(request.replacements.size());
	std::set<std::wstring, std::less<>> sourceIdentities;
	for (const auto& requested : request.replacements) {
		if (requested.source.scope == EConfigurationScope::Default) {
			return InvalidBatch(EConfigurationOutcome::InvalidScope,
				"default values are descriptor-owned and cannot be replaced");
		}
		std::string sourceDiagnostic;
		if (!IsSourceTargetValid(requested.source, sourceDiagnostic)) {
			return InvalidBatch(EConfigurationOutcome::InvalidSource, std::move(sourceDiagnostic));
		}

		auto identity = SourceIdentity(requested.source);
		EntryMap entries;
		if (!sourceIdentities.emplace(identity).second) {
			return InvalidBatch(EConfigurationOutcome::InvalidSource,
				"batch contains the same source more than once");
		}
		for (const auto& entry : requested.Entries()) {
			if (!IsCanonicalKey(entry.key)) {
				return InvalidBatch(EConfigurationOutcome::InvalidKey,
					"batch replacement contains a non-canonical key");
			}
			if (!entry.value.IsValid()) {
				return InvalidBatch(EConfigurationOutcome::InvalidValue,
					"batch replacement contains a non-finite value");
			}
			if (!entries.emplace(entry.key, entry.value).second) {
				return InvalidBatch(EConfigurationOutcome::InvalidSource,
					"batch replacement contains a duplicate key");
			}
		}
		prepared.emplace_back(requested, std::move(identity), std::move(entries));
	}
	const auto requestIdentity = ReplaceSourcesRequestIdentity(prepared);

	struct AffectedValue final {
		AffectedValue(const std::string& name, const ConfigurationTarget& owner, ConfigurationValue original)
			: key(name), target(owner), before(std::move(original)) {}

		const std::string key;
		const ConfigurationTarget& target;
		const ConfigurationValue before;
	};
	std::vector<ConfigurationChange> changes;
	bool shouldDrain = false;
	const auto answer = [&]() -> ConfigurationBatchResult {
		const auto lock = m_state->Lock();
		for (const auto& replacement : prepared) {
			for (const auto& [key, value] : replacement.Entries()) {
				(void)value;
				const auto descriptor = m_state->descriptors.find(key);
				if (descriptor == m_state->descriptors.end()) {
					// Keep latent file-source entries for a future descriptor registry or
					// later descriptor registration. Unknown keys are intentionally inert until
					// such a registry exists; this is not an activation mechanism.
					continue;
				}
				if (!IsScopePermitted(descriptor->second, replacement.source.scope)) {
					return InvalidBatch(EConfigurationOutcome::InvalidScope,
						"batch replacement contains a key not permitted at this scope");
				}
				if (!SatisfiesConstraint(value, descriptor->second.valueConstraint)) {
					return InvalidBatch(EConfigurationOutcome::InvalidValue,
						"batch replacement contains a value that does not satisfy its descriptor constraint");
				}
			}
		}
		const auto completedId = BatchCompletedOperationIdentity(request.operationId);
		if (const auto replayed = m_state->completedBatchOperations.Replay(completedId, requestIdentity)) {
			return *replayed;
		}

		std::vector<std::uint64_t> revisions;
		revisions.reserve(prepared.size());
		const auto completed = [&](EConfigurationOutcome outcome, std::string diagnostic) {
			std::vector<ConfigurationSourceRevision> snapshot;
			snapshot.reserve(prepared.size());
			for (std::size_t i = 0; i < prepared.size(); ++i) {
				snapshot.emplace_back(prepared[i].source, revisions[i]);
			}
			const ConfigurationBatchResult terminal{ outcome, std::move(snapshot), std::move(diagnostic) };
			m_state->completedBatchOperations.Remember(completedId, requestIdentity, terminal);
			return terminal;
		};
		bool revisionConflict = false;
		for (const auto& replacement : prepared) {
			const auto source = m_state->sources.find(replacement.sourceIdentity);
			if (source != m_state->sources.end()
				&& !HasMatchingSourcePriority(source->second, replacement.source)) {
				return InvalidBatch(EConfigurationOutcome::InvalidSource,
					"source priority cannot change after the source is created");
			}
			const auto currentRevision = source == m_state->sources.end() ? 0 : source->second.Revision();
			revisions.push_back(currentRevision);
			if (replacement.expectedRevision && *replacement.expectedRevision != currentRevision) {
				revisionConflict = true;
			}
		}
		if (revisionConflict) {
			return completed(EConfigurationOutcome::Conflict, "one or more expected revisions do not match their source revisions");
		}

		std::vector<bool> changed(prepared.size(), false);
		bool anyChanged = false;
		for (std::size_t index = 0; index < prepared.size(); ++index) {
			const auto source = m_state->sources.find(prepared[index].sourceIdentity);
			changed[index] = source == m_state->sources.end()
				? !prepared[index].Entries().empty()
				: source->second.Entries() != prepared[index].Entries();
			anyChanged = anyChanged || changed[index];
		}
		if (!anyChanged) {
			return completed(EConfigurationOutcome::NoChange, "every source already has the requested replacement model");
		}

		std::map<std::wstring, AffectedValue, std::less<>> affected;
		for (std::size_t index = 0; index < prepared.size(); ++index) {
			if (!changed[index]) {
				continue;
			}
			std::set<std::string, std::less<>> keys;
			const auto source = m_state->sources.find(prepared[index].sourceIdentity);
			if (source != m_state->sources.end()) {
				for (const auto& [key, value] : source->second.Entries()) {
					(void)value;
					if (m_state->descriptors.find(key) != m_state->descriptors.end()) {
						keys.insert(key);
					}
				}
			}
			for (const auto& [key, value] : prepared[index].Entries()) {
				(void)value;
				if (m_state->descriptors.find(key) != m_state->descriptors.end()) {
					keys.insert(key);
				}
			}
			for (const auto& key : keys) {
				std::wstring affectedIdentity = TargetIdentity(prepared[index].source.target);
				AppendIdentityComponent(affectedIdentity, SourceIdKey(key));
				if (affected.find(affectedIdentity) == affected.end()) {
					const auto& target = prepared[index].source.target;
					affected.try_emplace(std::move(affectedIdentity), key, target, EffectiveLocked(*m_state, key, target));
				}
			}
		}

		for (std::size_t index = 0; index < prepared.size(); ++index) {
			if (!changed[index]) {
				continue;
			}
			auto source = m_state->sources.find(prepared[index].sourceIdentity);
			if (source == m_state->sources.end()) {
				source = m_state->sources.try_emplace(prepared[index].sourceIdentity, prepared[index].source).first;
			}
			source->second.Replace(std::move(prepared[index]).TakeEntries());
			revisions[index] = source->second.Revision();
		}
		++m_state->committedRevision;
		const auto result = completed(EConfigurationOutcome::Applied, {});

		for (auto& [identity, value] : affected) {
			(void)identity;
			auto after = EffectiveLocked(*m_state, value.key, value.target);
			if (value.before != after) {
				changes.emplace_back(value.key, value.target, value.before, std::move(after));
			}
		}
		shouldDrain = !changes.empty() && m_state->observers->Enqueue(std::move(changes));
		return result;
	}();
	if (shouldDrain) State::Observers::Drain(m_state->observers);
	return answer;
}

ConfigurationSubscription CConfigurationService::ObserveChanges(ConfigurationListener listener)
{
	return m_state->observers->Observe(std::move(listener));
}

} // namespace config
