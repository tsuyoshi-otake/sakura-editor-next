/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "Funccode_enum.h"

#include "workbench/commands/ApiCommandArguments.h"
#include "workbench/commands/ExplorerCommandIds.h"
#include "workbench/commands/WorkbenchCommandRegistry.h"
#include "workbench/editor/WorkbenchCommandPaletteModel.h"
#include "Funccode_enum.h"
#include "sakura_rc.h"

#include "workbench/layout/WorkbenchIds.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace {

using workbench::commands::EWorkbenchCommandExecutionStatus;
using workbench::commands::EWorkbenchCommandExecutorTarget;
using workbench::commands::EWorkbenchCommandRegistrationStatus;
using workbench::commands::EWorkbenchCommandSurface;
using workbench::commands::EWorkbenchContextMutationStatus;
using workbench::commands::WorkbenchCommandDescriptor;
using workbench::commands::WorkbenchCommandExecutionResult;
using workbench::commands::WorkbenchCommandOwner;
using workbench::commands::WorkbenchCommandRegistry;
using workbench::commands::WorkbenchContextKeyService;
using workbench::commands::WorkbenchContextKeySnapshot;
using workbench::commands::WorkbenchContextValue;
using workbench::commands::WorkbenchWhenClauseEvaluator;
using workbench::layout::EWorkbenchPartPosition;
using workbench::layout::WorkbenchLayoutStateSnapshot;

TEST(WorkbenchCommandRegistryLocalization, ExtensionsUsesTheLocalizedCommandTitle)
{
	EXPECT_EQ(STR_WORKBENCH_COMMAND_EXTENSIONS,
		workbench::commands::ResolveBuiltinWorkbenchCommandTitleResourceId("workbench.view.extensions"));
}

const WorkbenchCommandOwner kContributorGenerationOne{ "sakura.test.contributor", 1 };
const WorkbenchCommandOwner kContributorGenerationTwo{ "sakura.test.contributor", 2 };

WorkbenchCommandDescriptor SampleDescriptor(std::string id = "sakura.test.contributor.run",
	std::string slot = "sakura.test.contributor.run.palette")
{
	return {
		std::move(id),
		"Contributor Run",
		kContributorGenerationOne,
		"workbenchReady",
		"contributor.enabled",
		EWorkbenchCommandExecutorTarget::Editor,
		{ { EWorkbenchCommandSurface::CommandPalette, std::move(slot), std::nullopt } },
	};
}

WorkbenchCommandDescriptor NativePaletteDescriptor()
{
	return {
		"sakura.test.nativePaletteCommand",
		"Native Palette Command",
		{ "sakura.test", 1 },
		"workbenchReady",
		"workbenchReady",
		EWorkbenchCommandExecutorTarget::Editor,
		{ { EWorkbenchCommandSurface::CommandPalette, "sakura.test.nativePaletteCommand.palette", std::nullopt } },
	};
}

WorkbenchContextKeySnapshot EnabledContext()
{
	return { .values = {
		{ "workbenchReady", true },
		{ "contributor.enabled", true },
		{ "resource.langId", std::string("cpp") },
	} };
}

WorkbenchContextKeySnapshot WithContextValues(const WorkbenchContextKeySnapshot& base,
	workbench::commands::WorkbenchContextKeyMap changes)
{
	auto values = base.values;
	for (auto& [key, value] : changes) values.insert_or_assign(key, std::move(value));
	return { .revision = base.revision, .values = std::move(values) };
}

WorkbenchContextKeySnapshot EnabledFileCommandContext(std::string workbenchState = "folder")
{
	return WithContextValues(EnabledContext(), {
		{ "editorHasActiveEditor", true },
		{ "editorIsDirty", true },
		{ "workbenchState", std::move(workbenchState) },
		{ "workspaceFolderCount", std::int64_t{ 1 } },
		{ "workbench.recentlyOpenedAvailable", true },
	});
}

} // namespace

TEST(WorkbenchContextKeyService, ProjectsLayoutKeysAsOneCoreSnapshot)
{
	WorkbenchLayoutStateSnapshot layout;
	layout.EditParts() = { { std::string(workbench::layout::ids::part::Sidebar), true, EWorkbenchPartPosition::Left, 300 } };
	layout.Selections().Select(workbench::layout::EWorkbenchViewContainerLocation::SideBar,
		std::string(workbench::layout::ids::viewContainer::Explorer));
	layout.EditContainers() = { { std::string(workbench::layout::ids::viewContainer::Explorer),
		workbench::layout::EWorkbenchViewContainerLocation::SideBar, 0, true,
		std::string(workbench::layout::ids::view::Explorer) } };

	WorkbenchContextKeyService service;
	const auto result = service.SetCoreProjection(layout);
	const auto snapshot = service.Snapshot();

	EXPECT_EQ(EWorkbenchContextMutationStatus::Succeeded, result.status);
	EXPECT_EQ(result.revision, snapshot.revision);
	EXPECT_EQ(WorkbenchContextValue(true), snapshot.values.at("workbenchReady"));
	EXPECT_EQ(WorkbenchContextValue(true), snapshot.values.at("workbench.sidebarVisible"));
	EXPECT_EQ(WorkbenchContextValue(std::string(workbench::layout::ids::view::Explorer)), snapshot.values.at("workbench.activeView"));
	EXPECT_EQ(WorkbenchContextValue(true), snapshot.values.at("workbench.explorerActive"));
}

TEST(WorkbenchContextKeyService, RepeatedProjectionKeepsTheRevisionAndPastReadsRemainStable)
{
	static_assert(!std::is_copy_assignable_v<WorkbenchContextKeySnapshot>);
	WorkbenchContextKeyService service;
	const auto initial = service.Snapshot();
	EXPECT_EQ(0U, initial.revision);
	EXPECT_TRUE(initial.values.empty());
	const auto first = service.SetCoreProjection({}, {}, { .editor = { .remoteName = "wsl" } });
	ASSERT_TRUE(first.Succeeded());
	const auto remote = service.Snapshot();
	const auto unchanged = service.SetCoreProjection({}, {}, { .editor = { .remoteName = "wsl" } });
	EXPECT_EQ(EWorkbenchContextMutationStatus::NotApplicable, unchanged.status);
	EXPECT_EQ(first.revision, unchanged.revision);
	const auto changed = service.SetCoreProjection({}, {}, {});
	ASSERT_TRUE(changed.Succeeded());
	const auto local = service.Snapshot();
	EXPECT_EQ(first.revision + 1, changed.revision);
	EXPECT_EQ(changed.revision, local.revision);
	EXPECT_EQ(WorkbenchContextValue(std::string()), local.values.at("remoteName"));
	EXPECT_EQ(first.revision, remote.revision);
	EXPECT_EQ(WorkbenchContextValue(std::string("wsl")), remote.values.at("remoteName"));
}

TEST(WorkbenchContextKeyService, OmittingSourcesReplacesAllOfTheirKeysInOneRevision)
{
	WorkbenchContextKeyService service;
	const auto projected = service.SetCoreProjection({}, {}, {
		.editor = { .hasActiveEditor = true, .debugState = "running", .remoteName = "ssh-remote" },
		.recentlyOpenedAvailable = true,
		.scm = { .gitOpenRepositoryCount = 2 },
		.update = { .updateState = "ready" },
	});
	ASSERT_TRUE(projected.Succeeded());
	const auto before = service.Snapshot();
	const auto cleared = service.SetCoreProjection({});
	ASSERT_TRUE(cleared.Succeeded());
	EXPECT_EQ(projected.revision + 1, cleared.revision);
	const auto after = service.Snapshot();
	EXPECT_EQ(WorkbenchContextValue(true), before.values.at("workbench.recentlyOpenedAvailable"));
	EXPECT_EQ(WorkbenchContextValue(std::int64_t{2}), before.values.at("gitOpenRepositoryCount"));
	EXPECT_EQ(WorkbenchContextValue(std::string("ready")), before.values.at("updateState"));
	EXPECT_EQ(WorkbenchContextValue(std::string("ssh-remote")), before.values.at("remoteName"));
	EXPECT_EQ(WorkbenchContextValue(false), after.values.at("workbench.recentlyOpenedAvailable"));
	EXPECT_EQ(WorkbenchContextValue(std::int64_t{0}), after.values.at("gitOpenRepositoryCount"));
	EXPECT_EQ(WorkbenchContextValue(std::string("uninitialized")), after.values.at("updateState"));
	EXPECT_EQ(WorkbenchContextValue(std::string()), after.values.at("remoteName"));
	EXPECT_EQ(WorkbenchContextValue(false), after.values.at("inDebugMode"));
	const auto same = service.SetCoreProjection({}, {}, { .update = { .updateState = "" } });
	EXPECT_EQ(EWorkbenchContextMutationStatus::NotApplicable, same.status);
	EXPECT_EQ(cleared.revision, same.revision);
}

TEST(WorkbenchContextKeyService, RecognizesReservedCoreNamespace)
{
	EXPECT_TRUE(WorkbenchContextKeyService::IsReservedCoreKey("workbenchState"));
	EXPECT_TRUE(WorkbenchContextKeyService::IsReservedCoreKey("workspaceFolderCount"));
	EXPECT_TRUE(WorkbenchContextKeyService::IsReservedCoreKey("editorHasActiveEditor"));
	EXPECT_TRUE(WorkbenchContextKeyService::IsReservedCoreKey("editorIsDirty"));
	EXPECT_TRUE(WorkbenchContextKeyService::IsReservedCoreKey("activeEditorCanRevert"));
}

TEST(WorkbenchWhenClauseEvaluator, SupportsBoundedBooleanComparisonAndRegexSubsetFailClosed)
{
	const auto context = EnabledContext();
	EXPECT_TRUE(WorkbenchWhenClauseEvaluator::Evaluate(
		"workbenchReady && (contributor.enabled || resource.langId == 'text')", context));
	EXPECT_TRUE(WorkbenchWhenClauseEvaluator::Evaluate("resource.langId =~ '^c..$'", context));
	EXPECT_TRUE(WorkbenchWhenClauseEvaluator::Evaluate("!missing && resource.langId != 'text'", context));
	EXPECT_FALSE(WorkbenchWhenClauseEvaluator::Evaluate("resource.langId =~ '['", context));
	EXPECT_FALSE(WorkbenchWhenClauseEvaluator::Evaluate("!(resource.langId =~ '[')", context));
	EXPECT_FALSE(WorkbenchWhenClauseEvaluator::Evaluate("true || resource.langId =~ '['", context));
	EXPECT_TRUE(WorkbenchWhenClauseEvaluator::Evaluate("!(resource.langId =~ '^x')", context));
	const auto overlong = WithContextValues(context, {
		{ "resource.langId", std::string(workbench::commands::kMaxWorkbenchContextValueLength + 1, 'x') },
	});
	EXPECT_FALSE(WorkbenchWhenClauseEvaluator::Evaluate("true || resource.langId", overlong));
	EXPECT_FALSE(WorkbenchWhenClauseEvaluator::Evaluate("workbenchReady &&", context));
}

TEST(WorkbenchWhenClauseEvaluator, ComparesIntegerContextKeysWithoutChangingBooleanOrStringSemantics)
{
	const auto context = WithContextValues(EnabledContext(), { { "workspaceFolderCount", std::int64_t{ 2 } } });

	EXPECT_TRUE(WorkbenchWhenClauseEvaluator::Evaluate("workspaceFolderCount == 2", context));
	EXPECT_TRUE(WorkbenchWhenClauseEvaluator::Evaluate("workspaceFolderCount != 1", context));
	EXPECT_TRUE(WorkbenchWhenClauseEvaluator::Evaluate("workspaceFolderCount > 1 && workspaceFolderCount <= 2", context));
	EXPECT_TRUE(WorkbenchWhenClauseEvaluator::Evaluate("workspaceFolderCount >= 2 && workspaceFolderCount < 3", context));
	EXPECT_TRUE(WorkbenchWhenClauseEvaluator::Evaluate("workspaceFolderCount > -1", context));
	EXPECT_FALSE(WorkbenchWhenClauseEvaluator::Evaluate("workspaceFolderCount == '2'", context));
	EXPECT_FALSE(WorkbenchWhenClauseEvaluator::Evaluate("workspaceFolderCount < '3'", context));
	EXPECT_TRUE(WorkbenchWhenClauseEvaluator::Evaluate("contributor.enabled && resource.langId == 'cpp'", context));
}

