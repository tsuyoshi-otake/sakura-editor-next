/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include <gtest/gtest.h>

#include "workbench/tasks/TaskConfigurationCatalog.h"
#include "workbench/workspace/WorkspaceArtifactDocumentService.h"

namespace {

using workbench::tasks::CTaskConfigurationCatalog;
using workbench::tasks::ETaskConfigurationCatalogStatus;
using workbench::tasks::ETaskExecutionKind;
using workbench::tasks::ETaskUnsupportedCapability;
using workbench::tasks::HasUnsupportedCapability;
using workbench::workspace::CWorkspaceArtifactDocumentService;
using workbench::workspace::EWorkspaceArtifactDocumentKind;
using workbench::workspace::EWorkspaceArtifactDocumentSource;
using workbench::workspace::WorkspaceArtifactDocumentUpdate;

platform::uri::Uri ParseUri(const wchar_t* text)
{
	auto parsed = platform::uri::Uri::Parse(text);
	EXPECT_TRUE(parsed);
	return std::move(parsed).TakeValue();
}

WorkspaceArtifactDocumentUpdate Update(
	EWorkspaceArtifactDocumentSource source,
	const platform::uri::Uri& resource,
	std::uint64_t generation,
	std::uint64_t revision,
	std::string utf8,
	std::optional<platform::uri::Uri> folderUri = std::nullopt)
{
	return { EWorkspaceArtifactDocumentKind::Tasks, source, std::move(folderUri), resource, generation, revision, std::move(utf8) };
}

TEST(TaskConfigurationCatalog, EnumeratesRunnableVscodeTasksWithBoundedMetadata)
{
	CWorkspaceArtifactDocumentService artifacts;
	CTaskConfigurationCatalog catalog;
	const auto folder = ParseUri(L"file:///C:/Work/engine");
	const auto resource = ParseUri(L"file:///C:/Work/engine/.vscode/tasks.json");
	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::Folder, resource, 4, 7, R"json({
  "version": "2.0.0",
  "tasks": [{
    "label": "build",
    "type": "process",
    "command": "ninja",
    "args": ["-C", "out"],
    "options": { "cwd": "${workspaceFolder}" },
    "group": { "kind": "build", "isDefault": true },
    "presentation": { "reveal": "always", "panel": "shared", "focus": false, "clear": true, "close": true }
  }]
})json", folder)).Succeeded());

	EXPECT_EQ(ETaskConfigurationCatalogStatus::Applied, catalog.Apply(artifacts.Tasks(folder)).status);
	const auto snapshot = catalog.Snapshot();
	ASSERT_EQ(1U, snapshot.Definitions().size());
	const auto& task = snapshot.Definitions().front();
	EXPECT_EQ(L"build", task.Label());
	EXPECT_EQ(ETaskExecutionKind::Process, task.ExecutionKind());
	EXPECT_EQ(L"ninja", task.Command());
	ASSERT_EQ(2U, task.Arguments().size());
	EXPECT_EQ(L"-C", task.Arguments()[0]);
	ASSERT_TRUE(task.WorkingDirectory());
	EXPECT_EQ(L"${workspaceFolder}", *task.WorkingDirectory());
	ASSERT_TRUE(task.Group());
	EXPECT_EQ(L"build", task.Group()->Id());
	EXPECT_TRUE(task.Group()->IsDefault());
	ASSERT_TRUE(task.Presentation());
	EXPECT_EQ(L"shared", *task.Presentation()->Panel());
	EXPECT_TRUE(*task.Presentation()->Clear());
	ASSERT_TRUE(task.SourceUri());
	EXPECT_EQ(resource.ToString(), task.SourceUri()->ToString());
	ASSERT_TRUE(task.FolderUri());
	EXPECT_EQ(folder.ToString(), task.FolderUri()->ToString());
	EXPECT_EQ(4U, task.Generation());
	EXPECT_EQ(7U, task.Revision());
	EXPECT_TRUE(task.IsRunnable());
}

