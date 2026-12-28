/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "StdAfx.h"

#include "workbench/tasks/TaskConfigurationCatalog.h"

#include "workbench/tasks/ProblemMatcherEngine.h"

#include <numeric>
#include <sakura/uri/UriIdentity.h>

#include <algorithm>
#include <set>
#include <utility>

namespace workbench::tasks {
namespace {

using Value = platform::serialization::JsoncValue;
using Object = Value::Object;
using Status = ETaskConfigurationCatalogStatus;

constexpr std::size_t kMaximumTasks = 256U;
constexpr std::size_t kMaximumArguments = 64U;
constexpr std::size_t kMaximumDependencies = 64U;
constexpr std::size_t kMaximumProblemMatchers = 64U;
constexpr std::size_t kMaximumLabelLength = 256U;
constexpr std::size_t kMaximumTypeLength = 256U;
constexpr std::size_t kMaximumValueLength = 4096U;

TaskConfigurationCatalogResult Failure(ETaskConfigurationCatalogStatus status, const char* diagnostic)
{
	return { status, diagnostic };
}

bool IsBoundedText(std::wstring_view value, std::size_t maximum = kMaximumValueLength) noexcept
{
	return !value.empty() && value.size() <= maximum
		&& std::none_of(value.begin(), value.end(), [](wchar_t character) { return character <= 0x1f || character == 0x7f; });
}

const std::wstring* StringValue(const platform::serialization::JsoncValue& value) noexcept
{
	return std::get_if<std::wstring>(&value.Value());
}

const platform::serialization::JsoncValue::Object* ObjectValue(const platform::serialization::JsoncValue& value) noexcept
{
	return std::get_if<platform::serialization::JsoncValue::Object>(&value.Value());
}

const platform::serialization::JsoncValue::Array* ArrayValue(const platform::serialization::JsoncValue& value) noexcept
{
	return std::get_if<platform::serialization::JsoncValue::Array>(&value.Value());
}

bool ReadStringArray(const platform::serialization::JsoncValue& value, std::size_t maximum, std::vector<std::wstring>& result,
	bool allowEmpty = false)
{
	const auto* entries = ArrayValue(value);
	if (!entries || entries->size() > maximum) return false;
	result.clear();
	result.reserve(entries->size());
	for (const auto& entry : *entries) {
		const auto* string = StringValue(entry);
		if (!string || (!(allowEmpty && string->empty()) && !IsBoundedText(*string))) return false;
		result.push_back(*string);
	}
	return true;
}

bool ReadStringOrArray(const platform::serialization::JsoncValue& value, std::size_t maximum, std::vector<std::wstring>& result)
{
	if (const auto* string = StringValue(value)) {
		if (!IsBoundedText(*string)) return false;
		result.assign(1U, *string);
		return true;
	}
	return ReadStringArray(value, maximum, result);
}

bool ReadOptionalString(
	const platform::serialization::JsoncValue::Object& object, const wchar_t* member, std::size_t maximum,
	std::optional<std::wstring>& result)
{
	const auto found = object.find(member);
	if (found == object.end()) return true;
	const auto* value = StringValue(found->second);
	if (!value || !IsBoundedText(*value, maximum)) return false;
	result = *value;
	return true;
}

bool ReadOptionalBool(
	const platform::serialization::JsoncValue::Object& object, const wchar_t* member, std::optional<bool>& result)
{
	const auto found = object.find(member);
	if (found == object.end()) return true;
	const auto* value = std::get_if<bool>(&found->second.Value());
	if (!value) return false;
	result = *value;
	return true;
}

bool ReadGroup(const platform::serialization::JsoncValue& value, std::optional<TaskGroupMetadata>& result)
{
	if (const auto* string = StringValue(value)) {
		if (!IsBoundedText(*string, kMaximumLabelLength)) return false;
		result = TaskGroupMetadata { *string, false };
		return true;
	}
	const auto* object = ObjectValue(value);
	if (!object) return false;
	const auto kind = object->find(L"kind");
	if (kind == object->end()) return false;
	const auto* groupId = StringValue(kind->second);
	if (!groupId || !IsBoundedText(*groupId, kMaximumLabelLength)) return false;
	bool selectedByDefault = false;
	if (const auto defaultValue = object->find(L"isDefault"); defaultValue != object->end()) {
		const auto* isDefault = std::get_if<bool>(&defaultValue->second.Value());
		if (!isDefault) return false;
		selectedByDefault = *isDefault;
	}
	result.emplace(*groupId, selectedByDefault);
	return true;
}

bool ReadPresentation(const platform::serialization::JsoncValue& value, std::optional<TaskPresentationMetadata>& result)
{
	const auto* object = ObjectValue(value);
	if (!object) return false;
	const TaskPresentationMetadata empty;
	const auto& previous = result ? *result : empty;
	auto reveal = previous.Reveal();
	auto panel = previous.Panel();
	auto focus = previous.Focus();
	auto clear = previous.Clear();
	auto close = previous.Close();
	if (!ReadOptionalString(*object, L"reveal", kMaximumLabelLength, reveal)
		|| !ReadOptionalString(*object, L"panel", kMaximumLabelLength, panel)
		|| !ReadOptionalBool(*object, L"focus", focus)
		|| !ReadOptionalBool(*object, L"clear", clear)
		|| !ReadOptionalBool(*object, L"close", close)) return false;
	result.emplace(std::move(reveal), std::move(panel), focus, clear, close);
	return true;
}

const Value* Member(const Object& object, std::wstring_view key)
{
	const auto it = object.find(key);
	return it == object.end() ? nullptr : &it->second;
}

// VS Code taskConfiguration.ts separates OS-specific assignProperties from
// fillGlobals. In particular a task's own env object (even {}) takes the place
// of the global env, while linux.options.env merges with that task by key.
struct LinuxCommand {
	std::optional<std::wstring> type{};
	const Value* matcher = nullptr;
	bool hasEnvironment{};
};

struct LinuxDefaults {
	LinuxCommand fields{};
	TaskConfigurationDefinition::Builder launch{};
};

} // namespace

//! Only the parser can merge the private, partially decoded values of a draft.
//! Catalog readers never see a half-applied OS override or matcher policy.
class TaskConfigurationDefinition::Parser final {
public:
	static TaskConfigurationCatalogResult ReadLinuxCommand(const Object& object, Builder& draft, LinuxCommand& fields);
	static TaskConfigurationCatalogResult ParseDefinition(const Value& value,
		const workspace::WorkspaceArtifactDocument& document, const LinuxDefaults* defaults, Builder& draft);

private:
	static TaskConfigurationCatalogResult ReadLaunchFields(const Object& object, Builder& draft);
};

// Apply command fields in precedence order. An explicit args array replaces
// the previous one, including [], while options.env overrides individual keys.
TaskConfigurationCatalogResult TaskConfigurationDefinition::Parser::ReadLaunchFields(
	const Object& object, Builder& draft)
{
	auto& definition = draft.m_value;
	if (const auto command = object.find(L"command"); command != object.end()) {
		const auto* value = StringValue(command->second);
		if (!value || !IsBoundedText(*value)) return Failure(ETaskConfigurationCatalogStatus::EntryTooLarge, "task command is invalid or too large");
		draft.Command(definition.executionKind, *value, std::move(definition.arguments));
	}
	if (const auto arguments = object.find(L"args"); arguments != object.end()
		&& !ReadStringArray(arguments->second, kMaximumArguments, definition.arguments, true)) {
		return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "task arguments must be a bounded string array");
	}
	const auto options = object.find(L"options");
	if (options == object.end()) return { ETaskConfigurationCatalogStatus::Applied, {} };
	const auto* values = ObjectValue(options->second);
	auto directory = std::move(definition.workingDirectory);
	if (!values || !ReadOptionalString(*values, L"cwd", kMaximumValueLength, directory)) {
		return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "task options.cwd must be a bounded string");
	}
	auto environment = std::move(definition.environment);
	if (const auto env = values->find(L"env"); env != values->end()) {
		const auto* overrides = ObjectValue(env->second);
		if (!overrides || overrides->size() > 64) {
			return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "task options.env must be a bounded object");
		}
		for (const auto& [name, item] : *overrides) {
			const auto* value = StringValue(item);
			if (!IsBoundedText(name, 128) || name.find(L'=') != std::wstring::npos
				|| !value || value->size() > 16 * 1024 || value->find(L'\0') != std::wstring::npos) {
				return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "invalid task environment entry");
			}
			environment.insert_or_assign(name, *value);
		}
		if (environment.size() > 64) return Failure(ETaskConfigurationCatalogStatus::EntryTooLarge, "task environment limit exceeded");
	}
	draft.Options(std::move(directory), std::move(environment));
	return { ETaskConfigurationCatalogStatus::Applied, {} };
}