TEST(WorkbenchCommandRegistry, BuiltinsResolveEverySurfaceToTheSameStableCommandId)
{
	WorkbenchCommandRegistry registry;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands().status);
	const auto colorTheme = registry.Find("workbench.action.selectTheme");
	ASSERT_TRUE(colorTheme.has_value());
	EXPECT_EQ("Preferences: Color Theme", colorTheme->title);
	EXPECT_EQ("workbench.action.selectTheme.palette",
		colorTheme->surfaceBindings.front().slotId);
	EXPECT_FALSE(registry.Find("workbench.action.selectColorTheme").has_value());
	const auto openFolder = registry.Find("workbench.action.files.openFolder");
	ASSERT_TRUE(openFolder.has_value());
	EXPECT_EQ("Open Folder...", openFolder->title);
	EXPECT_EQ(EWorkbenchCommandExecutorTarget::Editor, openFolder->executorTarget);
	const std::array<std::pair<EWorkbenchCommandSurface, std::string_view>, 3> openFolderBindings = {
		std::pair{ EWorkbenchCommandSurface::CommandPalette, "workbench.action.files.openFolder.palette" },
		std::pair{ EWorkbenchCommandSurface::Menu, "workbench.action.files.openFolder.menu" },
		std::pair{ EWorkbenchCommandSurface::Keybinding, "workbench.action.files.openFolder.key" },
	};
	for (const auto& [surface, slot] : openFolderBindings) {
		const auto resolved = registry.ResolveSurface(surface, slot);
		ASSERT_TRUE(resolved.has_value());
		EXPECT_EQ("workbench.action.files.openFolder", resolved->commandId);
		if (surface == EWorkbenchCommandSurface::Menu || surface == EWorkbenchCommandSurface::Keybinding) {
			ASSERT_TRUE(resolved->binding.legacyFunctionCode.has_value());
			EXPECT_EQ(30997, *resolved->binding.legacyFunctionCode);
		} else {
			EXPECT_FALSE(resolved->binding.legacyFunctionCode.has_value());
		}
	}
	EXPECT_TRUE(registry.Find("notifications.showList").has_value());
	EXPECT_TRUE(registry.Find("notifications.hideList").has_value());
	EXPECT_TRUE(registry.Find("workbench.action.toggleStatusbarVisibility").has_value());

	const std::array<std::pair<EWorkbenchCommandSurface, std::string_view>, 4> toggleBindings = {
		std::pair{ EWorkbenchCommandSurface::CommandPalette, "workbench.action.toggleSidebarVisibility.palette" },
		std::pair{ EWorkbenchCommandSurface::Menu, "workbench.action.toggleSidebarVisibility.menu" },
		std::pair{ EWorkbenchCommandSurface::ActivityBar, "workbench.action.toggleSidebarVisibility.activity" },
		std::pair{ EWorkbenchCommandSurface::Keybinding, "workbench.action.toggleSidebarVisibility.key" },
	};
	for (const auto& [surface, slot] : toggleBindings) {
		const auto resolved = registry.ResolveSurface(surface, slot);
		ASSERT_TRUE(resolved.has_value());
		EXPECT_EQ("workbench.action.toggleSidebarVisibility", resolved->commandId);
		if (surface == EWorkbenchCommandSurface::Menu || surface == EWorkbenchCommandSurface::Keybinding) {
			ASSERT_TRUE(resolved->binding.legacyFunctionCode.has_value());
			EXPECT_EQ(30991, *resolved->binding.legacyFunctionCode);
		} else {
			EXPECT_FALSE(resolved->binding.legacyFunctionCode.has_value());
		}
	}

	const std::array<std::pair<EWorkbenchCommandSurface, std::string_view>, 2> explorerBindings = {
		std::pair{ EWorkbenchCommandSurface::CommandPalette, "workbench.view.explorer.palette" },
		std::pair{ EWorkbenchCommandSurface::ActivityBar, "workbench.view.explorer.activity" },
	};
	for (const auto& [surface, slot] : explorerBindings) {
		const auto resolved = registry.ResolveSurface(surface, slot);
		ASSERT_TRUE(resolved.has_value());
		EXPECT_EQ("workbench.view.explorer", resolved->commandId);
		EXPECT_FALSE(resolved->binding.legacyFunctionCode.has_value());
	}
	const std::array<std::pair<EWorkbenchCommandSurface, std::string_view>, 3> extensionsBindings = {
		std::pair{ EWorkbenchCommandSurface::CommandPalette, "workbench.view.extensions.palette" },
		std::pair{ EWorkbenchCommandSurface::ActivityBar, "workbench.view.extensions.activity" },
		std::pair{ EWorkbenchCommandSurface::Keybinding, "workbench.view.extensions.key" },
	};
	for (const auto& [surface, slot] : extensionsBindings) {
		const auto resolved = registry.ResolveSurface(surface, slot);
		ASSERT_TRUE(resolved.has_value());
		EXPECT_EQ("workbench.view.extensions", resolved->commandId);
		EXPECT_FALSE(resolved->binding.legacyFunctionCode.has_value());
	}
	EXPECT_EQ(EWorkbenchCommandRegistrationStatus::Conflict, registry.RegisterBuiltinCommands().status);
}

TEST(WorkbenchCommandRegistry, ActivityBarLocationCommandsUseExactIdsPaletteSlotsAndBoundExecutors)
{
	WorkbenchCommandRegistry registry;
	std::array<int, 3> calls{};
	const auto executor = [&calls](std::size_t index) {
		return [&calls, index] {
			++calls[index];
			return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} };
		};
	};

	const workbench::commands::WorkbenchBuiltinCommandExecutors executors{
		.activityBarLocationDefault = executor(0),
		.activityBarLocationTop = executor(1),
		.activityBarLocationBottom = executor(2),
	};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded,
		registry.RegisterBuiltinCommands(executors).status);

	const std::array<std::pair<std::string_view, std::string_view>, 3> expected = {{
		{ "workbench.action.activityBarLocation.default", "Move Activity Bar to Side" },
		{ "workbench.action.activityBarLocation.top", "Move Activity Bar to Top" },
		{ "workbench.action.activityBarLocation.bottom", "Move Activity Bar to Bottom" },
	}};
	const auto context = EnabledContext();
	for (std::size_t index = 0; index < expected.size(); ++index) {
		const auto [commandId, title] = expected[index];
		const auto descriptor = registry.Find(commandId);
		ASSERT_TRUE(descriptor.has_value()) << commandId;
		EXPECT_EQ(title, descriptor->title);
		EXPECT_EQ(EWorkbenchCommandExecutorTarget::Layout, descriptor->executorTarget);
		EXPECT_EQ("workbenchReady", descriptor->whenClause);
		EXPECT_EQ("workbenchReady", descriptor->enablementClause);

		const auto palette = registry.ResolveSurface(EWorkbenchCommandSurface::CommandPalette,
			std::string(commandId) + ".palette");
		ASSERT_TRUE(palette.has_value()) << commandId;
		EXPECT_EQ(commandId, palette->commandId);
		EXPECT_FALSE(palette->binding.legacyFunctionCode.has_value());
		EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
			registry.Execute(commandId, context).status);
	}

	const std::array<int, 3> expectedCalls{ 1, 1, 1 };
	EXPECT_EQ(expectedCalls, calls);
	EXPECT_FALSE(registry.Find("workbench.action.activityBarLocation.hide").has_value());
}

TEST(WorkbenchCommandRegistry, FileCommandsRegisterStableIdsAliasesSurfacesAndOnlyTheirBoundExecutors)
{
	class ExpectedCommand final {
	public:
		constexpr ExpectedCommand(std::string_view id, std::int32_t legacyFunctionCode) noexcept
			: m_id(id), m_legacyFunctionCode(legacyFunctionCode) {}

		[[nodiscard]] constexpr std::string_view Id() const noexcept { return m_id; }
		[[nodiscard]] constexpr std::int32_t LegacyFunctionCode() const noexcept { return m_legacyFunctionCode; }

	private:
		std::string_view m_id;
		std::int32_t m_legacyFunctionCode;
	};
	const std::array<ExpectedCommand, 16> expected = {{
		{ "workbench.action.files.newUntitledFile", 30101 },
		{ "workbench.action.newWindow", 30110 },
		{ "workbench.action.files.openFile", 30102 },
		{ "workbench.action.files.openFolder", 30997 },
		{ "workbench.action.openWorkspace", 31002 },
		{ "workbench.action.openRecent", 29007 },
		{ "workbench.action.addRootFolder", 31003 },
		{ "workbench.action.saveWorkspaceAs", 31004 },
		{ "workbench.action.duplicateWorkspaceInNewWindow", 31005 },
		{ "workbench.action.files.save", 30103 },
		{ "workbench.action.files.saveAs", 30104 },
		{ "workbench.action.files.saveAll", 30120 },
		{ "workbench.action.closeActiveEditor", 31007 },
		{ "workbench.action.closeFolder", 31006 },
		{ "workbench.action.closeWindow", 31320 },
		{ "workbench.action.quit", 30195 },
	}};

	std::map<std::string, int, std::less<>> calls;
	const auto executor = [&calls](std::string_view id) {
		return [&calls, id = std::string(id)] {
			++calls[id];
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		};
	};
	const workbench::commands::WorkbenchBuiltinCommandExecutors executors{
		.openFolder = executor(expected[3].Id()),
		.newUntitledFile = executor(expected[0].Id()),
		.newWindow = executor(expected[1].Id()),
		.openFile = executor(expected[2].Id()),
		.openWorkspace = executor(expected[4].Id()),
		.openRecent = executor(expected[5].Id()),
		.addRootFolder = executor(expected[6].Id()),
		.saveWorkspaceAs = executor(expected[7].Id()),
		.duplicateWorkspaceInNewWindow = executor(expected[8].Id()),
		.save = executor(expected[9].Id()),
		.saveAs = executor(expected[10].Id()),
		.saveAll = executor(expected[11].Id()),
		.closeActiveEditor = executor(expected[12].Id()),
		.closeFolder = executor(expected[13].Id()),
		.closeWindow = executor(expected[14].Id()),
		.quit = executor(expected[15].Id()),
	};

	WorkbenchCommandRegistry registry;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded,
		registry.RegisterBuiltinCommands(executors).status);
	const auto context = EnabledFileCommandContext();
	std::set<std::int32_t> aliases;
	for (const auto& command : expected) {
		EXPECT_TRUE(aliases.insert(command.LegacyFunctionCode()).second);
		const auto descriptor = registry.Find(command.Id());
		ASSERT_TRUE(descriptor.has_value()) << command.Id();
		EXPECT_EQ(EWorkbenchCommandExecutorTarget::Editor, descriptor->executorTarget);

		const auto palette = registry.ResolveSurface(EWorkbenchCommandSurface::CommandPalette,
			std::string(command.Id()) + ".palette");
		const auto menu = registry.ResolveSurface(EWorkbenchCommandSurface::Menu,
			std::string(command.Id()) + ".menu");
		const auto key = registry.ResolveSurface(EWorkbenchCommandSurface::Keybinding,
			std::string(command.Id()) + ".key");
		ASSERT_TRUE(palette.has_value());
		ASSERT_TRUE(menu.has_value());
		ASSERT_TRUE(key.has_value());
		EXPECT_EQ(command.Id(), palette->commandId);
		EXPECT_EQ(command.Id(), menu->commandId);
		EXPECT_EQ(command.Id(), key->commandId);
		EXPECT_FALSE(palette->binding.legacyFunctionCode.has_value());
		ASSERT_TRUE(menu->binding.legacyFunctionCode.has_value());
		ASSERT_TRUE(key->binding.legacyFunctionCode.has_value());
		EXPECT_EQ(command.LegacyFunctionCode(), *menu->binding.legacyFunctionCode);
		EXPECT_EQ(command.LegacyFunctionCode(), *key->binding.legacyFunctionCode);
		const auto resolvedAlias = registry.ResolveLegacyFunctionCode(command.LegacyFunctionCode());
		ASSERT_TRUE(resolvedAlias.has_value());
		EXPECT_EQ(command.Id(), *resolvedAlias);
		EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded, registry.Execute(command.Id(), context).status);
	}
	for (const auto& command : expected) {
		EXPECT_EQ(1, calls[std::string(command.Id())]) << command.Id();
	}

	const auto revision = registry.Revision();
	EXPECT_EQ(EWorkbenchCommandRegistrationStatus::Conflict, registry.RegisterBuiltinCommands().status);
	EXPECT_EQ(revision, registry.Revision());
}

TEST(WorkbenchCommandRegistry, LinuxOpenFileUsesOnlyTheConnectedPickerWithOrWithoutAnEditor)
{
	using namespace workbench::commands;
	using Status = EWorkbenchCommandExecutionStatus;
	constexpr auto id = "workbench.action.files.openFile";
	WorkbenchCommandRegistry registry;
	WorkbenchContextKeyService service;
	int local = 0, remote = 0;
	Status outcome = Status::Succeeded;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands({
		.openFile = [&] {
			++local;
			return WorkbenchCommandExecutionResult{ Status::Succeeded, {} };
		},
		.remoteOpenFile = [&] {
			++remote;
			return WorkbenchCommandExecutionResult{ outcome, {} };
		},
	}).status);
	const auto menu = registry.ResolveSurface(EWorkbenchCommandSurface::Menu, std::string(id) + ".menu");
	const auto key = registry.ResolveSurface(EWorkbenchCommandSurface::Keybinding, std::string(id) + ".key");
	const auto alias = registry.ResolveLegacyFunctionCode(30102);
	ASSERT_TRUE(menu && key && alias);
	EXPECT_EQ(id, menu->commandId);
	EXPECT_EQ(id, key->commandId);
	EXPECT_EQ(id, *alias);
	for (const auto name : { "wsl", "ssh-remote" }) {
		for (const bool active : { false, true }) {
			ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {}, { .editor = { .hasActiveEditor = active, .remoteName = name } }).status);
			const auto context = service.Snapshot();
			const auto palette = workbench::editor::SearchRegisteredCommandPalette(registry, L"", {}, &context);
			EXPECT_EQ(1, std::count_if(palette.begin(), palette.end(), [&](const auto& item) { return item.id == id; }));
			const auto before = remote;
			for (const auto payload : { R"(["file:///C:/a"])", R"(["vscode-remote://wsl+other/root/a"])", R"({"path":"a"})" })
				EXPECT_EQ(Status::Unsupported, registry.Execute(id, context, payload).status);
			EXPECT_EQ(before, remote);
			outcome = Status::Succeeded;
			EXPECT_EQ(outcome, registry.Execute(menu->commandId, context, "[]").status);
			outcome = Status::NotApplicable;
			EXPECT_EQ(outcome, registry.Execute(key->commandId, context).status);
			outcome = Status::Failed;
			EXPECT_EQ(outcome, registry.Execute(*alias, context).status);
			EXPECT_EQ(before + 3, remote);
			EXPECT_EQ(0, local);
		}
	}
	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {}, { .editor = { .remoteName = "other" } }).status);
	EXPECT_EQ(Status::NotApplicable, registry.Execute(id, service.Snapshot()).status);
	EXPECT_EQ(12, remote);
	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {}, {}).status);
	EXPECT_EQ(Status::Succeeded, registry.Execute(id, service.Snapshot()).status);
	EXPECT_EQ(1, local);
}

