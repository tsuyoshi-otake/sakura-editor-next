/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "pch.h"
#include <gtest/gtest.h>
#include "senp/SenpManagementService.h"

namespace {
std::string Candidate()
{
	return R"json({"archiveSha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","signed":false,
	"manifest":{"schemaVersion":2,"id":"sample.extension","displayName":"Sample","version":"1.0.0",
	"publisher":"sample","description":"Fixture","runtime":{"abi":"sakura:senp/extension@3.0.0","module":"module/extension.wasm"},
	"activationEvents":["onView:sample:view"],"capabilities":["workbench.views.tree","workbench.commands"],
	"contributes":{"editorDecorations":[],"languages":[],"grammars":[],
	"commands":[{"command":"sample.open","title":"Open"}],
	"viewsContainers":{"activitybar":[{"id":"sample.container","title":"Sample","icon":"$(beaker)","order":1}]},
	"views":{"sample.container":[{"id":"sample:view","name":"View","provider":"senp.tree","order":1}]}}}})json";
}
void Replace(std::string& text, std::string_view from, std::string_view to)
{
	const auto offset = text.find(from);
	ASSERT_NE(std::string::npos, offset);
	text.replace(offset, from.size(), to);
}
}

TEST(SenpManagementCodec, RetainsRuntimeMetadataForCatalogAndInstalledAuthorities)
{
	const auto catalog = senp::DecodeBuiltInExtension(Candidate());
	ASSERT_TRUE(catalog);
	EXPECT_FALSE(catalog->Installed());
	EXPECT_FALSE(catalog->Enabled());
	EXPECT_EQ(2U, catalog->Runtime().SchemaVersion());
	EXPECT_EQ(L"sakura:senp/extension@3.0.0", catalog->Runtime().Abi());
	EXPECT_EQ((std::vector<std::wstring>{ L"onView:sample:view" }), catalog->Runtime().ActivationEvents());
	ASSERT_EQ(1U, catalog->Runtime().Commands().size());
	EXPECT_EQ(L"sample.open", catalog->Runtime().Commands()[0].Command());
	EXPECT_EQ(L"Open", catalog->Runtime().Commands()[0].Title());
	EXPECT_EQ(L"sample:view", catalog->Views()[0].Id());
	auto installedJson = Candidate();
	std::erase(installedJson, '\n');
	installedJson.insert(1, R"json("kind":"installed","enabled":true,"compatible":true,"trust":"developer","extensionPath":"C:/fixture","modulePath":"C:/fixture/module/extension.wasm","moduleSha256":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",)json");
	const auto installed = senp::DecodeInstalledExtensions(installedJson + "\n");
	ASSERT_TRUE(installed);
	ASSERT_EQ(1U, installed->size());
	EXPECT_TRUE(installed->front().Enabled());
	EXPECT_EQ(catalog->Runtime(), installed->front().Runtime());
}

TEST(SenpManagementCodec, PublishesCompleteLanguageAndGrammarEntries)
{
	auto json = Candidate();
	Replace(json, R"json("languages":[],"grammars":[])json",
		R"json("languages":[{"id":"sample","aliases":["Sample"],"extensions":[".s"],
		"filenames":["sample"],"filenamePatterns":["*.s"],"mimetypes":["text/sample"],
		"firstLine":"^sample","configuration":"sample.json"}],
		"grammars":[{"language":"sample","scopeName":"source.sample","path":"syntax.json","injectTo":[]}])json");
	const auto catalog = senp::DecodeBuiltInExtension(json);
	ASSERT_TRUE(catalog);
	ASSERT_EQ(1u, catalog->Languages().size());
	const auto& language = catalog->Languages().front();
	EXPECT_EQ(L"sample", language.Id());
	EXPECT_EQ((std::vector<std::wstring>{ L"Sample" }), language.Aliases());
	EXPECT_EQ((std::vector<std::wstring>{ L"text/sample" }), language.Mimetypes());
	EXPECT_EQ(L"sample.json", language.Configuration());
	ASSERT_EQ(1u, catalog->Grammars().size());
	EXPECT_EQ(language.Id(), catalog->Grammars().front().Language());
	EXPECT_EQ(L"syntax.json", catalog->Grammars().front().Path());
	Replace(json, R"json("injectTo":[])json", R"json("injectTo":[false])json");
	EXPECT_FALSE(senp::DecodeBuiltInExtension(json));
}

