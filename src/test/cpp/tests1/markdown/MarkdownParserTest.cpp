/*! @file */
#include "pch.h"

#include "markdown/MarkdownParser.h"
#include "markdown/MarkdownMath.h"

#include <algorithm>
#include <cstdio>

namespace markdown {
namespace {

[[nodiscard]] const InlineSpan* FindInline(const Block& block, InlineKind kind)
{
	const auto found = std::find_if(block.InlineSpans().begin(), block.InlineSpans().end(),
		[kind](const InlineSpan& span) { return span.Kind() == kind; });
	return found == block.InlineSpans().end() ? nullptr : &*found;
}

[[nodiscard]] std::size_t CountInline(const Block& block, InlineKind kind)
{
	return static_cast<std::size_t>(std::count_if(block.InlineSpans().begin(), block.InlineSpans().end(),
		[kind](const InlineSpan& span) { return span.Kind() == kind; }));
}

TEST(MarkdownParser, RecognizesTheInitialNativePreviewBlockSubset)
{
	const auto document = ParseMarkdown(
		L"# Heading [site](https://example.test)\n"
		L"\n"
		L"A paragraph continues\n"
		L"on the next source line.\n"
		L"\n"
		L"- first bullet\n"
		L"1. first ordered item\n"
		L"> quoted text\n"
		L"\n"
		L"---\n"
		L"\n"
		L"```cpp\n"
		L"int value = 1;\n"
		L"```\n");

	ASSERT_EQ(7u, document.Blocks().size());
	EXPECT_EQ(BlockKind::Heading, document.Blocks()[0].Kind());
	EXPECT_EQ(1, document.Blocks()[0].Level());
	EXPECT_EQ(L"Heading site", document.Blocks()[0].Text());
	ASSERT_EQ(1u, document.Blocks()[0].InlineSpans().size());
	EXPECT_EQ(InlineKind::Link, document.Blocks()[0].InlineSpans()[0].Kind());
	EXPECT_EQ(8u, document.Blocks()[0].InlineSpans()[0].Start());
	EXPECT_EQ(4u, document.Blocks()[0].InlineSpans()[0].Length());
	ASSERT_TRUE(document.Blocks()[0].InlineSpans()[0].Resource().has_value());
	EXPECT_EQ(ResourceDisposition::ExternalBlocked,
		document.Blocks()[0].InlineSpans()[0].Resource()->Disposition());
	EXPECT_EQ(BlockKind::Paragraph, document.Blocks()[1].Kind());
	EXPECT_EQ(L"A paragraph continues on the next source line.", document.Blocks()[1].Text());
	EXPECT_EQ(BlockKind::BulletListItem, document.Blocks()[2].Kind());
	EXPECT_EQ(L"\x2022 ", document.Blocks()[2].Marker());
	EXPECT_EQ(BlockKind::OrderedListItem, document.Blocks()[3].Kind());
	EXPECT_EQ(L"1. ", document.Blocks()[3].Marker());
	EXPECT_EQ(BlockKind::BlockQuote, document.Blocks()[4].Kind());
	EXPECT_EQ(BlockKind::HorizontalRule, document.Blocks()[5].Kind());
	EXPECT_EQ(BlockKind::CodeBlock, document.Blocks()[6].Kind());
	EXPECT_EQ(L"int value = 1;", document.Blocks()[6].Text());
	EXPECT_EQ(L"cpp", document.Blocks()[6].Language());
}

TEST(MarkdownParser, PreservesUnclosedFencedCodeAsCodeAndLeavesMalformedLinksLiteral)
{
	const auto document = ParseMarkdown(L"~~~\nline one\nline two\n\n[text](missing\n");

	ASSERT_EQ(1u, document.Blocks().size());
	EXPECT_EQ(BlockKind::CodeBlock, document.Blocks().front().Kind());
	EXPECT_EQ(L"line one\nline two\n\n[text](missing", document.Blocks().front().Text());
	EXPECT_TRUE(document.Blocks().front().InlineSpans().empty());
}

TEST(MarkdownParser, ProjectsInlineFormattingAndTablesIntoTheNativeModel)
{
	const auto document = ParseMarkdown(
		L"Plain *emphasis*, **strong**, `code`, and [relative](guide.md).\n"
		L"\n"
		L"| Name | Value |\n"
		L"| :--- | ---: |\n"
		L"| **alpha** | `1` |\n",
		{ L"C:\\workspace\\docs\\readme.md", L"C:\\workspace" });

	ASSERT_EQ(2u, document.Blocks().size());
	const auto& paragraph = document.Blocks()[0];
	EXPECT_EQ(BlockKind::Paragraph, paragraph.Kind());
	EXPECT_NE(nullptr, FindInline(paragraph, InlineKind::Emphasis));
	EXPECT_NE(nullptr, FindInline(paragraph, InlineKind::Strong));
	EXPECT_NE(nullptr, FindInline(paragraph, InlineKind::Code));
	const auto* link = FindInline(paragraph, InlineKind::Link);
	ASSERT_NE(nullptr, link);
	ASSERT_TRUE(link->Resource().has_value());
	EXPECT_EQ(ResourceDisposition::ResolvedLocal, link->Resource()->Disposition());
	EXPECT_EQ(L"C:\\workspace\\docs\\guide.md", link->Resource()->ResolvedPath());

	const auto& table = document.Blocks()[1];
	EXPECT_EQ(BlockKind::Table, table.Kind());
	ASSERT_EQ(2u, table.TableRows().size());
	ASSERT_EQ(2u, table.TableAlignments().size());
	EXPECT_EQ(TableAlignment::Left, table.TableAlignments()[0]);
	EXPECT_EQ(TableAlignment::Right, table.TableAlignments()[1]);
	EXPECT_TRUE(table.TableRows()[0].Header());
	ASSERT_EQ(2u, table.TableRows()[1].Cells().size());
	ASSERT_EQ(1u, table.TableRows()[1].Cells()[0].InlineSpans().size());
	EXPECT_EQ(InlineKind::Strong, table.TableRows()[1].Cells()[0].InlineSpans()[0].Kind());
}

TEST(MarkdownParser, ConvertsSafeHtmlWrappersWithoutExposingOrExecutingRawTags)
{
	const auto document = ParseMarkdown(
		L"<h1 align=\"center\"><img src=\"./hero.png\" alt=\"Hero\" onerror=\"boom()\"></h1>\n"
		L"<p onclick=\"boom()\">Safe <strong>bold</strong> and <em>emphasis</em>. "
		L"<a href=\"javascript:boom()\">blocked link</a></p>\n"
		L"<script>secretScriptText()</script><style>secretStyleText{}</style>\n"
		L"<table><tr><th>A</th><th>B</th></tr><tr><td>one</td><td>two</td></tr></table>\n",
		{ L"C:\\workspace\\README.md", L"C:\\workspace" });

	ASSERT_FALSE(document.Blocks().empty());
	ASSERT_EQ(BlockKind::Image, document.Blocks().front().Kind());
	ASSERT_EQ(1u, document.Blocks().front().Images().size());
	EXPECT_EQ(L"Hero", document.Blocks().front().Images().front().AltText());
	EXPECT_EQ(ResourceDisposition::ResolvedLocal, document.Blocks().front().Images().front().Source().Disposition());
	EXPECT_EQ(L"C:\\workspace\\hero.png", document.Blocks().front().Images().front().Source().ResolvedPath());

	bool foundTable = false;
	bool foundUnsafeLink = false;
	std::wstring allVisibleText;
	for (const auto& block : document.Blocks()) {
		allVisibleText.append(block.Text());
		if (block.Kind() == BlockKind::Table) foundTable = true;
		for (const auto& span : block.InlineSpans()) {
			if (span.Kind() == InlineKind::Link && span.Resource().has_value()
				&& span.Resource()->Disposition() == ResourceDisposition::UnsafeSchemeBlocked) {
				foundUnsafeLink = true;
			}
		}
	}
	EXPECT_TRUE(foundTable);
	EXPECT_TRUE(foundUnsafeLink);
	EXPECT_EQ(std::wstring::npos, allVisibleText.find(L'<'));
	EXPECT_EQ(std::wstring::npos, allVisibleText.find(L"secretScriptText"));
	EXPECT_EQ(std::wstring::npos, allVisibleText.find(L"secretStyleText"));
	EXPECT_EQ(std::wstring::npos, allVisibleText.find(L"onclick"));
	EXPECT_EQ(std::wstring::npos, allVisibleText.find(L"onerror"));
}

TEST(MarkdownParser, KeepsConsecutiveHtmlBadgesInOneImageRow)
{
	const auto document = ParseMarkdown(
		L"<p>\n"
		L"  <a href=\"https://example.test/build\"><img src=\"https://example.test/build.svg\" alt=\"Build\"></a>\n"
		L"  <img src=\"https://example.test/platform.svg\" alt=\"Platform\">\n"
		L"  <a href=\"./LICENSE\"><img src=\"https://example.test/license.svg\" alt=\"License\"></a>\n"
		L"</p>\n");

	ASSERT_EQ(1u, document.Blocks().size());
	ASSERT_EQ(BlockKind::Image, document.Blocks().front().Kind());
	ASSERT_EQ(3u, document.Blocks().front().Images().size());
	EXPECT_EQ(L"Build", document.Blocks().front().Images()[0].AltText());
	EXPECT_EQ(L"Platform", document.Blocks().front().Images()[1].AltText());
	EXPECT_EQ(L"License", document.Blocks().front().Images()[2].AltText());
	for (const auto& image : document.Blocks().front().Images()) {
		EXPECT_EQ(ResourceDisposition::ResolvedHttps, image.Source().Disposition());
	}
}

TEST(MarkdownParser, ProjectsAdditionalSafeHtmlElementsIntoNativeMarkdown)
{
	const auto document = ParseMarkdown(
		L"<p>safe <kbd>Ctrl+C</kbd> <del>old</del> <s>stale</s> <mark>new</mark></p>\n"
		L"<dl><dt>Term</dt><dd>Definition</dd></dl>\n"
		L"<table><caption>Caption</caption><thead><tr><th>Name</th></tr></thead>"
		L"<tbody><tr><td>Value</td></tr></tbody></table>\n"
		L"<button>must not appear</button><textarea>nor this</textarea>\n");

	ASSERT_FALSE(document.Blocks().empty());
	std::wstring allVisibleText;
	bool foundTable = false;
	for (const auto& block : document.Blocks()) {
		allVisibleText.append(block.Text());
		if (block.Kind() == BlockKind::Table) foundTable = true;
	}
	EXPECT_NE(std::wstring::npos, allVisibleText.find(L"safe Ctrl+C old stale new"));
	EXPECT_NE(std::wstring::npos, allVisibleText.find(L"Term"));
	EXPECT_NE(std::wstring::npos, allVisibleText.find(L"Definition"));
	EXPECT_NE(std::wstring::npos, allVisibleText.find(L"Caption"));
	EXPECT_EQ(std::wstring::npos, allVisibleText.find(L"must not appear"));
	EXPECT_EQ(std::wstring::npos, allVisibleText.find(L"nor this"));
	EXPECT_TRUE(foundTable);

	const auto& paragraph = document.Blocks().front();
	EXPECT_EQ(1u, CountInline(paragraph, InlineKind::Code));
	EXPECT_EQ(2u, CountInline(paragraph, InlineKind::Strikethrough));
}

TEST(MarkdownParser, PreservesHtmlBreaksPreformattedBackticksAndLinkLabels)
{
	const auto document = ParseMarkdown(
		L"<p>one<br>two<br/>three</p>\n"
		L"<pre><code>&lt;b&gt; ``` inside</code></pre>\n"
		L"<a href=\"#section\">label [x]</a>\n");

	const Block* paragraph = nullptr;
	const Block* code = nullptr;
	const Block* link = nullptr;
	for (const auto& block : document.Blocks()) {
		if (block.Kind() == BlockKind::Paragraph && paragraph == nullptr) paragraph = &block;
		if (block.Kind() == BlockKind::CodeBlock) code = &block;
		if (block.Kind() == BlockKind::Paragraph && FindInline(block, InlineKind::Link) != nullptr) link = &block;
	}
	ASSERT_NE(nullptr, paragraph);
	ASSERT_NE(nullptr, code);
	ASSERT_NE(nullptr, link);
	EXPECT_EQ(L"one\ntwo\nthree", paragraph->Text());
	EXPECT_EQ(L"<b> ``` inside", code->Text());
	EXPECT_EQ(L"label [x]", link->Text());
	ASSERT_EQ(1u, CountInline(*link, InlineKind::Link));
}

TEST(MarkdownParser, PreservesLiteralHtmlInsideMarkdownCodeBeforeSanitizingRawHtml)
{
	const auto document = ParseMarkdown(
		L"`<b>inline</b>`\n\n"
		L"```html\n"
		L"<script>alert(1)</script>\n"
		L"<div onclick=\"boom()\">literal</div>\n"
		L"```\n\n"
		L"<script>outside()</script><p>safe</p>\n");

	ASSERT_EQ(3u, document.Blocks().size());
	EXPECT_EQ(BlockKind::Paragraph, document.Blocks()[0].Kind());
	EXPECT_EQ(L"<b>inline</b>", document.Blocks()[0].Text());
	ASSERT_EQ(1u, document.Blocks()[0].InlineSpans().size());
	EXPECT_EQ(InlineKind::Code, document.Blocks()[0].InlineSpans()[0].Kind());

	EXPECT_EQ(BlockKind::CodeBlock, document.Blocks()[1].Kind());
	EXPECT_EQ(L"html", document.Blocks()[1].Language());
	EXPECT_EQ(L"<script>alert(1)</script>\n<div onclick=\"boom()\">literal</div>",
		document.Blocks()[1].Text());

	EXPECT_EQ(BlockKind::Paragraph, document.Blocks()[2].Kind());
	EXPECT_EQ(L"safe", document.Blocks()[2].Text());
}

math::Metrics MeasureMath(std::wstring_view text, int font)
{
	const int em = math::kFontSizes.at(font);
	return { em * static_cast<int>(text.size()) / 2, em, em / 4 };
}

TEST(MarkdownMath, LaysOutBothScriptsFractionsAndRootsAgainstOneBaseline)
{
	const auto scripts = math::Typeset(L"x_i^2", false, MeasureMath);
	ASSERT_TRUE(scripts);
	ASSERT_EQ(3u, scripts->glyphs.size());
	EXPECT_EQ(scripts->glyphs[1].x, scripts->glyphs[2].x);
	EXPECT_GT(scripts->glyphs[1].baseline, scripts->glyphs[0].baseline);
	EXPECT_LT(scripts->glyphs[2].baseline, scripts->glyphs[0].baseline);
	const auto equation = math::Typeset(LR"(\frac{\alpha+1}{\sqrt{x^2+y^2}})", true, MeasureMath);
	ASSERT_TRUE(equation);
	ASSERT_GE(equation->strokes.size(), 5u);
	ASSERT_GE(equation->glyphs.size(), 8u);
	EXPECT_EQ(L"\u03b1", equation->glyphs.front().text);
	EXPECT_LT(equation->glyphs.front().baseline, equation->strokes.front().y1);
	EXPECT_GT(equation->glyphs[3].baseline, equation->strokes.front().y1);
	for (const auto& glyph : equation->glyphs) {
		EXPECT_LE(0, glyph.x);
		EXPECT_LT(glyph.x, equation->width);
		EXPECT_LE(-equation->ascent, glyph.baseline);
		EXPECT_LT(glyph.baseline, equation->descent);
	}
}

TEST(MarkdownMath, RejectsUnsupportedCommandsImbalanceAndExcessWorkWithoutPartialResults)
{
	for (const auto* text : { L"", L"x^", L"x_2_3", L"{y", L"}", L"\\frac{a}", L"\\sqrt[3]{b}",
		L"\\input{secret}", L"\\href{file:///a}{a}", L"\\write18{cmd}", L"\\def\\foo{hi}", L"x%comment" })
		EXPECT_FALSE(math::Typeset(text, true, MeasureMath)) << text;
	EXPECT_FALSE(math::Typeset(std::wstring(1025, L'x'), false, MeasureMath));
	EXPECT_FALSE(math::Typeset(std::wstring(300, L'x'), false, MeasureMath));
	EXPECT_FALSE(math::Typeset(std::wstring(30, L'{') + L"x" + std::wstring(30, L'}'), false, MeasureMath));
}

TEST(MarkdownMath, DistinguishesInlineDisplayCodeEscapesAndOpenDelimiters)
{
	const auto doc = ParseMarkdown(L"Cost \\$3. \x60$x$\x60 and $a^2+b^2=c^2$\n\n"
		L"$$\\frac{1}{2}$$\n\n$$\n\\sum_{i=1}^n i\n$$\n\n$$\nunfinished");
	ASSERT_EQ(4u, doc.Blocks().size());
	const auto* span = FindInline(doc.Blocks()[0], InlineKind::Math);
	ASSERT_NE(nullptr, span);
	EXPECT_EQ(1u, CountInline(doc.Blocks()[0], InlineKind::Math));
	EXPECT_EQ(L"a^2+b^2=c^2", doc.Blocks()[0].Text().substr(span->Start(), span->Length()));
	for (int i : { 1, 2 }) {
		EXPECT_EQ(BlockKind::Math, doc.Blocks()[i].Kind());
		EXPECT_TRUE(math::Typeset(doc.Blocks()[i].Text(), true, MeasureMath));
	}
	EXPECT_EQ(NativeFallbackKind::UnsupportedSyntax, doc.Blocks().back().FallbackKind());
}

TEST(MarkdownParser, ResolvesOnlyLocalResourcesInsideTheApprovedRoot)
{
	const auto document = ParseMarkdown(
		L"![local](images/local.png)\n\n"
		L"![root](/assets/root.png)\n\n"
		L"![traversal](../../outside.png)\n\n"
		L"![absolute](C:\\outside\\outside.png)\n\n"
		L"![external](https://example.test/image.png)\n\n"
		L"![data](data:image/png;base64,AAAA)\n\n"
		L"[fragment](#section) [script](javascript:boom()) [file](file:///C:/secret.txt)\n",
		{ L"C:\\workspace\\docs\\README.md", L"C:\\workspace" });

	ASSERT_EQ(7u, document.Blocks().size());
	ASSERT_EQ(1u, document.Blocks()[0].Images().size());
	EXPECT_EQ(ResourceDisposition::ResolvedLocal, document.Blocks()[0].Images().front().Source().Disposition());
	EXPECT_EQ(L"C:\\workspace\\docs\\images\\local.png", document.Blocks()[0].Images().front().Source().ResolvedPath());
	ASSERT_EQ(1u, document.Blocks()[1].Images().size());
	EXPECT_EQ(ResourceDisposition::ResolvedLocal, document.Blocks()[1].Images().front().Source().Disposition());
	EXPECT_EQ(L"C:\\workspace\\assets\\root.png", document.Blocks()[1].Images().front().Source().ResolvedPath());
	ASSERT_EQ(1u, document.Blocks()[2].Images().size());
	EXPECT_EQ(ResourceDisposition::OutsideAllowedRoots, document.Blocks()[2].Images().front().Source().Disposition());
	ASSERT_EQ(1u, document.Blocks()[3].Images().size());
	EXPECT_EQ(ResourceDisposition::OutsideAllowedRoots, document.Blocks()[3].Images().front().Source().Disposition());
	ASSERT_EQ(1u, document.Blocks()[4].Images().size());
	EXPECT_EQ(ResourceDisposition::ResolvedHttps, document.Blocks()[4].Images().front().Source().Disposition());
	ASSERT_EQ(1u, document.Blocks()[5].Images().size());
	EXPECT_EQ(ResourceDisposition::UnsafeSchemeBlocked, document.Blocks()[5].Images().front().Source().Disposition());

	const auto& links = document.Blocks()[6];
	ASSERT_EQ(3u, links.InlineSpans().size());
	EXPECT_EQ(ResourceDisposition::Fragment, links.InlineSpans()[0].Resource()->Disposition());
	EXPECT_EQ(ResourceDisposition::UnsafeSchemeBlocked, links.InlineSpans()[1].Resource()->Disposition());
	EXPECT_EQ(ResourceDisposition::UnsafeSchemeBlocked, links.InlineSpans()[2].Resource()->Disposition());
}

TEST(MarkdownParser, RemoteDocumentResolvesPosixResourcesOnceWithoutWindowsFallback)
{
	ParseOptions options{ L"C:\\workspace\\readme.md", L"C:\\workspace" };
	options.BindRemoteDocument(L"docs/A%20B/README.md");
	const auto document = ParseMarkdown(
		L"![case](./A.png) ![other](a.png) ![parent](../%E5%90%8D%20%23.png?v=1)\n\n"
		L"[root](/assets/next.md) [encoded](%252e%252e/file.md) [fragment](#here)\n", options);
	ASSERT_EQ(2u, document.Blocks().size());
	const auto& images = document.Blocks().front().Images();
	ASSERT_EQ(3u, images.size());
	for (const auto& image : images) EXPECT_EQ(ResourceDisposition::ResolvedWorkspace, image.Source().Disposition());
	EXPECT_EQ(L"docs/A%20B/A.png", images[0].Source().ResolvedPath());
	EXPECT_EQ(L"docs/A%20B/a.png", images[1].Source().ResolvedPath());
	EXPECT_EQ(L"docs/\u540d #.png", images[2].Source().ResolvedPath());
	const auto& links = document.Blocks().back().InlineSpans();
	ASSERT_EQ(3u, links.size());
	ASSERT_TRUE(std::ranges::all_of(links, [](const auto& link) { return static_cast<bool>(link.Resource()); }));
	EXPECT_EQ(ResourceDisposition::ResolvedWorkspace, links[0].Resource()->Disposition());
	EXPECT_EQ(L"assets/next.md", links[0].Resource()->ResolvedPath());
	EXPECT_EQ(L"docs/A%20B/%2e%2e/file.md", links[1].Resource()->ResolvedPath());
	EXPECT_EQ(ResourceDisposition::Fragment, links[2].Resource()->Disposition());
}

TEST(MarkdownParser, AnUnboundWorkspaceNeverReusesThePreviousLocalRoot)
{
	ParseOptions options{ L"C:\\workspace\\docs\\readme.md", L"C:\\workspace" };
	options.BindRemoteDocument();
	ASSERT_TRUE(options.RemoteDocumentPath().has_value());
	EXPECT_TRUE(options.RemoteDocumentPath()->empty());
	EXPECT_TRUE(options.DocumentPath().empty());
	EXPECT_TRUE(options.WorkspaceRoot().empty());
	const auto unbound = ParseMarkdown(L"![img](a.png)", options);
	ASSERT_EQ(1u, unbound.Blocks().size());
	ASSERT_EQ(1u, unbound.Blocks().front().Images().size());
	EXPECT_EQ(ResourceDisposition::Invalid, unbound.Blocks().front().Images().front().Source().Disposition());

	options.BindLocalDocument(L"C:\\workspace\\readme.md", L"C:\\workspace");
	EXPECT_FALSE(options.RemoteDocumentPath());
	const auto local = ParseMarkdown(L"![img](a.png)", options);
	ASSERT_EQ(1u, local.Blocks().size());
	ASSERT_EQ(1u, local.Blocks().front().Images().size());
	EXPECT_EQ(ResourceDisposition::ResolvedLocal, local.Blocks().front().Images().front().Source().Disposition());
}

TEST(MarkdownParser, MixedImageAndTextLinesAreNotDroppedOrCountedTwice)
{
	ParseOptions options(ParseLimits{ .maximumImages = 3 });
	options.BindRemoteDocument(L"test.md");
	const auto doc = ParseMarkdown(
		L"![one](one.png) and text\n\n![two](two.png)\n![three](three.png) ![four](four.png)\n", options);
	ASSERT_EQ(2u, doc.Blocks().size());
	EXPECT_NE(doc.Blocks()[0].Text().npos, doc.Blocks()[0].Text().find(L"and text"));
	ASSERT_EQ(3u, doc.Blocks()[1].Images().size());
	EXPECT_EQ(ResourceDisposition::ResolvedWorkspace, doc.Blocks()[1].Images()[1].Source().Disposition());
	EXPECT_EQ(ResourceDisposition::LimitExceeded, doc.Blocks()[1].Images()[2].Source().Disposition());
}

TEST(MarkdownParser, RemoteDocumentRejectsTraversalUnboundAndForeignTargets)
{
	ParseOptions options{ L"C:\\workspace\\readme.md", L"C:\\workspace" };
	options.BindRemoteDocument(L"docs/readme.md");
	for (const auto* target : { L"../../escape", L"%2e%2e/%2E%2E/escape", L"/../file",
		L"//other/a", L"%2F%2Fother/a", L"C:/workspace/a", L"C%3a/afile", L"%5C%5Chost",
		L"file:///local", L"vscode-remote://other/a", L"%00", L"%FF", L"bad%2", L"a%0ab" }) {
		SCOPED_TRACE(::testing::Message() << target);
		const auto doc = ParseMarkdown(std::wstring(L"![alt](") + target + L")", options);
		ASSERT_EQ(1u, doc.Blocks().size());
		ASSERT_EQ(1u, doc.Blocks().front().Images().size());
		const auto& source = doc.Blocks().front().Images().front().Source();
		EXPECT_NE(ResourceDisposition::ResolvedLocal, source.Disposition());
		EXPECT_NE(ResourceDisposition::ResolvedWorkspace, source.Disposition());
		EXPECT_TRUE(source.ResolvedPath().empty());
	}
	options.BindRemoteDocument(L"");
	const auto unbound = ParseMarkdown(L"![alt](local.png)", options);
	ASSERT_EQ(1u, unbound.Blocks().size());
	ASSERT_EQ(1u, unbound.Blocks().front().Images().size());
	EXPECT_EQ(ResourceDisposition::Invalid, unbound.Blocks().front().Images().front().Source().Disposition());
}

TEST(MarkdownParser, ProjectsExtendedGfmAndNativeOnlyFallbackNodesFromOneFixture)
{
	const auto document = ParseMarkdown(
		L"---\n"
		L"title: Native preview\n"
		L"tags:\n"
		L"  - editor\n"
		L"---\n"
		L"# Extended syntax\n\n"
		L"- [ ] unchecked\n"
		L"- [X] checked\n\n"
		L"~~removed~~ ~also~ ~~~plain~~~ <https://example.test/angle> https://example.test/bare "
		L"<irc://chat.example.test/room> <mail@example.test> www.example.test mail@example.test $z$\n\n"
		L"```C++ title=sample\n"
		L"int value = 1;\n"
		L"```\n\n"
		L"$$\n"
		L"x^2 + y^2\n"
		L"$$\n\n"
		L"```math\n"
		L"a/b\n"
		L"```\n\n"
		L"```mermaid\n"
		L"graph TD; A-->B\n"
		L"```\n\n"
		L":::mermaid\n"
		L"sequenceDiagram\n"
		L":::\n");

	ASSERT_EQ(10u, document.Blocks().size());
	const auto& frontMatter = document.Blocks()[0];
	EXPECT_EQ(BlockKind::FrontMatter, frontMatter.Kind());
	EXPECT_EQ(FrontMatterMode::Table, frontMatter.FrontMatter());
	EXPECT_EQ(NativeFallbackKind::None, frontMatter.FallbackKind());
	ASSERT_EQ(3u, frontMatter.FrontMatterFields().size());
	EXPECT_EQ(L"title", frontMatter.FrontMatterFields()[0].Name());
	EXPECT_EQ(L"Native preview", frontMatter.FrontMatterFields()[0].Value());
	EXPECT_EQ(L"  -", frontMatter.FrontMatterFields()[2].Name());
	EXPECT_EQ(L"editor", frontMatter.FrontMatterFields()[2].Value());

	EXPECT_EQ(BlockKind::Heading, document.Blocks()[1].Kind());
	EXPECT_EQ(5u, document.Blocks()[1].SourceLine());
	EXPECT_EQ(TaskListState::Unchecked, document.Blocks()[2].TaskState());
	EXPECT_EQ(L"unchecked", document.Blocks()[2].Text());
	EXPECT_EQ(TaskListState::Checked, document.Blocks()[3].TaskState());
	EXPECT_EQ(L"checked", document.Blocks()[3].Text());

	const auto& inlineSyntax = document.Blocks()[4];
	EXPECT_EQ(L"removed also ~~~plain~~~ https://example.test/angle https://example.test/bare "
		L"irc://chat.example.test/room mail@example.test www.example.test mail@example.test z", inlineSyntax.Text());
	EXPECT_EQ(2u, CountInline(inlineSyntax, InlineKind::Strikethrough));
	EXPECT_EQ(6u, CountInline(inlineSyntax, InlineKind::Autolink));
	EXPECT_EQ(1u, CountInline(inlineSyntax, InlineKind::Math));
	std::size_t blockedExternal = 0;
	std::size_t blockedUnsafeScheme = 0;
	for (const auto& span : inlineSyntax.InlineSpans()) {
		if (span.Kind() == InlineKind::Autolink) {
			ASSERT_TRUE(span.Resource().has_value());
			if (span.Resource()->Disposition() == ResourceDisposition::ExternalBlocked) ++blockedExternal;
			if (span.Resource()->Disposition() == ResourceDisposition::UnsafeSchemeBlocked) ++blockedUnsafeScheme;
		}
	}
	EXPECT_EQ(5u, blockedExternal);
	EXPECT_EQ(1u, blockedUnsafeScheme);

	EXPECT_EQ(BlockKind::CodeBlock, document.Blocks()[5].Kind());
	EXPECT_EQ(L"c++", document.Blocks()[5].Language());
	EXPECT_EQ(NativeFallbackKind::None, document.Blocks()[5].FallbackKind());
	for (std::size_t index = 6; index < document.Blocks().size(); ++index) {
		EXPECT_EQ(NativeFallbackKind::LiteralSource, document.Blocks()[index].FallbackKind());
	}
	EXPECT_EQ(BlockKind::Math, document.Blocks()[6].Kind());
	EXPECT_EQ(BlockKind::Math, document.Blocks()[7].Kind());
	EXPECT_EQ(L"math", document.Blocks()[7].Language());
	EXPECT_EQ(BlockKind::MermaidDiagram, document.Blocks()[8].Kind());
	EXPECT_EQ(BlockKind::MermaidDiagram, document.Blocks()[9].Kind());
}

TEST(MarkdownParser, FrontMatterModesAndUnsupportedYamlRemainExplicitAndInert)
{
	constexpr auto source = L"---\ntitle: Demo\ndefaults: &defaults\ncopy: *defaults\n---\nbody\n";

	const ParseOptions hiddenOptions(FrontMatterMode::Hide);
	const auto hidden = ParseMarkdown(source, hiddenOptions);
	ASSERT_FALSE(hidden.Blocks().empty());
	EXPECT_EQ(BlockKind::FrontMatter, hidden.Blocks()[0].Kind());
	EXPECT_TRUE(hidden.Blocks()[0].Text().empty());
	EXPECT_EQ(NativeFallbackKind::UnsupportedSyntax, hidden.Blocks()[0].FallbackKind());

	const ParseOptions tableOptions(FrontMatterMode::Table);
	const auto table = ParseMarkdown(source, tableOptions);
	ASSERT_FALSE(table.Blocks().empty());
	EXPECT_EQ(FrontMatterMode::Table, table.Blocks()[0].FrontMatter());
	ASSERT_EQ(1u, table.Blocks()[0].FrontMatterFields().size());
	EXPECT_EQ(L"title", table.Blocks()[0].FrontMatterFields()[0].Name());

	const ParseOptions codeOptions(FrontMatterMode::CodeBlock);
	const auto code = ParseMarkdown(source, codeOptions);
	ASSERT_FALSE(code.Blocks().empty());
	EXPECT_EQ(FrontMatterMode::CodeBlock, code.Blocks()[0].FrontMatter());
	EXPECT_NE(std::wstring::npos, code.Blocks()[0].Text().find(L"defaults: &defaults"));
	EXPECT_EQ(BlockKind::Paragraph, code.Blocks()[1].Kind());
	EXPECT_EQ(L"body", code.Blocks()[1].Text());
}

TEST(MarkdownParser, EnforcesInputBlockImageHtmlAndFrontMatterLimits)
{
	const ParseOptions inputOptions(ParseLimits{ .maximumInputCharacters = 4 });
	const auto inputLimited = ParseMarkdown(L"abcdef", inputOptions);
	EXPECT_EQ(ParseCompletion::InputLimitReached, inputLimited.Completion());
	ASSERT_EQ(1u, inputLimited.Blocks().size());
	EXPECT_EQ(L"abcd", inputLimited.Blocks()[0].Text());

	const ParseOptions blockOptions(ParseLimits{ .maximumBlocks = 2 });
	const auto blockLimited = ParseMarkdown(L"one\n\ntwo\n\nthree\n", blockOptions);
	EXPECT_EQ(ParseCompletion::BlockLimitReached, blockLimited.Completion());
	ASSERT_EQ(2u, blockLimited.Blocks().size());

	const ParseOptions noBlocks(ParseLimits{ .maximumBlocks = 0 });
	const auto noFrontMatter = ParseMarkdown(L"---\nname: test\n---\nbody", noBlocks);
	EXPECT_TRUE(noFrontMatter.Blocks().empty());
	EXPECT_EQ(ParseCompletion::BlockLimitReached, noFrontMatter.Completion());
	const ParseOptions bothLimits(ParseLimits{ .maximumInputCharacters = 4, .maximumBlocks = 0 });
	const auto truncated = ParseMarkdown(L"abc\U0001f600", bothLimits);
	EXPECT_TRUE(truncated.Blocks().empty());
	EXPECT_EQ(ParseCompletion::InputLimitReached, truncated.Completion());
	const auto splitPair = ParseMarkdown(L"abc\U0001f600", inputOptions);
	ASSERT_EQ(1U, splitPair.Blocks().size());
	EXPECT_EQ(L"abc", splitPair.Blocks().front().Text());

	const ParseOptions imageOptions(L"C:\\workspace\\README.md", L"C:\\workspace", ParseLimits{ .maximumImages = 1 });
	const auto imageLimited = ParseMarkdown(L"![one](one.png)\n\n![two](two.png)\n", imageOptions);
	ASSERT_EQ(2u, imageLimited.Blocks().size());
	ASSERT_EQ(1u, imageLimited.Blocks()[1].Images().size());
	EXPECT_EQ(ResourceDisposition::LimitExceeded, imageLimited.Blocks()[1].Images().front().Source().Disposition());
	EXPECT_EQ(L"two.png", imageLimited.Blocks()[1].Images().front().Source().Original());

	const ParseOptions htmlOptions(ParseLimits{ .maximumHtmlDepth = 1 });
	const auto htmlLimited = ParseMarkdown(L"<div>outer<span>deep</span>end</div>", htmlOptions);
	ASSERT_EQ(1u, htmlLimited.Blocks().size());
	EXPECT_EQ(L"outerend", htmlLimited.Blocks()[0].Text());
	EXPECT_EQ(std::wstring::npos, htmlLimited.Blocks()[0].Text().find(L"deep"));

	const ParseOptions inlineDepthOptions(ParseLimits{ .maximumInlineDepth = 0 });
	const auto inlineDepthLimited = ParseMarkdown(L"*literal emphasis*", inlineDepthOptions);
	ASSERT_EQ(1u, inlineDepthLimited.Blocks().size());
	EXPECT_EQ(L"*literal emphasis*", inlineDepthLimited.Blocks()[0].Text());
	EXPECT_EQ(NativeFallbackKind::LimitExceeded, inlineDepthLimited.Blocks()[0].FallbackKind());

	const ParseOptions frontLineOptions(ParseLimits{ .maximumFrontMatterLines = 1 });
	const auto frontLineLimited = ParseMarkdown(L"---\na: 1\nb: 2\n---\nbody\n", frontLineOptions);
	ASSERT_FALSE(frontLineLimited.Blocks().empty());
	EXPECT_EQ(BlockKind::FrontMatter, frontLineLimited.Blocks()[0].Kind());
	EXPECT_EQ(NativeFallbackKind::LimitExceeded, frontLineLimited.Blocks()[0].FallbackKind());

	const ParseOptions frontFieldOptions(ParseLimits{ .maximumFrontMatterFields = 1 });
	const auto frontFieldLimited = ParseMarkdown(L"---\na: 1\nb: 2\n---\n", frontFieldOptions);
	ASSERT_FALSE(frontFieldLimited.Blocks().empty());
	EXPECT_EQ(NativeFallbackKind::LimitExceeded, frontFieldLimited.Blocks()[0].FallbackKind());
	ASSERT_EQ(1u, frontFieldLimited.Blocks()[0].FrontMatterFields().size());
}

TEST(MarkdownParser, BoundsAdversarialInlineSearchAndKeepsLongUtf16ScanSemantics)
{
	std::wstring unmatched(8192, L'[');
	const auto bounded = ParseMarkdown(unmatched);
	ASSERT_EQ(1u, bounded.Blocks().size());
	EXPECT_EQ(NativeFallbackKind::LimitExceeded, bounded.Blocks()[0].FallbackKind());
	EXPECT_EQ(unmatched, bounded.Blocks()[0].Text());

	std::wstring unterminatedHtml(8192, L'<');
	const auto boundedHtml = ParseMarkdown(unterminatedHtml);
	ASSERT_EQ(1u, boundedHtml.Blocks().size());
	EXPECT_EQ(NativeFallbackKind::LimitExceeded, boundedHtml.Blocks()[0].FallbackKind());
	EXPECT_EQ(unterminatedHtml, boundedHtml.Blocks()[0].Text());

	std::wstring parenthesizedUrl = L"https://example.test/";
	parenthesizedUrl.append(8192, L')');
	const auto boundedUrl = ParseMarkdown(parenthesizedUrl);
	ASSERT_EQ(1u, boundedUrl.Blocks().size());
	EXPECT_EQ(1u, CountInline(boundedUrl.Blocks()[0], InlineKind::Autolink));
	EXPECT_EQ(NativeFallbackKind::None, boundedUrl.Blocks()[0].FallbackKind());

	std::wstring longSource(80, L'a');
	longSource.append(L" 日本語 ~~removed~~ <https://example.test/long>");
	const auto longDocument = ParseMarkdown(longSource);
	ASSERT_EQ(1u, longDocument.Blocks().size());
	EXPECT_EQ(1u, CountInline(longDocument.Blocks()[0], InlineKind::Strikethrough));
	EXPECT_EQ(1u, CountInline(longDocument.Blocks()[0], InlineKind::Autolink));
	EXPECT_EQ(NativeFallbackKind::None, longDocument.Blocks()[0].FallbackKind());
}

TEST(MarkdownParser, Utf16DispatchCallerPreservesMixedLineModel)
{
	// The CR is code unit 63 and the LF is code unit 64, so the pair crosses
	// every currently supported UTF-16 vector width (8, 16, and 32 units).
	std::wstring boundaryHeading = L"# ";
	boundaryHeading.append(61, L'x');
	ASSERT_EQ(63u, boundaryHeading.size());

	std::wstring surrogateHeading = L"# ";
	surrogateHeading.push_back(static_cast<wchar_t>(0xd83d));
	surrogateHeading.push_back(static_cast<wchar_t>(0xde80));
	surrogateHeading.append(L" lone ");
	surrogateHeading.push_back(static_cast<wchar_t>(0xd800));

	std::wstring source = boundaryHeading;
	source.append(L"\r\n");
	source.append(L"\n");
	source.append(L"# 日本語\r");
	source.append(surrogateHeading);
	source.append(L"\r\n");
	source.append(L"\r");
	source.append(L"# last\n");

	const auto document = ParseMarkdown(source);
	ASSERT_EQ(4u, document.Blocks().size());
	for (const auto& block : document.Blocks()) {
		EXPECT_EQ(BlockKind::Heading, block.Kind());
	}
	EXPECT_EQ(std::wstring(61, L'x'), document.Blocks()[0].Text());
	EXPECT_EQ(L"日本語", document.Blocks()[1].Text());

	std::wstring expectedSurrogateText;
	expectedSurrogateText.push_back(static_cast<wchar_t>(0xd83d));
	expectedSurrogateText.push_back(static_cast<wchar_t>(0xde80));
	expectedSurrogateText.append(L" lone ");
	expectedSurrogateText.push_back(static_cast<wchar_t>(0xd800));
	EXPECT_EQ(expectedSurrogateText, document.Blocks()[2].Text());
	EXPECT_EQ(L"last", document.Blocks()[3].Text());

	EXPECT_EQ(0u, document.Blocks()[0].SourceLine());
	EXPECT_EQ(2u, document.Blocks()[1].SourceLine());
	EXPECT_EQ(3u, document.Blocks()[2].SourceLine());
	EXPECT_EQ(5u, document.Blocks()[3].SourceLine());
	EXPECT_TRUE(ParseMarkdown(L"").Blocks().empty());
}

TEST(MarkdownParser, Utf16DispatchCallerCoversSpecialPositionsAndLargeCorpora)
{
	// One literal paragraph begins with a special, ends with a special, and
	// contains all ten scanner kinds. None is paired into Markdown syntax, so
	// the exact external model remains the source text.
	const std::wstring everySpecial = L"\\ ` ! [ * _ ~ < & $";
	const auto specialDocument = ParseMarkdown(everySpecial);
	ASSERT_EQ(1u, specialDocument.Blocks().size());
	EXPECT_EQ(everySpecial, specialDocument.Blocks()[0].Text());
	EXPECT_TRUE(specialDocument.Blocks()[0].InlineSpans().empty());

	const std::wstring noSpecial(160, L'x');
	const auto noSpecialDocument = ParseMarkdown(noSpecial);
	ASSERT_EQ(1u, noSpecialDocument.Blocks().size());
	EXPECT_EQ(noSpecial, noSpecialDocument.Blocks()[0].Text());

	std::wstring lastSpecial(160, L'x');
	lastSpecial.push_back(L'$');
	const auto lastSpecialDocument = ParseMarkdown(lastSpecial);
	ASSERT_EQ(1u, lastSpecialDocument.Blocks().size());
	EXPECT_EQ(lastSpecial, lastSpecialDocument.Blocks()[0].Text());

	constexpr std::size_t longLength = 3U * 1024U * 1024U;
	const std::wstring longLine(longLength, L'x');
	const auto longDocument = ParseMarkdown(longLine);
	ASSERT_EQ(1u, longDocument.Blocks().size());
	EXPECT_EQ(ParseCompletion::Complete, longDocument.Completion());
	EXPECT_EQ(longLine, longDocument.Blocks()[0].Text());

	constexpr std::size_t shortLineCount = 4096;
	std::wstring shortLines;
	shortLines.reserve(shortLineCount * 4);
	for (std::size_t line = 0; line < shortLineCount; ++line) {
		shortLines.append(L"# x\n");
	}
	const auto manyLinesDocument = ParseMarkdown(shortLines);
	ASSERT_EQ(shortLineCount, manyLinesDocument.Blocks().size());
	EXPECT_EQ(L"x", manyLinesDocument.Blocks().front().Text());
	EXPECT_EQ(L"x", manyLinesDocument.Blocks().back().Text());
	EXPECT_EQ(0u, manyLinesDocument.Blocks().front().SourceLine());
	EXPECT_EQ(shortLineCount - 1, manyLinesDocument.Blocks().back().SourceLine());
}

TEST(MarkdownParser, ExposesUnsupportedNativeCapabilitiesAsTypedBoundaries)
{
	const auto document = ParseMarkdown(L"text");
	EXPECT_EQ(CapabilityStatus::Supported, document.Capabilities().localImageProjection);
	EXPECT_EQ(CapabilityStatus::Supported, document.Capabilities().secureRemoteImageProjection);
	EXPECT_EQ(CapabilityStatus::Unsupported, document.Capabilities().linkActivation);
	EXPECT_EQ(CapabilityStatus::Supported, document.Capabilities().scrollPreviewWithEditor);
	EXPECT_EQ(CapabilityStatus::Supported, document.Capabilities().scrollEditorWithPreview);
	EXPECT_EQ(CapabilityStatus::Unsupported, document.Capabilities().rawHtmlExecution);
	EXPECT_EQ(CapabilityStatus::Partial, document.Capabilities().mathTypesetting);
	EXPECT_EQ(CapabilityStatus::Supported, document.Capabilities().mermaidFlowchartRendering);
	EXPECT_EQ(CapabilityStatus::Unsupported, document.Capabilities().mermaidNonFlowchartRendering);
}

TEST(MarkdownParser, StructuredProjectionRevokesLocalAndRemoteResourcesTogether)
{
	auto parsed = ParseMarkdown(L"![local](logo.png)\n\n| Heading |\n| --- |\n| [link](more.md) |\n\n"
		L"![remote](https://example.invalid/image.png)", { L"C:\\docs\\README.md", L"C:\\docs" });
	ASSERT_EQ(3u, parsed.Blocks().size());
	ASSERT_EQ(1u, parsed.Blocks()[0].Images().size());
	ASSERT_EQ(1u, parsed.Blocks()[2].Images().size());
	const auto& local = parsed.Blocks()[0].Images()[0].Source();
	ASSERT_EQ(ResourceDisposition::ResolvedLocal, local.Disposition());
	ASSERT_FALSE(local.AllowedRoot().empty());
	ASSERT_EQ(ResourceDisposition::ResolvedHttps, parsed.Blocks()[2].Images()[0].Source().Disposition());
	const auto document = Document::Structured(std::move(parsed).TakeBlocks());
	EXPECT_EQ(CapabilityStatus::Unsupported, document.Capabilities().localImageProjection);
	EXPECT_EQ(CapabilityStatus::Unsupported, document.Capabilities().secureRemoteImageProjection);
	EXPECT_EQ(CapabilityStatus::Unsupported, document.Capabilities().scrollPreviewWithEditor);
	EXPECT_EQ(CapabilityStatus::Unsupported, document.Capabilities().scrollEditorWithPreview);
	ASSERT_EQ(3u, document.Blocks().size());
	for (std::size_t i = 0; i < document.Blocks().size(); ++i) {
		const auto& block = document.Blocks()[i];
		EXPECT_EQ(i, block.SourceLine());
		for (const auto& image : block.Images()) {
			EXPECT_EQ(ResourceDisposition::ExternalBlocked, image.Source().Disposition());
			EXPECT_TRUE(image.Source().AllowedRoot().empty());
			EXPECT_TRUE(image.Source().ResolvedPath().empty());
		}
	}
	const auto& rows = document.Blocks()[1].TableRows();
	ASSERT_EQ(2u, rows.size());
	ASSERT_EQ(1u, rows[1].Cells().size());
	const auto& spans = rows[1].Cells()[0].InlineSpans();
	ASSERT_EQ(1u, spans.size());
	ASSERT_TRUE(spans[0].Resource());
	EXPECT_EQ(ResourceDisposition::ExternalBlocked, spans[0].Resource()->Disposition());
	EXPECT_TRUE(spans[0].Resource()->AllowedRoot().empty());
	EXPECT_TRUE(spans[0].Resource()->ResolvedPath().empty());
}

TEST(MarkdownParser, LiveUpdateWaitsForAStableRevisionAndEveryBranchTerminates)
{
	PreviewLiveUpdateModel model;
	EXPECT_EQ(LiveUpdateAction::AwaitStableRevision, model.Observe(10));
	EXPECT_TRUE(model.HasPendingUpdate());
	EXPECT_EQ(LiveUpdateAction::Render, model.Observe(10));
	model.Commit(10);
	EXPECT_EQ(LiveUpdateAction::None, model.Observe(10));
	EXPECT_FALSE(model.HasPendingUpdate());

	EXPECT_EQ(LiveUpdateAction::AwaitStableRevision, model.Observe(11));
	EXPECT_EQ(LiveUpdateAction::AwaitStableRevision, model.Observe(12));
	EXPECT_EQ(LiveUpdateAction::AwaitStableRevision, model.Observe(13));
	EXPECT_EQ(LiveUpdateAction::Render, model.Observe(13));
	model.Commit(13);
	EXPECT_EQ(13, model.RenderedRevision());
	EXPECT_EQ(LiveUpdateAction::None, model.Observe(13));

	model.Reset();
	EXPECT_EQ(-1, model.RenderedRevision());
	EXPECT_FALSE(model.HasPendingUpdate());
}

} // namespace
} // namespace markdown