TEST(WorkbenchCommandRegistry, LinuxSaveAsRoutesOnlyTheExplicitPickerAcrossPaletteMenuAndKeybinding)
{
	using namespace workbench::commands;
	using Status = EWorkbenchCommandExecutionStatus;
	constexpr auto id = "workbench.action.files.saveAs";
	WorkbenchCommandRegistry registry;
	WorkbenchContextKeyService service;
	int localCalls = 0;
	int remoteCalls = 0;
	Status result = Status::Succeeded;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands({
		.saveAs = [&] {
			++localCalls;
			return WorkbenchCommandExecutionResult{ Status::Succeeded, {} };
		},
		.remoteSaveAs = [&] {
			++remoteCalls;
			return WorkbenchCommandExecutionResult{ result, {} };
		},
	}).status);
	const auto menu = registry.ResolveSurface(EWorkbenchCommandSurface::Menu, std::string(id) + ".menu");
	const auto key = registry.ResolveSurface(EWorkbenchCommandSurface::Keybinding, std::string(id) + ".key");
	const auto alias = registry.ResolveLegacyFunctionCode(30104);
	ASSERT_TRUE(menu && key && alias);
	EXPECT_EQ(id, menu->commandId);
	EXPECT_EQ(id, key->commandId);
	EXPECT_EQ(id, *alias);
	for (const auto name : { "wsl", "ssh-remote" }) {
		SCOPED_TRACE(name);
		ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {},
			{ .editor = { .hasActiveEditor = true, .remoteName = name } }).status);
		const auto context = service.Snapshot();
		const auto palette = workbench::editor::SearchRegisteredCommandPalette(registry, L"", {}, &context);
		EXPECT_EQ(1, std::count_if(palette.begin(), palette.end(), [&](const auto& item) { return item.id == id; }));
		const auto before = remoteCalls;
		for (const auto* payload : { R"(["file:///C:/local.txt"])", R"(["vscode-remote://wsl+Other/work/a"])",
			R"({"path":"/work/target"})", R"(["/work/target"])" }) {
			EXPECT_EQ(Status::Unsupported, registry.Execute(id, context, payload).status);
		}
		EXPECT_EQ(before, remoteCalls);
		result = Status::Succeeded;
		EXPECT_EQ(result, registry.Execute(id, context, "[]").status);
		EXPECT_EQ(result, registry.Execute(menu->commandId, context).status);
		EXPECT_EQ(result, registry.Execute(key->commandId, context).status);
		result = Status::Unsupported;
		EXPECT_EQ(result, registry.Execute(*alias, context).status);
		result = Status::Failed;
		EXPECT_EQ(result, registry.Execute(id, context).status);
		EXPECT_EQ(before + 5, remoteCalls);
		ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded,
			service.SetCoreProjection({}, {}, { .editor = { .remoteName = name } }).status);
		EXPECT_EQ(Status::Disabled, registry.Execute(id, service.Snapshot()).status);
		EXPECT_EQ(before + 5, remoteCalls);
		EXPECT_EQ(0, localCalls);
	}
	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {},
		{ .editor = { .hasActiveEditor = true, .remoteName = "other" } }).status);
	EXPECT_EQ(Status::NotApplicable, registry.Execute(id, service.Snapshot()).status);
	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded,
		service.SetCoreProjection({}, {}, { .editor = { .hasActiveEditor = true } }).status);
	EXPECT_EQ(Status::Succeeded, registry.Execute(*alias, service.Snapshot()).status);
	EXPECT_EQ(1, localCalls);
	EXPECT_EQ(10, remoteCalls);
}

TEST(WorkbenchCommandRegistry, LinuxSaveAsWithoutProviderIsUnavailableEvenByLegacyAlias)
{
	using namespace workbench::commands;
	using Status = EWorkbenchCommandExecutionStatus;
	WorkbenchCommandRegistry registry;
	WorkbenchContextKeyService service;
	int localCalls = 0;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands({
		.saveAs = [&] {
			++localCalls;
			return WorkbenchCommandExecutionResult{ Status::Succeeded, {} };
		},
	}).status);
	const auto alias = registry.ResolveLegacyFunctionCode(30104);
	ASSERT_TRUE(alias);
	for (const auto name : { "wsl", "ssh-remote" }) {
		ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {},
			{ .editor = { .hasActiveEditor = true, .remoteName = name } }).status);
		const auto context = service.Snapshot();
		const auto palette = workbench::editor::SearchRegisteredCommandPalette(registry, L"", {}, &context);
		EXPECT_FALSE(std::any_of(palette.begin(), palette.end(), [&](const auto& item) { return item.id == *alias; }));
		EXPECT_EQ(Status::NotApplicable, registry.Execute(*alias, context).status);
	}
	EXPECT_EQ(0, localCalls);
}

TEST(WorkbenchCommandRegistry, LinuxTasksAreOptInAndNeverAcceptLocalArguments)
{
	using namespace workbench::commands;
	using Status = EWorkbenchCommandExecutionStatus;
	WorkbenchCommandRegistry registry;
	int localCalls = 0;
	auto local = [&] {
		++localCalls;
		return WorkbenchCommandExecutionResult{ Status::Succeeded, {} };
	};
	std::string called;
	auto linuxTask = [&](std::string_view id) {
		called = id;
		return WorkbenchCommandExecutionResult{ Status::Succeeded, {} };
	};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded,
		registry.RegisterTaskCommands({ local, local, local, local, linuxTask }).status);
	WorkbenchCommandRegistry localOnly;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded,
		localOnly.RegisterTaskCommands({ local, local, local, local, {} }).status);
	WorkbenchContextKeyService service;
	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {}, {}).status);
	ASSERT_EQ(Status::Succeeded, registry.Execute(kTasksBuildCommandId, service.Snapshot()).status);
	for (const auto name : { "ssh-remote", "wsl" }) {
		ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {},
			{ .editor = { .remoteName = name } }).status);
		const auto snapshot = service.Snapshot();
		const auto palette = workbench::editor::SearchRegisteredCommandPalette(registry, L"", {}, &snapshot);
		for (const auto id : { kTasksRunTaskCommandId, kTasksBuildCommandId, kTasksTestCommandId, kTasksShowLogCommandId }) {
			called.clear();
			EXPECT_EQ(Status::NotApplicable, localOnly.Execute(id, snapshot, "[]").status);
			EXPECT_TRUE(std::any_of(palette.begin(), palette.end(), [&](const auto& item) { return item.id == id; }));
			EXPECT_EQ(Status::Unsupported, registry.Execute(id, snapshot, R"(["local"])").status);
			EXPECT_TRUE(called.empty());
			EXPECT_EQ(Status::Succeeded, registry.Execute(id, snapshot, "[]").status);
			EXPECT_EQ(id, called);
		}
	}
	EXPECT_EQ(1, localCalls);
}

TEST(WorkbenchCommandRegistry, LinuxGitDiffUsesOnlyTheExplicitRemoteArgumentHandler)
{
	using namespace workbench::commands;
	using Status = EWorkbenchCommandExecutionStatus;
	WorkbenchCommandRegistry registry;
	int local = 0;
	std::string seen;
	const WorkbenchBuiltinCommandExecutors executors{
		.vscodeDiff = [&](std::string_view) {
			++local;
			return WorkbenchCommandExecutionResult{ Status::Succeeded, {} };
		},
		.remoteVscodeDiff = [&](std::string_view args) {
			seen = args;
			return WorkbenchCommandExecutionResult{ Status::Unsupported, {} };
		},
	};
	ASSERT_TRUE(registry.RegisterBuiltinCommands(executors).Succeeded());
	WorkbenchContextKeyService service;
	for (const auto name : { "wsl", "ssh-remote" }) {
		ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {}, { .editor = { .remoteName = name } }).status);
		seen.clear();
		const auto json = R"(["git:///a","file:///C:/test.txt"])";
		EXPECT_EQ(Status::Unsupported, registry.Execute("vscode.diff", service.Snapshot(), json).status);
		EXPECT_EQ(json, seen);
		EXPECT_EQ(Status::NotApplicable, registry.Execute("vscode.open", service.Snapshot(), json).status);
	}
	EXPECT_EQ(0, local);
	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {}, {}).status);
	EXPECT_EQ(Status::Succeeded, registry.Execute("vscode.diff", service.Snapshot(), "[]").status);
	EXPECT_EQ(1, local);
}

TEST(WorkbenchCommandRegistry, LinuxGitOpenUsesOnlyTheExplicitRemoteArgumentHandler)
{
	using namespace workbench::commands;
	using Status = EWorkbenchCommandExecutionStatus;
	WorkbenchCommandRegistry registry;
	int local = 0;
	std::string seen;
	const WorkbenchBuiltinCommandExecutors executors{
		.vscodeOpen = [&](std::string_view) {
			++local;
			return WorkbenchCommandExecutionResult{ Status::Succeeded, {} };
		},
		.remoteVscodeOpen = [&](std::string_view args) {
			seen = args;
			return WorkbenchCommandExecutionResult{ Status::Unsupported, {} };
		},
	};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands(executors).status);
	WorkbenchContextKeyService service;
	for (const auto name : { "wsl", "ssh-remote" }) {
		ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {}, { .editor = { .remoteName = name } }).status);
		seen.clear();
		const auto json = R"(["file:///C:/test.txt"])";
		EXPECT_EQ(Status::Unsupported, registry.Execute("vscode.open", service.Snapshot(), json).status);
		EXPECT_EQ(json, seen);
		EXPECT_EQ(Status::NotApplicable, registry.Execute("vscode.diff", service.Snapshot(), json).status);
	}
	EXPECT_EQ(0, local);
	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {}, {}).status);
	EXPECT_EQ(Status::Succeeded, registry.Execute("vscode.open", service.Snapshot(), "[]").status);
	EXPECT_EQ(1, local);
}

TEST(WorkbenchCommandRegistry, LinuxGitRequiresItsProviderAndCannotInvokeLocalExecutors)
{
	using namespace workbench::commands;
	using Status = EWorkbenchCommandExecutionStatus;
	WorkbenchCommandRegistry registry;
	std::string called;
	const WorkbenchGitCommandExecutors git{
		.stage = [&](std::string_view) {
			called = "local";
			return WorkbenchCommandExecutionResult{ Status::Succeeded, {} };
		},
		.remoteGit = [&](std::string_view id) {
			called = id;
			return WorkbenchCommandExecutionResult{ Status::Succeeded, {} };
		},
	};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterGitCommands(git).status);
	WorkbenchContextKeyService service;
	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {}, { .scm = { .gitOpenRepositoryCount = 1 } }).status);
	EXPECT_EQ(Status::Succeeded, registry.Execute("git.stage", service.Snapshot()).status);
	EXPECT_EQ("local", called);
	EXPECT_EQ(Status::NotApplicable, registry.Execute("git.stash", service.Snapshot()).status);
	for (const auto name : { "ssh-remote", "wsl" }) {
		ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {},
			{ .editor = { .remoteName = name } }).status);
		EXPECT_EQ(Status::NotApplicable, registry.Execute("git.stage", service.Snapshot()).status);
		EXPECT_EQ(Status::Succeeded, registry.Execute("git.refresh", service.Snapshot()).status);
		ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {},
			{ .editor = { .remoteName = name }, .scm = { .gitOpenRepositoryCount = 1 } }).status);
		const auto snapshot = service.Snapshot();
		called.clear();
		EXPECT_EQ(Status::NotApplicable, registry.Execute("git.clean", snapshot).status);
		EXPECT_EQ(Status::Unsupported, registry.Execute("git.stage", snapshot, R"(["file:///C:/local.txt"])").status);
		EXPECT_TRUE(called.empty());
		for (const auto id : { "git.stage", "git.unstage", "git.branch", "git.checkout", "git.commit",
			"git.commitStaged", "git.fetch", "git.pull", "git.pullRebase", "git.push", "git.sync",
			"git.syncRebase", "git.stash", "git.stashApply", "git.stashPop", "git.openHEADFile", "git.openChange" }) {
			EXPECT_EQ(Status::Succeeded, registry.Execute(id, snapshot, "[]").status) << id;
			EXPECT_EQ(id, called);
		}
	}
}