TEST(TaskConfigurationCatalog, WindowsLaunchOverridesReplaceArgumentsAndMergeEnvironmentByName)
{
	CWorkspaceArtifactDocumentService artifacts;
	CTaskConfigurationCatalog catalog;
	const auto folder = ParseUri(L"file:///C:/Work/engine");
	const auto resource = ParseUri(L"file:///C:/Work/engine/.vscode/tasks.json");
	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::Folder, resource, 1, 1, R"json({
		"version":"2.0.0",
		"tasks":[{
			"label":"build", "type":"process", "command":"base", "args":["base"],
			"options":{"cwd":"base", "env":{"KEEP":"ok", "CHANGE":"base"}},
			"windows":{"command":"win", "args":["", "win"],
				"options":{"cwd":"win", "env":{"CHANGE":"win", "EMPTY":""}}}
		}]
	})json", folder)).Succeeded());
	ASSERT_TRUE(catalog.Apply(artifacts.Tasks(folder)).Succeeded());
	const auto snapshot = catalog.Snapshot();
	ASSERT_EQ(1U, snapshot.Definitions().size());
	const auto& definition = snapshot.Definitions().front();
	EXPECT_EQ(L"win", definition.Command());
	EXPECT_EQ((std::vector<std::wstring>{ L"", L"win" }), definition.Arguments());
	EXPECT_EQ(L"win", definition.WorkingDirectory().value_or(L""));
	EXPECT_EQ(L"ok", definition.Environment().at(L"KEEP"));
	EXPECT_EQ(L"win", definition.Environment().at(L"CHANGE"));
	EXPECT_EQ(L"", definition.Environment().at(L"EMPTY"));
}

TEST(TaskConfigurationCatalog, LinuxTaskOverridesAndGlobalDefaultsUseTheExecutionTarget)
{
	using workbench::tasks::ETaskExecutionPlatform;
	CWorkspaceArtifactDocumentService artifacts;
	CTaskConfigurationCatalog catalog;
	const auto folder = ParseUri(L"vscode-remote://wsl+Fixture/Work");
	const auto source = ParseUri(L"vscode-remote://wsl+Fixture/Work/.vscode/tasks.json");
	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::Folder, source, 5, 1, R"json({
		"version":"2.0.0",
		"type":"process", "command":"base", "args":["prefix"],
		"problemMatcher":"$gcc",
		"presentation":{"reveal":"silent","focus":true,"panel":"shared"},
		"options":{"cwd":"base","env":{"PATH":"global","KEEP":"yes"}},
		"linux":{"command":"make","args":["-j2"],"options":{"cwd":"source","env":{"Path":"mixed"}}},
		"windows":{"command":"must-not-run"},
		"tasks":[
			{"label":"build","args":["goal"]},
			{"label":"check","command":"custom","args":["actual"],"options":{"env":{"A":"base","a":"keep"}},
			 "presentation":{"clear":true,"panel":"dedicated"},
			 "windows":false, "linux":{"type":"shell","args":[],"options":{"env":{"A":"override"}},"problemMatcher":[],
			   "presentation":{"focus":false,"close":true}}},
			{"label":"extension","type":"custom","linux":{"type":"process","command":"unsafe"}}
		]
	})json", folder)).Succeeded());
	EXPECT_EQ(ETaskConfigurationCatalogStatus::Unsupported, catalog.Apply(artifacts.Tasks(folder)).status);
	ASSERT_TRUE(catalog.Apply(artifacts.Tasks(folder), ETaskExecutionPlatform::Linux).Succeeded());
	const auto snapshot = catalog.Snapshot();
	ASSERT_EQ(3u, snapshot.Definitions().size());
	const auto& build = snapshot.Definitions()[0];
	EXPECT_TRUE(build.IsRunnable());
	EXPECT_EQ(ETaskExecutionKind::Process, build.ExecutionKind());
	EXPECT_EQ(L"make", build.Command());
	EXPECT_EQ((std::vector<std::wstring>{ L"-j2", L"goal" }), build.Arguments());
	EXPECT_EQ(L"source", build.WorkingDirectory().value_or(L""));
	EXPECT_EQ(L"global", build.Environment().at(L"PATH"));
	EXPECT_EQ(L"mixed", build.Environment().at(L"Path"));
	EXPECT_EQ(L"yes", build.Environment().at(L"KEEP"));
	EXPECT_EQ((std::vector<std::wstring>{ L"$gcc" }), build.ProblemMatchers());
	const auto& check = snapshot.Definitions()[1];
	EXPECT_EQ(L"custom", check.Command());
	EXPECT_EQ(ETaskExecutionKind::Shell, check.ExecutionKind());
	EXPECT_TRUE(check.Arguments().empty());
	EXPECT_TRUE(check.ProblemMatchers().empty());
	EXPECT_EQ(2u, check.Environment().size());
	EXPECT_EQ(L"override", check.Environment().at(L"A"));
	EXPECT_EQ(L"keep", check.Environment().at(L"a"));
	ASSERT_TRUE(build.Presentation());
	EXPECT_EQ(L"shared", build.Presentation()->Panel());
	EXPECT_EQ(true, build.Presentation()->Focus());
	EXPECT_FALSE(build.Presentation()->Clear().has_value());
	ASSERT_TRUE(check.Presentation());
	EXPECT_EQ(L"silent", check.Presentation()->Reveal());
	EXPECT_EQ(L"dedicated", check.Presentation()->Panel());
	EXPECT_EQ(true, check.Presentation()->Clear());
	EXPECT_EQ(false, check.Presentation()->Focus());
	EXPECT_EQ(true, check.Presentation()->Close());
	EXPECT_FALSE(snapshot.Definitions()[2].IsRunnable());
}