TEST(SenpManagementCodec, TakesRuntimeCompatibilityFromTheRustListingOnly)
{
	// sakura_senp decides whether an installed package's runtime ABI is the one
	// this build executes. A package built for another WIT world is still listed
	// (it can be refreshed or removed) and C++ neither re-derives nor overrides that.
	auto stale = Candidate();
	std::erase(stale, '\n');
	Replace(stale, "extension@3.0.0", "extension@2.0.0");
	stale.insert(1, R"json("kind":"installed","enabled":true,"compatible":false,"trust":"builtin","extensionPath":"C:/fixture","modulePath":"C:/fixture/module/extension.wasm","moduleSha256":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",)json");
	const auto listed = senp::DecodeInstalledExtensions(stale + "\n");
	ASSERT_TRUE(listed);
	ASSERT_EQ(1U, listed->size());
	EXPECT_FALSE(listed->front().Runtime().Compatible());
	EXPECT_EQ(L"sakura:senp/extension@2.0.0", listed->front().Runtime().Abi());

	// The listing must say; an absent or non-boolean value fails closed and the
	// row degrades to an invalid descriptor rather than dropping the list.
	for (const auto& mutation : { std::string{ "\"compatible\":false," }, std::string{ "\"compatible\":false" } }) {
		auto json = stale;
		Replace(json, mutation, mutation.back() == ',' ? "" : "\"compatible\":\"no\"");
		const auto decoded = senp::DecodeInstalledExtensions(json + "\n");
		ASSERT_TRUE(decoded);
		ASSERT_EQ(1U, decoded->size());
		EXPECT_EQ(L"invalidRow", decoded->front().InvalidCode()) << mutation;
	}
	// A built-in candidate comes from archive verification, which admits only
	// the current ABI, so it is compatible by construction.
	const auto candidate = senp::DecodeBuiltInExtension(Candidate());
	ASSERT_TRUE(candidate);
	EXPECT_TRUE(candidate->Runtime().Compatible());
}

TEST(SenpManagementCodec, PreservesLegacyMetadataAndRejectsCrossedRuntime)
{
	auto legacy = Candidate();
	Replace(legacy, "\"schemaVersion\":2", "\"schemaVersion\":1");
	Replace(legacy, "extension@3.0.0", "extension@1.0.0");
	Replace(legacy, "\"commands\":[{\"command\":\"sample.open\",\"title\":\"Open\"}],", "");
	Replace(legacy, "onView:sample:view", "onStartupFinished");
	Replace(legacy, "\"workbench.views.tree\",\"workbench.commands\"", "\"editor.visibleText\",\"editor.decorations\"");
	const auto decoded = senp::DecodeBuiltInExtension(legacy);
	ASSERT_TRUE(decoded);
	EXPECT_EQ(1U, decoded->Runtime().SchemaVersion());
	EXPECT_TRUE(decoded->Runtime().Commands().empty());
	for (const auto& mutation : std::vector<std::pair<std::string, std::string>>{
		{ "extension@3.0.0", "extension@1.0.0" },
		{ "module/extension.wasm", "elsewhere.wasm" },
		{ "\"schemaVersion\":2", "\"schemaVersion\":3" },
		{ "\"command\":\"sample.open\"", "\"command\":null" },
		{ "\"activationEvents\":[\"onView:sample:view\"]", "\"activationEvents\":null" },
	}) {
		auto json = Candidate(); Replace(json, mutation.first, mutation.second);
		EXPECT_FALSE(senp::DecodeBuiltInExtension(json)) << mutation.first;
	}
}

namespace {
std::string WithViewTitle()
{
	auto json = Candidate();
	Replace(json, "\"commands\":[{\"command\":\"sample.open\",\"title\":\"Open\"}],",
		"\"commands\":[{\"command\":\"sample.open\",\"title\":\"Open\"},"
		"{\"command\":\"sample.refresh\",\"title\":\"Refresh\",\"icon\":\"$(refresh)\"}],"
		"\"menus\":{\"view/title\":[{\"command\":\"sample.refresh\","
		"\"when\":\"view == sample:view || view==other:view\",\"group\":\"navigation\"}]},");
	return json;
}
}