TEST(WorkbenchCommandRegistry, RemoteNameScopesLocalExecutorsAndTheLivePaletteTogether)
{
	using namespace workbench::commands;
	using Status = EWorkbenchCommandExecutionStatus;
	WorkbenchCommandRegistry registry;
	int calls{};
	const auto run = [&] { ++calls; return WorkbenchCommandExecutionResult{ Status::Succeeded, {} }; };
	const auto arguments = [&](std::string_view) { return run(); };
	const WorkbenchBuiltinCommandExecutors builtins{
		.openFolder = run,
		.newWindow = run,
		.save = run,
		.saveAs = run,
		.saveAll = run,
		.revert = run,
		.closeActiveEditor = run,
		.closeFolder = run,
		.debugCommand = arguments,
		.vscodeDiff = arguments,
		.vscodeOpen = arguments,
		.vscodeOpenFolder = arguments,
	};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands(builtins).status);
	const WorkbenchGitCommandExecutors git{
		.clone = run,
		.stage = arguments,
		.refresh = run,
	};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterGitCommands(git).status);
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterTaskCommands({ .build = run }).status);
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterExplorerCommands({
		.createFileFromExplorer = run, .createFolderFromExplorer = run,
		.refreshFilesExplorer = run, .collapseExplorerFolders = run,
	}).status);

	WorkbenchContextKeyService service;
	EXPECT_TRUE(WorkbenchContextKeyService::IsReservedCoreKey("remoteName"));
	for (const auto name : { "wsl", "ssh-remote" }) {
		SCOPED_TRACE(name);
		ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {},
			{ .editor = { .hasActiveEditor = true, .activeEditorCanRevert = true,
				.debugState = "stopped", .remoteName = name },
			  .scm = { .gitOpenRepositoryCount = 1 } }).status);
		const auto context = service.Snapshot();
		EXPECT_EQ(WorkbenchContextValue(std::string(name)), context.values.at("remoteName"));
		const auto palette = workbench::editor::SearchRegisteredCommandPalette(registry, L"", {}, &context);
		const auto advertised = [&](std::string_view id) {
			return std::any_of(palette.begin(), palette.end(), [&](const auto& item) { return item.id == id; });
		};
		const auto previous = calls;
		for (const auto* id : {
			"git.init", "git.clone", "git.cloneRecursive", "git.checkout", "git.openChange", "git.stage",
			"git.stageAll", "git.clean", "git.commit", "git.fetch", "git.pull", "git.push", "git.sync",
			"workbench.action.tasks.runTask", "workbench.action.tasks.build", "workbench.action.tasks.test",
			"workbench.action.tasks.showLog", "workbench.view.debug", "workbench.debug.action.toggleRepl",
			"workbench.action.debug.start", "workbench.action.debug.continue", "workbench.action.debug.stop",
			"workbench.action.debug.restart", "editor.debug.action.toggleBreakpoint",
			"workbench.action.files.newUntitledFile", "workbench.action.files.openFile", "workbench.action.openWorkspace",
			"workbench.action.openRecent", "workbench.action.clearRecentFiles", "workbench.action.addRootFolder",
			"workbench.action.saveWorkspaceAs", "workbench.action.duplicateWorkspaceInNewWindow",
			"workbench.action.files.saveAs", "vscode.open", "vscode.openFolder", "vscode.diff", "explorer.newFile",
			"explorer.newFolder", "renameFile", "moveFileToTrash", "deleteFile", "copyFilePath",
			"copyRelativeFilePath", "revealFileInOS",
		}) {
			EXPECT_FALSE(advertised(id)) << id;
			EXPECT_EQ(Status::NotApplicable, registry.Execute(id, context, R"(["file:///C:/local.txt"])").status) << id;
		}
		EXPECT_EQ(previous, calls);
		for (const auto* id : { "workbench.action.files.openFolder", "workbench.action.files.save",
			"workbench.action.files.saveAll", "workbench.action.files.revert", "workbench.action.closeFolder",
			"workbench.action.closeActiveEditor", "workbench.action.newWindow", "git.refresh" }) {
			EXPECT_TRUE(advertised(id)) << id;
			EXPECT_EQ(Status::Succeeded, registry.Execute(id, context).status) << id;
		}
		EXPECT_EQ(Status::Succeeded, registry.Execute(kCreateFileFromExplorerCommandId, context).status);
		EXPECT_EQ(Status::Succeeded, registry.Execute(kCreateFolderFromExplorerCommandId, context).status);
		EXPECT_EQ(Status::Succeeded, registry.Execute(kRefreshFilesExplorerCommandId, context).status);
		EXPECT_EQ(Status::Succeeded, registry.Execute(kCollapseExplorerFoldersCommandId, context).status);
		const auto noRepository = WithContextValues(context, { { "gitOpenRepositoryCount", std::int64_t{0} } });
		EXPECT_EQ(Status::Succeeded, registry.Execute("git.refresh", noRepository).status);
	}
	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded,
		service.SetCoreProjection({}, {}, { .editor = { .hasActiveEditor = true } }).status);
	const auto local = service.Snapshot();
	EXPECT_EQ(WorkbenchContextValue(std::string()), local.values.at("remoteName"));
	EXPECT_EQ(Status::Succeeded, registry.Execute("git.clone", local).status);
	EXPECT_EQ(Status::Succeeded, registry.Execute("workbench.action.files.saveAs", local).status);
	EXPECT_EQ(Status::Succeeded, registry.Execute("vscode.open", local, R"(["file:///C:/local.txt"])").status);
	EXPECT_EQ(Status::Succeeded, registry.Execute("workbench.action.tasks.build", local).status);
	EXPECT_EQ(Status::Succeeded, registry.Execute("workbench.action.debug.start", local).status);
}

TEST(WorkbenchCommandRegistry, DebugCommandsDispatchStableIdsOnlyForApplicableSessionAndEditorState)
{
	using Status = EWorkbenchCommandExecutionStatus;
	EXPECT_TRUE(WorkbenchContextKeyService::IsReservedCoreKey("debugState"));
	EXPECT_TRUE(WorkbenchContextKeyService::IsReservedCoreKey("inDebugMode"));
	WorkbenchContextKeyService service;
	WorkbenchCommandRegistry registry;
	std::string called;
	auto outcome = Status::Succeeded;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands({
		.debugCommand = [&](std::string_view id) {
			called = id;
			return WorkbenchCommandExecutionResult{ outcome, {} };
		},
	}).status);
	const auto check = [&](std::string_view id, Status expected) {
		SCOPED_TRACE(std::string(id));
		called.clear();
		EXPECT_EQ(expected, registry.Execute(id, service.Snapshot()).status);
		if (expected == Status::Disabled) {
			EXPECT_TRUE(called.empty());
		} else {
			EXPECT_EQ(id, called);
		}
	};
	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {}, {}).status);
	check("workbench.view.debug", Status::Succeeded);
	check("workbench.debug.action.toggleRepl", Status::Succeeded);
	check("workbench.action.debug.start", Status::Succeeded);
	check("workbench.action.debug.continue", Status::Disabled);
	check("workbench.action.debug.stop", Status::Disabled);
	check("workbench.action.debug.restart", Status::Disabled);
	check("editor.debug.action.toggleBreakpoint", Status::Disabled);

	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {},
		{ .editor = { .hasActiveEditor = true, .debugState = "initializing" } }).status);
	check("workbench.action.debug.start", Status::Disabled);
	check("workbench.action.debug.stop", Status::Succeeded);
	check("editor.debug.action.toggleBreakpoint", Status::Succeeded);
	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {},
		{ .editor = { .hasActiveEditor = true, .inDiffEditor = true, .debugState = "running" } }).status);
	check("editor.debug.action.toggleBreakpoint", Status::Disabled);
	check("workbench.action.debug.start", Status::Succeeded);
	check("workbench.action.debug.continue", Status::Disabled);
	check("workbench.action.debug.restart", Status::Succeeded);
	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {},
		{ .editor = { .debugState = "stopped" } }).status);
	check("workbench.action.debug.continue", Status::Succeeded);
	outcome = Status::Failed;
	check("workbench.action.debug.stop", Status::Failed);

	WorkbenchCommandRegistry unbound;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, unbound.RegisterBuiltinCommands().status);
	EXPECT_EQ(Status::Unsupported, unbound.Execute("workbench.action.debug.continue", service.Snapshot()).status);
}

TEST(WorkbenchCommandPalette, DebugTitlesAndBindingsShareIdsWithoutLegacyAliases)
{
	WorkbenchCommandRegistry registry;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands().status);
	struct Expected {
		const std::string_view id;
		const std::string_view title;
		const std::uint32_t resource{};
	};
	constexpr Expected commands[] = {
		{ "workbench.view.debug", "View: Show Run and Debug", STR_WORKBENCH_COMMAND_DEBUG_VIEW },
		{ "workbench.debug.action.toggleRepl", "View: Toggle Debug Console", STR_WORKBENCH_COMMAND_DEBUG_CONSOLE },
		{ "workbench.action.debug.start", "Debug: Start Debugging", STR_WORKBENCH_COMMAND_DEBUG_START },
		{ "workbench.action.debug.continue", "Debug: Continue", STR_WORKBENCH_COMMAND_DEBUG_CONTINUE },
		{ "workbench.action.debug.stop", "Debug: Stop", STR_WORKBENCH_COMMAND_DEBUG_STOP },
		{ "workbench.action.debug.restart", "Debug: Restart", STR_WORKBENCH_COMMAND_DEBUG_RESTART },
		{ "editor.debug.action.toggleBreakpoint", "Debug: Toggle Breakpoint", STR_WORKBENCH_COMMAND_DEBUG_BREAKPOINT },
	};
	for (const auto& expected : commands) {
		const std::string id(expected.id);
		SCOPED_TRACE(id);
		const auto descriptor = registry.Find(id);
		ASSERT_TRUE(descriptor.has_value());
		EXPECT_EQ(EWorkbenchCommandExecutorTarget::Debug, descriptor->executorTarget);
		EXPECT_EQ(expected.title, descriptor->title);
		EXPECT_EQ(expected.resource, workbench::commands::ResolveBuiltinWorkbenchCommandTitleResourceId(id));
		const auto palette = registry.ResolveSurface(EWorkbenchCommandSurface::CommandPalette, id + ".palette");
		const auto key = registry.ResolveSurface(EWorkbenchCommandSurface::Keybinding, id + ".key");
		ASSERT_TRUE(palette.has_value());
		ASSERT_TRUE(key.has_value());
		EXPECT_EQ(id, palette->commandId);
		EXPECT_EQ(id, key->commandId);
		EXPECT_FALSE(key->binding.legacyFunctionCode.has_value());
	}
	const auto activity = registry.ResolveSurface(EWorkbenchCommandSurface::ActivityBar, "workbench.view.debug.activity");
	ASSERT_TRUE(activity.has_value());
	EXPECT_EQ("workbench.view.debug", activity->commandId);
}

TEST(WorkbenchCommandRegistry, RevertRequiresAnEligibleFileAndCanReloadACleanEditor)
{
	constexpr auto id = "workbench.action.files.revert";
	int calls{};
	auto status = EWorkbenchCommandExecutionStatus::Succeeded;
	WorkbenchCommandRegistry registry;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands({
		.revert = [&] {
			++calls;
			return WorkbenchCommandExecutionResult{ status, {} };
		},
	}).status);

	WorkbenchContextKeyService service;
	const auto execute = [&](workbench::commands::WorkbenchEditorCommandContext editor) {
		EXPECT_EQ(EWorkbenchContextMutationStatus::Succeeded, service.SetCoreProjection({}, {}, { .editor = editor }).status);
		return registry.Execute(id, service.Snapshot()).status;
	};
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Disabled, execute({}));
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Disabled,
		execute({ .hasActiveEditor = true, .activeEditorDirty = true }));
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Disabled,
		execute({ .hasActiveEditor = true, .inDiffEditor = true, .activeEditorCanRevert = true }));
	EXPECT_EQ(0, calls);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		execute({ .hasActiveEditor = true, .activeEditorCanRevert = true }));
	status = EWorkbenchCommandExecutionStatus::Failed;
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Failed,
		execute({ .hasActiveEditor = true, .activeEditorDirty = true, .activeEditorCanRevert = true }));
	EXPECT_EQ(2, calls);
}

TEST(WorkbenchCommandPalette, RevertFileUsesLocalizedTitleAndNoLegacyReloadAlias)
{
	constexpr auto id = "workbench.action.files.revert";
	WorkbenchCommandRegistry registry;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands().status);
	const auto descriptor = registry.Find(id);
	ASSERT_TRUE(descriptor.has_value());
	EXPECT_EQ(EWorkbenchCommandExecutorTarget::Editor, descriptor->executorTarget);
	ASSERT_EQ(1u, descriptor->surfaceBindings.size());
	EXPECT_EQ(EWorkbenchCommandSurface::CommandPalette, descriptor->surfaceBindings.front().surface);
	EXPECT_FALSE(descriptor->surfaceBindings.front().legacyFunctionCode.has_value());

	const auto english = workbench::editor::SearchRegisteredCommandPalette(registry, L"revert file");
	ASSERT_EQ(1u, english.size());
	EXPECT_EQ(id, english.front().id);
	const auto localized = workbench::editor::SearchRegisteredCommandPalette(registry, L"元に戻す",
		[](const WorkbenchCommandDescriptor& command) {
			if (workbench::commands::ResolveBuiltinWorkbenchCommandTitleResourceId(command.id)
				== STR_WORKBENCH_COMMAND_REVERT) return std::wstring(L"ファイルを元に戻す");
			return std::wstring{};
		});
	ASSERT_EQ(1u, localized.size());
	EXPECT_EQ(id, localized.front().id);
	EXPECT_EQ(L"ファイルを元に戻す", localized.front().label);
}

TEST(WorkbenchCommandRegistry, OpenRecentRemainsEnabledForEmptyHistoryWhileOtherFileCommandsFailClosed)
{
	int recentCalls{};
	int editorCalls{};
	int closeFolderCalls{};
	WorkbenchCommandRegistry registry;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands({
		.openRecent = [&recentCalls] {
			++recentCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::NotApplicable, "recent history is empty or selection was cancelled" };
		},
		.save = [&editorCalls] {
			++editorCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.saveAll = [] {
			return workbench::commands::WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Failed, "peer save failed" };
		},
		.closeFolder = [&closeFolderCalls] {
			++closeFolderCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
	}).status);

	const auto empty = WithContextValues(EnabledContext(), {
		{ "workbenchState", std::string("empty") },
		{ "workspaceFolderCount", std::int64_t{ 0 } },
		{ "editorHasActiveEditor", false },
	});
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::NotApplicable,
		registry.Execute("workbench.action.openRecent", empty).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Disabled,
		registry.Execute("workbench.action.files.save", empty).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Failed,
		registry.Execute("workbench.action.files.saveAll", empty).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Disabled,
		registry.Execute("workbench.action.closeFolder", empty).status);
	EXPECT_EQ(1, recentCalls);
	EXPECT_EQ(0, editorCalls);
	EXPECT_EQ(0, closeFolderCalls);

	for (const std::string_view state : { "folder", "workspace" }) {
		const auto nonEmpty = WithContextValues(EnabledFileCommandContext(std::string(state)), { { "workbench.recentlyOpenedAvailable", false } });
		EXPECT_EQ(EWorkbenchCommandExecutionStatus::NotApplicable,
			registry.Execute("workbench.action.openRecent", nonEmpty).status);
		EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
			registry.Execute("workbench.action.closeFolder", nonEmpty).status);
	}
	EXPECT_EQ(3, recentCalls);
	EXPECT_EQ(2, closeFolderCalls);
}

TEST(WorkbenchCommandRegistry, FileFunctionSourceAllocationsAndDynamicRangeDoNotCollide)
{
	EXPECT_EQ(31002, static_cast<int>(F_OPEN_WORKSPACE));
	EXPECT_EQ(31003, static_cast<int>(F_ADD_FOLDER_TO_WORKSPACE));
	EXPECT_EQ(31004, static_cast<int>(F_SAVE_WORKSPACE_AS));
	EXPECT_EQ(31005, static_cast<int>(F_DUPLICATE_WORKSPACE));
	EXPECT_EQ(31006, static_cast<int>(F_CLOSE_WORKSPACE));
	EXPECT_EQ(31007, static_cast<int>(F_CLOSE_ACTIVE_EDITOR));
	EXPECT_EQ(29007, static_cast<int>(F_RECENT_WORKSPACE_LIST));
	EXPECT_EQ(13000, static_cast<int>(F_RECENT_WORKSPACE_DYNAMIC_FIRST));

	const std::array<int, 7> fixedCodes = { 29007, 31002, 31003, 31004, 31005, 31006, 31007 };
	const std::set<int> uniqueCodes(fixedCodes.begin(), fixedCodes.end());
	EXPECT_EQ(fixedCodes.size(), uniqueCodes.size());
	for (const int code : fixedCodes) {
		EXPECT_TRUE(code < 13000 || code >= 13064);
	}
}

