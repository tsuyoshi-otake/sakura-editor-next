/*! @file
 * @brief Pure catalog of accepted workspace task configurations.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "platform/foundation/LockedModel.h"
#include "workbench/workspace/WorkspaceArtifactDocumentService.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace workbench::tasks {

//! The execution target is chosen by the owner of the task source, never
//! inferred from the machine on which the catalog parser happens to run.
enum class ETaskExecutionPlatform : std::uint8_t {
	Windows,
	Linux,
};

//! The catalog can describe custom tasks but does not supply an execution bridge for them.
enum class ETaskExecutionKind : std::uint8_t {
	Shell,
	Process,
	Custom,
};

//! Bit flags explain why a displayed task must not be offered as runnable yet.
enum class ETaskUnsupportedCapability : std::uint8_t {
	None = 0,
	CustomExecution = 1 << 0,
	Dependencies = 1 << 1,
	Background = 1 << 2,
	ProblemMatcher = 1 << 3,
};

[[nodiscard]] constexpr ETaskUnsupportedCapability operator|(ETaskUnsupportedCapability left, ETaskUnsupportedCapability right) noexcept
{
	return static_cast<ETaskUnsupportedCapability>(static_cast<std::uint8_t>(left) | static_cast<std::uint8_t>(right));
}

[[nodiscard]] constexpr bool HasUnsupportedCapability(ETaskUnsupportedCapability value, ETaskUnsupportedCapability capability) noexcept
{
	return (static_cast<std::uint8_t>(value) & static_cast<std::uint8_t>(capability)) != 0;
}

class TaskGroupMetadata final {
public:
	TaskGroupMetadata(std::wstring name, bool isDefault) : m_id(std::move(name)), m_isDefault(isDefault) {}

	[[nodiscard]] const std::wstring& Id() const noexcept { return m_id; }
	[[nodiscard]] bool IsDefault() const noexcept { return m_isDefault; }

	[[nodiscard]]
	friend bool operator==(const TaskGroupMetadata&, const TaskGroupMetadata&) = default;

private:
	std::wstring m_id;
	bool m_isDefault;
};

//! Declarative policy. The workbench applies reveal, focus and close to the task's terminal tab.
class TaskPresentationMetadata final {
public:
	TaskPresentationMetadata() = default;
	TaskPresentationMetadata(std::optional<std::wstring> reveal, std::optional<std::wstring> panel,
		std::optional<bool> focus, std::optional<bool> clear, std::optional<bool> close)
		: m_reveal(std::move(reveal)), m_panel(std::move(panel)), m_focus(focus), m_clear(clear), m_close(close) {}

	[[nodiscard]] const std::optional<std::wstring>& Reveal() const noexcept { return m_reveal; }
	[[nodiscard]] const std::optional<std::wstring>& Panel() const noexcept { return m_panel; }
	[[nodiscard]] std::optional<bool> Focus() const noexcept { return m_focus; }
	[[nodiscard]] std::optional<bool> Clear() const noexcept { return m_clear; }
	[[nodiscard]] std::optional<bool> Close() const noexcept { return m_close; }

	[[nodiscard]]
	friend bool operator==(const TaskPresentationMetadata&, const TaskPresentationMetadata&) = default;

private:
	std::optional<std::wstring> m_reveal;
	std::optional<std::wstring> m_panel;
	std::optional<bool> m_focus;
	std::optional<bool> m_clear;
	std::optional<bool> m_close;
};

//! An immutable value copied from one accepted WorkspaceArtifactDocument.
struct TaskConfigurationDefinition final {
	class Builder;
	using EnvironmentMap = std::map<std::wstring, std::wstring, std::less<>>;

	[[nodiscard]] const std::wstring& Label() const noexcept { return label; }
	[[nodiscard]] ETaskExecutionKind ExecutionKind() const noexcept { return executionKind; }
	[[nodiscard]] const std::optional<std::wstring>& CustomType() const noexcept { return customType; }
	[[nodiscard]] const std::wstring& Command() const noexcept { return command; }
	[[nodiscard]] const std::vector<std::wstring>& Arguments() const noexcept { return arguments; }
	[[nodiscard]] const std::optional<std::wstring>& WorkingDirectory() const noexcept { return workingDirectory; }
	[[nodiscard]] const EnvironmentMap& Environment() const noexcept { return environment; }
	[[nodiscard]] const std::optional<TaskGroupMetadata>& Group() const noexcept { return group; }
	[[nodiscard]] const std::optional<TaskPresentationMetadata>& Presentation() const noexcept { return presentation; }
	[[nodiscard]] const std::vector<std::wstring>& Dependencies() const noexcept { return dependencies; }
	[[nodiscard]] const std::optional<std::wstring>& DependencyOrder() const noexcept { return dependencyOrder; }
	[[nodiscard]] bool IsBackground() const noexcept { return isBackground; }
	[[nodiscard]] const std::vector<std::wstring>& ProblemMatchers() const noexcept { return problemMatchers; }
	[[nodiscard]] ETaskUnsupportedCapability UnsupportedCapabilities() const noexcept { return unsupportedCapabilities; }
	[[nodiscard]] const std::optional<platform::uri::Uri>& SourceUri() const noexcept { return sourceUri; }
	[[nodiscard]] const std::optional<platform::uri::Uri>& FolderUri() const noexcept { return folderUri; }
	[[nodiscard]] std::uint64_t Generation() const noexcept { return generation; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return revision; }

	[[nodiscard]] bool IsRunnable() const noexcept
	{
		return (executionKind == ETaskExecutionKind::Shell || executionKind == ETaskExecutionKind::Process)
			&& !command.empty() && unsupportedCapabilities == ETaskUnsupportedCapability::None;
	}

private:
	friend class CTaskConfigurationCatalog;
	class Parser;
	TaskConfigurationDefinition() = default;

	std::wstring label;
	ETaskExecutionKind executionKind = ETaskExecutionKind::Shell;
	//! The configured task type for Custom tasks; empty for Shell and Process.
	std::optional<std::wstring> customType;
	std::wstring command;
	std::vector<std::wstring> arguments;
	std::optional<std::wstring> workingDirectory;
	EnvironmentMap environment;
	std::optional<TaskGroupMetadata> group;
	std::optional<TaskPresentationMetadata> presentation;
	std::vector<std::wstring> dependencies;
	std::optional<std::wstring> dependencyOrder;
	bool isBackground = false;
	std::vector<std::wstring> problemMatchers;
	ETaskUnsupportedCapability unsupportedCapabilities = ETaskUnsupportedCapability::None;
	//! Always populated for an accepted definition; optional only to keep this value type default-constructible while parsing.
	std::optional<platform::uri::Uri> sourceUri;
	//! Explicit owning folder, absent for workspace-file tasks.
	std::optional<platform::uri::Uri> folderUri{};
	std::uint64_t generation = 0;
	std::uint64_t revision = 0;
};

//! Keep intermediate overrides in a draft. Publishing transfers the whole
//! invocation and its source fence. This is not an admission check: the
//! catalog validates parsed values and the execution service validates a run.
class TaskConfigurationDefinition::Builder final {
public:
	explicit Builder(std::wstring name = {}) { m_value.label = std::move(name); }
	explicit Builder(TaskConfigurationDefinition base) : m_value(std::move(base)) {}

	void BindSource(std::optional<platform::uri::Uri> source, std::optional<platform::uri::Uri> folder = {},
		std::uint64_t sourceGeneration = 0, std::uint64_t sourceRevision = 0)
	{
		m_value.sourceUri = std::move(source);
		m_value.folderUri = std::move(folder);
		m_value.generation = sourceGeneration;
		m_value.revision = sourceRevision;
	}

	void Command(ETaskExecutionKind kind, std::wstring executable, std::vector<std::wstring> tokens = {})
	{
		m_value.executionKind = kind;
		m_value.command = std::move(executable);
		m_value.arguments = std::move(tokens);
	}

	void Options(std::optional<std::wstring> directory, EnvironmentMap overrides = {})
	{
		m_value.workingDirectory = std::move(directory);
		m_value.environment = std::move(overrides);
	}

	void Matchers(std::vector<std::wstring> names) { m_value.problemMatchers = std::move(names); }

	void MarkBackground() noexcept
	{
		m_value.isBackground = true;
		m_value.unsupportedCapabilities = m_value.unsupportedCapabilities | ETaskUnsupportedCapability::Background;
	}

	[[nodiscard]] TaskConfigurationDefinition Build() && { return std::move(m_value); }

private:
	friend class Parser;
	TaskConfigurationDefinition m_value;
};

enum class ETaskConfigurationCatalogStatus : std::uint8_t {
	Applied,
	Cleared,
	StaleGeneration,
	StaleRevision,
	Stopped,
	InvalidSnapshot,
	InvalidArtifact,
	InvalidSchema,
	DuplicateLabel,
	MaximumTasksExceeded,
	EntryTooLarge,
	Unsupported,
};

struct TaskConfigurationCatalogResult final {
	const ETaskConfigurationCatalogStatus status = ETaskConfigurationCatalogStatus::InvalidSnapshot;
	const std::string diagnostic;

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return status == ETaskConfigurationCatalogStatus::Applied || status == ETaskConfigurationCatalogStatus::Cleared;
	}
};

//! A copied value snapshot. Definitions are label-sorted for stable enumeration.
class TaskConfigurationCatalogSnapshot final {
public:
	TaskConfigurationCatalogSnapshot() = default;
	[[nodiscard]] std::uint64_t Generation() const noexcept { return generation; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return revision; }
	[[nodiscard]] bool Stopped() const noexcept { return stopped; }
	[[nodiscard]] const std::optional<platform::uri::Uri>& SourceUri() const noexcept { return sourceUri; }
	[[nodiscard]] const std::vector<TaskConfigurationDefinition>& Definitions() const & noexcept { return definitions; }
	//! The picker can consume an owned snapshot without copying command payloads a second time.
	[[nodiscard]] std::vector<TaskConfigurationDefinition> Definitions() && noexcept { return std::move(definitions); }

private:
	friend class CTaskConfigurationCatalog;

	TaskConfigurationCatalogSnapshot(std::uint64_t epoch, std::uint64_t version,
		std::optional<platform::uri::Uri> source, std::vector<TaskConfigurationDefinition> tasks)
		: generation(epoch), revision(version), sourceUri(std::move(source)), definitions(std::move(tasks)) {}

	std::uint64_t generation = 0;
	std::uint64_t revision = 0;
	bool stopped = false;
	std::optional<platform::uri::Uri> sourceUri;
	std::vector<TaskConfigurationDefinition> definitions;
};

//! Thread-safe, pure task configuration catalog. It parses no files and starts no tasks.
class CTaskConfigurationCatalog final {
public:
	[[nodiscard]] TaskConfigurationCatalogResult Apply(const workspace::TasksDocumentSnapshot& snapshot,
		const ETaskExecutionPlatform platform = ETaskExecutionPlatform::Windows);
	//! A known-absent selected task source clears the catalog with the caller's source fence.
	[[nodiscard]] TaskConfigurationCatalogResult Clear(std::uint64_t generation, std::uint64_t revision) noexcept;
	[[nodiscard]] TaskConfigurationCatalogResult Stop() noexcept;
	[[nodiscard]] TaskConfigurationCatalogSnapshot Snapshot() const;

private:
	// A selected source and its definitions form one publication. A rejected
	// parse or a failed copy cannot advance either of its freshness fences.
	class Publication final {
		friend class CTaskConfigurationCatalog;
		std::optional<std::wstring> sourceIdentity;
		TaskConfigurationCatalogSnapshot snapshot;
	};
	platform::foundation::LockedModel<Publication> m_publication;
};

} // namespace workbench::tasks
