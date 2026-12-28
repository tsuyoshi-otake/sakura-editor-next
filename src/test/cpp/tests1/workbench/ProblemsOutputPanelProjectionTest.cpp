/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "workbench/output/OutputService.h"
#include "workbench/problems/MarkerService.h"
#include "workbench/win32/ProblemsOutputPanelProjection.h"

#include <algorithm>
#include <string>
#include <utility>

namespace {

platform::uri::Uri Uri(std::wstring text)
{
	auto parsed = platform::uri::Uri::Parse(text);
	EXPECT_TRUE(parsed);
	return std::move(parsed).TakeValue();
}

workbench::problems::ProblemMarker Marker(
	std::uint32_t startLine, std::uint32_t startColumn, std::uint32_t endLine, std::uint32_t endColumn,
	workbench::problems::EMarkerSeverity severity, std::string message, std::string source)
{
	return { { startLine, startColumn, endLine, endColumn }, severity, std::move(message), {}, std::move(source), {} };
}

} // namespace

TEST(ProblemsOutputPanelProjection, FlattensMarkerResourcesDeterministicallyAndPreservesFullHalfOpenRange)
{
	std::vector<workbench::problems::ProblemResourceSnapshot> resources{
		{ Uri(L"file:///C:/zeta.txt"), {}, { Marker(7, 3, 9, 11, workbench::problems::EMarkerSeverity::Warning,
			"later", "lint") } },
		{ Uri(L"file:///C:/alpha.txt"), {}, { Marker(0, 0, 0, 5, workbench::problems::EMarkerSeverity::Error,
			"first", "compiler") } },
	};

	const auto first = workbench::win32::ProjectProblemsPanel({ 41, false, 0, resources });
	std::ranges::reverse(resources);
	const auto second = workbench::win32::ProjectProblemsPanel({ 41, false, 0, std::move(resources) });

	EXPECT_TRUE(first.SameProjection(second));
	ASSERT_EQ(2U, first.Entries().size());
	EXPECT_EQ(L"file:///C:/alpha.txt", first.Entries()[0].ResourceUri());
	EXPECT_EQ(L"file:///C:/zeta.txt", first.Entries()[1].ResourceUri());
	EXPECT_EQ(7U, first.Entries()[1].Range().StartLine());
	EXPECT_EQ(3U, first.Entries()[1].Range().StartColumn());
	EXPECT_EQ(9U, first.Entries()[1].Range().EndLine());
	EXPECT_EQ(11U, first.Entries()[1].Range().EndColumn());
	EXPECT_EQ(workbench::win32::EProblemsPanelSeverity::Warning, first.Entries()[1].Severity());
}

TEST(ProblemsOutputPanelProjection, PreservesOutputAuthorityMetadataAndProjectedTextDeterministically)
{
	const workbench::output::OutputServiceSnapshot snapshot{ 12, false, 0, "channel-b", {
		{ .channelId = "channel-b", .label = "Build Log", .visible = true,
			.lastShowPreservedFocus = true, .projectedText = "[info] finished" },
		{ .channelId = "channel-a", .label = "Build", .projectedText = "compiler output" },
	} };
	ASSERT_NE(nullptr, snapshot.Active());
	EXPECT_EQ("channel-b", snapshot.Active()->channelId);
	EXPECT_EQ(nullptr, snapshot.Find("missing"));
	const auto projection = workbench::win32::ProjectOutputPanel(snapshot);

	EXPECT_EQ(12U, projection.Revision());
	EXPECT_FALSE(projection.Stopped());
	ASSERT_TRUE(projection.ActiveChannelId().has_value());
	EXPECT_EQ("channel-b", *projection.ActiveChannelId());
	ASSERT_EQ(2U, projection.Channels().size());
	EXPECT_EQ("channel-a", projection.Channels()[0].channelId);
	EXPECT_EQ("channel-b", projection.Channels()[1].channelId);
	EXPECT_EQ(L"[info] finished", projection.Channels()[1].projectedText);
	EXPECT_TRUE(projection.Channels()[1].visible);
	EXPECT_TRUE(projection.Channels()[1].lastShowPreservedFocus);
}

