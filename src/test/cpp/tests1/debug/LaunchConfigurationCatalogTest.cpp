/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include <gtest/gtest.h>
#include <memory>

#include "debug/launch/LaunchConfigurationCatalog.h"

namespace {

using debug::launch::CLaunchConfigurationCatalog;
using debug::launch::ELaunchConfigurationCatalogState;
using debug::launch::ELaunchConfigurationCatalogStatus;
using workbench::workspace::EWorkspaceArtifactDocumentKind;
using workbench::workspace::EWorkspaceArtifactDocumentSource;
using workbench::workspace::LaunchDocumentSnapshot;
using workbench::workspace::WorkspaceArtifactDocument;

platform::uri::Uri ParseUri(const wchar_t* text)
{
	auto parsed = platform::uri::Uri::Parse(text);
	EXPECT_TRUE(parsed);
	return std::move(parsed).TakeValue();
}

LaunchDocumentSnapshot FolderSnapshot(const platform::uri::Uri& resource, std::uint64_t generation,
	std::uint64_t revision, const std::string& rawJsonc)
{
	auto parsed = platform::serialization::CJsoncDocument::Parse(rawJsonc);
	EXPECT_TRUE(parsed.Succeeded());
	const auto* root = std::get_if<platform::serialization::JsoncValue::Object>(&parsed.Document()->Value());
	EXPECT_NE(nullptr, root);
	return { std::make_shared<const WorkspaceArtifactDocument>(
		EWorkspaceArtifactDocumentKind::Launch, EWorkspaceArtifactDocumentSource::Folder,
		std::nullopt, resource, generation, revision, rawJsonc, *root, *root) };
}

LaunchDocumentSnapshot WorkspaceSnapshot(const platform::uri::Uri& resource, std::uint64_t generation,
	std::uint64_t revision, const std::string& rawJsonc)
{
	auto parsed = platform::serialization::CJsoncDocument::Parse(rawJsonc);
	EXPECT_TRUE(parsed.Succeeded());
	const auto* root = std::get_if<platform::serialization::JsoncValue::Object>(&parsed.Document()->Value());
	EXPECT_NE(nullptr, root);
	const auto launch = root->find(L"launch");
	EXPECT_NE(root->end(), launch);
	const auto* artifact = std::get_if<platform::serialization::JsoncValue::Object>(&launch->second.Value());
	EXPECT_NE(nullptr, artifact);
	return { std::make_shared<const WorkspaceArtifactDocument>(
		EWorkspaceArtifactDocumentKind::Launch, EWorkspaceArtifactDocumentSource::WorkspaceFile,
		std::nullopt, resource, generation, revision, rawJsonc, *root, *artifact) };
}

std::string Configuration(const char* name, const char* type = "cppdbg", const char* request = "launch")
{
	return std::string(R"json({ "name": ")json") + name + R"json(", "type": ")json" + type
		+ R"json(", "request": ")json" + request + R"json(" })json";
}

TEST(LaunchConfigurationCatalog, BuildsImmutableCatalogsFromFolderAndWorkspaceLaunchDocuments)
{
	CLaunchConfigurationCatalog catalog;
	const auto folder = ParseUri(L"file:///C:/Work/demo/.vscode/launch.json");
	const auto workspace = ParseUri(L"file:///C:/Work/demo.code-workspace");

	EXPECT_EQ(ELaunchConfigurationCatalogStatus::Applied, catalog.Apply(FolderSnapshot(folder, 1, 1,
		R"json({ "configurations": [{ "name": "Folder", "type": "cppdbg", "request": "launch", "program": "a.exe" }], "compounds": [{ "name": "All", "configurations": ["Folder"] }] })json")).Status());
	auto folderCatalog = catalog.Snapshot();
	ASSERT_EQ(ELaunchConfigurationCatalogState::Ready, folderCatalog.State());
	ASSERT_TRUE(folderCatalog.Catalog());
	EXPECT_EQ(folder.ToString(), folderCatalog.Catalog()->Source().ToString());
	ASSERT_EQ(1U, folderCatalog.Catalog()->Configurations().size());
	EXPECT_EQ(L"Folder", folderCatalog.Catalog()->Configurations().front().Name());
	EXPECT_TRUE(folderCatalog.Catalog()->Configurations().front().Raw().contains(L"program"));
	const auto compound = catalog.FindCompound(L"All");
	ASSERT_TRUE(compound);
	EXPECT_EQ(L"All", compound->Name());
	ASSERT_EQ(1U, compound->Configurations().size());
	EXPECT_EQ(L"Folder", compound->Configurations().front());
	EXPECT_TRUE(compound->Raw().contains(L"configurations"));

	EXPECT_EQ(ELaunchConfigurationCatalogStatus::Applied, catalog.Apply(WorkspaceSnapshot(workspace, 2, 1,
		R"json({ "folders": [], "launch": { "configurations": [{ "name": "Workspace", "type": "coreclr", "request": "attach" }], "compounds": [] } })json")).Status());
	const auto workspaceCatalog = catalog.Snapshot();
	ASSERT_TRUE(workspaceCatalog.Catalog());
	EXPECT_EQ(workspace.ToString(), workspaceCatalog.Catalog()->Source().ToString());
	EXPECT_EQ(2U, workspaceCatalog.Catalog()->Generation());
	EXPECT_EQ(L"Workspace", workspaceCatalog.Catalog()->Configurations().front().Name());
	EXPECT_FALSE(catalog.FindConfiguration(L"Folder"));
	// A published source remains a self-contained value for earlier readers.
	ASSERT_EQ(1U, folderCatalog.Catalog()->Compounds().size());
	EXPECT_EQ(L"Folder", folderCatalog.Catalog()->Configurations().front().Name());
	EXPECT_EQ(L"cppdbg", folderCatalog.Catalog()->Configurations().front().Type());
	EXPECT_EQ(L"launch", folderCatalog.Catalog()->Configurations().front().Request());
}

