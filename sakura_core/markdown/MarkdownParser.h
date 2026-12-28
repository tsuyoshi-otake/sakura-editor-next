/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <cstddef>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace markdown {

//! The block types rendered by the lightweight native Markdown preview.
enum class BlockKind {
	Heading,
	Paragraph,
	BulletListItem,
	OrderedListItem,
	BlockQuote,
	CodeBlock,
	HorizontalRule,
	Image,
	Table,
	FrontMatter,
	Math,
	MermaidDiagram,
};

//! Inline decoration kinds projected by the native renderer.
enum class InlineKind {
	Emphasis,
	Strong,
	Code,
	Link,
	Image,
	Strikethrough,
	Autolink,
	Math,
};

enum class TaskListState {
	NotTask,
	Unchecked,
	Checked,
};

//! Why native preview is showing inert source instead of pretending to execute
//! a capability that is not available in the process.
enum class NativeFallbackKind {
	None,
	LiteralSource,
	UnsupportedSyntax,
	LimitExceeded,
};

enum class FrontMatterMode {
	Hide,
	Table,
	CodeBlock,
};

class FrontMatterField final {
public:
	FrontMatterField(std::wstring name, std::wstring value) : m_name(std::move(name)), m_value(std::move(value)) {}
	[[nodiscard]] const std::wstring& Name() const noexcept { return m_name; }
	[[nodiscard]] const std::wstring& Value() const noexcept { return m_value; }

private:
	friend class Block;
	std::wstring m_name;
	std::wstring m_value;
};

enum class TableAlignment {
	Default,
	Left,
	Center,
	Right,
};

enum class ResourceUse {
	Link,
	Image,
};

//! The result of resolving a Markdown resource without performing I/O.
enum class ResourceDisposition {
	ResolvedLocal,
	//! Decoded, case-sensitive path relative to the active Linux workspace.
	ResolvedWorkspace,
	//! Absolute HTTPS image admitted by the default VS Code Strict policy.
	ResolvedHttps,
	Fragment,
	ExternalBlocked,
	UnsafeSchemeBlocked,
	OutsideAllowedRoots,
	LimitExceeded,
	Invalid,
};

class ResourceReference final {
public:
	[[nodiscard]] ResourceUse Use() const noexcept { return use; }
	[[nodiscard]] ResourceDisposition Disposition() const noexcept { return disposition; }
	[[nodiscard]] const std::wstring& Original() const noexcept { return original; }
	[[nodiscard]] const std::wstring& ResolvedPath() const noexcept { return resolvedPath; }
	[[nodiscard]] const std::wstring& AllowedRoot() const noexcept { return allowedRoot; }
	[[nodiscard]] const std::wstring& ImageIdentity() const noexcept
	{
		return disposition == ResourceDisposition::ResolvedHttps ? original : resolvedPath;
	}

	//! Revocation removes both the resolved target and its authorization root.
	void Deny() noexcept
	{
		disposition = ResourceDisposition::ExternalBlocked;
		resolvedPath.clear();
		allowedRoot.clear();
	}

private:
	friend class MarkdownResourceResolver;
	ResourceUse use = ResourceUse::Link;
	ResourceDisposition disposition = ResourceDisposition::Invalid;
	std::wstring original;
	//! Win32 absolute for ResolvedLocal, POSIX relative for ResolvedWorkspace.
	std::wstring resolvedPath;
	//! The root the native image loader must verify again after following reparse points.
	std::wstring allowedRoot;
};

class InlineSpan final {
public:
	InlineSpan(InlineKind kind, std::size_t start, std::size_t length, std::optional<ResourceReference> resource = {})
		: m_kind(kind), m_start(start), m_length(length), m_resource(std::move(resource)) {}
	[[nodiscard]] InlineKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] std::size_t Start() const noexcept { return m_start; }
	[[nodiscard]] std::size_t Length() const noexcept { return m_length; }
	[[nodiscard]] const std::optional<ResourceReference>& Resource() const noexcept { return m_resource; }
	void DenyResource() noexcept { if (m_resource) m_resource->Deny(); }

	//! Transform both ends against the same source text, including collapsed ranges.
	template <typename Projection>
	void Remap(const Projection& map)
	{
		const auto start = map(m_start);
		const auto end = map(m_start + m_length);
		m_start = start;
		m_length = end > start ? end - start : 0;
	}

private:
	InlineKind m_kind;
	std::size_t m_start;
	std::size_t m_length;
	std::optional<ResourceReference> m_resource;
};

class TableCell final {
public:
	TableCell(std::wstring text, std::vector<InlineSpan> spans)
		: m_text(std::move(text)), m_spans(std::move(spans)) {}
	[[nodiscard]] const std::wstring& Text() const noexcept { return m_text; }
	[[nodiscard]] const std::vector<InlineSpan>& InlineSpans() const noexcept { return m_spans; }

private:
	friend class Block;
	std::wstring m_text;
	std::vector<InlineSpan> m_spans;
};

