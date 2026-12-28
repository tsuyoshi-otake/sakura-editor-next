/*! @file
	@brief HWND-free Problems and Output panel presentation snapshots.
*/
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <string>
#include <vector>

#include "workbench/output/OutputServiceTypes.h"

namespace workbench::problems {
class ProblemsSnapshot;
}

namespace workbench::win32 {

//! The native panel preserves the complete zero-based half-open marker range.
class ProblemsPanelRange final {
public:
	constexpr ProblemsPanelRange(std::uint32_t firstLine, std::uint32_t firstColumn,
		std::uint32_t lastLine, std::uint32_t lastColumn) noexcept
		: m_coordinates{ firstLine, firstColumn, lastLine, lastColumn } {}
	[[nodiscard]] constexpr std::uint32_t StartLine() const noexcept { return m_coordinates[0]; }
	[[nodiscard]] constexpr std::uint32_t StartColumn() const noexcept { return m_coordinates[1]; }
	[[nodiscard]] constexpr std::uint32_t EndLine() const noexcept { return m_coordinates[2]; }
	[[nodiscard]] constexpr std::uint32_t EndColumn() const noexcept { return m_coordinates[3]; }
	//! Sorting, deduplication and display comparisons use the same half-open range.
	[[nodiscard]] constexpr const auto& Coordinates() const noexcept { return m_coordinates; }

private:
	std::array<std::uint32_t, 4> m_coordinates;
};

enum class EProblemsPanelSeverity : std::uint8_t {
	Error,
	Warning,
	Information,
	Hint,
};

//! VS Code's IRelatedInformation projected for the native Problems view.
class ProblemsPanelRelatedInformation final {
public:
	ProblemsPanelRelatedInformation(std::wstring uri, ProblemsPanelRange location, std::wstring message)
		: m_resourceUri(std::move(uri)), m_range(location), m_message(std::move(message)) {}
	[[nodiscard]] const std::wstring& ResourceUri() const noexcept { return m_resourceUri; }
	[[nodiscard]] const ProblemsPanelRange& Range() const noexcept { return m_range; }
	[[nodiscard]] const std::wstring& Message() const noexcept { return m_message; }
	[[nodiscard]] bool SameContent(const ProblemsPanelRelatedInformation& other) const noexcept
	{
		return m_resourceUri == other.m_resourceUri && m_range.Coordinates() == other.m_range.Coordinates()
			&& m_message == other.m_message;
	}

private:
	std::wstring m_resourceUri;
	ProblemsPanelRange m_range;
	std::wstring m_message;
};

//! A value-only native panel entry. resourceUri is a full canonical URI, never a truncated file path.
class ProblemsPanelEntry final {
public:
	ProblemsPanelEntry(std::wstring uri, ProblemsPanelRange location, EProblemsPanelSeverity severity,
		std::wstring message, std::wstring source, std::wstring code, std::wstring owner,
		std::vector<ProblemsPanelRelatedInformation> related)
		: m_resourceUri(std::move(uri)), m_range(location), m_severity(severity), m_message(std::move(message)),
		  m_source(std::move(source)), m_code(std::move(code)), m_owner(std::move(owner)), m_related(std::move(related)) {}
	[[nodiscard]] const std::wstring& ResourceUri() const noexcept { return m_resourceUri; }
	[[nodiscard]] const ProblemsPanelRange& Range() const noexcept { return m_range; }
	[[nodiscard]] EProblemsPanelSeverity Severity() const noexcept { return m_severity; }
	[[nodiscard]] const std::wstring& Message() const noexcept { return m_message; }
	[[nodiscard]] const std::wstring& Source() const noexcept { return m_source; }
	[[nodiscard]] const std::wstring& Code() const noexcept { return m_code; }
	[[nodiscard]] const std::wstring& Owner() const noexcept { return m_owner; }
	[[nodiscard]] const auto& RelatedInformation() const noexcept { return m_related; }
	//! Includes copied owner, code and secondary locations, unlike the tree's dedup key.
	[[nodiscard]] bool SameContent(const ProblemsPanelEntry& other) const noexcept;
	void FilterRelated(std::wstring_view text, bool negate, bool parentVisible);

private:
	std::wstring m_resourceUri;
	ProblemsPanelRange m_range;
	EProblemsPanelSeverity m_severity;
	std::wstring m_message;
	std::wstring m_source;
	std::wstring m_code;
	std::wstring m_owner;
	std::vector<ProblemsPanelRelatedInformation> m_related;
};

class ProblemsPanelSnapshot final {
public:
	ProblemsPanelSnapshot() = default;
	ProblemsPanelSnapshot(std::uint64_t revision, bool stopped, std::vector<ProblemsPanelEntry> entries)
		: m_revision(revision), m_stopped(stopped), m_entries(std::move(entries)) {}
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] bool Stopped() const noexcept { return m_stopped; }
	[[nodiscard]] const std::vector<ProblemsPanelEntry>& Entries() const noexcept { return m_entries; }
	[[nodiscard]] bool SameProjection(const ProblemsPanelSnapshot& other) const noexcept;

private:
	std::uint64_t m_revision{};
	bool m_stopped{};
	std::vector<ProblemsPanelEntry> m_entries;
};