TEST(WorkbenchContextKeyService, ProjectsWorkspaceAndEditorStateInTheSameImmutableSnapshot)
{
	WorkbenchLayoutStateSnapshot layout;
	const auto firstFolder = platform::uri::Uri::FromWindowsPath(L"C:\\workspace-one");
	const auto secondFolder = platform::uri::Uri::FromWindowsPath(L"C:\\workspace-two");
	ASSERT_TRUE(firstFolder.Value().has_value());
	ASSERT_TRUE(secondFolder.Value().has_value());
	const config::WorkspaceContextSnapshot workspace{ 0, 0, config::EWorkspaceKind::Workspace,
		std::nullopt, { { *firstFolder.Value(), L"" }, { *secondFolder.Value(), L"" } }, {} };

	WorkbenchContextKeyService service;
	const auto mutation = service.SetCoreProjection(layout, workspace, { .editor = { true, true } });
	const auto snapshot = service.Snapshot();

	ASSERT_EQ(EWorkbenchContextMutationStatus::Succeeded, mutation.status);
	EXPECT_EQ(mutation.revision, snapshot.revision);
	EXPECT_EQ(WorkbenchContextValue(std::string("workspace")), snapshot.values.at("workbenchState"));
	EXPECT_EQ(WorkbenchContextValue(std::int64_t{ 2 }), snapshot.values.at("workspaceFolderCount"));
	EXPECT_EQ(WorkbenchContextValue(true), snapshot.values.at("editorHasActiveEditor"));
	EXPECT_EQ(WorkbenchContextValue(true), snapshot.values.at("editorIsDirty"));
}

TEST(WorkbenchCommandPalette, EnumeratesEveryRegisteredPaletteBindingAndDispatchesStableIds)
{
	WorkbenchCommandRegistry registry;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands().status);
	int nativePaletteCalls{};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded,
		registry.Register(NativePaletteDescriptor(), [&nativePaletteCalls] {
			++nativePaletteCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		}).status);

	const auto expectedDescriptors = registry.EnumerateSurface(EWorkbenchCommandSurface::CommandPalette);
	ASSERT_GT(expectedDescriptors.size(), 3U);
	const auto allItems = workbench::editor::SearchRegisteredCommandPalette(registry, L"");
	ASSERT_EQ(expectedDescriptors.size(), allItems.size());
	const auto nativeItem = std::find_if(allItems.begin(), allItems.end(),
		[](const workbench::editor::WorkbenchCommandPaletteItem& item) {
			return item.id == "sakura.test.nativePaletteCommand";
		});
	ASSERT_NE(allItems.end(), nativeItem);
	EXPECT_EQ(L"Native Palette Command", nativeItem->label);
	const auto outputItem = std::find_if(allItems.begin(), allItems.end(),
		[](const workbench::editor::WorkbenchCommandPaletteItem& item) {
			return item.id == "workbench.action.output.toggleOutput";
		});
	ASSERT_NE(allItems.end(), outputItem);
	EXPECT_EQ(L"Toggle Output", outputItem->label);
	const auto localized = workbench::editor::SearchRegisteredCommandPalette(registry, L"",
		[](const WorkbenchCommandDescriptor& descriptor) {
			if (descriptor.id == "workbench.action.output.toggleOutput") return std::wstring(L"出力の表示を切り替える");
			return std::wstring{};
		});
	const auto localizedOutput = std::find_if(localized.begin(), localized.end(),
		[](const workbench::editor::WorkbenchCommandPaletteItem& item) {
			return item.id == "workbench.action.output.toggleOutput";
		});
	ASSERT_NE(localized.end(), localizedOutput);
	EXPECT_EQ(L"出力の表示を切り替える", localizedOutput->label);

	const auto filtered = workbench::editor::SearchRegisteredCommandPalette(registry, L"native palette");
	ASSERT_EQ(1U, filtered.size());
	EXPECT_EQ("sakura.test.nativePaletteCommand", filtered.front().id);
	const auto idFiltered = workbench::editor::SearchRegisteredCommandPalette(registry, L"toggleoutput");
	ASSERT_EQ(1U, idFiltered.size());
	EXPECT_EQ("workbench.action.output.toggleOutput", idFiltered.front().id);

	std::optional<WorkbenchCommandExecutionResult> accepted;
	EXPECT_TRUE(workbench::editor::DispatchRegisteredCommandPaletteSelection(registry,
		L"sakura.test.nativePaletteCommand", [&registry, &accepted](std::string_view commandId) {
			accepted.emplace(registry.Execute(commandId, EnabledContext()));
		}));
	ASSERT_TRUE(accepted.has_value());
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded, accepted->status);
	EXPECT_EQ(1, nativePaletteCalls);

	std::string acceptedCommand;
	EXPECT_TRUE(workbench::editor::DispatchRegisteredCommandPaletteSelection(registry,
		L"workbench.action.files.openFolder", [&acceptedCommand](std::string_view commandId) {
			acceptedCommand.assign(commandId);
		}));
	EXPECT_EQ("workbench.action.files.openFolder", acceptedCommand);
	EXPECT_FALSE(workbench::editor::DispatchRegisteredCommandPaletteSelection(registry,
		L"workbench.action.showCommands", [](std::string_view) {}));
	EXPECT_FALSE(workbench::editor::DispatchRegisteredCommandPaletteSelection(registry,
		L"sakura.test.contributor.notRegistered", [](std::string_view) {}));
}

TEST(WorkbenchCommandRegistry, ManageMenuSurfacesResolveToTheirCanonicalVsCodeCommands)
{
	WorkbenchCommandRegistry registry;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands().status);
	const std::array<std::pair<std::string_view, std::string_view>, 4> bindings = {
		std::pair{ "workbench.manage.commandPalette", "workbench.action.showCommands" },
		std::pair{ "workbench.manage.settings", "workbench.action.openSettings" },
		std::pair{ "workbench.manage.keybindings", "workbench.action.openGlobalKeybindings" },
		std::pair{ "workbench.manage.colorTheme", "workbench.action.selectTheme" },
	};
	for (const auto& [slot, commandId] : bindings) {
		const auto resolved = registry.ResolveSurface(EWorkbenchCommandSurface::Menu, slot);
		ASSERT_TRUE(resolved.has_value());
		EXPECT_EQ(commandId, resolved->commandId);
		EXPECT_FALSE(resolved->binding.legacyFunctionCode.has_value());
	}
}

TEST(WorkbenchCommandRegistry, ProblemsAndOutputUseCanonicalIdsAcrossTheirSupportedSurfaces)
{
	WorkbenchCommandRegistry registry;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands().status);

	const std::array<std::pair<EWorkbenchCommandSurface, std::string_view>, 3> problemsBindings = {
		std::pair{ EWorkbenchCommandSurface::CommandPalette, "workbench.actions.view.problems.palette" },
		std::pair{ EWorkbenchCommandSurface::Menu, "workbench.actions.view.problems.menu" },
		std::pair{ EWorkbenchCommandSurface::Keybinding, "workbench.actions.view.problems.key" },
	};
	for (const auto& [surface, slot] : problemsBindings) {
		const auto resolved = registry.ResolveSurface(surface, slot);
		ASSERT_TRUE(resolved.has_value());
		EXPECT_EQ("workbench.actions.view.problems", resolved->commandId);
		// Only the keybinding surface carries the F_SHOW_PROBLEMS (31011)
		// compatibility alias for Ctrl+Shift+M.
		EXPECT_EQ(surface == EWorkbenchCommandSurface::Keybinding,
			resolved->binding.legacyFunctionCode.has_value());
		if (surface == EWorkbenchCommandSurface::Keybinding) {
			EXPECT_EQ(31011, *resolved->binding.legacyFunctionCode);
		}
	}

	const std::array<std::pair<EWorkbenchCommandSurface, std::string_view>, 3> outputBindings = {
		std::pair{ EWorkbenchCommandSurface::CommandPalette, "workbench.action.output.toggleOutput.palette" },
		std::pair{ EWorkbenchCommandSurface::Menu, "workbench.action.output.toggleOutput.menu" },
		std::pair{ EWorkbenchCommandSurface::Keybinding, "workbench.action.output.toggleOutput.key" },
	};
	for (const auto& [surface, slot] : outputBindings) {
		const auto resolved = registry.ResolveSurface(surface, slot);
		ASSERT_TRUE(resolved.has_value());
		EXPECT_EQ("workbench.action.output.toggleOutput", resolved->commandId);
		// Only the keybinding surface carries the F_TOGGLE_OUTPUT (31016)
		// compatibility alias for Ctrl+Shift+U.
		EXPECT_EQ(surface == EWorkbenchCommandSurface::Keybinding,
			resolved->binding.legacyFunctionCode.has_value());
		if (surface == EWorkbenchCommandSurface::Keybinding) {
			EXPECT_EQ(31016, *resolved->binding.legacyFunctionCode);
		}
	}

	EXPECT_FALSE(registry.ResolveSurface(EWorkbenchCommandSurface::ActivityBar,
		"workbench.actions.view.problems.activity").has_value());
	EXPECT_FALSE(registry.ResolveSurface(EWorkbenchCommandSurface::ActivityBar,
		"workbench.action.output.toggleOutput.activity").has_value());
}

TEST(WorkbenchCommandRegistry, MarkerNavigationCommandsUseCanonicalIdsAndF8Aliases)
{
	WorkbenchCommandRegistry registry;
	int nextInFilesCalls{};
	int prevInFilesCalls{};
	int nextCalls{};
	int prevCalls{};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded,
		registry.RegisterProblemsViewCommands({
			.markerNextInFiles = [&nextInFilesCalls] {
				++nextInFilesCalls;
				return workbench::commands::WorkbenchCommandExecutionResult{
					EWorkbenchCommandExecutionStatus::Succeeded, {} };
			},
			.markerPrevInFiles = [&prevInFilesCalls] {
				++prevInFilesCalls;
				return workbench::commands::WorkbenchCommandExecutionResult{
					EWorkbenchCommandExecutionStatus::Succeeded, {} };
			},
			.markerNext = [&nextCalls] {
				++nextCalls;
				return workbench::commands::WorkbenchCommandExecutionResult{
					EWorkbenchCommandExecutionStatus::Succeeded, {} };
			},
			.markerPrev = [&prevCalls] {
				++prevCalls;
				return workbench::commands::WorkbenchCommandExecutionResult{
					EWorkbenchCommandExecutionStatus::Succeeded, {} };
			},
		}).status);

	// upstream gotoError.ts の安定 ID、Go-menu 寄与、F8 系の整数別名。
	const std::array<std::pair<std::string_view, std::int32_t>, 4> commands = {
		std::pair{ "editor.action.marker.nextInFiles", 31012 },
		std::pair{ "editor.action.marker.prevInFiles", 31013 },
		std::pair{ "editor.action.marker.next", 31014 },
		std::pair{ "editor.action.marker.prev", 31015 },
	};
	for (const auto& [id, functionCode] : commands) {
		const auto palette = registry.ResolveSurface(
			EWorkbenchCommandSurface::CommandPalette, std::string(id) + ".palette");
		ASSERT_TRUE(palette.has_value());
		EXPECT_EQ(id, palette->commandId);
		const auto key = registry.ResolveSurface(
			EWorkbenchCommandSurface::Keybinding, std::string(id) + ".key");
		ASSERT_TRUE(key.has_value());
		EXPECT_EQ(id, key->commandId);
		ASSERT_TRUE(key->binding.legacyFunctionCode.has_value());
		EXPECT_EQ(functionCode, *key->binding.legacyFunctionCode);
	}
	// *InFiles の 2 本だけが MenubarGoMenu (group 6_problem_nav) 相当の
	// Menu surface を持つ。next/prev は upstream では marker navigation
	// widget の title menu 寄与のみで、このビルドでは Menu surface を持たない。
	EXPECT_TRUE(registry.ResolveSurface(EWorkbenchCommandSurface::Menu,
		"editor.action.marker.nextInFiles.goMenu").has_value());
	EXPECT_TRUE(registry.ResolveSurface(EWorkbenchCommandSurface::Menu,
		"editor.action.marker.prevInFiles.goMenu").has_value());
	EXPECT_FALSE(registry.ResolveSurface(EWorkbenchCommandSurface::Menu,
		"editor.action.marker.next.goMenu").has_value());
	EXPECT_FALSE(registry.ResolveSurface(EWorkbenchCommandSurface::Menu,
		"editor.action.marker.prev.goMenu").has_value());

	const auto context = EnabledContext();
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("editor.action.marker.nextInFiles", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("editor.action.marker.prevInFiles", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("editor.action.marker.next", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("editor.action.marker.prev", context).status);
	EXPECT_EQ(1, nextInFilesCalls);
	EXPECT_EQ(1, prevInFilesCalls);
	EXPECT_EQ(1, nextCalls);
	EXPECT_EQ(1, prevCalls);
}

TEST(WorkbenchCommandRegistry, OutputViewCommandsUseCanonicalIdsAndUpstreamSurfaces)
{
	WorkbenchCommandRegistry registry;
	int clearCalls{};
	int autoScrollCalls{};
	int openInEditorCalls{};
	int saveAsCalls{};
	int showChannelsCalls{};
	int clearFilterCalls{};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded,
		registry.RegisterOutputViewCommands({
			.clearOutput = [&clearCalls] {
				++clearCalls;
				return workbench::commands::WorkbenchCommandExecutionResult{
					EWorkbenchCommandExecutionStatus::Succeeded, {} };
			},
			.toggleAutoScroll = [&autoScrollCalls] {
				++autoScrollCalls;
				return workbench::commands::WorkbenchCommandExecutionResult{
					EWorkbenchCommandExecutionStatus::Succeeded, {} };
			},
			.openActiveLogOutputFile = [&openInEditorCalls] {
				++openInEditorCalls;
				return workbench::commands::WorkbenchCommandExecutionResult{
					EWorkbenchCommandExecutionStatus::Succeeded, {} };
			},
			.saveActiveLogOutputAs = [&saveAsCalls] {
				++saveAsCalls;
				return workbench::commands::WorkbenchCommandExecutionResult{
					EWorkbenchCommandExecutionStatus::Succeeded, {} };
			},
			.showOutputChannels = [&showChannelsCalls] {
				++showChannelsCalls;
				return workbench::commands::WorkbenchCommandExecutionResult{
					EWorkbenchCommandExecutionStatus::Succeeded, {} };
			},
			.clearFilterText = [&clearFilterCalls] {
				++clearFilterCalls;
				return workbench::commands::WorkbenchCommandExecutionResult{
					EWorkbenchCommandExecutionStatus::Succeeded, {} };
			},
		}).status);

	// upstream output.contribution.ts の安定 ID と surface。
	// clearOutput は ViewTitle (navigation order 2) と CommandPalette。
	EXPECT_TRUE(registry.ResolveSurface(EWorkbenchCommandSurface::ViewTitle,
		"workbench.output.action.clearOutput").has_value());
	EXPECT_TRUE(registry.ResolveSurface(EWorkbenchCommandSurface::CommandPalette,
		"workbench.output.action.clearOutput.palette").has_value());
	// toggleAutoScroll の登録タイトルは `Toggle Auto Scrolling`。
	// `Turn Auto Scrolling Off`/`On` は tooltip 側で、title には使わない。
	const auto autoScroll = registry.Find("workbench.output.action.toggleAutoScroll");
	ASSERT_TRUE(autoScroll.has_value());
	EXPECT_EQ("Toggle Auto Scrolling", autoScroll->title);
	EXPECT_TRUE(registry.ResolveSurface(EWorkbenchCommandSurface::ViewTitle,
		"workbench.output.action.toggleAutoScroll").has_value());
	// `...` overflow の 2 本も ViewTitle 寄与。
	EXPECT_TRUE(registry.ResolveSurface(EWorkbenchCommandSurface::ViewTitle,
		"workbench.action.openActiveLogOutputFile").has_value());
	EXPECT_TRUE(registry.ResolveSurface(EWorkbenchCommandSurface::ViewTitle,
		"workbench.action.saveActiveLogOutputAs").has_value());
	// showOutputChannels は palette-only。
	EXPECT_TRUE(registry.ResolveSurface(EWorkbenchCommandSurface::CommandPalette,
		"workbench.action.showOutputChannels.palette").has_value());
	EXPECT_FALSE(registry.ResolveSurface(EWorkbenchCommandSurface::ViewTitle,
		"workbench.action.showOutputChannels").has_value());
	// clearFilterText は keybinding-only の ViewAction。整数別名は持たない。
	const auto clearFilter = registry.ResolveSurface(EWorkbenchCommandSurface::Keybinding,
		"workbench.actions.workbench.panel.output.clearFilterText.key");
	ASSERT_TRUE(clearFilter.has_value());
	EXPECT_FALSE(clearFilter->binding.legacyFunctionCode.has_value());

	const auto context = EnabledContext();
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.output.action.clearOutput", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.output.action.toggleAutoScroll", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.action.openActiveLogOutputFile", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.action.saveActiveLogOutputAs", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.action.showOutputChannels", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.actions.workbench.panel.output.clearFilterText",
			context).status);
	EXPECT_EQ(1, clearCalls);
	EXPECT_EQ(1, autoScrollCalls);
	EXPECT_EQ(1, openInEditorCalls);
	EXPECT_EQ(1, saveAsCalls);
	EXPECT_EQ(1, showChannelsCalls);
	EXPECT_EQ(1, clearFilterCalls);
}