TEST(SenpManagementCodec, RetainsViewTitleActionsPlacedByViewEquality)
{
	const auto decoded = senp::DecodeBuiltInExtension(WithViewTitle());
	ASSERT_TRUE(decoded);
	ASSERT_EQ(2U, decoded->Runtime().Commands().size());
	EXPECT_TRUE(decoded->Runtime().Commands()[0].Icon().empty());
	EXPECT_EQ(L"$(refresh)", decoded->Runtime().Commands()[1].Icon());
	ASSERT_EQ(1U, decoded->Runtime().ViewTitle().size());
	EXPECT_EQ(L"sample.refresh", decoded->Runtime().ViewTitle()[0].Command());
	EXPECT_EQ((std::vector<std::wstring>{ L"sample:view", L"other:view" }), decoded->Runtime().ViewTitle()[0].Views());
	// Absent menus are an empty set, not a schema error.
	const auto plain = senp::DecodeBuiltInExtension(Candidate());
	ASSERT_TRUE(plain);
	EXPECT_TRUE(plain->Runtime().ViewTitle().empty());
}

TEST(SenpManagementCodec, RejectsViewTitleActionsATitleButtonCannotShow)
{
	for (const auto& mutation : std::vector<std::pair<std::string, std::string>>{
		{ "\"group\":\"navigation\"", "\"group\":\"inline\"" },
		{ ",\"group\":\"navigation\"", "" },
		{ "view == sample:view || view==other:view", "view != sample:view" },
		{ "view == sample:view || view==other:view", "view == sample:view && focusedView == sample:view" },
		{ "view == sample:view || view==other:view", "view == sample:view || view == sample:view" },
		{ "view == sample:view || view==other:view", "view == " },
		{ "{\"command\":\"sample.refresh\",\"when\"", "{\"command\":\"sample.open\",\"when\"" },
		{ "{\"command\":\"sample.refresh\",\"when\"", "{\"command\":\"sample.missing\",\"when\"" },
		{ "\"$(refresh)\"", "\"refresh\"" },
		{ "\"$(refresh)\"", "\"$(re fresh)\"" },
		{ "\"menus\":{\"view/title\"", "\"menus\":{\"editor/title\"" },
		{ "\"group\":\"navigation\"}]", "\"group\":\"navigation\"},{\"command\":\"sample.refresh\",\"when\":\"view == other:view\",\"group\":\"navigation\"}]" },
	}) {
		auto json = WithViewTitle(); Replace(json, mutation.first, mutation.second);
		EXPECT_FALSE(senp::DecodeBuiltInExtension(json)) << mutation.second;
	}
	auto empty = Candidate();
	Replace(empty, "\"viewsContainers\"", "\"menus\":{\"view/title\":[]},\"viewsContainers\"");
	EXPECT_FALSE(senp::DecodeBuiltInExtension(empty));
	// Schema 1 has no command surface for a title action to name.
	auto legacy = Candidate();
	Replace(legacy, "\"schemaVersion\":2", "\"schemaVersion\":1");
	Replace(legacy, "extension@3.0.0", "extension@1.0.0");
	Replace(legacy, "\"commands\":[{\"command\":\"sample.open\",\"title\":\"Open\"}],", "\"menus\":{\"view/title\":[]},");
	Replace(legacy, "onView:sample:view", "onStartupFinished");
	Replace(legacy, "\"workbench.views.tree\",\"workbench.commands\"", "\"editor.visibleText\",\"editor.decorations\"");
	EXPECT_FALSE(senp::DecodeBuiltInExtension(legacy));
}

namespace {
std::string WithViewItem()
{
	auto json = Candidate();
	Replace(json, "\"commands\":[{\"command\":\"sample.open\",\"title\":\"Open\"}],",
		"\"commands\":[{\"command\":\"sample.open\",\"title\":\"Open\"},"
		"{\"command\":\"sample.logs\",\"title\":\"View logs\",\"icon\":\"resources/icons/light/logs.svg\"}],"
		"\"menus\":{\"view/item/context\":[{\"command\":\"sample.logs\","
		"\"when\":\"viewItem =~ /job/ && viewItem =~ /completed/\",\"group\":\"inline\"}]},");
	return json;
}
}