namespace markdown {
namespace {

//! The concatenated text of the first block, which is what the preview draws.
[[nodiscard]] std::wstring FirstText(std::wstring_view source)
{
	const auto document = ParseMarkdown(source);
	return document.Blocks().empty() ? std::wstring{} : document.Blocks().front().Text();
}

TEST(MarkdownParserGfm, PairsEmphasisWithTheCommonMarkDelimiterStack)
{
	// Forward pairing cannot resolve these: the closing run of `***all***` has
	// to be split between the strong and the emphasis span.
	const auto document = ParseMarkdown(L"***all*** and **a *b* c** and _**x**_");
	ASSERT_EQ(1u, document.Blocks().size());
	const auto& block = document.Blocks().front();
	EXPECT_EQ(L"all and a b c and x", block.Text());
	EXPECT_EQ(3u, CountInline(block, InlineKind::Strong));
	EXPECT_EQ(3u, CountInline(block, InlineKind::Emphasis));
}

TEST(MarkdownParserGfm, LeavesIntrawordUnderscoresAlone)
{
	EXPECT_EQ(L"a_b_c", FirstText(L"a_b_c"));
	const auto document = ParseMarkdown(L"snake_case_name and _real_");
	ASSERT_EQ(1u, document.Blocks().size());
	EXPECT_EQ(L"snake_case_name and real", document.Blocks().front().Text());
	EXPECT_EQ(1u, CountInline(document.Blocks().front(), InlineKind::Emphasis));
}

TEST(MarkdownParserGfm, KeepsStrikethroughToOneOrTwoTildes)
{
	const auto document = ParseMarkdown(L"~~gone~~ but ~~~kept~~~");
	ASSERT_EQ(1u, document.Blocks().size());
	EXPECT_EQ(1u, CountInline(document.Blocks().front(), InlineKind::Strikethrough));
	EXPECT_NE(std::wstring::npos, document.Blocks().front().Text().find(L"~~~kept~~~"));
}

TEST(MarkdownParserGfm, DecodesNamedAndNumericEntities)
{
	EXPECT_EQ(L"\u00a9 \u2014 \u2026 \u00a0 \u00a9 \u2014",
		FirstText(L"&copy; &mdash; &hellip; &nbsp; &#169; &#x2014;"));
	// An unknown name stays literal rather than becoming a replacement character.
	EXPECT_EQ(L"&notanentity;", FirstText(L"&notanentity;"));
}

TEST(MarkdownParserGfm, ReplacesEmojiShortcodes)
{
	EXPECT_EQ(L"Ship it \U0001f680 \U0001f44d", FirstText(L"Ship it :rocket: :+1:"));
	// A shortcode inside a code span is verbatim, as on GitHub.
	const auto document = ParseMarkdown(L"`:rocket:` stays");
	ASSERT_EQ(1u, document.Blocks().size());
	EXPECT_EQ(L":rocket: stays", document.Blocks().front().Text());
	EXPECT_EQ(1u, CountInline(document.Blocks().front(), InlineKind::Code));
	EXPECT_EQ(L"a :notanemoji: b", FirstText(L"a :notanemoji: b"));
}

TEST(MarkdownParserGfm, ReadsIndentedCodeBlocks)
{
	const auto document = ParseMarkdown(L"paragraph\n\n    int x = 1;\n    int y = 2;\n");
	ASSERT_EQ(2u, document.Blocks().size());
	EXPECT_EQ(BlockKind::Paragraph, document.Blocks()[0].Kind());
	EXPECT_EQ(BlockKind::CodeBlock, document.Blocks()[1].Kind());
	EXPECT_EQ(L"int x = 1;\nint y = 2;", document.Blocks()[1].Text());
}

TEST(MarkdownParserGfm, DoesNotLetAnIndentedCodeBlockInterruptAParagraph)
{
	const auto document = ParseMarkdown(L"paragraph\n    still the paragraph\n");
	ASSERT_EQ(1u, document.Blocks().size());
	EXPECT_EQ(BlockKind::Paragraph, document.Blocks()[0].Kind());
}

TEST(MarkdownParserGfm, KeepsHardLineBreaks)
{
	// Two trailing spaces and a trailing backslash are both GFM hard breaks;
	// a plain line ending is not.
	EXPECT_EQ(L"one\ntwo\nthree", FirstText(L"one  \ntwo" + std::wstring(1, L'\\') + L"\nthree"));
	EXPECT_EQ(L"one two", FirstText(L"one\ntwo"));
}

TEST(MarkdownParserGfm, AcceptsShortTableDelimiterCells)
{
	// GFM needs only one dash per column, so `|:-|-:|` is a valid delimiter row.
	const auto document = ParseMarkdown(L"| a | b |\n|:-|-:|\n| 1 | 2 |\n");
	ASSERT_EQ(1u, document.Blocks().size());
	EXPECT_EQ(BlockKind::Table, document.Blocks().front().Kind());
	ASSERT_EQ(2u, document.Blocks().front().TableAlignments().size());
	EXPECT_EQ(TableAlignment::Left, document.Blocks().front().TableAlignments()[0]);
	EXPECT_EQ(TableAlignment::Right, document.Blocks().front().TableAlignments()[1]);
}

} // namespace
} // namespace markdown