TaskConfigurationCatalogResult TaskConfigurationDefinition::Parser::ReadLinuxCommand(
	const Object& object, Builder& draft, LinuxCommand& fields)
{
	const Object* linuxOverrides = nullptr;
	if (const auto* linuxMember = Member(object, L"linux")) {
		linuxOverrides = ObjectValue(*linuxMember);
		if (!linuxOverrides) return Failure(Status::InvalidSchema, "task linux must be an object");
		for (const auto& [key, unused] : *linuxOverrides) {
			if (key != L"command" && key != L"args" && key != L"options" && key != L"type" &&
				key != L"presentation" && key != L"problemMatcher")
				return Failure(Status::Unsupported, "unsupported Linux task override");
		}
	}
	for (const auto* layer : { &object, linuxOverrides }) {
		if (!layer) continue;
		if (layer->contains(L"runOptions") || layer->contains(L"profile") || layer->contains(L"shell") ||
			layer->contains(L"isShellCommand") || layer->contains(L"taskSelector") ||
			layer->contains(L"suppressTaskName") || layer->contains(L"isWatching"))
			return Failure(Status::Unsupported, "unsupported Linux task execution option");
		if (const auto* command = Member(*layer, L"command")) {
			const auto* text = StringValue(*command);
			if (!text || text->empty()) return Failure(Status::InvalidSchema, "Linux task command must be a nonempty string");
		}
		if (const auto* options = Member(*layer, L"options")) {
			const auto* values = ObjectValue(*options);
			if (!values) return Failure(Status::InvalidSchema, "task options must be an object");
			for (const auto& [key, unused] : *values) {
				if (key == L"env") fields.hasEnvironment = true;
				else if (key != L"cwd") return Failure(Status::Unsupported, "unsupported Linux task option");
			}
		}
		auto parsed = ReadLaunchFields(*layer, draft);
		if (!parsed.Succeeded()) return parsed;
		if (!ReadOptionalString(*layer, L"type", kMaximumTypeLength, fields.type))
			return Failure(Status::InvalidSchema, "task type must be a bounded string");
		if (const auto* presentation = Member(*layer, L"presentation");
			presentation && !ReadPresentation(*presentation, draft.m_value.presentation))
			return Failure(Status::InvalidSchema, "task presentation is invalid");
		if (const auto* matcher = Member(*layer, L"problemMatcher")) fields.matcher = matcher;
	}
	return { Status::Applied, {} };
}

