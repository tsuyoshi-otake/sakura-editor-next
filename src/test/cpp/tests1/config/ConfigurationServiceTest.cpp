/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"
#include "TestSubscription.h"

#include "config/BuiltinConfigurationDescriptors.h"
#include "config/CConfigurationService.h"

#include <iterator>
#include <algorithm>
#include <atomic>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

using config::BuiltinConfigurationDescriptors;
using config::CConfigurationService;
using config::ConfigurationChange;
using config::ConfigurationDescriptor;
using config::ConfigurationEntry;
using config::ConfigurationReplaceSources;
using config::ConfigurationReplaceSource;
using config::ConfigurationResult;
using config::ConfigurationSource;
using config::ConfigurationSourceReplacement;
using config::ConfigurationTarget;
using config::ConfigurationUpdate;
using config::ConfigurationValue;
using config::EConfigurationOutcome;
using config::EConfigurationScope;

ConfigurationTarget Target(std::wstring profile = L"default", const wchar_t* workspace = nullptr, const wchar_t* folder = nullptr, const wchar_t* language = nullptr)
{
	const auto parse = [](const wchar_t* text) -> std::optional<platform::uri::Uri> {
		if (!text) return std::nullopt;
		auto parsed = platform::uri::Uri::Parse(text);
		EXPECT_TRUE(parsed);
		return std::move(parsed).ToOptional();
	};
	return { std::move(profile), parse(workspace), parse(folder),
		language ? std::optional<std::wstring>(language) : std::nullopt };
}
ConfigurationSource Source(EConfigurationScope scope, const ConfigurationTarget& target = {}, std::string id = "test", std::int32_t priority = 0)
{
	return { scope, target, std::move(id), priority };
}

CConfigurationService Service()
{
	return CConfigurationService({
		{ "editor.tabSize", ConfigurationValue(4), { EConfigurationScope::Application, EConfigurationScope::Profile, EConfigurationScope::Workspace, EConfigurationScope::Folder, EConfigurationScope::LanguageOverride } },
		{ "editor.lineHeight", ConfigurationValue(20), { EConfigurationScope::Application, EConfigurationScope::Profile, EConfigurationScope::Workspace, EConfigurationScope::Folder, EConfigurationScope::LanguageOverride } },
	});
}

std::int64_t Integer(const CConfigurationService& service, const ConfigurationTarget& target, const char* key = "editor.tabSize")
{
	auto result = service.GetValue(key, target);
	EXPECT_EQ(EConfigurationOutcome::Applied, result.outcome);
	EXPECT_TRUE(result.value.has_value());
	return std::get<std::int64_t>(result.value->Value());
}

ConfigurationResult Apply(CConfigurationService& service, EConfigurationScope scope, const ConfigurationTarget& target, int value, const char* operation, std::optional<std::uint64_t> expected = std::nullopt)
{
	return service.Update({ Source(scope, target), "editor.tabSize", ConfigurationValue(value), operation, expected });
}

} // namespace

TEST(ConfigurationService, ReturnsDescriptorDefaultAndDetailedInspection)
{
	auto service = Service();
	const auto target = Target();

	EXPECT_EQ(4, Integer(service, target));
	auto inspected = service.Inspect("editor.tabSize", target);
	ASSERT_EQ(EConfigurationOutcome::Applied, inspected.outcome);
	ASSERT_EQ(1U, inspected.provenance.size());
	EXPECT_EQ(EConfigurationScope::Default, inspected.provenance.front().scope);
	EXPECT_EQ("descriptor", inspected.provenance.front().sourceId);
}

TEST(ConfigurationService, GitAutoStashIsBooleanAndScopedToTheRepositoryFolder)
{
	CConfigurationService service(BuiltinConfigurationDescriptors());
	const auto workspace = Target(L"default", L"file:///C:/work/project.code-workspace");
	const auto first = Target(L"default", L"file:///C:/work/project.code-workspace", L"file:///C:/work/one");
	const auto second = Target(L"default", L"file:///C:/work/project.code-workspace", L"file:///C:/work/two");
	const auto enabled = [&](const ConfigurationTarget& target) {
		const auto result = service.GetValue("git.autoStash", target);
		EXPECT_EQ(EConfigurationOutcome::Applied, result.outcome);
		return result.value && std::get<bool>(result.value->Value());
	};
	EXPECT_FALSE(enabled(first));
	ASSERT_EQ(EConfigurationOutcome::Applied, service.Update({
		Source(EConfigurationScope::Workspace, workspace, "workspace"), "git.autoStash",
		ConfigurationValue(true), "auto-stash-workspace" }).outcome);
	ASSERT_EQ(EConfigurationOutcome::Applied, service.Update({
		Source(EConfigurationScope::Folder, first, "one"), "git.autoStash",
		ConfigurationValue(false), "auto-stash-folder" }).outcome);
	EXPECT_FALSE(enabled(first));
	EXPECT_TRUE(enabled(second));
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Folder, second, "two"), "git.autoStash",
		ConfigurationValue(L"true"), "auto-stash-not-boolean" }).outcome);
}

TEST(ConfigurationService, BuiltinTerminalTabSettingsReadAsOneCoherentSnapshot)
{
	CConfigurationService service(BuiltinConfigurationDescriptors());
	const std::vector<std::string> keys {
		"terminal.integrated.tabs.title",
		"terminal.integrated.tabs.description",
		"terminal.integrated.tabs.separator",
		"terminal.integrated.tabs.allowAgentCliTitle",
		"terminal.integrated.tabs.enabled",
		"terminal.integrated.tabs.hideCondition",
		"terminal.integrated.tabs.showActiveTerminal",
		"terminal.integrated.tabs.showActions",
		"terminal.integrated.tabs.location",
	};
	const auto read = service.ReadSnapshot(keys, Target());
	ASSERT_EQ(EConfigurationOutcome::Applied, read.outcome);
	ASSERT_TRUE(read.snapshot);
	ASSERT_EQ(keys.size(), read.snapshot->values.size());
	EXPECT_EQ(L"${process}", std::get<std::wstring>(read.snapshot->values[0].Value()));
	EXPECT_EQ(L"${task}${separator}${local}${separator}${cwdFolder}",
		std::get<std::wstring>(read.snapshot->values[1].Value()));
	EXPECT_EQ(L" - ", std::get<std::wstring>(read.snapshot->values[2].Value()));
	EXPECT_TRUE(std::get<bool>(read.snapshot->values[3].Value()));
	EXPECT_TRUE(std::get<bool>(read.snapshot->values[4].Value()));
	EXPECT_EQ(L"singleTerminal", std::get<std::wstring>(read.snapshot->values[5].Value()));
	EXPECT_EQ(L"singleTerminalOrNarrow", std::get<std::wstring>(read.snapshot->values[6].Value()));
	EXPECT_EQ(L"singleTerminalOrNarrow", std::get<std::wstring>(read.snapshot->values[7].Value()));
	EXPECT_EQ(L"right", std::get<std::wstring>(read.snapshot->values[8].Value()));
}