TEST(TaskConfigurationCatalog, LinuxLaunchCannotUseAnUnsupportedShellOrMalformedTarget)
{
	using workbench::tasks::ETaskExecutionPlatform;
	CWorkspaceArtifactDocumentService artifacts;
	CTaskConfigurationCatalog catalog;
	const auto folder = ParseUri(L"vscode-remote://ssh-remote+Fixture/root");
	const auto source = ParseUri(L"vscode-remote://ssh-remote+Fixture/root/.vscode/tasks.json");
	std::uint64_t revision = 0;
	for (const auto* field : { R"("linux":false)", R"("linux":{"command":false})",
		R"("linux":{"args":[{}]})", R"("linux":{"options":{"env":{"BAD":true}}})",
		R"("linux":{"options":{"shell":{"executable":"other"}}})",
		R"("options":{"profile":"Windows"})", R"("runOptions":{"runOn":"folderOpen"})" }) {
		const auto body = std::string(R"({"tasks":[{"label":"task","command":"fallback",)") + field + "}]}";
		ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::Folder, source, 1, ++revision, body, folder)).Succeeded());
		EXPECT_FALSE(catalog.Apply(artifacts.Tasks(folder), ETaskExecutionPlatform::Linux).Succeeded());
		EXPECT_TRUE(catalog.Snapshot().Definitions().empty());
	}
}

TEST(TaskConfigurationCatalog, RejectsMalformedOverridesWithoutFallingBackToTheBaseCommand)
{
	CWorkspaceArtifactDocumentService artifacts;
	CTaskConfigurationCatalog catalog;
	const auto folder = ParseUri(L"file:///C:/Work/engine");
	const auto resource = ParseUri(L"file:///C:/Work/engine/.vscode/tasks.json");
	std::uint64_t revision = 0;
	for (const auto* invalid : { R"("windows":false)", R"("windows":{"args":42})",
		R"("options":{"env":{"BAD=NAME":"value"}})", R"("windows":{"options":{"env":{"BAD":true}}})" }) {
		const auto json = std::string(R"({"version":"2.0.0","tasks":[{"label":"bad","command":"base",)") + invalid + "}]}";
		ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::Folder, resource, 1, ++revision, json, folder)).Succeeded());
		EXPECT_EQ(ETaskConfigurationCatalogStatus::InvalidSchema, catalog.Apply(artifacts.Tasks(folder)).status);
		EXPECT_TRUE(catalog.Snapshot().Definitions().empty());
	}
}