TEST(ProblemsOutputPanelProjection, ParsesProblemsViewFilterTextLikeUpstreamFilterOptions)
{
	const auto plain = workbench::win32::ParseProblemsViewFilterText(L"eslint");
	EXPECT_EQ(L"eslint", plain.text);
	EXPECT_FALSE(plain.negate);
	EXPECT_TRUE(plain.includeSources.empty());
	EXPECT_TRUE(plain.excludeSources.empty());
	// Every non-negated comma piece is also a resource glob upstream.
	EXPECT_EQ(std::vector<std::wstring>{ L"eslint" }, plain.includePatterns);
	EXPECT_TRUE(plain.excludePatterns.empty());

	const auto source = workbench::win32::ParseProblemsViewFilterText(L"@source:ESLint foo");
	EXPECT_EQ(L"foo", source.text);
	EXPECT_EQ(std::vector<std::wstring>{ L"eslint" }, source.includeSources);

	const auto negatedSource = workbench::win32::ParseProblemsViewFilterText(L"!@source:eslint");
	EXPECT_EQ(std::vector<std::wstring>{ L"eslint" }, negatedSource.excludeSources);
	EXPECT_TRUE(negatedSource.text.empty());

	const auto quoted = workbench::win32::ParseProblemsViewFilterText(L"@source:\"my source\"");
	EXPECT_EQ(std::vector<std::wstring>{ L"my source" }, quoted.includeSources);

	const auto negated = workbench::win32::ParseProblemsViewFilterText(L"!word");
	EXPECT_TRUE(negated.negate);
	EXPECT_EQ(L"word", negated.text);

	const auto globs = workbench::win32::ParseProblemsViewFilterText(L"*.ts, !*.d.ts");
	EXPECT_EQ(std::vector<std::wstring>{ L"*.ts" }, globs.includePatterns);
	EXPECT_EQ(std::vector<std::wstring>{ L"*.d.ts" }, globs.excludePatterns);
}

TEST(ProblemsOutputPanelProjection, MatchesFuzzyLikeUpstreamMatchesFuzzy2)
{
	EXPECT_TRUE(workbench::win32::ProblemsViewMatchesFuzzy(L"ts", L"TypeScript"));
	EXPECT_TRUE(workbench::win32::ProblemsViewMatchesFuzzy(L"TS", L"typescript"));
	EXPECT_TRUE(workbench::win32::ProblemsViewMatchesFuzzy(L"mkr", L"marker"));
	EXPECT_FALSE(workbench::win32::ProblemsViewMatchesFuzzy(L"cba", L"abc"));
	EXPECT_FALSE(workbench::win32::ProblemsViewMatchesFuzzy(L"", L"marker"));
	EXPECT_FALSE(workbench::win32::ProblemsViewMatchesFuzzy(L"x", L""));
}

TEST(ProblemsOutputPanelProjection, GlobMatchesResourcePathsLikeUpstreamSetPattern)
{
	EXPECT_TRUE(workbench::win32::ProblemsViewGlobMatches(L"*.ts", L"C:\\src\\a.ts"));
	EXPECT_TRUE(workbench::win32::ProblemsViewGlobMatches(L".ts", L"C:\\src\\a.ts"));
	EXPECT_TRUE(workbench::win32::ProblemsViewGlobMatches(
		L"**/node_modules/**", L"C:\\w\\node_modules\\pkg\\index.js"));
	EXPECT_TRUE(workbench::win32::ProblemsViewGlobMatches(L"src/*.ts", L"C:\\w\\src\\a.ts"));
	EXPECT_TRUE(workbench::win32::ProblemsViewGlobMatches(L"a.??", L"C:\\src\\a.ts"));
	EXPECT_FALSE(workbench::win32::ProblemsViewGlobMatches(L"*.js", L"C:\\src\\a.ts"));
	EXPECT_FALSE(workbench::win32::ProblemsViewGlobMatches(L"", L"C:\\src\\a.ts"));
	EXPECT_FALSE(workbench::win32::ProblemsViewGlobMatches(L"*.ts", L""));
}