TEST(ConfigurationService, BuiltinMinimapSettingsMatchUpstreamDefaultsAndBounds)
{
	CConfigurationService service(BuiltinConfigurationDescriptors());
	const std::vector<std::string> keys{
		"editor.minimap.enabled",
		"editor.minimap.autohide",
		"editor.minimap.side",
		"editor.minimap.size",
		"editor.minimap.showSlider",
		"editor.minimap.renderCharacters",
		"editor.minimap.maxColumn",
		"editor.minimap.scale",
	};
	const auto profile = Target();
	const auto read = service.ReadSnapshot(keys, profile);
	ASSERT_EQ(EConfigurationOutcome::Applied, read.outcome);
	ASSERT_TRUE(read.snapshot);
	ASSERT_EQ(keys.size(), read.snapshot->values.size());
	EXPECT_TRUE(std::get<bool>(read.snapshot->values[0].Value()));
	EXPECT_EQ(L"none", std::get<std::wstring>(read.snapshot->values[1].Value()));
	EXPECT_EQ(L"right", std::get<std::wstring>(read.snapshot->values[2].Value()));
	EXPECT_EQ(L"proportional", std::get<std::wstring>(read.snapshot->values[3].Value()));
	EXPECT_EQ(L"mouseover", std::get<std::wstring>(read.snapshot->values[4].Value()));
	EXPECT_TRUE(std::get<bool>(read.snapshot->values[5].Value()));
	EXPECT_EQ(120, std::get<std::int64_t>(read.snapshot->values[6].Value()));
	EXPECT_EQ(1, std::get<std::int64_t>(read.snapshot->values[7].Value()));

	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "editor.minimap.maxColumn",
		ConfigurationValue(0), "minimap-column-too-small" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "editor.minimap.scale",
		ConfigurationValue(4), "minimap-scale-too-large" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "editor.minimap.size",
		ConfigurationValue(L"cover"), "minimap-size-invalid" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidScope, service.Update({
		Source(EConfigurationScope::Application, {}), "editor.minimap.enabled",
		ConfigurationValue(false), "minimap-application-scope" }).outcome);
}

TEST(ConfigurationService, BuiltinIndentationGuidesMatchTheUpstreamDefault)
{
	CConfigurationService service(BuiltinConfigurationDescriptors());
	const auto profile = Target();
	const auto lookup = service.GetValue("editor.guides.indentation", profile);
	ASSERT_EQ(EConfigurationOutcome::Applied, lookup.outcome);
	ASSERT_TRUE(lookup.value.has_value());
	EXPECT_TRUE(std::get<bool>(lookup.value->Value()));

	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "editor.guides.indentation",
		ConfigurationValue(L"always"), "indent-guides-not-boolean" }).outcome);
}