// ---------------------------------------------------------------------------
// VS Code Problems view (`workbench.panel.markers.view`) tree projection.
// Pure: no HWND, theme, font, or mutation; consumed by the native panel tool.
// ---------------------------------------------------------------------------

//! The Problems view's filter state. The text box is parsed separately through
//! ParseProblemsViewFilterText; the toggles mirror upstream's More Filters menu.
class ProblemsViewFilterState final {
public:
	enum class Toggle { Errors, Warnings, Infos, ActiveFile };
	void Flip(Toggle flag) noexcept
	{
		switch (flag) {
		case Toggle::Errors: m_showErrors = !m_showErrors; break;
		case Toggle::Warnings: m_showWarnings = !m_showWarnings; break;
		case Toggle::Infos: m_showInfos = !m_showInfos; break;
		case Toggle::ActiveFile: m_activeFileOnly = !m_activeFileOnly; break;
		}
	}
	void Clear() noexcept { *this = {}; }
	void SetText(std::wstring text) { m_text = std::move(text); }
	[[nodiscard]] const std::wstring& Text() const noexcept { return m_text; }
	[[nodiscard]] bool ShowErrors() const noexcept { return m_showErrors; }
	[[nodiscard]] bool ShowWarnings() const noexcept { return m_showWarnings; }
	[[nodiscard]] bool ShowInfos() const noexcept { return m_showInfos; }
	[[nodiscard]] bool ActiveFileOnly() const noexcept { return m_activeFileOnly; }

private:
	std::wstring m_text;
	bool m_showErrors = true;
	bool m_showWarnings = true;
	bool m_showInfos = true;
	bool m_activeFileOnly = false;
};

//! Parsed `markers.action.filter` text: `@source:` filters, `!` negation, and
//! comma-separated glob patterns, exactly as upstream's FilterOptions builds it.
struct ProblemsViewFilterOptions final {
	const std::wstring text;
	const bool negate{};

	const std::vector<std::wstring> includePatterns;
	const std::vector<std::wstring> excludePatterns;
	const std::vector<std::wstring> includeSources;
	const std::vector<std::wstring> excludeSources;
};

[[nodiscard]] ProblemsViewFilterOptions ParseProblemsViewFilterText(std::wstring_view filterText);

//! VS Code's fuzzy match (matchesFuzzy2): every query character must appear in
//! order in the candidate; the match itself is case-insensitive.
[[nodiscard]] bool ProblemsViewMatchesFuzzy(std::wstring_view query, std::wstring_view candidate) noexcept;

//! Matches `pattern` (a VS Code glob like `*.ts` or `** /node_modules/**`) against
//! the resource path. Patterns are expanded the way FilterOptions.setPattern does
//! (`**/{pattern}` and `**/{pattern}/**`), so a pattern may hit any contiguous
//! run of path segments. `*` and `?` work inside a segment; a `**` segment spans
//! any number of segments. Matching is case-sensitive, like upstream's glob.
[[nodiscard]] bool ProblemsViewGlobMatches(std::wstring_view pattern, std::wstring_view resourcePath);

class ProblemsViewTree;

class ProblemsViewMarker final {
public:
	explicit ProblemsViewMarker(const ProblemsPanelEntry& projected);
	[[nodiscard]] const ProblemsPanelEntry& Entry() const noexcept { return entry; }
	[[nodiscard]] const std::vector<std::wstring>& Lines() const noexcept { return lines; }

private:
	friend ProblemsViewTree ProjectProblemsViewTree(const ProblemsPanelSnapshot&,
		const ProblemsViewFilterState&, const std::optional<std::wstring>&);
	ProblemsPanelEntry entry;
	std::vector<std::wstring> lines;
};