TEST(LaunchConfigurationCatalog, NameLookupPreservesCaseAndNestedAdapterFields)
{
	CLaunchConfigurationCatalog catalog;
	const auto folder = ParseUri(L"file:///C:/Work/demo/.vscode/launch.json");
	const auto snapshot = FolderSnapshot(folder, 1, 1, R"json({
		"configurations": [
			{ "name": "First", "type": "cppdbg", "request": "launch" },
			{ "name": "Second", "type": "cppdbg", "request": "launch", "adapter": [{ "args": [1, 2] }] }
		],
		"compounds": [{ "name": "Both", "configurations": ["Second", "First"] }]
	})json");
	ASSERT_EQ(ELaunchConfigurationCatalogStatus::Applied, catalog.Apply(snapshot).Status());
	EXPECT_FALSE(catalog.FindConfiguration(L"second"));
	EXPECT_FALSE(catalog.FindCompound(L"both"));
	const auto selected = catalog.FindConfiguration(L"Second");
	ASSERT_TRUE(selected);
	EXPECT_TRUE(selected->Raw().contains(L"adapter"));
	const auto compound = catalog.FindCompound(L"Both");
	ASSERT_TRUE(compound);
	ASSERT_EQ(2U, compound->Configurations().size());
	EXPECT_EQ(L"Second", compound->Configurations()[0]);
	EXPECT_EQ(L"First", compound->Configurations()[1]);
}

TEST(LaunchConfigurationCatalog, RejectsDuplicateInvalidAndOversizedEntriesWithoutReplacingLastGoodCatalog)
{
	CLaunchConfigurationCatalog catalog;
	const auto resource = ParseUri(L"file:///C:/Work/demo/.vscode/launch.json");
	ASSERT_TRUE(catalog.Apply(FolderSnapshot(resource, 3, 1,
		R"json({ "configurations": [{ "name": "Good", "type": "cppdbg", "request": "launch" }] })json")).Succeeded());

	EXPECT_EQ(ELaunchConfigurationCatalogStatus::DuplicateName, catalog.Apply(FolderSnapshot(resource, 3, 2,
		R"json({ "configurations": [{ "name": "Same", "type": "cppdbg", "request": "launch" }, { "name": "Same", "type": "coreclr", "request": "attach" }] })json")).Status());
	EXPECT_EQ(ELaunchConfigurationCatalogStatus::InvalidConfiguration, catalog.Apply(FolderSnapshot(resource, 3, 3,
		R"json({ "configurations": [{ "name": "Missing request", "type": "cppdbg" }] })json")).Status());

	std::string oversized = R"json({ "configurations": [)json";
	for (std::size_t index = 0; index <= debug::launch::LaunchConfigurationCatalogLimits::kMaximumConfigurations; ++index) {
		if (index != 0) oversized += ',';
		oversized += Configuration(("Many" + std::to_string(index)).c_str());
	}
	oversized += R"json(] })json";
	EXPECT_EQ(ELaunchConfigurationCatalogStatus::MaximumConfigurationsExceeded,
		catalog.Apply(FolderSnapshot(resource, 3, 4, oversized)).Status());

	const auto retained = catalog.Snapshot();
	ASSERT_TRUE(retained.Catalog());
	EXPECT_EQ(3U, retained.Catalog()->Generation());
	EXPECT_EQ(1U, retained.Catalog()->Revision());
	ASSERT_EQ(1U, retained.Catalog()->Configurations().size());
	EXPECT_EQ(L"Good", retained.Catalog()->Configurations().front().Name());
}