TEST(ConfigurationService, BuiltinTerminalScrollbackMatchesUpstreamDefaultAndStaysBounded)
{
	CConfigurationService service(BuiltinConfigurationDescriptors());
	const auto profile = Target();
	const auto initial = service.GetValue("terminal.integrated.scrollback", profile);
	ASSERT_EQ(EConfigurationOutcome::Applied, initial.outcome);
	ASSERT_TRUE(initial.value.has_value());
	EXPECT_EQ(1000, std::get<std::int64_t>(initial.value->Value()));

	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({
		Source(EConfigurationScope::Profile, profile), "terminal.integrated.scrollback",
		ConfigurationValue(0), "terminal-scrollback-zero" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({
		Source(EConfigurationScope::Profile, profile), "terminal.integrated.scrollback",
		ConfigurationValue(100000), "terminal-scrollback-maximum" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "terminal.integrated.scrollback",
		ConfigurationValue(-1), "terminal-scrollback-negative" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "terminal.integrated.scrollback",
		ConfigurationValue(100001), "terminal-scrollback-over-maximum" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidScope, service.Update({
		Source(EConfigurationScope::Application, {}), "terminal.integrated.scrollback",
		ConfigurationValue(1000), "terminal-scrollback-application" }).outcome);
}

TEST(ConfigurationService, BuiltinActivityBarLocationIsWindowScopedAndBounded)
{
	CConfigurationService service(BuiltinConfigurationDescriptors());
	const auto profile = Target();

	auto initial = service.GetValue("workbench.activityBar.location", profile);
	ASSERT_EQ(EConfigurationOutcome::Applied, initial.outcome);
	ASSERT_TRUE(initial.value.has_value());
	EXPECT_EQ(L"default", std::get<std::wstring>(initial.value->Value()));

	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({
		Source(EConfigurationScope::Profile, profile), "workbench.activityBar.location",
		ConfigurationValue(L"top"), "activity-bar-top" }).outcome);
	EXPECT_EQ(L"top", std::get<std::wstring>(service.GetValue(
		"workbench.activityBar.location", profile).value->Value()));

	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({
		Source(EConfigurationScope::Workspace, Target(L"default", L"file:///C:/work")),
		"workbench.activityBar.location", ConfigurationValue(L"bottom"), "activity-bar-bottom" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Folder, Target(L"default", L"file:///C:/work", L"file:///C:/work/folder")),
		"workbench.activityBar.location", ConfigurationValue(L"hidden"), "activity-bar-hidden" }).outcome);

	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "workbench.activityBar.location",
		ConfigurationValue(L"side"), "activity-bar-invalid-enum" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "workbench.activityBar.location",
		ConfigurationValue(L"default!!"), "activity-bar-invalid-length" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidScope, service.Update({
		Source(EConfigurationScope::Application, {}), "workbench.activityBar.location",
		ConfigurationValue(L"top"), "activity-bar-application" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidScope, service.Update({
		Source(EConfigurationScope::LanguageOverride, Target(L"default", nullptr, nullptr, L"cpp")),
		"workbench.activityBar.location", ConfigurationValue(L"top"), "activity-bar-language" }).outcome);
}

TEST(ConfigurationService, BuiltinProblemsAutoRevealMatchesUpstreamDefaultAndScope)
{
	CConfigurationService service(BuiltinConfigurationDescriptors());
	const auto profile = Target();

	const auto initial = service.GetValue("problems.autoReveal", profile);
	ASSERT_EQ(EConfigurationOutcome::Applied, initial.outcome);
	ASSERT_TRUE(initial.value.has_value());
	EXPECT_EQ(true, std::get<bool>(initial.value->Value()));

	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({
		Source(EConfigurationScope::Workspace, Target(L"default", L"file:///C:/work")),
		"problems.autoReveal", ConfigurationValue(false), "problems-autoreveal-workspace" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "problems.autoReveal",
		ConfigurationValue(L"true"), "problems-autoreveal-string" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidScope, service.Update({
		Source(EConfigurationScope::Application, {}), "problems.autoReveal",
		ConfigurationValue(true), "problems-autoreveal-application" }).outcome);
	// The sibling keys stay unregistered: surfaces for them do not exist here.
	EXPECT_EQ(EConfigurationOutcome::InvalidKey, service.Update({
		Source(EConfigurationScope::Profile, profile), "problems.defaultViewMode",
		ConfigurationValue(L"tree"), "problems-viewmode" }).outcome);

	// `problems.sortOrder` accepts only upstream's two enum values.
	const auto sortOrder = service.GetValue("problems.sortOrder", profile);
	ASSERT_EQ(EConfigurationOutcome::Applied, sortOrder.outcome);
	ASSERT_TRUE(sortOrder.value.has_value());
	EXPECT_EQ(L"severity", std::get<std::wstring>(sortOrder.value->Value()));
	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({
		Source(EConfigurationScope::Profile, profile), "problems.sortOrder",
		ConfigurationValue(L"position"), "problems-sortorder" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "problems.sortOrder",
		ConfigurationValue(L"name"), "problems-sortorder-name" }).outcome);

	// `problems.visibility` / `problems.showCurrentInStatus` upstream defaults.
	for (const auto& [key, expectedDefault] : {
			std::pair{ "problems.visibility", true },
			std::pair{ "problems.showCurrentInStatus", false } }) {
		const auto value = service.GetValue(key, profile);
		ASSERT_EQ(EConfigurationOutcome::Applied, value.outcome) << key;
		ASSERT_TRUE(value.value.has_value()) << key;
		EXPECT_EQ(expectedDefault, std::get<bool>(value.value->Value())) << key;
	}
	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({
		Source(EConfigurationScope::Profile, profile), "problems.visibility",
		ConfigurationValue(false), "problems-visibility" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({
		Source(EConfigurationScope::Profile, profile), "problems.showCurrentInStatus",
		ConfigurationValue(true), "problems-showcurrent" }).outcome);
}

TEST(ConfigurationService, ReadSnapshotPreservesRequestOrderAndUsesEffectivePrecedence)
{
	auto service = Service();
	const auto target = Target(L"default", L"file:///C:/work", L"file:///C:/work/folder", L"cpp");

	ASSERT_EQ(EConfigurationOutcome::Applied,
		service.Update({ Source(EConfigurationScope::Application, {}, "application"), "editor.tabSize", ConfigurationValue(3), "application" }).outcome);
	ASSERT_EQ(EConfigurationOutcome::Applied,
		service.Update({ Source(EConfigurationScope::Profile, Target(), "profile"), "editor.tabSize", ConfigurationValue(5), "profile" }).outcome);
	ASSERT_EQ(EConfigurationOutcome::Applied,
		service.Update({ Source(EConfigurationScope::Workspace, Target(L"default", L"file:///C:/work"), "workspace"), "editor.tabSize", ConfigurationValue(6), "workspace" }).outcome);
	ASSERT_EQ(EConfigurationOutcome::Applied,
		service.Update({ Source(EConfigurationScope::Folder, Target(L"default", L"file:///C:/work", L"file:///C:/work/folder"), "folder"), "editor.tabSize", ConfigurationValue(7), "folder" }).outcome);
	ASSERT_EQ(EConfigurationOutcome::Applied,
		service.Update({ Source(EConfigurationScope::LanguageOverride, target, "language"), "editor.tabSize", ConfigurationValue(8), "language" }).outcome);

	const auto read = service.ReadSnapshot({ "editor.tabSize", "editor.lineHeight", "editor.tabSize" }, target);
	ASSERT_EQ(EConfigurationOutcome::Applied, read.outcome);
	ASSERT_TRUE(read.snapshot);
	EXPECT_EQ(5U, read.snapshot->revision);
	ASSERT_EQ(3U, read.snapshot->values.size());
	EXPECT_EQ(8, std::get<std::int64_t>(read.snapshot->values[0].Value()));
	EXPECT_EQ(20, std::get<std::int64_t>(read.snapshot->values[1].Value()));
	EXPECT_EQ(8, std::get<std::int64_t>(read.snapshot->values[2].Value()));
}

TEST(ConfigurationService, ReadSnapshotRejectsUnknownKeysAndInvalidTargetsWithoutPartialValues)
{
	auto service = Service();

	const auto unknown = service.ReadSnapshot({ "editor.tabSize", "provider.futureSetting" }, Target());
	EXPECT_EQ(EConfigurationOutcome::InvalidKey, unknown.outcome);
	EXPECT_FALSE(unknown.snapshot);

	auto folder = platform::uri::Uri::Parse(L"file:///C:/work/folder");
	ASSERT_TRUE(folder.Value().has_value());
	const ConfigurationTarget invalid{ L"default", {}, std::move(folder).TakeValue() };
	const auto invalidTarget = service.ReadSnapshot({ "editor.tabSize" }, invalid);
	EXPECT_EQ(EConfigurationOutcome::InvalidScope, invalidTarget.outcome);
	EXPECT_FALSE(invalidTarget.snapshot);
}

TEST(ConfigurationService, ReadSnapshotRevisionAdvancesOnlyForCommittedStateChanges)
{
	auto service = Service();
	const auto profile = Target();
	const auto language = Target(L"default", nullptr, nullptr, L"cpp");
	const auto readRevision = [&](const ConfigurationTarget& target = Target()) {
		const auto read = service.ReadSnapshot({ "editor.tabSize" }, target);
		EXPECT_EQ(EConfigurationOutcome::Applied, read.outcome);
		EXPECT_TRUE(read.snapshot);
		return read.snapshot ? read.snapshot->revision : 0U;
	};

	EXPECT_EQ(0U, readRevision());
	const auto retained = service.ReadSnapshot({ "editor.tabSize" }, profile);
	ASSERT_TRUE(retained.snapshot);
	ASSERT_EQ(1u, retained.snapshot->values.size());
	const auto initial = retained.snapshot->values.front();
	const ConfigurationUpdate update { Source(EConfigurationScope::Profile, profile), "editor.tabSize", ConfigurationValue(8), "snapshot-update", 0 };
	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update(update).outcome);
	EXPECT_EQ(1U, readRevision());
	EXPECT_EQ(0u, retained.snapshot->revision);
	EXPECT_EQ(initial, retained.snapshot->values.front());
	EXPECT_EQ(EConfigurationOutcome::NoChange,
		service.Update({ Source(EConfigurationScope::Profile, profile), "editor.tabSize", ConfigurationValue(8), "snapshot-nochange", 1 }).outcome);
	EXPECT_EQ(1U, readRevision());
	EXPECT_EQ(EConfigurationOutcome::Replayed, service.Update(update).outcome);
	EXPECT_EQ(1U, readRevision());
	EXPECT_EQ(EConfigurationOutcome::Conflict,
		service.Update({ Source(EConfigurationScope::Profile, profile), "editor.tabSize", ConfigurationValue(9), "snapshot-conflict", 0 }).outcome);
	EXPECT_EQ(1U, readRevision());
	const auto replaced = service.ReplaceSource({ Source(EConfigurationScope::Profile, profile),
			{ { "editor.tabSize", ConfigurationValue(8) }, { "editor.lineHeight", ConfigurationValue(25) } },
			"snapshot-replace", 1 });
	EXPECT_EQ(EConfigurationOutcome::Applied, replaced.outcome);
	EXPECT_EQ(2U, replaced.revision);
	EXPECT_EQ(2U, readRevision());
	EXPECT_EQ(EConfigurationOutcome::NoChange,
		service.ReplaceSource({ Source(EConfigurationScope::Profile, profile),
			{ { "editor.tabSize", ConfigurationValue(8) }, { "editor.lineHeight", ConfigurationValue(25) } },
			"snapshot-replace-nochange", 2 }).outcome);
	EXPECT_EQ(2U, readRevision());

	const ConfigurationReplaceSources batch {
		{
			{ Source(EConfigurationScope::Profile, profile), { { "editor.tabSize", ConfigurationValue(6) }, { "editor.lineHeight", ConfigurationValue(30) } }, 2 },
			{ Source(EConfigurationScope::LanguageOverride, language), { { "editor.tabSize", ConfigurationValue(2) } }, 0 },
		},
		"snapshot-batch",
	};
	const auto batchApplied = service.ReplaceSources(batch);
	EXPECT_EQ(EConfigurationOutcome::Applied, batchApplied.outcome);
	ASSERT_EQ(2U, batchApplied.revisions.size());
	EXPECT_EQ(3U, batchApplied.revisions[0].revision);
	EXPECT_EQ(1U, batchApplied.revisions[1].revision);
	EXPECT_EQ(3U, readRevision(language));
	EXPECT_EQ(EConfigurationOutcome::NoChange,
		service.ReplaceSources({
			{
				{ Source(EConfigurationScope::Profile, profile), { { "editor.tabSize", ConfigurationValue(6) }, { "editor.lineHeight", ConfigurationValue(30) } }, 3 },
				{ Source(EConfigurationScope::LanguageOverride, language), { { "editor.tabSize", ConfigurationValue(2) } }, 1 },
			},
			"snapshot-batch-nochange",
		}).outcome);
	EXPECT_EQ(3U, readRevision(language));
	EXPECT_EQ(EConfigurationOutcome::Replayed, service.ReplaceSources(batch).outcome);
	EXPECT_EQ(3U, readRevision(language));
	const auto conflictingBatch = service.ReplaceSources({
		{
			{ Source(EConfigurationScope::Profile, profile), { { "editor.tabSize", ConfigurationValue(7) } }, 2 },
			{ Source(EConfigurationScope::LanguageOverride, language), { { "editor.tabSize", ConfigurationValue(3) } }, 1 },
		},
		"snapshot-batch-conflict",
	});
	EXPECT_EQ(EConfigurationOutcome::Conflict, conflictingBatch.outcome);
	EXPECT_EQ(3U, readRevision(language));
}

TEST(ConfigurationService, ReadSnapshotNeverCombinesValuesFromSeparateReplacementTransactions)
{
	auto service = Service();
	const auto target = Target();
	std::atomic_bool writerStarted = false;
	std::atomic_bool writerFinished = false;
	std::atomic_bool sawMixedSnapshot = false;

	std::thread writer([&] {
		writerStarted.store(true);
		for (int index = 0; index < 256; ++index) {
			const auto value = index % 2 == 0 ? 10 : 20;
			const auto lineHeight = index % 2 == 0 ? 100 : 200;
			const auto result = service.ReplaceSource({ Source(EConfigurationScope::Profile, target),
				{ { "editor.tabSize", ConfigurationValue(value) }, { "editor.lineHeight", ConfigurationValue(lineHeight) } },
				"snapshot-pair-" + std::to_string(index) });
			if (result.outcome != EConfigurationOutcome::Applied) {
				sawMixedSnapshot.store(true);
				break;
			}
		}
		writerFinished.store(true);
	});

	while (!writerStarted.load()) {
		std::this_thread::yield();
	}
	for (int index = 0; index < 4096 && !writerFinished.load(); ++index) {
		const auto read = service.ReadSnapshot({ "editor.tabSize", "editor.lineHeight" }, target);
		if (read.outcome != EConfigurationOutcome::Applied || !read.snapshot || read.snapshot->values.size() != 2U) {
			sawMixedSnapshot.store(true);
			break;
		}
		const auto tabSize = std::get<std::int64_t>(read.snapshot->values[0].Value());
		const auto lineHeight = std::get<std::int64_t>(read.snapshot->values[1].Value());
		if (!((tabSize == 4 && lineHeight == 20)
			|| (tabSize == 10 && lineHeight == 100)
			|| (tabSize == 20 && lineHeight == 200))) {
			sawMixedSnapshot.store(true);
			break;
		}
	}
	writer.join();
	EXPECT_FALSE(sawMixedSnapshot.load());
}

TEST(ConfigurationService, DoesNotRegisterDescriptorWhoseDefaultViolatesItsDeclarativeConstraint)
{
	CConfigurationService service({
		{ "network.invalidDefault", ConfigurationValue(L"outside"), { EConfigurationScope::Profile },
			{ config::EConfigurationValueKind::String, 8, { L"inside" } } },
	});

	EXPECT_EQ(EConfigurationOutcome::InvalidKey,
		service.GetValue("network.invalidDefault", Target()).outcome);
}

TEST(ConfigurationService, ResolvesAllScopesInDocumentedPrecedenceOrder)
{
	auto service = Service();
	const auto application = ConfigurationTarget{};
	const auto profile = Target();
	const auto workspace = Target(L"default", L"file:///C:/work");
	const auto folder = Target(L"default", L"file:///C:/work", L"file:///C:/work/one");
	const auto language = Target(L"default", L"file:///C:/work", L"file:///C:/work/one", L"cpp");

	EXPECT_EQ(EConfigurationOutcome::Applied, Apply(service, EConfigurationScope::Application, application, 1, "application").outcome);
	EXPECT_EQ(EConfigurationOutcome::Applied, Apply(service, EConfigurationScope::Profile, profile, 2, "profile").outcome);
	EXPECT_EQ(EConfigurationOutcome::Applied, Apply(service, EConfigurationScope::Workspace, workspace, 3, "workspace").outcome);
	EXPECT_EQ(EConfigurationOutcome::Applied, Apply(service, EConfigurationScope::Folder, folder, 4, "folder").outcome);
	EXPECT_EQ(EConfigurationOutcome::Applied, Apply(service, EConfigurationScope::LanguageOverride, language, 5, "language").outcome);

	EXPECT_EQ(1, Integer(service, application));
	EXPECT_EQ(2, Integer(service, profile));
	EXPECT_EQ(3, Integer(service, workspace));
	EXPECT_EQ(4, Integer(service, folder));
	EXPECT_EQ(5, Integer(service, language));

	auto inspection = service.Inspect("editor.tabSize", language);
	ASSERT_EQ(6U, inspection.provenance.size());
	EXPECT_EQ(EConfigurationScope::LanguageOverride, inspection.provenance.back().scope);
}

TEST(ConfigurationService, KeepsFolderAndLanguageOverridesIsolatedByUriIdentity)
{
	auto service = Service();
	const auto folderOne = Target(L"default", L"file:///C:/work", L"file:///C:/work/one");
	const auto folderTwo = Target(L"default", L"file:///C:/work", L"file:///C:/work/two");
	const auto cpp = Target(L"default", L"file:///C:/work", L"file:///C:/work/one", L"cpp");
	const auto markdown = Target(L"default", L"file:///C:/work", L"file:///C:/work/one", L"markdown");

	ASSERT_EQ(EConfigurationOutcome::Applied, Apply(service, EConfigurationScope::Folder, folderOne, 8, "folder-one").outcome);
	ASSERT_EQ(EConfigurationOutcome::Applied, Apply(service, EConfigurationScope::LanguageOverride, cpp, 2, "cpp").outcome);
	EXPECT_EQ(8, Integer(service, folderOne));
	EXPECT_EQ(4, Integer(service, folderTwo));
	EXPECT_EQ(2, Integer(service, cpp));
	EXPECT_EQ(8, Integer(service, markdown));
}

TEST(ConfigurationService, RemovesSourceValueAndFallsBackToLowerPrecedence)
{
	auto service = Service();
	const auto target = Target();
	ASSERT_EQ(EConfigurationOutcome::Applied, Apply(service, EConfigurationScope::Profile, target, 9, "set").outcome);
	EXPECT_EQ(9, Integer(service, target));

	auto removed = service.Update({ Source(EConfigurationScope::Profile, target), "editor.tabSize", std::nullopt, "remove", 1 });
	EXPECT_EQ(EConfigurationOutcome::Applied, removed.outcome);
	EXPECT_EQ(2U, removed.revision);
	EXPECT_EQ(4, Integer(service, target));
}

TEST(ConfigurationService, SuppressesEventsForShadowedSourceUpdates)
{
	auto service = Service();
	const auto profile = Target();
	ASSERT_EQ(EConfigurationOutcome::Applied,
		service.Update({ Source(EConfigurationScope::Profile, profile, "high", 2),
			"editor.tabSize", ConfigurationValue(7), "high" }).outcome);
	int callbackCount = 0;
	auto subscription = test_support::Observe(service, [&callbackCount](const auto&) { ++callbackCount; });

	EXPECT_EQ(EConfigurationOutcome::Applied,
		service.Update({ Source(EConfigurationScope::Profile, profile, "low", 1),
			"editor.tabSize", ConfigurationValue(6), "low" }).outcome);
	EXPECT_EQ(0, callbackCount);
	EXPECT_EQ(7, Integer(service, profile));
}

TEST(ConfigurationService, EnforcesSourceRevisionAndReplaysOperationIds)
{
	auto service = Service();
	const auto target = Target();
	auto first = Apply(service, EConfigurationScope::Profile, target, 7, "operation", 0);
	ASSERT_EQ(EConfigurationOutcome::Applied, first.outcome);
	EXPECT_EQ(1U, first.revision);

	auto replay = Apply(service, EConfigurationScope::Profile, target, 7, "operation", 0);
	EXPECT_EQ(EConfigurationOutcome::Replayed, replay.outcome);
	EXPECT_EQ(1U, replay.revision);

	auto conflict = Apply(service, EConfigurationScope::Profile, target, 8, "another-operation", 0);
	EXPECT_EQ(EConfigurationOutcome::Conflict, conflict.outcome);
	EXPECT_EQ(1U, conflict.revision);

	auto replayedConflict = Apply(service, EConfigurationScope::Profile, target, 8, "another-operation", 0);
	EXPECT_EQ(EConfigurationOutcome::Replayed, replayedConflict.outcome);
	EXPECT_EQ(1U, replayedConflict.revision);

	auto noChange = Apply(service, EConfigurationScope::Profile, target, 7, "no-change", 1);
	EXPECT_EQ(EConfigurationOutcome::NoChange, noChange.outcome);
	EXPECT_EQ(1U, noChange.revision);
	auto replayedNoChange = Apply(service, EConfigurationScope::Profile, target, 7, "no-change", 1);
	EXPECT_EQ(EConfigurationOutcome::Replayed, replayedNoChange.outcome);
	EXPECT_EQ(1U, replayedNoChange.revision);

	auto reusedId = Apply(service, EConfigurationScope::Profile, target, 9, "operation", 0);
	EXPECT_EQ(EConfigurationOutcome::OperationIdConflict, reusedId.outcome);
	EXPECT_EQ(1U, reusedId.revision);
}

TEST(ConfigurationService, ReplaceSourceReplayIdentityProtectsAllTerminalResults)
{
	auto service = Service();
	const auto target = Target();
	const auto source = Source(EConfigurationScope::Profile, target);

	ConfigurationReplaceSource empty { source, {}, "empty", 0 };
	auto noChange = service.ReplaceSource(empty);
	EXPECT_EQ(EConfigurationOutcome::NoChange, noChange.outcome);
	EXPECT_EQ(EConfigurationOutcome::Replayed, service.ReplaceSource(empty).outcome);

	ConfigurationReplaceSource different { source, { { "editor.tabSize", ConfigurationValue(6) } }, "empty", 0 };
	EXPECT_EQ(EConfigurationOutcome::OperationIdConflict, service.ReplaceSource(different).outcome);

	ConfigurationReplaceSource set { source, { { "editor.tabSize", ConfigurationValue(6) } }, "set", 0 };
	EXPECT_EQ(EConfigurationOutcome::Applied, service.ReplaceSource(set).outcome);
	ConfigurationReplaceSource stale { source, { { "editor.tabSize", ConfigurationValue(7) } }, "stale", 0 };
	EXPECT_EQ(EConfigurationOutcome::Conflict, service.ReplaceSource(stale).outcome);
	EXPECT_EQ(EConfigurationOutcome::Replayed, service.ReplaceSource(stale).outcome);
}

TEST(ConfigurationService, AtomicallyReplacesBaseAndLanguageOverrideSources)
{
	auto service = Service();
	const auto profile = Target();
	const auto cpp = Target(L"default", nullptr, nullptr, L"cpp");
	const auto profileSource = Source(EConfigurationScope::Profile, profile, "settings-json");
	const auto languageSource = Source(EConfigurationScope::LanguageOverride, cpp, "settings-json");
	int notificationCount = 0;
	std::size_t deliveredChanges = 0;
	auto subscription = test_support::Observe(service, [&](const auto& changes) {
		++notificationCount;
		deliveredChanges = changes.size();
	});

	ConfigurationReplaceSources request {
		{
			ConfigurationSourceReplacement { profileSource, { { "editor.tabSize", ConfigurationValue(8) } }, 0 },
			ConfigurationSourceReplacement { languageSource, { { "editor.tabSize", ConfigurationValue(2) } }, 0 },
		},
		"settings-json-load-1",
	};
	const auto applied = service.ReplaceSources(request);
	ASSERT_EQ(EConfigurationOutcome::Applied, applied.outcome);
	ASSERT_EQ(2U, applied.revisions.size());
	EXPECT_EQ(1U, applied.revisions[0].revision);
	EXPECT_EQ(1U, applied.revisions[1].revision);
	EXPECT_EQ(8, Integer(service, profile));
	EXPECT_EQ(2, Integer(service, cpp));
	EXPECT_EQ(1, notificationCount);
	EXPECT_EQ(2U, deliveredChanges);

	const auto replayed = service.ReplaceSources(request);
	EXPECT_EQ(EConfigurationOutcome::Replayed, replayed.outcome);
	ASSERT_EQ(2U, replayed.revisions.size());
	EXPECT_EQ(1U, replayed.revisions[0].revision);
	EXPECT_EQ(1U, replayed.revisions[1].revision);
	EXPECT_EQ(1, notificationCount);

	const ConfigurationReplaceSources changed{
		{ { profileSource, { { "editor.tabSize", ConfigurationValue(9) } }, 0 }, request.replacements[1] },
		request.operationId };
	const auto reused = service.ReplaceSources(changed);
	EXPECT_EQ(EConfigurationOutcome::Replayed, service.ReplaceSources(request).outcome);
	EXPECT_EQ(EConfigurationOutcome::OperationIdConflict, reused.outcome);
	EXPECT_EQ(8, Integer(service, profile));
	EXPECT_EQ(2, Integer(service, cpp));
}

TEST(ConfigurationService, RejectsWholeBatchBeforeMutatingAnySource)
{
	CConfigurationService service({
		{ "editor.tabSize", ConfigurationValue(4), { EConfigurationScope::Profile, EConfigurationScope::LanguageOverride } },
		{ "workbench.applicationOnly", ConfigurationValue(false), { EConfigurationScope::Application } },
	});
	const auto profile = Target();
	const auto cpp = Target(L"default", nullptr, nullptr, L"cpp");
	ASSERT_EQ(EConfigurationOutcome::Applied,
		Apply(service, EConfigurationScope::Profile, profile, 6, "initial-profile").outcome);

	ConfigurationReplaceSources invalid {
		{
			ConfigurationSourceReplacement {
				Source(EConfigurationScope::Profile, profile),
				{ { "editor.tabSize", ConfigurationValue(7) } },
				1,
			},
			ConfigurationSourceReplacement {
				Source(EConfigurationScope::LanguageOverride, cpp),
				{ { "workbench.applicationOnly", ConfigurationValue(true) } },
				0,
			},
		},
		"invalid-batch",
	};
	EXPECT_EQ(EConfigurationOutcome::InvalidScope, service.ReplaceSources(invalid).outcome);
	EXPECT_EQ(6, Integer(service, profile));
	EXPECT_EQ(6, Integer(service, cpp));

	const ConfigurationReplaceSources stale{
		{ invalid.replacements[0],
			{ invalid.replacements[1].source, { { "editor.tabSize", ConfigurationValue(2) } }, 1 } },
		"conflicting-batch" };
	const auto conflict = service.ReplaceSources(stale);
	EXPECT_EQ(EConfigurationOutcome::Conflict, conflict.outcome);
	ASSERT_EQ(2U, conflict.revisions.size());
	EXPECT_EQ(1U, conflict.revisions[0].revision);
	EXPECT_EQ(0U, conflict.revisions[1].revision);
	EXPECT_EQ(6, Integer(service, profile));
	EXPECT_EQ(6, Integer(service, cpp));
	EXPECT_EQ(EConfigurationOutcome::Replayed, service.ReplaceSources(stale).outcome);
}

TEST(ConfigurationService, FileSourceKeepsLatentEntriesButOnlyKnownKeysParticipateInConfiguration)
{
	auto service = Service();
	const auto profile = Target();
	const auto source = Source(EConfigurationScope::Profile, profile, "settings-json");
	int notificationCount = 0;
	std::vector<config::ConfigurationChange> delivered;
	auto subscription = test_support::Observe(service, [&](const auto& changes) {
		++notificationCount;
		delivered = std::vector<config::ConfigurationChange>(changes);
	});

	const auto applied = service.ReplaceSources({
		{
			{ source, {
				{ "editor.tabSize", ConfigurationValue(8) },
				{ "provider.futureSetting", ConfigurationValue(true) },
			}, 0 },
		},
		"mixed-known-and-latent",
	});
	ASSERT_EQ(EConfigurationOutcome::Applied, applied.outcome);
	ASSERT_EQ(1U, applied.revisions.size());
	EXPECT_EQ(1U, applied.revisions.front().revision);
	EXPECT_EQ(8, Integer(service, profile));
	EXPECT_EQ(EConfigurationOutcome::InvalidKey,
		service.GetValue("provider.futureSetting", profile).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidKey,
		service.Inspect("provider.futureSetting", profile).outcome);
	ASSERT_EQ(1, notificationCount);
	ASSERT_EQ(1U, delivered.size());
	EXPECT_EQ("editor.tabSize", delivered.front().key);

	const auto replayed = service.ReplaceSources({
		{
			{ source, {
				{ "editor.tabSize", ConfigurationValue(8) },
				{ "provider.futureSetting", ConfigurationValue(true) },
			}, 0 },
		},
		"mixed-known-and-latent",
	});
	EXPECT_EQ(EConfigurationOutcome::Replayed, replayed.outcome);
	EXPECT_EQ(1, notificationCount);
}

TEST(ConfigurationService, EnforcesDeclarativeConstraintsBeforeChangingStateOrNotifying)
{
	CConfigurationService service({
		{ "network.mode", ConfigurationValue(L"fallback"), { EConfigurationScope::Profile },
			{ config::EConfigurationValueKind::String, 16, { L"off", L"fallback" } } },
		{ "network.timeout", ConfigurationValue(1000), { EConfigurationScope::Profile },
			{ config::EConfigurationValueKind::Integer, std::nullopt, {}, 100, 5000 } },
		{ "network.bypass", ConfigurationValue(ConfigurationValue::Array{}), { EConfigurationScope::Profile },
			{ config::EConfigurationValueKind::Array, std::nullopt, {}, std::nullopt, std::nullopt, 2, true, 8 } },
	});
	const auto profile = Target();
	int callbackCount = 0;
	auto subscription = test_support::Observe(service, [&](const auto&) { ++callbackCount; });

	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "network.mode", ConfigurationValue(true), "wrong-kind" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "network.mode", ConfigurationValue(L"override"), "wrong-enum" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "network.timeout", ConfigurationValue(99), "wrong-range" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.Update({
		Source(EConfigurationScope::Profile, profile), "network.bypass",
		ConfigurationValue(ConfigurationValue::Array { ConfigurationValue(1) }), "wrong-array" }).outcome);

	EXPECT_EQ(0, callbackCount);
	auto mode = service.GetValue("network.mode", profile);
	ASSERT_TRUE(mode.value.has_value());
	EXPECT_EQ(L"fallback", std::get<std::wstring>(mode.value->Value()));
	auto timeout = service.GetValue("network.timeout", profile);
	ASSERT_TRUE(timeout.value.has_value());
	EXPECT_EQ(1000, std::get<std::int64_t>(timeout.value->Value()));

	const auto applied = service.Update({
		Source(EConfigurationScope::Profile, profile), "network.timeout", ConfigurationValue(2500), "valid" });
	EXPECT_EQ(EConfigurationOutcome::Applied, applied.outcome);
	EXPECT_EQ(1, callbackCount);
}