TEST(ProblemsOutputPanelProjection, GroupsSortsAndCountsLikeMarkersModel)
{
	std::vector<workbench::problems::ProblemResourceSnapshot> resources{
		{ Uri(L"file:///C:/dir/zeta.txt"), {}, {
			Marker(0, 0, 0, 1, workbench::problems::EMarkerSeverity::Information, "info", "lint"),
			Marker(1, 0, 1, 1, workbench::problems::EMarkerSeverity::Error, "err", "lint"),
			Marker(2, 0, 2, 1, workbench::problems::EMarkerSeverity::Hint, "hint", "lint"),
		} },
		{ Uri(L"file:///C:/dir/alpha.txt"), {}, {
			Marker(4, 2, 4, 6, workbench::problems::EMarkerSeverity::Warning, "warn", "lint"),
		} },
	};
	// The task-matcher/language-server double-report shape upstream removes (#244424).
	resources.push_back(resources[1]);
	const workbench::problems::ProblemsSnapshot snapshot{ 3, false, 0, std::move(resources) };

	const auto panel = workbench::win32::ProjectProblemsPanel(snapshot);
	const auto tree = workbench::win32::ProjectProblemsViewTree(panel, {}, std::nullopt);

	EXPECT_EQ(3U, tree.Revision());
	EXPECT_EQ(3U, tree.TotalMarkers()); // Hint is not a model severity; the dup is merged.
	EXPECT_EQ(3U, tree.VisibleMarkers());
	EXPECT_EQ(1U, tree.Errors());
	EXPECT_EQ(1U, tree.Warnings());
	EXPECT_EQ(1U, tree.Infos());
	EXPECT_EQ(workbench::win32::EProblemsViewEmptyState::None, tree.EmptyState());

	ASSERT_EQ(2U, tree.Resources().size());
	// The resource containing an Error sorts before the Warning-only resource.
	EXPECT_EQ(L"file:///C:/dir/zeta.txt", tree.Resources()[0].ResourceUri());
	EXPECT_EQ(L"zeta.txt", tree.Resources()[0].Name());
	EXPECT_EQ(L"C:\\dir", tree.Resources()[0].Description());
	EXPECT_EQ(L"alpha.txt", tree.Resources()[1].Name());

	const auto& markers = tree.Resources()[0].Markers();
	ASSERT_EQ(2U, markers.size());
	EXPECT_EQ(workbench::win32::EProblemsPanelSeverity::Error, markers[0].Entry().Severity());
	EXPECT_EQ(workbench::win32::EProblemsPanelSeverity::Information, markers[1].Entry().Severity());
}

TEST(ProblemsOutputPanelProjection, AppliesSeverityActiveFileAndTextFiltersLikeUpstreamFilter)
{
	const workbench::problems::ProblemsSnapshot snapshot{ 0, false, 0, {
		{ Uri(L"file:///C:/dir/one.txt"), {}, {
			Marker(0, 0, 0, 1, workbench::problems::EMarkerSeverity::Error, "first", "eslint"),
			Marker(1, 0, 1, 1, workbench::problems::EMarkerSeverity::Warning, "second", "tsc"),
		} },
		{ Uri(L"file:///C:/dir/two.txt"), {}, {
			Marker(0, 0, 0, 1, workbench::problems::EMarkerSeverity::Error, "third", "eslint"),
		} },
	} };
	const auto panel = workbench::win32::ProjectProblemsPanel(snapshot);

	workbench::win32::ProblemsViewFilterState noErrors;
	noErrors.Flip(workbench::win32::ProblemsViewFilterState::Toggle::Errors);
	const auto warningsOnly = workbench::win32::ProjectProblemsViewTree(panel, noErrors, std::nullopt);
	EXPECT_EQ(3U, warningsOnly.TotalMarkers());
	EXPECT_EQ(1U, warningsOnly.VisibleMarkers());
	ASSERT_EQ(1U, warningsOnly.Resources().size());
	EXPECT_EQ(L"second", warningsOnly.Resources()[0].Markers()[0].Entry().Message());

	// file URIs compare path-insensitively on Windows (extUri identity).
	workbench::win32::ProblemsViewFilterState activeOnly;
	activeOnly.Flip(workbench::win32::ProblemsViewFilterState::Toggle::ActiveFile);
	const auto active = workbench::win32::ProjectProblemsViewTree(
		panel, activeOnly, std::wstring{ L"file:///c:/dir/ONE.TXT" });
	EXPECT_EQ(2U, active.VisibleMarkers());
	ASSERT_EQ(1U, active.Resources().size());
	EXPECT_EQ(L"file:///C:/dir/one.txt", active.Resources()[0].ResourceUri());

	workbench::win32::ProblemsViewFilterState bySource;
	bySource.SetText(L"@source:eslint");
	const auto eslintOnly = workbench::win32::ProjectProblemsViewTree(panel, bySource, std::nullopt);
	EXPECT_EQ(2U, eslintOnly.VisibleMarkers());
	EXPECT_EQ(2U, eslintOnly.Resources().size());

	workbench::win32::ProblemsViewFilterState byPattern;
	byPattern.SetText(L"*.txt, !one.txt");
	const auto patternFiltered = workbench::win32::ProjectProblemsViewTree(panel, byPattern, std::nullopt);
	EXPECT_EQ(1U, patternFiltered.VisibleMarkers());
	ASSERT_EQ(1U, patternFiltered.Resources().size());
	EXPECT_EQ(L"two.txt", patternFiltered.Resources()[0].Name());
}