TEST(WorkbenchCommandRegistry, BuiltinExecutorsAreBoundAtomicallyAndReachTypedSuccess)
{
	WorkbenchCommandRegistry registry;
	int sidebarCalls{};
	int explorerCalls{};
	int extensionsCalls{};
	int problemsCalls{};
	int outputCalls{};
	int openFolderCalls{};
	int showNotificationsCalls{};
	int hideNotificationsCalls{};
	int toggleStatusbarCalls{};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands({
		.openFolder = [&openFolderCalls] {
			++openFolderCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.toggleSidebarVisibility = [&sidebarCalls] {
			++sidebarCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.showExplorer = [&explorerCalls] {
			++explorerCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.showExtensions = [&extensionsCalls] {
			++extensionsCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.showProblems = [&problemsCalls] {
			++problemsCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.toggleOutput = [&outputCalls] {
			++outputCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.showNotifications = [&showNotificationsCalls] {
			++showNotificationsCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.hideNotifications = [&hideNotificationsCalls] {
			++hideNotificationsCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.toggleStatusbarVisibility = [&toggleStatusbarCalls] {
			++toggleStatusbarCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
	}).status);
	const auto context = EnabledContext();
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.action.toggleSidebarVisibility", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.view.explorer", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.view.extensions", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.actions.view.problems", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.action.output.toggleOutput", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.action.files.openFolder", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("notifications.showList", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("notifications.hideList", context).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("workbench.action.toggleStatusbarVisibility", context).status);
	EXPECT_EQ(1, sidebarCalls);
	EXPECT_EQ(1, explorerCalls);
	EXPECT_EQ(1, extensionsCalls);
	EXPECT_EQ(1, problemsCalls);
	EXPECT_EQ(1, outputCalls);
	EXPECT_EQ(1, openFolderCalls);
	EXPECT_EQ(1, showNotificationsCalls);
	EXPECT_EQ(1, hideNotificationsCalls);
	EXPECT_EQ(1, toggleStatusbarCalls);
}

TEST(WorkbenchCommandRegistry, ManageExecutorsReachOnlyTheirBoundStableCommands)
{
	WorkbenchCommandRegistry registry;
	int commandPaletteCalls{};
	int settingsCalls{};
	int keybindingsCalls{};
	int colorThemeCalls{};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands({
		.showCommands = [&commandPaletteCalls] {
			++commandPaletteCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.openSettings = [&settingsCalls] {
			++settingsCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.openGlobalKeybindings = [&keybindingsCalls] {
			++keybindingsCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.selectTheme = [&colorThemeCalls] {
			++colorThemeCalls;
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
	}).status);

	const auto context = EnabledContext();
	for (const auto commandId : {
		"workbench.action.showCommands",
		"workbench.action.openSettings",
		"workbench.action.openGlobalKeybindings",
		"workbench.action.selectTheme",
	}) {
		EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded, registry.Execute(commandId, context).status);
	}
	EXPECT_EQ(1, commandPaletteCalls);
	EXPECT_EQ(1, settingsCalls);
	EXPECT_EQ(1, keybindingsCalls);
	EXPECT_EQ(1, colorThemeCalls);
}

TEST(WorkbenchCommandRegistry, TerminalCommandsRegisterPaletteOnlyAndDispatchTheirExecutors)
{
	WorkbenchCommandRegistry registry;
	std::array<int, 2> calls{};
	const auto registered = registry.RegisterTerminalCommands({
		.unsplit = [&calls] {
			++calls[0];
			return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
		.join = [&calls] {
			++calls[1];
			return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
	});
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registered.status);
	const std::array<std::pair<std::string_view, std::string_view>, 2> commands = {
		std::pair{ "workbench.action.terminal.unsplit", "Terminal: Unsplit Terminal" },
		std::pair{ "workbench.action.terminal.join", "Terminal: Join Terminals..." },
	};
	for (const auto& [id, title] : commands) {
		const auto descriptor = registry.Find(id);
		ASSERT_TRUE(descriptor.has_value());
		EXPECT_EQ(title, descriptor->title);
		EXPECT_EQ("workbenchReady", descriptor->whenClause);
		EXPECT_EQ("workbenchReady", descriptor->enablementClause);
		EXPECT_EQ(EWorkbenchCommandExecutorTarget::Terminal, descriptor->executorTarget);
		ASSERT_EQ(1u, descriptor->surfaceBindings.size());
		EXPECT_EQ(EWorkbenchCommandSurface::CommandPalette, descriptor->surfaceBindings[0].surface);
		EXPECT_EQ(std::string(id) + ".palette", descriptor->surfaceBindings[0].slotId);
		EXPECT_FALSE(descriptor->surfaceBindings[0].legacyFunctionCode.has_value());
		const auto palette = registry.ResolveSurface(EWorkbenchCommandSurface::CommandPalette,
			std::string(id) + ".palette");
		ASSERT_TRUE(palette.has_value());
		EXPECT_EQ(id, palette->commandId);
		EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded, registry.Execute(id, EnabledContext()).status);
	}
	EXPECT_EQ((std::array<int, 2>{ 1, 1 }), calls);
	EXPECT_FALSE(registry.Find("workbench.action.terminal.joinActiveTab").has_value());

	const auto revision = registry.Revision();
	EXPECT_EQ(EWorkbenchCommandRegistrationStatus::Conflict, registry.RegisterTerminalCommands().status);
	EXPECT_EQ(revision, registry.Revision());
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute(workbench::commands::kTerminalJoinCommandId, EnabledContext()).status);
	EXPECT_EQ(2, calls[1]);
}

TEST(WorkbenchCommandRegistry, TerminalCommandBatchDoesNotPartiallyRegisterOnConflict)
{
	WorkbenchCommandRegistry registry;
	const auto existing = SampleDescriptor(std::string(workbench::commands::kTerminalJoinCommandId),
		"existing.terminal.join.palette");
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.Register(existing).status);
	const auto revision = registry.Revision();
	EXPECT_EQ(EWorkbenchCommandRegistrationStatus::Conflict, registry.RegisterTerminalCommands().status);
	EXPECT_EQ(revision, registry.Revision());
	EXPECT_FALSE(registry.Find(workbench::commands::kTerminalUnsplitCommandId).has_value());
	const auto join = registry.Find(workbench::commands::kTerminalJoinCommandId);
	ASSERT_TRUE(join.has_value());
	EXPECT_EQ("Contributor Run", join->title);
	EXPECT_FALSE(registry.ResolveSurface(EWorkbenchCommandSurface::CommandPalette,
		"workbench.action.terminal.unsplit.palette").has_value());
}

TEST(WorkbenchCommandRegistry, DuplicateAndExactOwnerGenerationDisposalAreTerminal)
{
	WorkbenchCommandRegistry registry;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.Register(SampleDescriptor()).status);
	EXPECT_EQ(EWorkbenchCommandRegistrationStatus::Conflict, registry.Register(SampleDescriptor()).status);
	EXPECT_EQ(EWorkbenchCommandRegistrationStatus::NotApplicable, registry.DisposeOwner(kContributorGenerationTwo).status);
	ASSERT_TRUE(registry.Find("sakura.test.contributor.run").has_value());
	EXPECT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.DisposeOwner(kContributorGenerationOne).status);
	EXPECT_FALSE(registry.Find("sakura.test.contributor.run").has_value());
}

TEST(WorkbenchCommandRegistry, SelfDisposalAndReuseResolveAllSurfacesToTheNewGeneration)
{
	static_assert(!std::is_copy_assignable_v<WorkbenchCommandDescriptor>);
	static_assert(!std::is_copy_assignable_v<WorkbenchCommandExecutionResult>);
	WorkbenchCommandRegistry registry;
	const auto descriptor = [](const WorkbenchCommandOwner& owner, std::string id, std::string slot) {
		return WorkbenchCommandDescriptor{
			std::move(id), "Contributor", owner, "workbenchReady", "contributor.enabled",
			EWorkbenchCommandExecutorTarget::Editor, {
				{ EWorkbenchCommandSurface::Menu, slot, 1234 },
				{ EWorkbenchCommandSurface::Keybinding, slot, 1234 },
			},
		};
	};
	const auto original = descriptor(kContributorGenerationOne, "test.invoke", "test.slot");
	const auto replacement = descriptor(kContributorGenerationTwo, "test.invoke", "test.slot");
	const auto first = registry.Register(original, [&] {
		EXPECT_TRUE(registry.DisposeOwner(original.owner).Succeeded());
		EXPECT_FALSE(registry.Find(original.id));
		EXPECT_FALSE(registry.ResolveSurface(EWorkbenchCommandSurface::Menu, "test.slot"));
		EXPECT_FALSE(registry.ResolveLegacyFunctionCode(1234));
		EXPECT_TRUE(registry.Register(replacement, [] {
			return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, "second" };
		}).Succeeded());
		return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, "first" };
	});
	ASSERT_TRUE(first.Succeeded());
	const auto rejected = registry.Register(descriptor(kContributorGenerationTwo, "other.invoke", "other.slot"));
	EXPECT_EQ(EWorkbenchCommandRegistrationStatus::Conflict, rejected.status);
	EXPECT_EQ(first.revision, rejected.revision);
	EXPECT_FALSE(registry.ResolveSurface(EWorkbenchCommandSurface::Menu, "other.slot"));
	EXPECT_EQ("first", registry.Execute(original.id, EnabledContext()).Detail());
	EXPECT_EQ(first.revision + 2, registry.Revision());
	EXPECT_EQ(EWorkbenchCommandRegistrationStatus::NotApplicable, registry.DisposeOwner(original.owner).status);
	const auto current = registry.Find(original.id);
	ASSERT_TRUE(current);
	EXPECT_EQ(replacement.owner, current->owner);
	for (const auto surface : { EWorkbenchCommandSurface::Menu, EWorkbenchCommandSurface::Keybinding }) {
		const auto slot = registry.ResolveSurface(surface, "test.slot");
		ASSERT_TRUE(slot);
		EXPECT_EQ(original.id, slot->commandId);
	}
	EXPECT_EQ(original.id, registry.ResolveLegacyFunctionCode(1234));
	EXPECT_EQ("second", registry.Execute(original.id, EnabledContext()).Detail());
}

TEST(WorkbenchCommandRegistry, CallbackRetirementCanReadTheCommittedRevision)
{
	class Observer final {
	public:
		Observer(WorkbenchCommandRegistry& registry, std::optional<std::uint64_t>& observed)
			: m_registry(registry), m_observed(observed) {}
		~Observer() { m_observed.emplace(m_registry.Revision()); }
	private:
		WorkbenchCommandRegistry& m_registry;
		std::optional<std::uint64_t>& m_observed;
	};

	std::optional<std::uint64_t> observed;
	WorkbenchCommandRegistry registry;
	ASSERT_TRUE(registry.Register(SampleDescriptor(), [observer = std::make_shared<Observer>(registry, observed)] {
		return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} };
	}).Succeeded());
	EXPECT_FALSE(observed);
	const auto disposed = registry.DisposeOwner(kContributorGenerationOne);
	ASSERT_TRUE(disposed.Succeeded());
	ASSERT_TRUE(observed);
	EXPECT_EQ(disposed.revision, *observed);
}

TEST(WorkbenchCommandRegistry, CallbackCopyFailureIsTypedAndDoesNotConsumeRegistration)
{
	class Executor final {
	public:
		explicit Executor(bool& fail) : m_fail(fail) {}
		Executor(const Executor& other) : m_fail(other.m_fail) {
			if (std::exchange(m_fail, false)) throw 17;
		}
		WorkbenchCommandExecutionResult operator()() const {
			return { EWorkbenchCommandExecutionStatus::Succeeded, {} };
		}
	private:
		bool& m_fail;
	};

	bool fail = false;
	WorkbenchCommandRegistry registry;
	const auto command = SampleDescriptor();
	const auto registered = registry.Register(command, Executor(fail));
	ASSERT_TRUE(registered.Succeeded());
	fail = true;
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Failed, registry.Execute(command.id, EnabledContext()).status);
	EXPECT_EQ(registered.revision, registry.Revision());
	EXPECT_FALSE(fail);
	EXPECT_TRUE(registry.Execute(command.id, EnabledContext()).Succeeded());
}

TEST(WorkbenchCommandRegistry, DisabledCommandNeverInvokesExecutorAndUnknownUnsupportedAndThrownAreTyped)
{
	WorkbenchCommandRegistry registry;
	int calls{};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded,
		registry.Register(SampleDescriptor(), [&calls] {
			++calls;
			return workbench::commands::WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} };
		}).status);

	const auto disabled = WithContextValues(EnabledContext(), { { "contributor.enabled", false } });
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Disabled, registry.Execute("sakura.test.contributor.run", disabled).status);
	EXPECT_EQ(0, calls);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::UnknownCommand, registry.Execute("missing.command", EnabledContext()).status);

	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands().status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Unsupported,
		registry.Execute("workbench.view.explorer", EnabledContext()).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Unsupported,
		registry.Execute("workbench.view.extensions", EnabledContext()).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Unsupported,
		registry.Execute("workbench.actions.view.problems", EnabledContext()).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Unsupported,
		registry.Execute("workbench.action.output.toggleOutput", EnabledContext()).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Unsupported,
		registry.Execute("workbench.action.files.openFolder", EnabledContext()).status);

	WorkbenchContextKeySnapshot unavailable;
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::NotApplicable,
		registry.Execute("workbench.actions.view.problems", unavailable).status);

	WorkbenchCommandRegistry failedBuiltin;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, failedBuiltin.RegisterBuiltinCommands({
		.toggleOutput = [] {
			return workbench::commands::WorkbenchCommandExecutionResult{
				EWorkbenchCommandExecutionStatus::Failed, "projection failed" };
		},
	}).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Failed,
		failedBuiltin.Execute("workbench.action.output.toggleOutput", EnabledContext()).status);

	const auto throwing = SampleDescriptor("sakura.test.contributor.throwing",
		"sakura.test.contributor.throwing.palette");
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.Register(throwing, []() -> workbench::commands::WorkbenchCommandExecutionResult {
		throw std::runtime_error("test");
	}).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Failed, registry.Execute("sakura.test.contributor.throwing", EnabledContext()).status);
}