TEST(ConfigurationService, RejectsInvalidConstrainedReplacementWithoutChangingLastValidSource)
{
	CConfigurationService service({
		{ "network.timeout", ConfigurationValue(1000), { EConfigurationScope::Profile },
			{ config::EConfigurationValueKind::Integer, std::nullopt, {}, 100, 5000 } },
		{ "network.mode", ConfigurationValue(L"fallback"), { EConfigurationScope::Profile },
			{ config::EConfigurationValueKind::String, 16, { L"off", L"fallback" } } },
	});
	const auto profile = Target();
	const auto source = Source(EConfigurationScope::Profile, profile, "settings-json");
	ASSERT_EQ(EConfigurationOutcome::Applied, service.ReplaceSource({ source,
		{ { "network.timeout", ConfigurationValue(2500) }, { "network.mode", ConfigurationValue(L"off") } },
		"initial", 0 }).outcome);
	int callbackCount = 0;
	auto subscription = test_support::Observe(service, [&](const auto&) { ++callbackCount; });

	EXPECT_EQ(EConfigurationOutcome::InvalidValue, service.ReplaceSource({ source,
		{ { "network.timeout", ConfigurationValue(7500) }, { "network.mode", ConfigurationValue(L"fallback") } },
		"invalid", 1 }).outcome);
	EXPECT_EQ(0, callbackCount);
	EXPECT_EQ(2500, Integer(service, profile, "network.timeout"));
	auto mode = service.GetValue("network.mode", profile);
	ASSERT_TRUE(mode.value.has_value());
	EXPECT_EQ(L"off", std::get<std::wstring>(mode.value->Value()));
}