class TableRow final {
public:
	TableRow(bool header, std::vector<TableCell> cells) : m_header(header), m_cells(std::move(cells)) {}
	[[nodiscard]] bool Header() const noexcept { return m_header; }
	[[nodiscard]] const std::vector<TableCell>& Cells() const noexcept { return m_cells; }

private:
	friend class Block;
	bool m_header;
	std::vector<TableCell> m_cells;
};

class ImageNode final {
public:
	ImageNode(std::wstring altText, ResourceReference source)
		: m_altText(std::move(altText)), m_source(std::move(source)) {}
	[[nodiscard]] const std::wstring& AltText() const noexcept { return m_altText; }
	[[nodiscard]] const ResourceReference& Source() const noexcept { return m_source; }
	void DenySource() noexcept { m_source.Deny(); }

private:
	std::wstring m_altText;
	ResourceReference m_source;
};

class Document;
struct ParseOptions;

//! Blocks keep their text, ranges and source coordinate together. Only the
//! parser builds arbitrary syntax. Presentation code can construct literal
//! paragraphs, titles and tables without invoking Markdown interpretation.
class Block final {
public:
	[[nodiscard]] static Block Paragraph(std::wstring content, std::size_t line = 0);
	[[nodiscard]] static Block StyledParagraph(std::wstring content, std::size_t line,
		std::vector<InlineSpan> spans);
	[[nodiscard]] static Block Title(std::wstring content);
	[[nodiscard]] static Block Table(std::size_t columns, std::vector<TableRow> rows);
	[[nodiscard]] BlockKind Kind() const noexcept { return kind; }
	[[nodiscard]] int Level() const noexcept { return level; }
	[[nodiscard]] const std::wstring& Marker() const noexcept { return marker; }
	[[nodiscard]] const std::wstring& Text() const noexcept { return text; }
	[[nodiscard]] const std::vector<InlineSpan>& InlineSpans() const noexcept { return inlineSpans; }
	[[nodiscard]] const std::vector<TableAlignment>& TableAlignments() const noexcept { return tableAlignments; }
	[[nodiscard]] const std::vector<TableRow>& TableRows() const noexcept { return tableRows; }
	[[nodiscard]] const std::vector<ImageNode>& Images() const noexcept { return images; }
	[[nodiscard]] const std::wstring& Language() const noexcept { return language; }
	[[nodiscard]] TaskListState TaskState() const noexcept { return taskListState; }
	[[nodiscard]] NativeFallbackKind FallbackKind() const noexcept { return fallbackKind; }
	[[nodiscard]] FrontMatterMode FrontMatter() const noexcept { return frontMatterMode; }
	[[nodiscard]] const std::vector<FrontMatterField>& FrontMatterFields() const noexcept { return frontMatterFields; }
	[[nodiscard]] std::size_t SourceLine() const noexcept { return sourceLine; }

private:
	friend class Document;
	friend class MarkdownBlockParser;
	friend Document ParseMarkdown(std::wstring_view, const ParseOptions&);
	void RestrictToText(std::size_t ordinal) noexcept;

	BlockKind kind = BlockKind::Paragraph;
	//! Heading depth for headings, indentation depth for list items.
	int level = 0;
	//! A rendered list marker, empty for non-list blocks.
	std::wstring marker;
	//! Plain text after inline Markdown has been normalized for display.
	std::wstring text;
	//! Ranges in text that receive an inline visual treatment.
	std::vector<InlineSpan> inlineSpans;
	std::vector<TableAlignment> tableAlignments;
	std::vector<TableRow> tableRows;
	//! Standalone images that belong to one Markdown paragraph. Consecutive
	//! image-only source lines share a row and wrap only when width requires it.
	std::vector<ImageNode> images;
	//! Normalized first word of a fenced-code info string.
	std::wstring language;
	TaskListState taskListState = TaskListState::NotTask;
	NativeFallbackKind fallbackKind = NativeFallbackKind::None;
	FrontMatterMode frontMatterMode = FrontMatterMode::Table;
	std::vector<FrontMatterField> frontMatterFields;
	std::size_t sourceLine = 0;
};

enum class CapabilityStatus {
	Supported,
	Partial,
	Unsupported,
};

//! Explicit native-preview boundaries. Unsupported features must never be inferred
//! from visual similarity with a full semantic renderer.
struct PreviewCapabilities {
	const CapabilityStatus localImageProjection = CapabilityStatus::Supported;
	const CapabilityStatus secureRemoteImageProjection = CapabilityStatus::Supported;
	const CapabilityStatus linkActivation = CapabilityStatus::Unsupported;
	//! Scroll sync is two independent directions upstream, named after the
	//! settings that gate them: markdown.preview.scrollPreviewWithEditor moves
	//! the preview when the editor scrolls, and
	//! markdown.preview.scrollEditorWithPreview moves the editor when the
	//! preview scrolls. One combined flag could not state that one direction
	//! works while the other does not, so the boundary is declared per axis.
	const CapabilityStatus scrollPreviewWithEditor = CapabilityStatus::Supported;
	const CapabilityStatus scrollEditorWithPreview = CapabilityStatus::Supported;
	const CapabilityStatus rawHtmlExecution = CapabilityStatus::Unsupported;
	const CapabilityStatus mathTypesetting{ CapabilityStatus::Partial };
	/*!
		@brief Native flowchart drawing

		Split from the other diagram families because they have genuinely
		different outcomes: a `graph`/`flowchart` block inside the supported
		subset is laid out and drawn, while every other family stays literal. A
		single flag could not say that.
	*/
	const CapabilityStatus mermaidFlowchartRendering = CapabilityStatus::Supported;
	//! `sequenceDiagram`, `classDiagram`, `stateDiagram`, `gantt`, and the rest.
	const CapabilityStatus mermaidNonFlowchartRendering = CapabilityStatus::Unsupported;
};