TEST(TaskConfigurationCatalog, EnumeratesWorkspaceTasksAndAcceptsFolderPrecedenceSelection)
{
	CWorkspaceArtifactDocumentService artifacts;
	CTaskConfigurationCatalog catalog;
	const auto workspace = ParseUri(L"file:///C:/Work/demo.code-workspace");
	const auto engine = ParseUri(L"file:///C:/Work/engine");
	const auto tools = ParseUri(L"file:///C:/Work/tools");
	const auto folderResource = ParseUri(L"file:///C:/Work/engine/.vscode/tasks.json");
	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::WorkspaceFile, workspace, 9, 1, R"json({
  "folders": [{ "path": "engine" }],
  "tasks": { "version": "2.0.0", "tasks": [{ "label": "workspace", "command": "ws" }] }
})json")).Succeeded());
	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::Folder, folderResource, 9, 1,
		R"json({ "version": "2.0.0", "tasks": [{ "label": "folder", "command": "folder" }] })json", engine)).Succeeded());

	EXPECT_EQ(ETaskConfigurationCatalogStatus::Applied, catalog.Apply(artifacts.Tasks(engine)).status);
	ASSERT_EQ(1U, catalog.Snapshot().Definitions().size());
	EXPECT_EQ(L"folder", catalog.Snapshot().Definitions().front().Label());
	EXPECT_EQ(folderResource.ToString(), catalog.Snapshot().SourceUri()->ToString());

	EXPECT_EQ(ETaskConfigurationCatalogStatus::Applied, catalog.Apply(artifacts.Tasks(tools)).status);
	ASSERT_EQ(1U, catalog.Snapshot().Definitions().size());
	EXPECT_EQ(L"workspace", catalog.Snapshot().Definitions().front().Label());
	EXPECT_FALSE(catalog.Snapshot().Definitions().front().FolderUri());
	EXPECT_EQ(workspace.ToString(), catalog.Snapshot().SourceUri()->ToString());
}

TEST(TaskConfigurationCatalog, RejectsDuplicateInvalidAndOversizedEntriesWithoutReplacingLastGoodCatalog)
{
	CWorkspaceArtifactDocumentService artifacts;
	CTaskConfigurationCatalog catalog;
	const auto workspace = ParseUri(L"file:///C:/Work/demo.code-workspace");
	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::WorkspaceFile, workspace, 11, 1,
		R"json({ "tasks": { "version": "2.0.0", "tasks": [{ "label": "good", "command": "ok" }] } })json")).Succeeded());
	ASSERT_TRUE(catalog.Apply(artifacts.Tasks()).Succeeded());

	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::WorkspaceFile, workspace, 11, 2,
		R"json({ "tasks": { "version": "2.0.0", "tasks": [{ "label": "same", "command": "a" }, { "label": "same", "command": "b" }] } })json")).Succeeded());
	EXPECT_EQ(ETaskConfigurationCatalogStatus::DuplicateLabel, catalog.Apply(artifacts.Tasks()).status);
	ASSERT_EQ(1U, catalog.Snapshot().Definitions().size());
	EXPECT_EQ(L"good", catalog.Snapshot().Definitions().front().Label());

	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::WorkspaceFile, workspace, 11, 3,
		R"json({ "tasks": { "version": "2.0.0", "tasks": [{ "label": "bad", "type": "process" }] } })json")).Succeeded());
	EXPECT_EQ(ETaskConfigurationCatalogStatus::InvalidSchema, catalog.Apply(artifacts.Tasks()).status);
	EXPECT_EQ(L"good", catalog.Snapshot().Definitions().front().Label());

	const std::string oversized(257U, 'x');
	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::WorkspaceFile, workspace, 11, 4,
		std::string("{ \"tasks\": { \"version\": \"2.0.0\", \"tasks\": [{ \"label\": \"") + oversized + "\", \"command\": \"x\" }] } }")).Succeeded());
	EXPECT_EQ(ETaskConfigurationCatalogStatus::EntryTooLarge, catalog.Apply(artifacts.Tasks()).status);
	EXPECT_EQ(L"good", catalog.Snapshot().Definitions().front().Label());
}