TaskConfigurationCatalogResult TaskConfigurationDefinition::Parser::ParseDefinition(
	const Value& value, const workspace::WorkspaceArtifactDocument& document,
	const LinuxDefaults* defaults, Builder& draft)
{
	auto& definition = draft.m_value;
	const auto* object = ObjectValue(value);
	if (!object) return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "task entry must be an object");
	const auto label = object->find(L"label");
	if (label == object->end()) return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "task label is required");
	const auto* labelValue = StringValue(label->second);
	if (!labelValue || !IsBoundedText(*labelValue, kMaximumLabelLength)) {
		return Failure(ETaskConfigurationCatalogStatus::EntryTooLarge, "task label is invalid or too large");
	}
	definition.label = *labelValue;
	draft.BindSource(document.resource, document.folderUri, document.generation, document.revision);

	const Value* matcher = Member(*object, L"problemMatcher");
	std::wstring type = L"shell";
	if (defaults) {
		LinuxCommand task;
		const auto& inherited = defaults->launch.m_value;
		definition.presentation = inherited.presentation;
		const auto parsed = ReadLinuxCommand(*object, draft, task);
		if (!parsed.Succeeded()) return parsed;
		// A contributed task type cannot become a built-in process merely
		// because someone supplied a linux.type override.
		const auto* original = Member(*object, L"type");
		const auto* baseType = original ? StringValue(*original) : nullptr;
		if (baseType && *baseType != L"process" && *baseType != L"shell")
			type = *baseType;
		else type = task.type.value_or(defaults->fields.type.value_or(L"process"));
		if (definition.command.empty() && !object->contains(L"dependsOn")) {
			definition.command = inherited.command;
			const auto& prefix = inherited.arguments;
			if (prefix.size() + definition.arguments.size() > kMaximumArguments)
				return Failure(Status::EntryTooLarge, "task argument limit exceeded");
			definition.arguments.insert(definition.arguments.begin(), prefix.begin(), prefix.end());
		}
		if (!definition.workingDirectory) definition.workingDirectory = inherited.workingDirectory;
		if (!task.hasEnvironment) definition.environment = inherited.environment;
		matcher = task.matcher ? task.matcher : defaults->fields.matcher;
	}
	else if (const auto typeMember = object->find(L"type"); typeMember != object->end()) {
		const auto* typeValue = StringValue(typeMember->second);
		if (!typeValue || !IsBoundedText(*typeValue, kMaximumTypeLength)) {
			return Failure(ETaskConfigurationCatalogStatus::EntryTooLarge, "task type is invalid or too large");
		}
		type = *typeValue;
	}
	if (type == L"shell") definition.executionKind = ETaskExecutionKind::Shell;
	else if (type == L"process") definition.executionKind = ETaskExecutionKind::Process;
	else {
		definition.executionKind = ETaskExecutionKind::Custom;
		definition.customType = std::move(type);
		definition.unsupportedCapabilities = definition.unsupportedCapabilities | ETaskUnsupportedCapability::CustomExecution;
	}

	if (!defaults) {
		const auto base = ReadLaunchFields(*object, draft);
		if (!base.Succeeded()) return base;
		if (const auto windows = object->find(L"windows"); windows != object->end()) {
			const auto* overrides = ObjectValue(windows->second);
			if (!overrides) return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "task windows must be an object");
			const auto applied = ReadLaunchFields(*overrides, draft);
			if (!applied.Succeeded()) return applied;
		}
	}
	if (definition.executionKind != ETaskExecutionKind::Custom && definition.command.empty() &&
		!(defaults && object->contains(L"dependsOn"))) {
		return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "shell and process tasks require a command");
	}
	if (const auto group = object->find(L"group"); group != object->end() && !ReadGroup(group->second, definition.group)) {
		return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "task group is invalid");
	}
	if (const auto presentation = object->find(L"presentation"); !defaults && presentation != object->end()
		&& !ReadPresentation(presentation->second, definition.presentation)) {
		return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "task presentation is invalid");
	}
	if (const auto dependencies = object->find(L"dependsOn"); dependencies != object->end()) {
		if (!ReadStringOrArray(dependencies->second, kMaximumDependencies, definition.dependencies)) {
			return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "task dependencies must be bounded strings");
		}
		definition.unsupportedCapabilities = definition.unsupportedCapabilities | ETaskUnsupportedCapability::Dependencies;
	}
	if (!ReadOptionalString(*object, L"dependsOrder", kMaximumLabelLength, definition.dependencyOrder)) {
		return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "task dependency order is invalid");
	}
	if (definition.dependencyOrder) definition.unsupportedCapabilities = definition.unsupportedCapabilities | ETaskUnsupportedCapability::Dependencies;
	if (const auto background = object->find(L"isBackground"); background != object->end()) {
		const auto* backgroundValue = std::get_if<bool>(&background->second.Value());
		if (!backgroundValue) return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "task background flag must be boolean");
		if (*backgroundValue) draft.MarkBackground();
	}
	if (matcher) {
		std::vector<std::wstring> names;
		if (!ReadStringOrArray(*matcher, kMaximumProblemMatchers, names)) {
			// VS Code accepts a string, an array of named matchers, or inline
			// matcher objects. Inline objects and other shapes stay unsupported.
			definition.unsupportedCapabilities = definition.unsupportedCapabilities | ETaskUnsupportedCapability::ProblemMatcher;
		}
		else {
			for (const auto& name : names) {
				const auto resolved = BuiltinProblemMatchers::Resolve(name);
				if (!resolved.Succeeded()) {
					definition.unsupportedCapabilities = definition.unsupportedCapabilities | ETaskUnsupportedCapability::ProblemMatcher;
					break;
				}
			}
		}
		draft.Matchers(std::move(names));
	}
	return { ETaskConfigurationCatalogStatus::Applied, {} };
}