enum class ParseCompletion {
	Complete,
	InputLimitReached,
	BlockLimitReached,
};

class Document final {
public:
	[[nodiscard]] static Document PlainText(std::wstring text);
	//! A structured document has no backing editor. Revoke every image and
	//! link and use output ordinals as source positions before publication.
	[[nodiscard]] static Document Structured(std::vector<Block> content);
	[[nodiscard]] const std::vector<Block>& Blocks() const noexcept { return blocks; }
	[[nodiscard]] std::vector<Block> TakeBlocks() && noexcept { return std::move(blocks); }
	[[nodiscard]] PreviewCapabilities Capabilities() const noexcept;
	[[nodiscard]] ParseCompletion Completion() const noexcept { return completion; }

private:
	friend Document ParseMarkdown(std::wstring_view, const ParseOptions&);
	enum class Origin { Editor, Workspace, Structured };
	Origin origin = Origin::Editor;
	std::vector<Block> blocks;
	ParseCompletion completion = ParseCompletion::Complete;
};

struct ParseLimits {
	const std::size_t maximumInputCharacters = 16U * 1024U * 1024U;
	const std::size_t maximumBlocks = 1U * 1024U * 1024U;
	const std::size_t maximumHtmlDepth = 64;
	const std::size_t maximumInlineDepth = 32;
	const std::size_t maximumImages = 1024;
	const std::size_t maximumFrontMatterLines = 1024;
	const std::size_t maximumFrontMatterFields = 512;
};

struct ParseOptions final {
	ParseOptions() = default;
	explicit ParseOptions(const ParseLimits& bounds) noexcept : limits(bounds) {}
	explicit ParseOptions(FrontMatterMode mode) noexcept : frontMatterMode(mode) {}
	ParseOptions(std::wstring document, std::wstring root, const ParseLimits& bounds = {})
		: limits(bounds), m_documentPath(std::move(document)), m_workspaceRoot(std::move(root)) {}

	const FrontMatterMode frontMatterMode = FrontMatterMode::Table;
	const ParseLimits limits{};

	void BindLocalDocument(std::wstring document, std::wstring root)
	{
		m_documentPath = std::move(document);
		m_workspaceRoot = std::move(root);
		m_remoteDocumentPath.reset();
	}
	//! Even an offline or unbound Linux document excludes Windows path resolution.
	//! An empty binding must remain present until an explicit local bind.
	void BindRemoteDocument(std::wstring path = {})
	{
		m_remoteDocumentPath.emplace(std::move(path));
		m_documentPath.clear();
		m_workspaceRoot.clear();
	}
	[[nodiscard]] const std::wstring& DocumentPath() const noexcept { return m_documentPath; }
	[[nodiscard]] const std::wstring& WorkspaceRoot() const noexcept { return m_workspaceRoot; }
	[[nodiscard]] const std::optional<std::wstring>& RemoteDocumentPath() const noexcept { return m_remoteDocumentPath; }

private:
	//! Absolute path of the Markdown document, when one exists.
	std::wstring m_documentPath;
	//! Semantic workspace folder. Root-relative resources resolve here; an empty
	//! value makes the document directory the only local-resource root.
	std::wstring m_workspaceRoot;
	//! Already decoded, relative to the Linux root.
	std::optional<std::wstring> m_remoteDocumentPath;
};

//! Parses Markdown into a safe, window-independent render model. Raw HTML is
//! interpreted only as a bounded set of structural and semantic wrappers and
//! is never executed.
[[nodiscard]] Document ParseMarkdown(std::wstring_view source, const ParseOptions& options = {});

enum class LiveUpdateAction {
	None,
	AwaitStableRevision,
	Render,
};

//! Pure debounce contract used by the existing edit timer. A changed revision
//! must be observed unchanged once before it is rendered.
class PreviewLiveUpdateModel final {
public:
	[[nodiscard]] LiveUpdateAction Observe(int revision) noexcept;
	void Commit(int revision) noexcept;
	void Reset() noexcept;

	[[nodiscard]] int RenderedRevision() const noexcept { return m_renderedRevision; }
	[[nodiscard]] bool HasPendingUpdate() const noexcept { return m_pending; }

private:
	int m_renderedRevision = -1;
	int m_observedRevision = -1;
	bool m_pending = false;
};

} // namespace markdown