TEST(WorkbenchCommandRegistry, TeXBuildAndViewHaveSeparateEditorActions)
{
	WorkbenchCommandRegistry registry;
	int builds = 0, views = 0;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands({
		.texBuild = [&] { ++builds; return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} }; },
		.texView = [&] { ++views; return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} }; },
	}).status);
	const auto context = EnabledFileCommandContext();
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded, registry.Execute("latex-workshop.view", context).status);
	EXPECT_EQ(0, builds);
	EXPECT_EQ(1, views);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded, registry.Execute("latex-workshop.build", context).status);
	EXPECT_EQ(1, builds);
	EXPECT_EQ(1, views);
}

TEST(WorkbenchCommandRegistry, RegistersExactMarkdownCommandIdsWithTheirOwnExecutors)
{
	WorkbenchCommandRegistry registry;
	std::array<int, 10> calls{};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands({
		.markdownShowPreview = [&calls] { ++calls[0]; return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} }; },
		.markdownShowPreviewToSide = [&calls] { ++calls[1]; return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} }; },
		.markdownShowLockedPreviewToSide = [&calls] { ++calls[2]; return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} }; },
		.markdownShowSource = [&calls] { ++calls[3]; return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} }; },
		.markdownShowPreviewSecuritySelector = [&calls] { ++calls[4]; return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} }; },
		.markdownPreviewRefresh = [&calls] { ++calls[5]; return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} }; },
		.markdownPreviewToggleLock = [&calls] { ++calls[6]; return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} }; },
		.markdownReopenAsPreview = [&calls] { ++calls[7]; return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} }; },
		.markdownReopenAsSource = [&calls] { ++calls[8]; return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} }; },
		.markdownTogglePreview = [&calls] { ++calls[9]; return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} }; },
	}).status);

	constexpr std::array commandIds{
		"markdown.showPreview",
		"markdown.showPreviewToSide",
		"markdown.showLockedPreviewToSide",
		"markdown.showSource",
		"markdown.showPreviewSecuritySelector",
		"markdown.preview.refresh",
		"markdown.preview.toggleLock",
		"markdown.reopenAsPreview",
		"markdown.reopenAsSource",
		"markdown.togglePreview",
	};
	const auto context = EnabledFileCommandContext();
	for (std::size_t index = 0; index < commandIds.size(); ++index) {
		const auto descriptor = registry.Find(commandIds[index]);
		ASSERT_TRUE(descriptor.has_value()) << commandIds[index];
		EXPECT_EQ(EWorkbenchCommandExecutorTarget::Editor, descriptor->executorTarget);
		EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
			registry.Execute(commandIds[index], context).status) << commandIds[index];
		EXPECT_EQ(1, calls[index]) << commandIds[index];
	}
}

TEST(WorkbenchCommandRegistry, MarkdownDefaultKeybindingsUseOnlyVsCodeCommandSlots)
{
	WorkbenchCommandRegistry registry;
	ASSERT_TRUE(registry.RegisterBuiltinCommands().Succeeded());
	const auto side = registry.ResolveSurface(EWorkbenchCommandSurface::Keybinding,
		"markdown.showPreviewToSide.key");
	ASSERT_TRUE(side.has_value());
	EXPECT_EQ("markdown.showPreviewToSide", side->commandId);
	const auto toggle = registry.ResolveSurface(EWorkbenchCommandSurface::Keybinding,
		"markdown.togglePreview.key");
	ASSERT_TRUE(toggle.has_value());
	EXPECT_EQ("markdown.togglePreview", toggle->commandId);
	EXPECT_FALSE(registry.ResolveSurface(EWorkbenchCommandSurface::Keybinding,
		"markdown.showPreview.key").has_value());
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Unsupported,
		registry.Execute("markdown.showPreview", EnabledFileCommandContext()).status);
}

namespace {

WorkbenchContextKeySnapshot GitRepositoryContext()
{
	// `git.*` is gated on `gitOpenRepositoryCount != 0`, which the core context
	// projection owns because this product's Git provider is native.
	return WithContextValues(EnabledContext(), { { "gitOpenRepositoryCount", std::int64_t{ 1 } } });
}

WorkbenchCommandExecutionResult Succeeded()
{
	return { EWorkbenchCommandExecutionStatus::Succeeded, {} };
}

} // namespace

TEST(WorkbenchCommandRegistry, DeliversTheArgumentsPayloadToGitResourceCommands)
{
	WorkbenchCommandRegistry registry;
	std::map<std::string, std::string> received;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterGitCommands({
		.stage = [&received](std::string_view arguments) {
			received.emplace("git.stage", arguments); return Succeeded(); },
		.unstage = [&received](std::string_view arguments) {
			received.emplace("git.unstage", arguments); return Succeeded(); },
		.clean = [&received](std::string_view arguments) {
			received.emplace("git.clean", arguments); return Succeeded(); },
	}).status);

	// A resource-scoped command is meaningless without its rows, so the payload
	// has to reach the executor byte for byte rather than being dropped en route.
	constexpr std::string_view payload = R"([{"group":"workingTree","path":"src/a.cpp","untracked":false,"deleted":false}])";
	const auto context = GitRepositoryContext();
	for (const auto* commandId : { "git.stage", "git.unstage", "git.clean" }) {
		EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
			registry.Execute(commandId, context, payload).status) << commandId;
		ASSERT_TRUE(received.contains(commandId)) << commandId;
		EXPECT_EQ(payload, received[commandId]) << commandId;
	}
}

TEST(WorkbenchCommandRegistry, DeliversTheOptionalPostCommitPayloadToGitCommit)
{
	WorkbenchCommandRegistry registry;
	std::optional<std::string> received;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterGitCommands({
		.commit = [&received](std::string_view arguments) {
			received = arguments; return Succeeded(); },
	}).status);

	constexpr std::string_view payload = "[\"git.push\"]";
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("git.commit", GitRepositoryContext(), payload).status);
	ASSERT_TRUE(received.has_value());
	EXPECT_EQ(payload, *received);
}

TEST(WorkbenchCommandRegistry, TheArgumentLessOverloadDeliversAnEmptyPayload)
{
	WorkbenchCommandRegistry registry;
	std::optional<std::string> received;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterGitCommands({
		.stage = [&received](std::string_view arguments) { received = arguments; return Succeeded(); },
	}).status);

	// Every surface but the SCM view invokes without arguments; that is an empty
	// selection the command reports as not applicable, not a malformed payload.
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("git.stage", GitRepositoryContext()).status);
	ASSERT_TRUE(received.has_value());
	EXPECT_TRUE(received->empty());
}

TEST(WorkbenchCommandRegistry, GitGroupCommandsIgnoreAnArgumentsPayload)
{
	WorkbenchCommandRegistry registry;
	int calls = 0;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterGitCommands({
		.stageAll = [&calls] { ++calls; return Succeeded(); },
		.unstageAll = [&calls] { ++calls; return Succeeded(); },
		.cleanAll = [&calls] { ++calls; return Succeeded(); },
	}).status);

	// Upstream's group-scoped handlers take only the repository, so binding them
	// to an argument-less executor is the faithful shape; a payload aimed at one
	// of them is simply not part of its contract.
	const auto context = GitRepositoryContext();
	for (const auto* commandId : { "git.stageAll", "git.unstageAll", "git.cleanAll" }) {
		EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
			registry.Execute(commandId, context, R"([{"group":"index","path":"a.txt"}])").status) << commandId;
	}
	EXPECT_EQ(3, calls);
}

TEST(WorkbenchCommandRegistry, AnUnboundGitCommandIsUnsupportedRatherThanASilentNoOp)
{
	WorkbenchCommandRegistry registry;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterGitCommands({}).status);

	const auto context = GitRepositoryContext();
	for (const auto* commandId : { "git.stage", "git.unstage", "git.clean",
			"git.stageAll", "git.unstageAll", "git.cleanAll" }) {
		const auto descriptor = registry.Find(commandId);
		ASSERT_TRUE(descriptor.has_value()) << commandId;
		EXPECT_EQ("gitOpenRepositoryCount != 0 && !remoteName", descriptor->whenClause) << commandId;
		EXPECT_EQ(EWorkbenchCommandExecutionStatus::Unsupported,
			registry.Execute(commandId, context).status) << commandId;
	}
	// With the count published as zero the whole batch is out of scope, not
	// merely disabled.
	const auto noRepository = WithContextValues(EnabledContext(), { { "gitOpenRepositoryCount", std::int64_t{ 0 } } });
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::NotApplicable,
		registry.Execute("git.stage", noRepository).status);

	// An *absent* key is a different fact and must not be mistaken for zero:
	// upstream evaluates `!=` loosely, so `undefined != 0` is true and the clause
	// matches. The core projection always publishes the key, so production never
	// reaches this state; the assertion pins the semantics rather than blessing it.
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Unsupported,
		registry.Execute("git.stage", EnabledContext()).status);
}

TEST(WorkbenchCommandRegistry, GitStagingCommandsCarryUpstreamTitlesAndPaletteSlots)
{
	WorkbenchCommandRegistry registry;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterGitCommands({}).status);

	// `extensions/git/package.nls.json` titles under the `Git` category every one
	// of these commands declares in `package.json`.
	const std::map<std::string, std::string> titles{
		{ "git.stage", "Git: Stage Changes" },
		{ "git.stageAll", "Git: Stage All Changes" },
		{ "git.unstage", "Git: Unstage Changes" },
		{ "git.unstageAll", "Git: Unstage All Changes" },
		{ "git.clean", "Git: Discard Changes" },
		{ "git.cleanAll", "Git: Discard All Changes" },
	};
	for (const auto& [commandId, title] : titles) {
		const auto descriptor = registry.Find(commandId);
		ASSERT_TRUE(descriptor.has_value()) << commandId;
		EXPECT_EQ(title, descriptor->title) << commandId;
		const auto slot = registry.ResolveSurface(EWorkbenchCommandSurface::CommandPalette, commandId + ".palette");
		ASSERT_TRUE(slot.has_value()) << commandId;
		EXPECT_EQ(commandId, slot->commandId) << commandId;
	}
}