//! VS Code ResourceMarkers: one file and its sorted, filter-visible markers.
class ProblemsViewResource final {
public:
	explicit ProblemsViewResource(std::wstring uri);
	[[nodiscard]] const std::wstring& ResourceUri() const noexcept { return resourceUri; }
	[[nodiscard]] const std::wstring& Path() const noexcept { return path; }
	[[nodiscard]] const std::wstring& Name() const noexcept { return name; }
	[[nodiscard]] const std::wstring& Description() const noexcept { return description; }
	[[nodiscard]] const std::vector<ProblemsViewMarker>& Markers() const noexcept { return markers; }

private:
	friend ProblemsViewTree ProjectProblemsViewTree(const ProblemsPanelSnapshot&,
		const ProblemsViewFilterState&, const std::optional<std::wstring>&);
	std::wstring resourceUri;
	std::wstring path;
	std::wstring name;
	std::wstring description;
	std::vector<ProblemsViewMarker> markers;
};

enum class EProblemsViewEmptyState : std::uint8_t {
	None,
	//! "No problems have been detected in the workspace."
	Workspace,
	//! "No problems have been detected in the current file."
	ActiveFile,
	//! "No results found with provided filter criteria." + Clear Filters.
	Filtered,
};

//! The fully projected view: grouped, sorted, filtered rows plus the counts the
//! tab badge and the `Showing X of Y` filter badge need.
class ProblemsViewTree final {
public:
	[[nodiscard]] std::uint64_t Revision() const noexcept { return revision; }
	[[nodiscard]] bool Stopped() const noexcept { return stopped; }
	[[nodiscard]] const std::vector<ProblemsViewResource>& Resources() const noexcept { return resources; }
	[[nodiscard]] std::uint32_t TotalMarkers() const noexcept { return totalMarkers; }
	[[nodiscard]] std::uint32_t VisibleMarkers() const noexcept { return visibleMarkers; }
	[[nodiscard]] std::uint32_t Errors() const noexcept { return errors; }
	[[nodiscard]] std::uint32_t Warnings() const noexcept { return warnings; }
	[[nodiscard]] std::uint32_t Infos() const noexcept { return infos; }
	[[nodiscard]] EProblemsViewEmptyState EmptyState() const noexcept { return emptyState; }

private:
	friend ProblemsViewTree ProjectProblemsViewTree(const ProblemsPanelSnapshot&,
		const ProblemsViewFilterState&, const std::optional<std::wstring>&);
	void Count(EProblemsPanelSeverity severity) noexcept;
	std::uint64_t revision{};
	bool stopped{};
	std::vector<ProblemsViewResource> resources;
	//! Total Error+Warning+Info markers in the model (the badge's Y and the tab count).
	std::uint32_t totalMarkers{};
	//! Markers visible after every filter (the badge's X).
	std::uint32_t visibleMarkers{};
	std::uint32_t errors{};
	std::uint32_t warnings{};
	std::uint32_t infos{};
	EProblemsViewEmptyState emptyState{ EProblemsViewEmptyState::None };
};

//! Groups, sorts, and filters the flat panel projection exactly as VS Code's
//! MarkersModel + Filter do. `activeResourceUri` is the canonical URI of the
//! active editor's document when `state.activeFileOnly` is on.
[[nodiscard]] ProblemsViewTree ProjectProblemsViewTree(
	const ProblemsPanelSnapshot& snapshot,
	const ProblemsViewFilterState& state,
	const std::optional<std::wstring>& activeResourceUri);

//! VS Code Marker.toString(): the marker serialized as tab-indented JSON.
[[nodiscard]] std::wstring SerializeProblemsViewMarker(const ProblemsPanelEntry& entry);

//! problems.action.copy payload: `[{marker},{marker}]` joined like upstream's
//! `[${markers}]` (each element serialized via SerializeProblemsViewMarker).
[[nodiscard]] std::wstring BuildProblemsViewCopyText(const std::vector<const ProblemsPanelEntry*>& entries);

//! A value-only channel presentation. projectedText covers both Output and structured Log channels.
struct OutputPanelChannel final {
	const std::string channelId;
	const std::wstring label;
	const std::wstring projectedText;
	//! Output/Log channel classification from the service model.
	const workbench::output::EOutputChannelKind kind{ workbench::output::EOutputChannelKind::Output };
	//! The channel owner's stable id (for example "core.tasks"); extension-versus-core
	//! grouping in `workbench.action.showOutputChannels` reads this, never the label.
	const std::string ownerId;
	const bool visible{};
	const bool lastShowPreservedFocus{};
};