TEST(ProblemsOutputPanelProjection, RemoteResourceKeepsExactAuthorityAndPosixBasename)
{
	const auto resource = Uri(L"vscode-remote://ssh-remote+Build/Proj/a%5Cb%23c.cpp");
	const workbench::problems::ProblemsSnapshot snapshot{ 0, false, 0, {
		{ resource, {}, { Marker(2, 4, 2, 5, workbench::problems::EMarkerSeverity::Error, "missing", "gcc") } },
	} };
	const auto panel = workbench::win32::ProjectProblemsPanel(snapshot);
	workbench::win32::ProblemsViewFilterState active;
	active.Flip(workbench::win32::ProblemsViewFilterState::Toggle::ActiveFile);
	const auto tree = workbench::win32::ProjectProblemsViewTree(panel, active, resource.ToString());
	ASSERT_EQ(1U, tree.Resources().size());
	EXPECT_EQ(resource.ToString(), tree.Resources().front().ResourceUri());
	EXPECT_EQ(L"a\\b#c.cpp", tree.Resources().front().Name());
	EXPECT_EQ(L"/Proj", tree.Resources().front().Description());
	const auto other = Uri(L"vscode-remote://ssh-remote+build/Proj/a%5Cb%23c.cpp");
	EXPECT_EQ(0U, workbench::win32::ProjectProblemsViewTree(panel, active, other.ToString()).VisibleMarkers());
}

TEST(ProblemsOutputPanelProjection, SelectsTheUpstreamEmptyState)
{
	workbench::problems::ProblemsSnapshot empty;
	const auto emptyPanel = workbench::win32::ProjectProblemsPanel(empty);
	const auto workspace = workbench::win32::ProjectProblemsViewTree(emptyPanel, {}, std::nullopt);
	EXPECT_EQ(workbench::win32::EProblemsViewEmptyState::Workspace, workspace.EmptyState());

	const workbench::problems::ProblemsSnapshot snapshot{ 0, false, 0, {
		{ Uri(L"file:///C:/dir/one.txt"), {}, {
			Marker(0, 0, 0, 1, workbench::problems::EMarkerSeverity::Error, "first", "eslint"),
		} },
	} };
	const auto panel = workbench::win32::ProjectProblemsPanel(snapshot);

	workbench::win32::ProblemsViewFilterState noMatch;
	noMatch.SetText(L"zzz");
	const auto filtered = workbench::win32::ProjectProblemsViewTree(panel, noMatch, std::nullopt);
	EXPECT_EQ(workbench::win32::EProblemsViewEmptyState::Filtered, filtered.EmptyState());

	workbench::win32::ProblemsViewFilterState activeOnly;
	activeOnly.Flip(workbench::win32::ProblemsViewFilterState::Toggle::ActiveFile);
	const auto activeEmpty = workbench::win32::ProjectProblemsViewTree(
		panel, activeOnly, std::wstring{ L"file:///C:/dir/other.txt" });
	EXPECT_EQ(workbench::win32::EProblemsViewEmptyState::ActiveFile, activeEmpty.EmptyState());
}