TEST(WorkbenchCommandRegistry, GitCloneRecursiveIsAnAlwaysAvailableRepositoryCreationCommand)
{
	WorkbenchCommandRegistry registry;
	int calls{};
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterGitCommands({
		.cloneRecursive = [&calls] { ++calls; return Succeeded(); },
	}).status);

	const auto descriptor = registry.Find("git.cloneRecursive");
	ASSERT_TRUE(descriptor.has_value());
	// `command.cloneRecursive` in the Git extension is `Clone (Recursive)`;
	// it is the distinct command linked by the SCM empty-workbench welcome view.
	EXPECT_EQ("Git: Clone (Recursive)", descriptor->title);
	EXPECT_EQ("workbenchReady && !remoteName", descriptor->whenClause);
	const auto slot = registry.ResolveSurface(
		EWorkbenchCommandSurface::CommandPalette, "git.cloneRecursive.palette");
	ASSERT_TRUE(slot.has_value());
	EXPECT_EQ("git.cloneRecursive", slot->commandId);

	// Its job is to create a repository, so it must not inherit the regular
	// Git command's `gitOpenRepositoryCount != 0` gate.
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("git.cloneRecursive", EnabledContext()).status);
	EXPECT_EQ(1, calls);
}

TEST(WorkbenchCommandRegistry, ApiCommandsAreRegisteredByTheWorkbenchWithNoSurfaceOfTheirOwn)
{
	WorkbenchCommandRegistry registry;
	std::map<std::string, std::string> received;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterBuiltinCommands({
		.vscodeDiff = [&received](std::string_view arguments) {
			received.emplace("vscode.diff", arguments); return Succeeded(); },
		.vscodeOpen = [&received](std::string_view arguments) {
			received.emplace("vscode.open", arguments); return Succeeded(); },
		.vscodeOpenFolder = [&received](std::string_view arguments) {
			received.emplace("vscode.openFolder", arguments); return Succeeded(); },
	}).status);

	// Upstream registers these in `workbench/api/common/apiCommands.ts` through
	// `CommandsRegistry` alone: no `MenuRegistry` contribution, no category, and
	// no keybinding. A palette slot here would put a raw URI-taking command in
	// front of a user who has no way to supply one.
	const std::map<std::string, std::string> titles{
		{ "vscode.diff", "Opens the provided resources in the diff editor to compare their contents." },
		{ "vscode.open", "Opens the provided resource in the editor." },
		{ "vscode.openFolder", "Opens a folder as a workspace." },
	};
	const std::map<std::string, std::string_view> payloads{
		{ "vscode.diff", R"(["git:/C:/repo/a.cpp?%7B%22ref%22%3A%22HEAD%22%7D","file:///C:/repo/a.cpp"])" },
		{ "vscode.open", R"(["git:/C:/repo/a.cpp?%7B%22ref%22%3A%22HEAD%22%7D","file:///C:/repo/a.cpp"])" },
		// The SCM ViewWelcome invokes `vscode.openFolder` without an operand, so
		// the native handler opens its folder picker rather than inventing a URI.
		{ "vscode.openFolder", "" },
	};
	const auto context = EnabledContext();
	for (const auto& [commandId, title] : titles) {
		const auto descriptor = registry.Find(commandId);
		ASSERT_TRUE(descriptor.has_value()) << commandId;
		EXPECT_EQ(title, descriptor->title) << commandId;
		EXPECT_TRUE(descriptor->surfaceBindings.empty()) << commandId;
		// Local URI executors work even when no repository is open.
		EXPECT_EQ("workbenchReady && !remoteName", descriptor->whenClause) << commandId;

		const std::string_view payload = payloads.at(commandId);
		EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
			registry.Execute(commandId, context, payload).status) << commandId;
		ASSERT_TRUE(received.contains(commandId)) << commandId;
		EXPECT_EQ(payload, received[commandId]) << commandId;
	}
}

TEST(WorkbenchCommandRegistry, GitOpenChangeIsAResourceScopedGitCommandLikeStage)
{
	WorkbenchCommandRegistry registry;
	std::optional<std::string> received;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, registry.RegisterGitCommands({
		.openChange = [&received](std::string_view arguments) { received = arguments; return Succeeded(); },
	}).status);

	const auto descriptor = registry.Find("git.openChange");
	ASSERT_TRUE(descriptor.has_value());
	// `command.openChange` in `extensions/git/package.nls.json`, under the `Git`
	// category `package.json` declares for it.
	EXPECT_EQ("Git: Open Changes", descriptor->title);
	EXPECT_EQ("gitOpenRepositoryCount != 0 && !remoteName", descriptor->whenClause);
	const auto slot = registry.ResolveSurface(
		EWorkbenchCommandSurface::CommandPalette, "git.openChange.palette");
	ASSERT_TRUE(slot.has_value());
	EXPECT_EQ("git.openChange", slot->commandId);

	// It names rows exactly as the staging commands do, because upstream's
	// handler takes the same `SourceControlResourceState[]`.
	constexpr std::string_view payload = R"([{"group":"index","path":"src/a.cpp","untracked":false,"deleted":false}])";
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
		registry.Execute("git.openChange", GitRepositoryContext(), payload).status);
	ASSERT_TRUE(received.has_value());
	EXPECT_EQ(payload, *received);

	// Unbound it is the same typed `Unsupported` every other Git command is, not
	// a silent no-op that would look like a diff the user simply cannot see.
	WorkbenchCommandRegistry unbound;
	ASSERT_EQ(EWorkbenchCommandRegistrationStatus::Succeeded, unbound.RegisterGitCommands({}).status);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Unsupported,
		unbound.Execute("git.openChange", GitRepositoryContext(), payload).status);
}

namespace {

using workbench::commands::ApiDiffArguments;
using workbench::commands::ApiOpenArguments;
using workbench::commands::BuildApiDiffArguments;
using workbench::commands::BuildApiOpenArguments;
using workbench::commands::ParseApiDiffArguments;
using workbench::commands::ParseApiOpenArguments;

} // namespace

TEST(ApiCommandArguments, DiffCarriesBothSidesAndUpstreamsTitle)
{
	const ApiDiffArguments arguments{ L"git:///C:/repo/a.cpp?x", L"file:///C:/repo/a.cpp", L"Open" };
	const auto encoded = BuildApiDiffArguments(arguments);
	EXPECT_EQ(R"(["git:///C:/repo/a.cpp?x","file:///C:/repo/a.cpp","Open"])", encoded);

	const auto parsed = ParseApiDiffArguments(encoded);
	ASSERT_TRUE(parsed.has_value());
	EXPECT_EQ(arguments, *parsed);
}

TEST(ApiCommandArguments, DiffAcceptsAnAbsentTitleButNeverOneSide)
{
	const auto twoElements = ParseApiDiffArguments(R"(["left","right"])");
	ASSERT_TRUE(twoElements.has_value());
	EXPECT_TRUE(twoElements->title.empty());

	// A comparison needs both sides; one URI is not a shorter `vscode.diff`.
	EXPECT_FALSE(ParseApiDiffArguments(R"(["left"])").has_value());
	EXPECT_FALSE(ParseApiDiffArguments("[]").has_value());
	EXPECT_FALSE(ParseApiDiffArguments(R"(["a","b","c","d"])").has_value());
	EXPECT_FALSE(ParseApiDiffArguments(R"(["a","b"] x)").has_value());
	EXPECT_FALSE(ParseApiDiffArguments(R"(["a",5])").has_value());
	EXPECT_FALSE(ParseApiDiffArguments("").has_value());
}

TEST(ApiCommandArguments, OpenKeepsAnAbsentOverrideApartFromAFalseOne)
{
	// `JSON.stringify({ override: undefined })` is `{}`, so absent travels as an
	// empty object rather than as a member whose value is null.
	const ApiOpenArguments absent{ L"file:///C:/repo/a.cpp", std::nullopt, L"Open" };
	EXPECT_EQ(R"(["file:///C:/repo/a.cpp",{},"Open"])", BuildApiOpenArguments(absent));

	// The built-in Git provider sets `false` for a both-modified merge resource,
	// which forces the default text editor. That is a different request.
	const ApiOpenArguments forced{ L"file:///C:/repo/a.cpp", false, L"Open" };
	const auto encoded = BuildApiOpenArguments(forced);
	EXPECT_EQ(R"(["file:///C:/repo/a.cpp",{"override":false},"Open"])", encoded);

	const auto parsedAbsent = ParseApiOpenArguments(BuildApiOpenArguments(absent));
	ASSERT_TRUE(parsedAbsent.has_value());
	EXPECT_EQ(absent, *parsedAbsent);

	const auto parsedForced = ParseApiOpenArguments(encoded);
	ASSERT_TRUE(parsedForced.has_value());
	EXPECT_EQ(forced, *parsedForced);
	EXPECT_NE(*parsedAbsent, *parsedForced);
}

TEST(ApiCommandArguments, OpenNeedsOnlyItsResourceAndRefusesAnythingElse)
{
	const auto bare = ParseApiOpenArguments(R"(["file:///C:/a.cpp"])");
	ASSERT_TRUE(bare.has_value());
	EXPECT_FALSE(bare->overrideEditor.has_value());
	EXPECT_TRUE(bare->label.empty());

	EXPECT_FALSE(ParseApiOpenArguments("[]").has_value());
	// A show option this command does not define is a request it cannot honour.
	EXPECT_FALSE(ParseApiOpenArguments(R"(["a",{"preview":true}])").has_value());
	EXPECT_FALSE(ParseApiOpenArguments(R"(["a",{"override":1}])").has_value());
	EXPECT_FALSE(ParseApiOpenArguments(R"(["a","b"])").has_value());
	EXPECT_FALSE(ParseApiOpenArguments(R"(["a",{},"b","c"])").has_value());
}

TEST(ApiCommandArguments, EscapedLimitAndOmittedOptionsAreBoundedIndependently)
{
	std::string encoded;
	for (std::size_t i = 0; i < workbench::commands::kMaximumApiCommandStringLength; ++i) {
		encoded += R"(\u0061)";
	}
	const auto parsed = ParseApiOpenArguments("[  \"" + encoded + R"(",{"\u006fverride":false},"x"])");
	ASSERT_TRUE(parsed);
	EXPECT_EQ(workbench::commands::kMaximumApiCommandStringLength, parsed->resourceUri.size());
	EXPECT_EQ(false, parsed->overrideEditor);
	EXPECT_EQ(L"x", parsed->label);
	EXPECT_FALSE(ParseApiOpenArguments(R"(["file",{} ,")" + encoded + R"(\u0061"])"));
	EXPECT_FALSE(ParseApiDiffArguments(R"(["a","b",")" + encoded + R"(x"])"));
	EXPECT_FALSE(ParseApiOpenArguments(R"(["file",{"override":true,"override":false}])"));
	EXPECT_FALSE(ParseApiOpenArguments(R"(["file",{},])"));
	EXPECT_FALSE(ParseApiDiffArguments(R"(["a","b",])"));
}

TEST(ApiCommandArguments, AnOverLongStringIsRefusedRatherThanTruncated)
{
	const std::string overLong(workbench::commands::kMaximumApiCommandStringLength + 1, 'a');
	EXPECT_FALSE(ParseApiDiffArguments(R"([")" + overLong + R"(","b"])").has_value());
	EXPECT_TRUE(ParseApiDiffArguments(R"([")" + overLong.substr(1) + R"(","b"])").has_value());
}

TEST(WorkbenchCommandRegistry, MaximizedPanelSharesPaletteAndPanelTitleWithoutDefaultKeybinding)
{
	constexpr auto id = "workbench.action.toggleMaximizedPanel";
	WorkbenchCommandRegistry registry;
	int calls = 0;
	ASSERT_TRUE(registry.RegisterBuiltinCommands({
		.toggleMaximizedPanel = [&calls]() {
			++calls;
			return WorkbenchCommandExecutionResult{ EWorkbenchCommandExecutionStatus::Succeeded, {} };
		},
	}).Succeeded());
	const auto descriptor = registry.Find(id);
	ASSERT_TRUE(descriptor.has_value());
	EXPECT_EQ("Toggle Maximized Panel", descriptor->title);
	EXPECT_EQ(STR_WORKBENCH_COMMAND_TOGGLE_MAXIMIZED_PANEL, descriptor->titleResourceId);
	EXPECT_EQ(EWorkbenchCommandExecutorTarget::Layout, descriptor->executorTarget);
	ASSERT_EQ(3u, descriptor->surfaceBindings.size());
	for (const auto& [surface, slot] : {
		std::pair{ EWorkbenchCommandSurface::CommandPalette, "workbench.action.toggleMaximizedPanel.palette" },
		std::pair{ EWorkbenchCommandSurface::Menu, "workbench.action.toggleMaximizedPanel.panelTitle" },
	}) {
		const auto resolved = registry.ResolveSurface(surface, slot);
		ASSERT_TRUE(resolved.has_value());
		EXPECT_EQ(id, resolved->commandId);
		EXPECT_FALSE(resolved->binding.legacyFunctionCode.has_value());
		EXPECT_EQ(EWorkbenchCommandExecutionStatus::Succeeded,
			registry.Execute(resolved->commandId, EnabledContext()).status);
	}
	EXPECT_EQ(2, calls);
	const auto key = registry.ResolveSurface(EWorkbenchCommandSurface::Keybinding,
		"workbench.action.toggleMaximizedPanel.key");
	ASSERT_TRUE(key.has_value());
	EXPECT_EQ(id, key->commandId);
	EXPECT_EQ(30999, key->binding.legacyFunctionCode);
	EXPECT_EQ(id, registry.ResolveLegacyFunctionCode(30999));
	EXPECT_EQ(static_cast<int>(F_TOGGLE_MAXIMIZED_PANEL), key->binding.legacyFunctionCode);
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::NotApplicable,
		registry.Execute(id, WorkbenchContextKeySnapshot{}).status);
	EXPECT_EQ(2, calls);

	WorkbenchCommandRegistry unsupported;
	ASSERT_TRUE(unsupported.RegisterBuiltinCommands().Succeeded());
	EXPECT_EQ(EWorkbenchCommandExecutionStatus::Unsupported,
		unsupported.Execute(id, EnabledContext()).status);
}