TEST(SenpManagementCodec, RetainsInlineItemActionsMatchedByContextValue)
{
	const auto decoded = senp::DecodeBuiltInExtension(WithViewItem());
	ASSERT_TRUE(decoded);
	ASSERT_EQ(2U, decoded->Runtime().Commands().size());
	// A path icon is kept verbatim; only an inline row action can draw it.
	EXPECT_EQ(L"resources/icons/light/logs.svg", decoded->Runtime().Commands()[1].Icon());
	EXPECT_TRUE(decoded->Runtime().ViewTitle().empty());
	ASSERT_EQ(1U, decoded->Runtime().ViewItemContext().size());
	const auto& action = decoded->Runtime().ViewItemContext()[0];
	EXPECT_EQ(L"sample.logs", action.Command());
	EXPECT_TRUE(action.Views().empty());
	EXPECT_EQ((std::vector<std::wstring>{ L"job", L"completed" }), action.Contains());
	EXPECT_TRUE(action.Equals().empty());
	auto scoped = WithViewItem();
	Replace(scoped, "viewItem =~ /job/ && viewItem =~ /completed/", "view == sample:view && viewItem == step");
	const auto equality = senp::DecodeBuiltInExtension(scoped);
	ASSERT_TRUE(equality);
	ASSERT_EQ(1U, equality->Runtime().ViewItemContext().size());
	EXPECT_EQ((std::vector<std::wstring>{ L"sample:view" }), equality->Runtime().ViewItemContext()[0].Views());
	EXPECT_TRUE(equality->Runtime().ViewItemContext()[0].Contains().empty());
	EXPECT_EQ((std::vector<std::wstring>{ L"step" }), equality->Runtime().ViewItemContext()[0].Equals());
}

TEST(SenpManagementCodec, RejectsInlineItemActionsARowCannotShow)
{
	for (const auto& mutation : std::vector<std::pair<std::string, std::string>>{
		{ "\"group\":\"inline\"", "\"group\":\"navigation\"" },
		{ ",\"group\":\"inline\"", "" },
		{ "viewItem =~ /job/ && viewItem =~ /completed/", "viewItem =~ /job/ || viewItem =~ /completed/" },
		{ "viewItem =~ /job/ && viewItem =~ /completed/", "!viewItem" },
		{ "viewItem =~ /job/ && viewItem =~ /completed/", "viewItem =~ /jo.b/" },
		{ "viewItem =~ /job/ && viewItem =~ /completed/", "view == sample:view" },
		{ "viewItem =~ /job/ && viewItem =~ /completed/", "view == sample:view && view == other:view && viewItem == job" },
		{ "viewItem =~ /job/ && viewItem =~ /completed/", "viewItem =~ /job/ && viewItem =~ /job/" },
		{ "{\"command\":\"sample.logs\",\"when\"", "{\"command\":\"sample.open\",\"when\"" },
		{ "{\"command\":\"sample.logs\",\"when\"", "{\"command\":\"sample.missing\",\"when\"" },
		{ "\"resources/icons/light/logs.svg\"", "\"../logs.svg\"" },
		{ "\"group\":\"inline\"}]", "\"group\":\"inline\"},{\"command\":\"sample.logs\",\"when\":\"viewItem == job\",\"group\":\"inline\"}]" },
	}) {
		auto json = WithViewItem(); Replace(json, mutation.first, mutation.second);
		EXPECT_FALSE(senp::DecodeBuiltInExtension(json)) << mutation.second;
	}
	auto empty = Candidate();
	Replace(empty, "\"viewsContainers\"", "\"menus\":{\"view/item/context\":[]},\"viewsContainers\"");
	EXPECT_FALSE(senp::DecodeBuiltInExtension(empty));
	// A path icon cannot draw on a title button.
	auto title = WithViewTitle();
	Replace(title, "\"$(refresh)\"", "\"resources/icons/light/logs.svg\"");
	EXPECT_FALSE(senp::DecodeBuiltInExtension(title));
}