TEST(ProblemsOutputPanelProjection, ProjectionComparisonIncludesSecondaryLocationAndRevision)
{
	const auto make = [](std::uint64_t revision, std::uint32_t line) {
		return workbench::win32::ProblemsPanelSnapshot{ revision, false, {
			{ L"file:///C:/dir/main", { 0, 1, 0, 3 }, workbench::win32::EProblemsPanelSeverity::Warning,
				L"warning", L"source", L"code", L"owner",
				{ { L"file:///C:/dir/ref", { line, 0, line, 2 }, L"see also" } } },
		} };
	};
	const auto original = make(1, 2);
	EXPECT_TRUE(original.SameProjection(make(1, 2)));
	EXPECT_FALSE(original.SameProjection(make(1, 3)));
	EXPECT_FALSE(original.SameProjection(make(2, 2)));
}

TEST(ProblemsOutputPanelProjection, SerializesMarkersLikeUpstreamToStringAndCopy)
{
	const workbench::win32::ProblemsPanelEntry entry{
		L"file:///C:/dir/one.txt", { 0, 2, 3, 9 }, workbench::win32::EProblemsPanelSeverity::Warning,
		L"say \"hi\"", L"eslint", L"no-undef", L"ext",
		{ { L"file:///C:/dir/two.txt", { 4, 0, 4, 5 }, L"see also" } },
	};

	const auto json = workbench::win32::SerializeProblemsViewMarker(entry);
	EXPECT_NE(std::wstring::npos, json.find(L"\"resource\": \"/C:/dir/one.txt\""));
	EXPECT_NE(std::wstring::npos, json.find(L"\"severity\": 4"));
	EXPECT_NE(std::wstring::npos, json.find(L"\"message\": \"say \\\"hi\\\"\""));
	EXPECT_NE(std::wstring::npos, json.find(L"\"source\": \"eslint\""));
	EXPECT_NE(std::wstring::npos, json.find(L"\"code\": \"no-undef\""));
	EXPECT_NE(std::wstring::npos, json.find(L"\"startLineNumber\": 1"));
	EXPECT_NE(std::wstring::npos, json.find(L"\"startColumn\": 3"));
	EXPECT_NE(std::wstring::npos, json.find(L"\"endLineNumber\": 4"));
	EXPECT_NE(std::wstring::npos, json.find(L"\"endColumn\": 10"));
	EXPECT_NE(std::wstring::npos, json.find(L"\"relatedInformation\": ["));

	const workbench::win32::ProblemsPanelEntry second{
		L"file:///C:/dir/two.txt", { 0, 0, 0, 1 }, workbench::win32::EProblemsPanelSeverity::Error,
		L"other", {}, {}, {}, {},
	};

	const std::vector<const workbench::win32::ProblemsPanelEntry*> entries{ &entry, &second };
	const auto copy = workbench::win32::BuildProblemsViewCopyText(entries);
	EXPECT_EQ(L'[', copy.front());
	EXPECT_EQ(L']', copy.back());
	EXPECT_NE(std::wstring::npos, copy.find(L"\"severity\": 8"));
	EXPECT_NE(std::wstring::npos, copy.find(L"\"severity\": 4"));
}

TEST(ProblemsOutputPanelProjection, ProjectsRelatedInformationAsChildRows)
{
	const workbench::problems::ProblemMarker marker{
		{ 0, 0, 0, 1 }, workbench::problems::EMarkerSeverity::Error, "main", {}, {},
		{ { Uri(L"file:///C:/dir/ref.txt"), { 2, 1, 2, 4 }, "reference" } },
	};

	const workbench::problems::ProblemsSnapshot snapshot{ 0, false, 0,
		{ { Uri(L"file:///C:/dir/one.txt"), {}, { marker } } } };
	const auto panel = workbench::win32::ProjectProblemsPanel(snapshot);

	ASSERT_EQ(1U, panel.Entries().size());
	ASSERT_EQ(1U, panel.Entries()[0].RelatedInformation().size());
	EXPECT_EQ(L"file:///C:/dir/ref.txt", panel.Entries()[0].RelatedInformation()[0].ResourceUri());
	EXPECT_EQ(2U, panel.Entries()[0].RelatedInformation()[0].Range().StartLine());
	EXPECT_EQ(L"reference", panel.Entries()[0].RelatedInformation()[0].Message());
}