TEST(TaskConfigurationCatalog, EnumeratesUnsupportedCapabilitiesButNeverMarksThemRunnable)
{
	CWorkspaceArtifactDocumentService artifacts;
	CTaskConfigurationCatalog catalog;
	const auto workspace = ParseUri(L"file:///C:/Work/demo.code-workspace");
	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::WorkspaceFile, workspace, 13, 1, R"json({
  "tasks": { "version": "2.0.0", "tasks": [
    { "label": "extension", "type": "npm", "dependsOn": ["prepare"], "isBackground": true, "problemMatcher": "$eslint-stylish" },
    { "label": "shell-with-problem", "type": "shell", "command": "build", "problemMatcher": [{ "owner": "custom", "pattern": {} }] }
  ] }
})json")).Succeeded());
	ASSERT_TRUE(catalog.Apply(artifacts.Tasks()).Succeeded());
	const auto snapshot = catalog.Snapshot();
	ASSERT_EQ(2U, snapshot.Definitions().size());
	const auto& custom = snapshot.Definitions()[0];
	EXPECT_EQ(L"extension", custom.Label());
	EXPECT_EQ(ETaskExecutionKind::Custom, custom.ExecutionKind());
	EXPECT_FALSE(custom.IsRunnable());
	EXPECT_TRUE(HasUnsupportedCapability(custom.UnsupportedCapabilities(), ETaskUnsupportedCapability::CustomExecution));
	EXPECT_TRUE(HasUnsupportedCapability(custom.UnsupportedCapabilities(), ETaskUnsupportedCapability::Dependencies));
	EXPECT_TRUE(HasUnsupportedCapability(custom.UnsupportedCapabilities(), ETaskUnsupportedCapability::Background));
	EXPECT_TRUE(HasUnsupportedCapability(custom.UnsupportedCapabilities(), ETaskUnsupportedCapability::ProblemMatcher));
	const auto& shell = snapshot.Definitions()[1];
	EXPECT_EQ(L"shell-with-problem", shell.Label());
	EXPECT_FALSE(shell.IsRunnable());
	EXPECT_TRUE(HasUnsupportedCapability(shell.UnsupportedCapabilities(), ETaskUnsupportedCapability::ProblemMatcher));
}

TEST(TaskConfigurationCatalog, SupportedBuiltinProblemMatcherNamesStayRunnable)
{
	CWorkspaceArtifactDocumentService artifacts;
	CTaskConfigurationCatalog catalog;
	const auto workspace = ParseUri(L"file:///C:/Work/demo.code-workspace");
	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::WorkspaceFile, workspace, 15, 1, R"json({
  "tasks": { "version": "2.0.0", "tasks": [
    { "label": "msbuild", "type": "shell", "command": "cl", "problemMatcher": "$msCompile" },
    { "label": "gcc-build", "type": "shell", "command": "make", "problemMatcher": ["$gcc", "$tsc"] },
    { "label": "unknown-matcher", "type": "shell", "command": "lint", "problemMatcher": "$eslint-stylish" },
    { "label": "mixed-matcher", "type": "shell", "command": "mixed", "problemMatcher": ["$gcc", "$eslint-stylish"] }
  ] }
})json")).Succeeded());
	ASSERT_TRUE(catalog.Apply(artifacts.Tasks()).Succeeded());
	const auto snapshot = catalog.Snapshot();
	ASSERT_EQ(4U, snapshot.Definitions().size());
	for (const auto& definition : snapshot.Definitions()) {
		const bool supported = definition.Label() == L"gcc-build" || definition.Label() == L"msbuild";
		EXPECT_EQ(supported, definition.IsRunnable()) << definition.Label();
		EXPECT_EQ(!supported,
			HasUnsupportedCapability(definition.UnsupportedCapabilities(), ETaskUnsupportedCapability::ProblemMatcher))
			<< definition.Label();
	}
	EXPECT_EQ((std::vector<std::wstring> { L"$msCompile" }), snapshot.Definitions()[2].ProblemMatchers());
}