namespace {

bool IsAcceptedTasksDocument(const workspace::WorkspaceArtifactDocument& document) noexcept
{
	return document.kind == workspace::EWorkspaceArtifactDocumentKind::Tasks && document.generation != 0 && document.revision != 0
		&& !document.resource.Scheme().empty() && !document.resource.Path().empty() && !document.resource.Query()
		&& !document.resource.Fragment() && !platform::uri::UriIdentityService::MakeComparisonKey(document.resource).empty();
}

} // namespace

TaskConfigurationCatalogResult CTaskConfigurationCatalog::Apply(const workspace::TasksDocumentSnapshot& snapshot,
	ETaskExecutionPlatform target)
{
	if (!snapshot.document) return Failure(ETaskConfigurationCatalogStatus::InvalidSnapshot, "an accepted tasks document is required; use Clear for a confirmed absence");
	const auto& document = *snapshot.document;
	if (!IsAcceptedTasksDocument(document)) return Failure(ETaskConfigurationCatalogStatus::InvalidArtifact, "tasks document identity is invalid");
	const auto tasks = document.artifact.find(L"tasks");
	if (tasks == document.artifact.end()) return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "tasks artifact requires a tasks array");
	const auto* entries = ArrayValue(tasks->second);
	if (!entries) return Failure(ETaskConfigurationCatalogStatus::InvalidSchema, "tasks must be an array");
	if (entries->size() > kMaximumTasks) return Failure(ETaskConfigurationCatalogStatus::MaximumTasksExceeded, "task limit exceeded");

	std::optional<LinuxDefaults> defaults;
	if (target == ETaskExecutionPlatform::Linux) {
		if (const auto* version = Member(document.artifact, L"version"); version &&
			(!StringValue(*version) || *StringValue(*version) != L"2.0.0"))
			return Failure(Status::Unsupported, "Linux tasks require version 2.0.0");
		defaults.emplace();
		const auto parsed = TaskConfigurationDefinition::Parser::ReadLinuxCommand(document.artifact, defaults->launch, defaults->fields);
		if (!parsed.Succeeded()) return parsed;
	}
	else if (target != ETaskExecutionPlatform::Windows || document.resource.Scheme() == L"vscode-remote") {
		return Failure(Status::Unsupported, "an explicit supported task execution target is required");
	}

	std::vector<TaskConfigurationDefinition> parsed;
	parsed.reserve(entries->size());
	std::set<std::wstring, std::less<>> labels;
	std::size_t expanded = 0;
	for (const auto& entry : *entries) {
		TaskConfigurationDefinition::Builder draft;
		const auto result = TaskConfigurationDefinition::Parser::ParseDefinition(entry, document,
			defaults ? &*defaults : nullptr, draft);
		if (!result.Succeeded()) return result;
		auto definition = std::move(draft).Build();
		if (defaults) {
			// Bound amplification from repeated inheritance across tiny tasks.
			const auto addLength = [](std::size_t size, const auto& value) { return size + value.size(); };
			expanded = std::accumulate(definition.arguments.begin(), definition.arguments.end(),
				expanded + definition.command.size(), addLength);
			expanded = std::accumulate(definition.environment.begin(), definition.environment.end(), expanded,
				[](std::size_t size, const auto& entry) { return size + entry.first.size() + entry.second.size(); });
			expanded = std::accumulate(definition.problemMatchers.begin(), definition.problemMatchers.end(),
				expanded, addLength);
			if (expanded > 4U * 1024U * 1024U) return Failure(Status::EntryTooLarge, "expanded Linux task catalog exceeds limit");
		}
		if (!labels.emplace(definition.label).second) return Failure(ETaskConfigurationCatalogStatus::DuplicateLabel, "task labels must be unique");
		parsed.push_back(std::move(definition));
	}
	std::sort(parsed.begin(), parsed.end(), [](const auto& left, const auto& right) { return left.label < right.label; });
	std::optional<std::wstring> sourceIdentity = defaults ? document.resource.ToString() :
		platform::uri::UriIdentityService::MakeComparisonKey(document.resource);
	TaskConfigurationCatalogSnapshot next{ document.generation, document.revision,
		document.resource, std::move(parsed) };

	return m_publication.Write([&](Publication& publication) -> TaskConfigurationCatalogResult {
		auto& current = publication.snapshot;
		if (current.stopped) return Failure(Status::Stopped, "task catalog is stopped");
		if (next.generation < current.generation) return Failure(Status::StaleGeneration, "task document belongs to an older generation");
		if (next.generation == current.generation && publication.sourceIdentity == sourceIdentity
			&& next.revision <= current.revision) {
			return Failure(Status::StaleRevision, "task document revision is not newer");
		}
		publication.sourceIdentity.swap(sourceIdentity);
		std::swap(current, next);
		return { Status::Applied, {} };
	});
}