TEST(ProblemsOutputPanelProjection, PreservesStoppedSnapshotsWithoutInventingPresentationState)
{
	const workbench::problems::ProblemsSnapshot problems{ 8, true, 0, {} };
	const auto projectedProblems = workbench::win32::ProjectProblemsPanel(problems);
	EXPECT_EQ(8U, projectedProblems.Revision());
	EXPECT_TRUE(projectedProblems.Stopped());
	EXPECT_TRUE(projectedProblems.Entries().empty());

	const workbench::output::OutputServiceSnapshot output{ 9, true, 0, {}, {} };
	const auto projectedOutput = workbench::win32::ProjectOutputPanel(output);
	EXPECT_EQ(9U, projectedOutput.Revision());
	EXPECT_TRUE(projectedOutput.Stopped());
	EXPECT_FALSE(projectedOutput.ActiveChannelId().has_value());
	EXPECT_TRUE(projectedOutput.Channels().empty());
}

TEST(ProblemsOutputPanelProjection, HighlightsStayWithTheFilteredText)
{
	const auto filtered = workbench::win32::ApplyOutputViewFilter(L"hit line",
		workbench::win32::OutputViewFilterOptions{ .includePatterns = { L"", L"hit" } });
	ASSERT_EQ(1u, filtered.MatchesFor(L"hit line").size());
	EXPECT_TRUE(filtered.MatchesFor(L"replaced").empty());
	EXPECT_EQ(3u, filtered.MatchesFor(L"hit line").front().length);
}

TEST(ProblemsOutputPanelProjection, ParsesOutputViewFilterTextLikeUpstreamParseText)
{
	using workbench::win32::ParseOutputViewFilterText;

	const auto empty = ParseOutputViewFilterText(L"");
	EXPECT_TRUE(empty.includePatterns.empty());
	EXPECT_TRUE(empty.excludePatterns.empty());

	// Upstream's splitGlobAware: commas split, pieces trim, `!` negates,
	// surrounding double quotes strip, empties drop.
	const auto parsed = ParseOutputViewFilterText(L" error , !noise ,, warn ");
	EXPECT_EQ(2U, parsed.includePatterns.size());
	EXPECT_EQ(L"error", parsed.includePatterns[0]);
	EXPECT_EQ(L"warn", parsed.includePatterns[1]);
	EXPECT_EQ(1U, parsed.excludePatterns.size());
	EXPECT_EQ(L"noise", parsed.excludePatterns[0]);

	// A comma inside double quotes is literal, and the quotes strip.
	const auto quoted = ParseOutputViewFilterText(L"\"one,two\" , !\"x,y\"");
	ASSERT_EQ(1U, quoted.includePatterns.size());
	EXPECT_EQ(L"one,two", quoted.includePatterns[0]);
	ASSERT_EQ(1U, quoted.excludePatterns.size());
	EXPECT_EQ(L"x,y", quoted.excludePatterns[0]);

	// `!` negation inside quotes stays an include pattern.
	const auto bangQuoted = ParseOutputViewFilterText(L"\"!literal\"");
	ASSERT_EQ(1U, bangQuoted.includePatterns.size());
	EXPECT_EQ(L"!literal", bangQuoted.includePatterns[0]);
	EXPECT_TRUE(bangQuoted.excludePatterns.empty());
}

TEST(ProblemsOutputPanelProjection, AppliesOutputViewFilterPerLineWithMatchRanges)
{
	using workbench::win32::ApplyOutputViewFilter;
	using workbench::win32::OutputViewFilterOptions;

	const auto unfiltered = ApplyOutputViewFilter(L"first\nsecond\n", {});
	EXPECT_EQ(L"first\r\nsecond\r\n", unfiltered.text);
	EXPECT_EQ(0U, unfiltered.hiddenLineCount);
	EXPECT_TRUE(unfiltered.matchRanges.empty());

	// Case-sensitive substring matching, like upstream's Matcher.
	OutputViewFilterOptions includes{ .includePatterns = { L"ERR" } };
	const auto included = ApplyOutputViewFilter(L"ERR one\nerr two\nno match", includes);
	EXPECT_EQ(L"ERR one", included.text);
	EXPECT_EQ(2U, included.hiddenLineCount);
	ASSERT_EQ(1U, included.matchRanges.size());
	EXPECT_EQ(0U, included.matchRanges[0].offset);
	EXPECT_EQ(3U, included.matchRanges[0].length);

	OutputViewFilterOptions excludes{ .excludePatterns = { L"debug" } };
	const auto excluded = ApplyOutputViewFilter(L"debug line\nkept\n", excludes);
	EXPECT_EQ(L"kept\r\n", excluded.text);
	EXPECT_EQ(1U, excluded.hiddenLineCount);

	// Both sets combine: a line survives when no exclude hits and at least one
	// include hits.
	OutputViewFilterOptions both{
		.includePatterns = { L"error", L"warn" },
		.excludePatterns = { L"deprecation" },
	};
	const auto combined = ApplyOutputViewFilter(
		L"error: fail\nwarn: ok\nwarn: deprecation notice\ninfo", both);
	EXPECT_EQ(L"error: fail\r\nwarn: ok", combined.text);
	EXPECT_EQ(2U, combined.hiddenLineCount);
	EXPECT_EQ(2U, combined.matchRanges.size());
}