TEST(TaskConfigurationCatalog, FencesStaleRevisionsAndPreservesAcceptedDefinitions)
{
	CWorkspaceArtifactDocumentService artifacts;
	CTaskConfigurationCatalog catalog;
	const auto workspace = ParseUri(L"file:///C:/Work/demo.code-workspace");
	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::WorkspaceFile, workspace, 17, 2,
		R"json({ "tasks": { "version": "2.0.0", "tasks": [{ "label": "new", "command": "new" }] } })json")).Succeeded());
	ASSERT_TRUE(catalog.Apply(artifacts.Tasks()).Succeeded());
	EXPECT_EQ(ETaskConfigurationCatalogStatus::StaleRevision, catalog.Apply(artifacts.Tasks()).status);
	EXPECT_EQ(L"new", catalog.Snapshot().Definitions().front().Label());

	CWorkspaceArtifactDocumentService previous;
	ASSERT_TRUE(previous.Apply(Update(EWorkspaceArtifactDocumentSource::WorkspaceFile, workspace, 16, 99,
		artifacts.Tasks().document->rawJsonc)).Succeeded());
	const auto stale = previous.Tasks();
	ASSERT_TRUE(stale.document);
	EXPECT_EQ(ETaskConfigurationCatalogStatus::StaleGeneration, catalog.Apply(stale).status);
	EXPECT_EQ(17U, catalog.Snapshot().Generation());
}

TEST(TaskConfigurationCatalog, ClearAndStopAreExplicitTerminalStates)
{
	CWorkspaceArtifactDocumentService artifacts;
	CTaskConfigurationCatalog catalog;
	const auto workspace = ParseUri(L"file:///C:/Work/demo.code-workspace");
	ASSERT_TRUE(artifacts.Apply(Update(EWorkspaceArtifactDocumentSource::WorkspaceFile, workspace, 19, 1,
		R"json({ "tasks": { "version": "2.0.0", "tasks": [{ "label": "one", "command": "one" }] } })json")).Succeeded());
	ASSERT_TRUE(catalog.Apply(artifacts.Tasks()).Succeeded());
	const auto accepted = catalog.Snapshot();
	EXPECT_EQ(ETaskConfigurationCatalogStatus::StaleRevision, catalog.Clear(19, 1).status);
	EXPECT_EQ(ETaskConfigurationCatalogStatus::Cleared, catalog.Clear(19, 2).status);
	EXPECT_TRUE(catalog.Snapshot().Definitions().empty());
	EXPECT_FALSE(catalog.Snapshot().SourceUri());
	EXPECT_EQ(19U, catalog.Snapshot().Generation());
	EXPECT_EQ(2U, catalog.Snapshot().Revision());

	EXPECT_TRUE(catalog.Stop().Succeeded());
	EXPECT_TRUE(catalog.Snapshot().Stopped());
	ASSERT_EQ(1U, accepted.Definitions().size());
	EXPECT_EQ(L"one", accepted.Definitions().front().Label());
	EXPECT_EQ(1U, accepted.Revision());
	EXPECT_FALSE(accepted.Stopped());
	EXPECT_EQ(ETaskConfigurationCatalogStatus::Stopped, catalog.Apply(artifacts.Tasks()).status);
	EXPECT_EQ(ETaskConfigurationCatalogStatus::Stopped, catalog.Clear(20, 1).status);
}

} // namespace