TaskConfigurationCatalogResult CTaskConfigurationCatalog::Clear(std::uint64_t generation, std::uint64_t revision) noexcept
{
	if (generation == 0 || revision == 0) return Failure(Status::InvalidSnapshot, "task clear generation and revision are required");
	return m_publication.Write([=](Publication& publication) -> TaskConfigurationCatalogResult {
		auto& current = publication.snapshot;
		if (current.stopped) return Failure(Status::Stopped, "task catalog is stopped");
		if (generation < current.generation) return Failure(Status::StaleGeneration, "task clear belongs to an older generation");
		if (generation == current.generation && revision <= current.revision) return Failure(Status::StaleRevision, "task clear revision is not newer");
		publication.sourceIdentity.reset();
		current = TaskConfigurationCatalogSnapshot{ generation, revision, std::nullopt, {} };
		return { Status::Cleared, {} };
	});
}

TaskConfigurationCatalogResult CTaskConfigurationCatalog::Stop() noexcept
{
	return m_publication.Write([](Publication& publication) -> TaskConfigurationCatalogResult {
		auto& current = publication.snapshot;
		if (current.stopped) return Failure(Status::Stopped, "task catalog is stopped");
		publication.sourceIdentity.reset();
		current.stopped = true;
		current.sourceUri.reset();
		current.definitions.clear();
		return { Status::Cleared, "task catalog stopped" };
	});
}

TaskConfigurationCatalogSnapshot CTaskConfigurationCatalog::Snapshot() const
{
	return m_publication.Read([](const Publication& publication) { return publication.snapshot; });
}

} // namespace workbench::tasks