TEST(ProblemsOutputPanelProjection, OrdersSelectorGroupsByOwnerLikeUpstreamMenuGroups)
{
	using workbench::win32::GroupOutputViewChannels;
	using workbench::win32::OutputPanelChannel;
	using workbench::output::EOutputChannelKind;

	// Upstream's `workbench.output.menu.switchOutput` selector uses the same
	// `0_ext_outputchannels`/`1_core_outputchannels` groups as the channel
	// quick pick, never an Output-versus-Log kind split: a Log channel owned
	// by an extension still lands in the extension group.
	std::vector<OutputPanelChannel> channels{
		{ .channelId = "core-b", .label = L"B Core", .kind = EOutputChannelKind::Output,
			.ownerId = "core.tasks" },
		{ .channelId = "ext-log", .label = L"Git", .kind = EOutputChannelKind::Log,
			.ownerId = "workbench.scm.git" },
		{ .channelId = "core-a", .label = L"A Core", .kind = EOutputChannelKind::Log,
			.ownerId = "core.main" },
	};
	const auto groups = GroupOutputViewChannels(channels);
	ASSERT_EQ(1U, groups.extensionChannels.size());
	EXPECT_EQ("ext-log", channels[groups.extensionChannels[0]].channelId);
	ASSERT_EQ(2U, groups.coreChannels.size());
	EXPECT_EQ("core-a", channels[groups.coreChannels[0]].channelId);
	EXPECT_EQ("core-b", channels[groups.coreChannels[1]].channelId);
	EXPECT_TRUE(groups.HasSeparator());
}

TEST(ProblemsOutputPanelProjection, GroupsExtensionAndCoreChannelsByOwnerId)
{
	using workbench::win32::GroupOutputViewChannels;
	using workbench::win32::OutputPanelChannel;

	// Upstream groups by the producer owner, never the label: `core.*` owners
	// are the workbench's own channels; everything else is an extension channel.
	std::vector<OutputPanelChannel> channels{
		{ .channelId = "core-b", .label = L"Tasks", .ownerId = "core.tasks" },
		{ .channelId = "ext-a", .label = L"Alpha", .ownerId = "publisher.ext" },
		{ .channelId = "core-a", .label = L"Git", .ownerId = "core.git" },
		{ .channelId = "ext-b", .label = L"Beta", .ownerId = "other.ext" },
	};
	const auto groups = GroupOutputViewChannels(channels);
	ASSERT_EQ(2U, groups.extensionChannels.size());
	EXPECT_EQ("ext-a", channels[groups.extensionChannels[0]].channelId);
	EXPECT_EQ("ext-b", channels[groups.extensionChannels[1]].channelId);
	ASSERT_EQ(2U, groups.coreChannels.size());
	EXPECT_EQ("core-a", channels[groups.coreChannels[0]].channelId);
	EXPECT_EQ("core-b", channels[groups.coreChannels[1]].channelId);
	EXPECT_TRUE(groups.HasSeparator());

	std::vector<OutputPanelChannel> coreOnly{
		{ .channelId = "core-a", .label = L"Git", .ownerId = "core.git" },
	};
	const auto single = GroupOutputViewChannels(coreOnly);
	EXPECT_TRUE(single.extensionChannels.empty());
	EXPECT_EQ(1U, single.coreChannels.size());
	EXPECT_FALSE(single.HasSeparator());
}