TEST(ConfigurationService, UnknownOnlyFileSourceHasDurableRevisionCasReplayAndClearSemantics)
{
	auto service = Service();
	const auto source = Source(EConfigurationScope::Application, {}, "provider-json");

	ConfigurationReplaceSource initial {
		source,
		{ { "provider.futureSetting", ConfigurationValue(true) } },
		"latent-initial",
		0,
	};
	const auto first = service.ReplaceSource(initial);
	ASSERT_EQ(EConfigurationOutcome::Applied, first.outcome);
	EXPECT_EQ(1U, first.revision);
	EXPECT_EQ(EConfigurationOutcome::Replayed, service.ReplaceSource(initial).outcome);

	ConfigurationReplaceSource stale {
		source,
		{ { "provider.futureSetting", ConfigurationValue(false) } },
		"latent-stale",
		0,
	};
	EXPECT_EQ(EConfigurationOutcome::Conflict, service.ReplaceSource(stale).outcome);
	EXPECT_EQ(EConfigurationOutcome::Replayed, service.ReplaceSource(stale).outcome);

	ConfigurationReplaceSource clear { source, {}, "latent-clear", 1 };
	const auto cleared = service.ReplaceSource(clear);
	EXPECT_EQ(EConfigurationOutcome::Applied, cleared.outcome);
	EXPECT_EQ(2U, cleared.revision);
	EXPECT_EQ(EConfigurationOutcome::Replayed, service.ReplaceSource(clear).outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidKey,
		service.GetValue("provider.futureSetting", {}).outcome);
}

