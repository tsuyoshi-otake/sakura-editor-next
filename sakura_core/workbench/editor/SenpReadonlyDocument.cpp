/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include "workbench/editor/SenpReadonlyDocument.h"
#include <iterator>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace workbench::editor {
namespace {
constexpr std::size_t kMaximumBlocks = 4096;
bool Title(std::wstring_view text)
{
	return !text.empty() && text.size() <= 256 && std::ranges::none_of(text,
		[](wchar_t value) { return value < 0x20 || value == 0x7f; });
}
markdown::TableRow Row(const std::vector<std::wstring>& values, bool header)
{
	std::vector<markdown::TableCell> cells;
	cells.reserve(values.size());
	std::ranges::transform(values, std::back_inserter(cells),
		[](const auto& value) { return markdown::TableCell{ value, {} }; });
	return markdown::TableRow(header, std::move(cells));
}
}

SenpPreparedDocument PrepareSenpReadonlyDocument(const senp::effect::PublishDocument& source,
	std::optional<SenpStructuredSectionRange> range, const std::wstring_view fieldLabel,
	const std::wstring_view valueLabel)
{
	if (!senp::effect::ValidateDocument(source) || !Title(source.title)) return {};
	const auto first = range ? range->First() : 0, count = range ? range->Count() : source.sections.size();
	if (first > source.sections.size() || count > source.sections.size() - first) return {};
	for (auto index = first; index < first + count; ++index)
		if (std::holds_alternative<senp::effect::TextResourceSection>(source.sections[index])) return { SenpDocumentResult::Unsupported, {} };
	std::vector<markdown::Block> blocks;
	blocks.push_back(markdown::Block::Title(source.title));
	for (auto index = first; index < first + count; ++index) {
		const auto& section = source.sections[index];
		if (const auto* text = std::get_if<senp::effect::MarkdownSection>(&section)) {
			const markdown::ParseOptions options(markdown::ParseLimits{
				.maximumInputCharacters = 262144,
				.maximumBlocks = kMaximumBlocks - blocks.size(),
				.maximumImages = 64,
			});
			auto parsed = markdown::ParseMarkdown(text->text, options);
			if (parsed.Completion() != markdown::ParseCompletion::Complete) return {};
			std::ranges::move(std::move(parsed).TakeBlocks(), std::back_inserter(blocks));
		} else if (const auto* metadata = std::get_if<senp::effect::MetadataSection>(&section)) {
			if (metadata->fields.empty()) continue;
			std::vector<markdown::TableRow> rows;
			rows.reserve(metadata->fields.size() + 1);
			rows.push_back(Row({ std::wstring(fieldLabel), std::wstring(valueLabel) }, true));
			std::ranges::transform(metadata->fields, std::back_inserter(rows),
				[](const auto& field) { return Row({ field.name, field.value }, false); });
			blocks.push_back(markdown::Block::Table(2, std::move(rows)));
		} else if (const auto* data = std::get_if<senp::effect::TableSection>(&section)) {
			std::vector<markdown::TableRow> rows;
			rows.reserve(data->rows.size() + 1);
			rows.push_back(Row(data->columns, true));
			std::ranges::transform(data->rows, std::back_inserter(rows),
				[](const auto& row) { return Row(row.cells, false); });
			blocks.push_back(markdown::Block::Table(data->columns.size(), std::move(rows)));
		}
		if (blocks.size() > kMaximumBlocks) return {};
	}
	return { SenpDocumentResult::Accepted, markdown::Document::Structured(std::move(blocks)) };
}