class OutputPanelSnapshot final {
public:
	OutputPanelSnapshot() = default;
	OutputPanelSnapshot(std::uint64_t revision, bool stopped, std::optional<std::string> activeId,
		std::vector<OutputPanelChannel> channels)
		: m_revision(revision), m_stopped(stopped), m_activeId(std::move(activeId)), m_channels(std::move(channels)) {}
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] bool Stopped() const noexcept { return m_stopped; }
	[[nodiscard]] const std::optional<std::string>& ActiveChannelId() const noexcept { return m_activeId; }
	[[nodiscard]] const std::vector<OutputPanelChannel>& Channels() const noexcept { return m_channels; }
	[[nodiscard]] const OutputPanelChannel* Find(std::string_view id) const noexcept;
	[[nodiscard]] const OutputPanelChannel* Active() const noexcept { return m_activeId ? Find(*m_activeId) : nullptr; }

private:
	std::uint64_t m_revision{};
	bool m_stopped{};
	std::optional<std::string> m_activeId;
	std::vector<OutputPanelChannel> m_channels;
};

//! Projects a copied MarkerService snapshot into a deterministic native presentation value.
[[nodiscard]] ProblemsPanelSnapshot ProjectProblemsPanel(const problems::ProblemsSnapshot& snapshot);

//! Projects a copied OutputService snapshot into a deterministic native presentation value.
[[nodiscard]] OutputPanelSnapshot ProjectOutputPanel(const output::OutputServiceSnapshot& snapshot);

// ---------------------------------------------------------------------------
// VS Code Output view (`workbench.panel.output`) projections.
// Pure: no HWND, theme, font, or mutation; consumed by the native panel tool.
// ---------------------------------------------------------------------------

//! The Output view filter's parsed text. Upstream's classic filter splits the
//! input on commas with `splitGlobAware` (commas inside double quotes are
//! literal), trims each piece, and treats `!`-prefixed pieces as exclusion
//! patterns. Surrounding double quotes are stripped from each pattern.
struct OutputViewFilterOptions final {
	const std::vector<std::wstring> includePatterns;
	const std::vector<std::wstring> excludePatterns;
};

[[nodiscard]] OutputViewFilterOptions ParseOutputViewFilterText(std::wstring_view filterText);

//! One half-open character range inside `OutputViewFilteredText::text`, where
//! an include pattern matched. The native view paints these as upstream's
//! find-match highlight decorations.
struct OutputViewTextRange final {
	const std::uint32_t offset{};
	const std::uint32_t length{};
};

//! The filtered display text for one channel. `text` joins the visible lines
//! with \r\n, the native control's line ending; `hiddenLineCount` feeds no
//! badge upstream but keeps the projection's loss explicit.
struct OutputViewFilteredText final {
	const std::wstring text;
	const std::vector<OutputViewTextRange> matchRanges;
	const std::uint32_t hiddenLineCount{};
	//! Highlight offsets belong to exactly the text on which filtering ran.
	[[nodiscard]] std::span<const OutputViewTextRange> MatchesFor(std::wstring_view displayed) const noexcept
	{
		if (displayed != text) return {};
		return matchRanges;
	}
};

//! Upstream's per-line filter: a line is visible when no exclude pattern is a
//! substring of it and (with no include patterns, or when at least one include
//! pattern is a substring). Matching is case-sensitive like upstream's Matcher.
[[nodiscard]] OutputViewFilteredText ApplyOutputViewFilter(
	std::wstring_view projectedText, const OutputViewFilterOptions& options);

//! Upstream's channel grouping for both `workbench.action.showOutputChannels`
//! and the view-title `workbench.output.menu.switchOutput` selector: channels
//! whose owner is not a `core.*` workbench producer count as extension
//! channels and come first, then the core channels. Upstream also has a third
//! `2_user_outputchannels` group behind `channel.user`; this service has no
//! user-channel kind, so the projection carries the two groups it can prove.
//! Each group is ordered by label.
struct OutputViewChannelGroups final {
	const std::vector<std::size_t> extensionChannels;
	const std::vector<std::size_t> coreChannels;

	//! Upstream inserts one separator only when both groups are non-empty.
	[[nodiscard]] bool HasSeparator() const noexcept
	{
		return !extensionChannels.empty() && !coreChannels.empty();
	}
};

[[nodiscard]] OutputViewChannelGroups GroupOutputViewChannels(
	const std::vector<OutputPanelChannel>& channels);

} // namespace workbench::win32