TEST(ConfigurationService, UnknownEntriesDoNotBypassKnownScopeValidationOrAtomicity)
{
	CConfigurationService service({
		{ "editor.tabSize", ConfigurationValue(4), { EConfigurationScope::Profile } },
		{ "workbench.applicationOnly", ConfigurationValue(false), { EConfigurationScope::Application } },
	});
	const auto profile = Target();
	const auto source = Source(EConfigurationScope::Profile, profile, "settings-json");
	ASSERT_EQ(EConfigurationOutcome::Applied,
		service.ReplaceSource({ source, { { "editor.tabSize", ConfigurationValue(6) } }, "initial", 0 }).outcome);

	const auto invalid = service.ReplaceSources({
		{
			{ source, {
				{ "editor.tabSize", ConfigurationValue(7) },
				{ "provider.futureSetting", ConfigurationValue(true) },
				{ "workbench.applicationOnly", ConfigurationValue(true) },
			}, 1 },
		},
		"known-scope-error",
	});
	EXPECT_EQ(EConfigurationOutcome::InvalidScope, invalid.outcome);
	EXPECT_EQ(6, Integer(service, profile));

	const auto latentOnly = service.ReplaceSource({
		source,
		{ { "provider.futureSetting", ConfigurationValue(true) } },
		"latent-replaces-known",
		1,
	});
	EXPECT_EQ(EConfigurationOutcome::Applied, latentOnly.outcome);
	EXPECT_EQ(2U, latentOnly.revision);
	EXPECT_EQ(4, Integer(service, profile));
}