TEST(SenpManagementCodec, JsonLinesIsolateOneBadRowInsteadOfDroppingTheList)
{
	auto installedJson = Candidate();
	std::erase(installedJson, '\n');
	installedJson.insert(1, R"json("kind":"installed","enabled":true,"compatible":true,"trust":"developer","extensionPath":"C:/fixture","modulePath":"C:/fixture/module/extension.wasm","moduleSha256":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",)json");
	// One valid row, one tool-emitted invalid row, one line that is not JSON.
	const std::string output = installedJson + "\n"
		+ R"json({"kind":"invalid","id":"pkg-beta","trust":"builtin","code":"checksumMismatch","message":"module/extension.wasm"})json" + "\n"
		+ "{this is not json\n";
	const auto decoded = senp::DecodeInstalledExtensions(output);
	ASSERT_TRUE(decoded);
	ASSERT_EQ(3U, decoded->size());
	EXPECT_TRUE(decoded->at(0).InvalidCode().empty());
	EXPECT_EQ(L"sample.extension", decoded->at(0).Id());
	EXPECT_TRUE(decoded->at(0).Enabled());
	EXPECT_EQ(L"pkg-beta", decoded->at(1).Id());
	EXPECT_EQ(L"checksumMismatch", decoded->at(1).InvalidCode());
	EXPECT_FALSE(decoded->at(1).Enabled());
	EXPECT_TRUE(decoded->at(1).Views().empty());
	EXPECT_EQ(1U, decoded->at(1).Runtime().SchemaVersion());
	EXPECT_EQ(L"invalidRow", decoded->at(2).InvalidCode());
	EXPECT_TRUE(decoded->at(2).Id().empty());
	// A missing or truncated code still yields a flagged invalid row.
	const auto fallback = senp::DecodeInstalledExtensions("{\"kind\":\"invalid\",\"id\":\"x\"}\n");
	ASSERT_TRUE(fallback);
	ASSERT_EQ(1U, fallback->size());
	EXPECT_EQ(L"invalidRow", fallback->front().InvalidCode());
}

TEST(SenpManagementCodec, RowsMustSayInstalledAndTheLineBoundIsMaxEntries)
{
	auto row = Candidate();
	std::erase(row, '\n');
	row.insert(1, R"json("kind":"installed","enabled":true,"compatible":true,"trust":"builtin","extensionPath":"C:/fixture","moduleSha256":null,)json");
	// The producer bounds state entries at MAX_ENTRIES (256): that many lines
	// decode, one more makes the whole stream untrustworthy.
	std::string output;
	for (std::size_t i = 0; i < 256; ++i) output += row + "\n";
	const auto atBound = senp::DecodeInstalledExtensions(output);
	ASSERT_TRUE(atBound);
	EXPECT_EQ(256U, atBound->size());
	output += row + "\n";
	EXPECT_EQ(std::nullopt, senp::DecodeInstalledExtensions(output));

	// A missing or unknown kind is never an installed row.
	auto noKind = row;
	Replace(noKind, "\"kind\":\"installed\",", "");
	const auto missing = senp::DecodeInstalledExtensions(noKind + "\n");
	ASSERT_TRUE(missing);
	ASSERT_EQ(1U, missing->size());
	EXPECT_EQ(L"invalidRow", missing->front().InvalidCode());
	auto future = row;
	Replace(future, "\"kind\":\"installed\"", "\"kind\":\"future\"");
	const auto unknown = senp::DecodeInstalledExtensions(future + "\n");
	ASSERT_TRUE(unknown);
	ASSERT_EQ(1U, unknown->size());
	EXPECT_EQ(L"invalidRow", unknown->front().InvalidCode());
}

TEST(SenpManagementCodec, ReadPipeBoundedRecordsOverflowInsteadOfParsingACutStream)
{
	const std::string payload(4U * 1024U * 1024U + 1U, 'x');
	for (const std::size_t bytes : { 4U * 1024U * 1024U + 1U, 4U * 1024U * 1024U }) {
		HANDLE read = nullptr;
		HANDLE write = nullptr;
		ASSERT_TRUE(::CreatePipe(&read, &write, nullptr, 0));
		std::thread writer([write, &payload, bytes] {
			DWORD written = 0;
			(void)::WriteFile(write, payload.data(), static_cast<DWORD>(bytes), &written, nullptr);
			::CloseHandle(write);
		});
		std::string output;
		bool overflow = false;
		senp::detail::ReadPipeBounded(static_cast<void*>(read), output, overflow);
		writer.join();
		::CloseHandle(read);
		EXPECT_EQ(4U * 1024U * 1024U, output.size());
		EXPECT_EQ(bytes > 4U * 1024U * 1024U, overflow);
	}
}