TEST(LaunchConfigurationCatalog, FencesStaleGenerationAndRevision)
{
	CLaunchConfigurationCatalog catalog;
	const auto resource = ParseUri(L"file:///C:/Work/demo/.vscode/launch.json");
	ASSERT_TRUE(catalog.Apply(FolderSnapshot(resource, 7, 2,
		R"json({ "configurations": [{ "name": "Current", "type": "cppdbg", "request": "launch" }] })json")).Succeeded());

	EXPECT_EQ(ELaunchConfigurationCatalogStatus::StaleRevision, catalog.Apply(FolderSnapshot(resource, 7, 2,
		R"json({ "configurations": [{ "name": "Same revision", "type": "cppdbg", "request": "launch" }] })json")).Status());
	EXPECT_EQ(ELaunchConfigurationCatalogStatus::StaleGeneration, catalog.Apply(FolderSnapshot(resource, 6, 99,
		R"json({ "configurations": [{ "name": "Older", "type": "cppdbg", "request": "launch" }] })json")).Status());
	ASSERT_TRUE(catalog.Snapshot().Catalog());
	EXPECT_EQ(L"Current", catalog.Snapshot().Catalog()->Configurations().front().Name());
}

TEST(LaunchConfigurationCatalog, CorruptSemanticUpdateRetainsLastGoodCatalog)
{
	CLaunchConfigurationCatalog catalog;
	const auto resource = ParseUri(L"file:///C:/Work/demo/.vscode/launch.json");
	ASSERT_TRUE(catalog.Apply(FolderSnapshot(resource, 9, 1,
		R"json({ "configurations": [{ "name": "Good", "type": "cppdbg", "request": "launch" }] })json")).Succeeded());

	EXPECT_EQ(ELaunchConfigurationCatalogStatus::UnknownCompoundReference, catalog.Apply(FolderSnapshot(resource, 9, 2,
		R"json({ "configurations": [{ "name": "Good", "type": "cppdbg", "request": "launch" }], "compounds": [{ "name": "Corrupt", "configurations": ["Missing"] }] })json")).Status());
	const auto snapshot = catalog.Snapshot();
	ASSERT_EQ(ELaunchConfigurationCatalogState::Ready, snapshot.State());
	ASSERT_TRUE(snapshot.Catalog());
	EXPECT_EQ(1U, snapshot.Catalog()->Revision());
	EXPECT_FALSE(catalog.FindCompound(L"Corrupt"));
	EXPECT_TRUE(catalog.FindConfiguration(L"Good"));
}

TEST(LaunchConfigurationCatalog, ClearStopAndInvalidInputHaveOnlyExplicitTerminalStates)
{
	CLaunchConfigurationCatalog catalog;
	const auto resource = ParseUri(L"file:///C:/Work/demo/.vscode/launch.json");
	EXPECT_EQ(ELaunchConfigurationCatalogState::Empty, catalog.Snapshot().State());
	const auto missing = catalog.Apply({});
	EXPECT_EQ(ELaunchConfigurationCatalogStatus::InvalidSnapshot, missing.Status());
	EXPECT_FALSE(missing.Diagnostic().empty());
	EXPECT_EQ(ELaunchConfigurationCatalogState::Empty, catalog.Snapshot().State());
	ASSERT_TRUE(catalog.Apply(FolderSnapshot(resource, 11, 1,
		R"json({ "configurations": [{ "name": "Ready", "type": "cppdbg", "request": "launch" }] })json")).Succeeded());
	EXPECT_EQ(ELaunchConfigurationCatalogStatus::Cleared, catalog.Clear(11, 2).Status());
	EXPECT_EQ(ELaunchConfigurationCatalogState::Empty, catalog.Snapshot().State());
	EXPECT_FALSE(catalog.Snapshot().Catalog());
	EXPECT_EQ(ELaunchConfigurationCatalogStatus::StaleRevision, catalog.Apply(FolderSnapshot(resource, 11, 2,
		R"json({ "configurations": [] })json")).Status());
	EXPECT_EQ(ELaunchConfigurationCatalogStatus::StaleGeneration, catalog.Clear(10, 55).Status());
	EXPECT_FALSE(catalog.FindConfiguration(L"Ready"));
	EXPECT_EQ(ELaunchConfigurationCatalogState::Empty, catalog.Snapshot().State());
	EXPECT_EQ(ELaunchConfigurationCatalogStatus::Cleared, catalog.Stop().Status());
	EXPECT_EQ(ELaunchConfigurationCatalogState::Stopped, catalog.Snapshot().State());
	EXPECT_EQ(ELaunchConfigurationCatalogStatus::Stopped, catalog.Clear(11, 3).Status());
	EXPECT_EQ(ELaunchConfigurationCatalogStatus::Stopped, catalog.Apply(FolderSnapshot(resource, 12, 1,
		R"json({ "configurations": [] })json")).Status());
}

} // namespace