TEST(ConfigurationService, BatchCanRemoveLanguageOverrideWithoutChangingBaseRevision)
{
	auto service = Service();
	const auto profile = Target();
	const auto cpp = Target(L"default", nullptr, nullptr, L"cpp");
	const auto profileSource = Source(EConfigurationScope::Profile, profile, "settings-json");
	const auto languageSource = Source(EConfigurationScope::LanguageOverride, cpp, "settings-json");
	ASSERT_EQ(EConfigurationOutcome::Applied,
		service.ReplaceSources({
			{
				{ profileSource, { { "editor.tabSize", ConfigurationValue(8) } }, 0 },
				{ languageSource, { { "editor.tabSize", ConfigurationValue(2) } }, 0 },
			},
			"language-add",
		}).outcome);

	const auto removed = service.ReplaceSources({
		{
			{ profileSource, { { "editor.tabSize", ConfigurationValue(8) } }, 1 },
			{ languageSource, {}, 1 },
		},
		"language-remove",
	});
	ASSERT_EQ(EConfigurationOutcome::Applied, removed.outcome);
	ASSERT_EQ(2U, removed.revisions.size());
	EXPECT_EQ(1U, removed.revisions[0].revision);
	EXPECT_EQ(2U, removed.revisions[1].revision);
	EXPECT_EQ(8, Integer(service, profile));
	EXPECT_EQ(8, Integer(service, cpp));
}