SenpReadonlyDocument::SenpReadonlyDocument(SenpReadonlyInput input) : m_input(std::move(input))
{
	const auto& scope = m_input.scope;
	const senp::effect::PublishDocument probe{ m_input.resourceId, m_input.title, 0, {} };
	if (m_input.inputId.empty() || scope.ExtensionId().empty() || scope.OwnerGeneration() <= 0
		|| scope.WorkspaceRevision() < 0 || scope.AccountGeneration() < 0 || !Title(m_input.title)
		|| !senp::effect::ValidateDocument(probe)) throw std::invalid_argument("Invalid SENP readonly document input.");
}
bool SenpReadonlyDocument::Matches(const senp::effect::OperationContext& context) const noexcept
{
	return m_pending && context.ownerGeneration == m_pending->ownerGeneration
		&& context.workspaceRevision == m_pending->workspaceRevision && context.accountGeneration == m_pending->accountGeneration
		&& context.requestGeneration == m_pending->requestGeneration;
}
SenpDocumentTransition SenpReadonlyDocument::Finish(SenpDocumentState state, SenpDocumentResult result) noexcept
{
	auto retired = std::exchange(m_pending, std::nullopt);
	if (m_generation == UINT64_MAX) { state = SenpDocumentState::Closed; result = SenpDocumentResult::Closed; }
	else ++m_generation;
	m_state = state;
	if (state == SenpDocumentState::Closed || state == SenpDocumentState::Expired) m_content.reset();
	return { result, std::move(retired) };
}
SenpDocumentTransition SenpReadonlyDocument::Begin(senp::effect::OperationContext context)
{
	if (m_state == SenpDocumentState::Closed || m_state == SenpDocumentState::Expired) return { SenpDocumentResult::Closed, {} };
	const auto& scope = m_input.scope;
	if (context.ownerGeneration != scope.OwnerGeneration() || context.workspaceRevision != scope.WorkspaceRevision()
		|| context.accountGeneration != scope.AccountGeneration() || context.requestGeneration <= m_lastRequest)
		return { SenpDocumentResult::Stale, {} };
	if (!senp::effect::Validate({ 2, 1, 1, senp::effect::EventMessage{ context, senp::effect::DocumentRequest{ m_input.resourceId } } })) return { SenpDocumentResult::Invalid };
	auto transition = Finish(SenpDocumentState::Loading, SenpDocumentResult::Accepted);
	if (transition.result != SenpDocumentResult::Accepted) return transition;
	m_lastRequest = context.requestGeneration; m_pending = std::move(context);
	return transition;
}
SenpDocumentTransition SenpReadonlyDocument::Apply(const senp::effect::OperationContext& context, senp::effect::PublishDocument document)
{
	if (!Matches(context)) return { SenpDocumentResult::Stale, {} };
	if (document.resourceId != m_input.resourceId || !Title(document.title) || !senp::effect::ValidateDocument(document))
		return Finish(SenpDocumentState::Failed, SenpDocumentResult::Invalid);
	if (document.revision < m_lastRevision) return Finish(SenpDocumentState::Failed, SenpDocumentResult::Stale);
	if (document.revision == m_lastRevision && (!m_content || *m_content != document))
		return Finish(SenpDocumentState::Failed, SenpDocumentResult::Invalid);
	auto content = std::make_shared<const senp::effect::PublishDocument>(std::move(document));
	m_lastRevision = content->revision; m_content = std::move(content);
	return Finish(SenpDocumentState::Ready, SenpDocumentResult::Accepted);
}
SenpDocumentTransition SenpReadonlyDocument::Fail(const senp::effect::OperationContext& context)
{
	if (!Matches(context)) return { SenpDocumentResult::Stale, {} };
	return Finish(SenpDocumentState::Failed, SenpDocumentResult::Accepted);
}
SenpDocumentTransition SenpReadonlyDocument::Expire() noexcept
{
	if (m_state == SenpDocumentState::Closed || m_state == SenpDocumentState::Expired) return { SenpDocumentResult::Closed, {} };
	return Finish(SenpDocumentState::Expired, SenpDocumentResult::Accepted);
}
SenpDocumentTransition SenpReadonlyDocument::Close() noexcept
{
	if (m_state == SenpDocumentState::Closed) return { SenpDocumentResult::Closed, {} };
	return Finish(SenpDocumentState::Closed, SenpDocumentResult::Accepted);
}

} // namespace workbench::editor