TEST(ConfigurationService, SourcePriorityAndSourceIdDefineSameLayerPrecedence)
{
	auto service = Service();
	const auto target = Target();

	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({ Source(EConfigurationScope::Profile, target, "low", 1), "editor.tabSize", ConfigurationValue(3), "low-first" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({ Source(EConfigurationScope::Profile, target, "low", 1), "editor.tabSize", ConfigurationValue(4), "low-second" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({ Source(EConfigurationScope::Profile, target, "high", 2), "editor.tabSize", ConfigurationValue(5), "high" }).outcome);
	EXPECT_EQ(5, Integer(service, target));

	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({ Source(EConfigurationScope::Profile, target, "alpha", 3), "editor.tabSize", ConfigurationValue(6), "alpha" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({ Source(EConfigurationScope::Profile, target, "zulu", 3), "editor.tabSize", ConfigurationValue(7), "zulu" }).outcome);
	EXPECT_EQ(EConfigurationOutcome::Applied, service.Update({ Source(EConfigurationScope::Profile, target, "alpha", 3), "editor.tabSize", ConfigurationValue(8), "alpha-second" }).outcome);
	EXPECT_EQ(7, Integer(service, target));

	auto inspection = service.Inspect("editor.tabSize", target);
	ASSERT_FALSE(inspection.provenance.empty());
	EXPECT_EQ("zulu", inspection.provenance.back().sourceId);
	EXPECT_EQ(3, inspection.provenance.back().priority);
}

TEST(ConfigurationService, ListenerExceptionsDoNotSuppressLaterListenersOrUpdateResult)
{
	auto service = Service();
	const auto target = Target();
	int successfulListenerCalls = 0;
	auto throwingListener = test_support::Observe(service, [](const auto&) { throw std::runtime_error("expected listener failure"); });
	auto successfulListener = test_support::Observe(service, [&successfulListenerCalls](const auto&) { ++successfulListenerCalls; });

	auto result = Apply(service, EConfigurationScope::Profile, target, 8, "listener-isolation");
	EXPECT_EQ(EConfigurationOutcome::Applied, result.outcome);
	EXPECT_EQ(1, successfulListenerCalls);
	EXPECT_EQ(8, Integer(service, target));
}

TEST(ConfigurationService, PermitsListenerReentryAndUnsubscriptionDuringDelivery)
{
	auto service = Service();
	const auto target = Target();
	int firstCount = 0;
	int secondCount = 0;
	std::vector<std::string> delivered;
	config::ConfigurationSubscription second;
	auto first = test_support::Observe(service, [&](const auto&) {
		++firstCount;
		second.Reset();
		if (firstCount == 1) {
			auto result = service.Update({ Source(EConfigurationScope::Profile, target), "editor.lineHeight", ConfigurationValue(30), "nested" });
			EXPECT_EQ(EConfigurationOutcome::Applied, result.outcome);
		}
	});
	second = test_support::Observe(service, [&](const auto&) { ++secondCount; });
	auto last = test_support::Observe(service, [&](const auto& changes) {
		std::ranges::transform(changes, std::back_inserter(delivered),
			[](const auto& change) { return change.key; });
	});

	EXPECT_EQ(EConfigurationOutcome::Applied, Apply(service, EConfigurationScope::Profile, target, 8, "outer").outcome);
	EXPECT_EQ(2, firstCount);
	EXPECT_EQ(0, secondCount);
	EXPECT_EQ((std::vector<std::string>{ "editor.tabSize", "editor.lineHeight" }), delivered);
}

TEST(ConfigurationService, RegistrationRejectsEmptyListenersAndAllowsCaptureDestructorsToDisconnect)
{
	auto service = Service();
	EXPECT_FALSE(service.ObserveChanges({}).IsActive());
	const auto target = Target();
	int calls = 0;
	auto second = test_support::Observe(service, [&](const auto&) { ++calls; });
	std::int64_t observed = 0;
	auto cleanup = std::make_shared<config::ConfigurationSubscription>([&] {
		second.Reset();
		observed = Integer(service, target);
	});
	auto first = test_support::Observe(service, [cleanup](const auto&) {});
	cleanup.reset();
	auto moved = std::move(first);
	EXPECT_FALSE(first.IsActive());
	first.Reset();
	EXPECT_EQ(0, observed);
	moved.Reset();
	EXPECT_EQ(4, observed);
	EXPECT_FALSE(second.IsActive());
	EXPECT_EQ(EConfigurationOutcome::Applied, Apply(service, EConfigurationScope::Profile, target, 8, "after-reset").outcome);
	EXPECT_EQ(0, calls);
}

TEST(ConfigurationService, DestroyingProviderDuringDeliveryCancelsLaterAndQueuedCalls)
{
	auto service = std::make_unique<CConfigurationService>(std::vector<ConfigurationDescriptor>{
		{ "editor.tabSize", ConfigurationValue(4), { EConfigurationScope::Profile } },
	});
	const auto target = Target();
	int calls = 0;
	auto first = test_support::Observe(*service, [&](const auto&) {
		++calls;
		EXPECT_EQ(EConfigurationOutcome::Applied, Apply(*service, EConfigurationScope::Profile, target, 9, "queued").outcome);
		service.reset();
	});
	auto last = test_support::Observe(*service, [&](const auto&) { ++calls; });

	EXPECT_EQ(EConfigurationOutcome::Applied, Apply(*service, EConfigurationScope::Profile, target, 8, "outer").outcome);
	EXPECT_FALSE(service);
	EXPECT_EQ(1, calls);
	first.Reset();
	last.Reset();
	EXPECT_FALSE(first.IsActive());
	EXPECT_FALSE(last.IsActive());
}

TEST(ConfigurationService, RejectsInvalidReplacementWithoutDiscardingLastValidSource)
{
	auto service = Service();
	const auto target = Target();
	ASSERT_EQ(EConfigurationOutcome::Applied, Apply(service, EConfigurationScope::Profile, target, 6, "initial").outcome);

	ConfigurationReplaceSource invalid {
		Source(EConfigurationScope::Profile, target),
		{ { "editor.tabSize", ConfigurationValue(3) }, { "editor.lineHeight", ConfigurationValue(std::numeric_limits<double>::infinity()) } },
		"invalid-replacement",
		1,
	};
	auto result = service.ReplaceSource(invalid);
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, result.outcome);
	EXPECT_EQ(6, Integer(service, target));
}

TEST(ConfigurationService, RejectsIrrelevantTargetFieldsThatWouldAliasAConfigurationLayer)
{
	auto service = Service();
	const auto profile = Target();
	const auto workspace = Target(L"default", L"file:///C:/work");
	const auto folder = Target(L"default", L"file:///C:/work", L"file:///C:/work/one");
	const auto language = Target(L"default", L"file:///C:/work", L"file:///C:/work/one", L"cpp");

	EXPECT_EQ(EConfigurationOutcome::InvalidSource,
		Apply(service, EConfigurationScope::Application, profile, 1, "bad-application").outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidSource,
		Apply(service, EConfigurationScope::Profile, workspace, 2, "bad-profile").outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidSource,
		Apply(service, EConfigurationScope::Workspace, folder, 3, "bad-workspace").outcome);
	EXPECT_EQ(EConfigurationOutcome::InvalidSource,
		Apply(service, EConfigurationScope::Folder, language, 4, "bad-folder").outcome);
	EXPECT_EQ(EConfigurationOutcome::Applied,
		Apply(service, EConfigurationScope::LanguageOverride, language, 5, "valid-language").outcome);
}

TEST(ConfigurationService, ExplicitJsonScalarsKeepTheirDistinctTypes)
{
	static_assert(!std::is_convertible_v<bool, ConfigurationValue>);
	static_assert(!std::is_convertible_v<int, ConfigurationValue>);
	static_assert(!std::is_convertible_v<const wchar_t*, ConfigurationValue>);
	EXPECT_TRUE(std::holds_alternative<std::monostate>(ConfigurationValue(nullptr).Value()));
	EXPECT_TRUE(std::holds_alternative<bool>(ConfigurationValue(false).Value()));
	EXPECT_TRUE(std::holds_alternative<std::int64_t>(ConfigurationValue(0).Value()));
	EXPECT_TRUE(std::holds_alternative<double>(ConfigurationValue(0.0).Value()));
	EXPECT_TRUE(std::holds_alternative<std::wstring>(ConfigurationValue(L"false").Value()));
}

TEST(ConfigurationService, RejectsConfigurationValuesBeyondTheSemanticDepthLimit)
{
	auto service = Service();
	ConfigurationValue nested(1);
	for (std::size_t depth = 0; depth < 65; ++depth) {
		ConfigurationValue::Array parent;
		parent.emplace_back(std::move(nested));
		nested = ConfigurationValue(std::move(parent));
	}

	auto result = service.Update({ Source(EConfigurationScope::Profile, Target()),
		"editor.tabSize", std::move(nested), "too-deep" });
	EXPECT_EQ(EConfigurationOutcome::InvalidValue, result.outcome);
	EXPECT_EQ(4, Integer(service, Target()));
}

TEST(ConfigurationService, RejectsUnpairedUtf16SurrogatesInValuesAndObjectKeys)
{
	const std::wstring unpairedHigh(1, static_cast<wchar_t>(0xd800));
	const std::wstring unpairedLow(1, static_cast<wchar_t>(0xdc00));
	EXPECT_FALSE(ConfigurationValue(unpairedHigh).IsValid());
	EXPECT_FALSE(ConfigurationValue(unpairedLow).IsValid());
	EXPECT_FALSE(ConfigurationValue(ConfigurationValue::Object {
		{ unpairedHigh, ConfigurationValue(true) },
	}).IsValid());
	EXPECT_TRUE(ConfigurationValue(std::wstring { static_cast<wchar_t>(0xd83d), static_cast<wchar_t>(0xde00) }).IsValid());
}

TEST(ConfigurationService, SubscriptionCleanupContainsUnsubscribeFailures)
{
	int calls = 0;
	config::ConfigurationSubscription subscription;
	subscription = config::ConfigurationSubscription([&]() {
		++calls;
		EXPECT_FALSE(subscription.IsActive());
		if (calls == 1) subscription.Reset();
		throw std::runtime_error("expected cleanup failure");
	});

	EXPECT_NO_THROW(subscription.Reset());
	EXPECT_EQ(1, calls);
	EXPECT_FALSE(subscription.IsActive());
	EXPECT_NO_THROW(subscription.Reset());
	EXPECT_EQ(1, calls);
}
