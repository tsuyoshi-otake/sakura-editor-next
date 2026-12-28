/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include "config/editing/CJsoncConfigurationEditor.h"
#include "config/CConfigurationService.h"
#include "config/ConfigurationFileSourceController.h"
#include "config/SettingsWritebackCoordinator.h"
#include "workbench/workspace/WorkspaceConfigurationDocumentParser.h"
#include "workbench/workspace/WorkspaceEditingService.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using config::ConfigurationTarget;
using config::ConfigurationValue;
using config::ConfigurationSource;
using config::CConfigurationFileSourceController;
using config::CConfigurationService;
using config::CSettingsWritebackCoordinator;
using config::EConfigurationScope;
using config::ESettingsWritebackStatus;
using config::SettingsWritebackRequest;
using config::editing::CJsoncConfigurationEditor;
using config::editing::ConfigurationDocumentEditRequest;
using config::editing::EConfigurationDocumentEditStatus;
using config::editing::EConfigurationDocumentScope;
using platform::filesystem::DirectoryEntry;
using platform::filesystem::EFileConditionalReplaceExpectation;
using platform::filesystem::EFileConditionalReplaceStatus;
using platform::filesystem::EFileResultStatus;
using platform::filesystem::FileBytes;
using platform::filesystem::FileConditionalReplaceOptions;
using platform::filesystem::FileConditionalReplaceResult;
using platform::filesystem::FileContentSnapshot;
using platform::filesystem::FileReadOptions;
using platform::filesystem::FileResult;
using platform::filesystem::FileStat;
using platform::filesystem::FileVersionToken;
using platform::filesystem::IFileService;
using platform::filesystem::IFileWatch;
using platform::uri::Uri;
using workbench::workspace::CWorkspaceEditingService;
using workbench::workspace::EWorkspaceEditingOutcome;
using workbench::workspace::WorkspaceFolderEdit;
using workbench::workspace::WorkspaceFoldersEditRequest;

Uri Resource()
{
	auto parsed = Uri::Parse(L"file:///C:/Sensitive/profile/settings.json");
	EXPECT_TRUE(parsed.Value().has_value());
	return parsed.Value().value();
}

FileVersionToken Token(std::uint8_t value)
{
	const std::uint8_t bytes[] { value };
	auto token = FileVersionToken::FromOpaqueBytes(bytes);
	EXPECT_TRUE(token.has_value());
	return token.value();
}

FileResult<FileContentSnapshot> Snapshot(std::string document, std::uint8_t version = 7)
{
	return FileResult<FileContentSnapshot>::Success({ FileBytes(document.begin(), document.end()), Token(version) });
}

std::string Text(const FileBytes& bytes)
{
	return std::string(bytes.begin(), bytes.end());
}

class FakeFileService final : public IFileService {
public:
	struct Attempt {
		const std::wstring target;
		const FileBytes bytes;
		const FileConditionalReplaceOptions options;
	};

	explicit FakeFileService(std::uint8_t publishedVersion = 8)
		: m_defaultResult(FileConditionalReplaceResult::Success(Token(publishedVersion))) {}

	void Supply(const Uri& resource, FileResult<FileContentSnapshot> result)
	{
		m_reads.insert_or_assign(resource.ToString(), std::move(result));
	}
	void SupplyAfterConflict(FileResult<FileContentSnapshot> result) { m_afterConflict = std::move(result); }
	void RespondWith(FileConditionalReplaceResult result) { m_defaultResult = std::move(result); }
	void QueueResults(std::initializer_list<FileConditionalReplaceResult> results) { m_results.assign(results); }
	void AllowSourceRead(std::function<void()> observer) { m_onSourceRead = std::move(observer); }

	[[nodiscard]] std::size_t ReadCalls() const noexcept { return m_readResources.size(); }
	[[nodiscard]] std::size_t ReplaceCalls() const noexcept { return m_attempts.size(); }
	[[nodiscard]] std::size_t LastMaximumBytes() const noexcept { return m_lastMaximumBytes; }
	[[nodiscard]] const std::wstring& ReadResource(std::size_t index) const { return m_readResources.at(index); }
	[[nodiscard]] const Attempt& Replacement(std::size_t index) const { return m_attempts.at(index); }
	[[nodiscard]] const Attempt& LastReplacement() const { return Replacement(ReplaceCalls() - 1); }
	[[nodiscard]] bool Published(const Uri& resource) const { return m_published.contains(resource.ToString()); }
	[[nodiscard]] const FileContentSnapshot& Supplied(const Uri& resource) const
	{
		return m_reads.at(resource.ToString()).Value().value();
	}

	FileResult<FileStat> Stat(const Uri&) override { return FileResult<FileStat>::Failure(EFileResultStatus::Unsupported); }
	FileResult<std::vector<DirectoryEntry>> Enumerate(const Uri&) override { return FileResult<std::vector<DirectoryEntry>>::Failure(EFileResultStatus::Unsupported); }
	FileResult<FileBytes> Read(const Uri& resource, const FileReadOptions&) override
	{
		if (!m_onSourceRead) return FileResult<FileBytes>::Failure(EFileResultStatus::Unsupported);
		m_onSourceRead();
		const auto found = m_published.find(resource.ToString());
		return found == m_published.end() ? FileResult<FileBytes>::Failure(EFileResultStatus::NotFound)
			: FileResult<FileBytes>::Success(found->second);
	}
	FileResult<FileContentSnapshot> ReadVersioned(const Uri& resource, const FileReadOptions& options) override
	{
		m_lastMaximumBytes = options.maximumBytes;
		m_readResources.push_back(resource.ToString());
		const auto found = m_reads.find(m_readResources.back());
		return found == m_reads.end() ? FileResult<FileContentSnapshot>::Failure(EFileResultStatus::NotFound) : found->second;
	}
	FileConditionalReplaceResult ConditionalAtomicReplace(const Uri& resource, const FileBytes& bytes,
		const FileConditionalReplaceOptions& options) override
	{
		m_attempts.push_back({ resource.ToString(), bytes, options });
		auto result = m_defaultResult;
		if (!m_results.empty()) {
			result = std::move(m_results.front());
			m_results.pop_front();
		}
		if (result.Status() == EFileConditionalReplaceStatus::Conflict && m_afterConflict) {
			Supply(resource, std::move(*m_afterConflict));
			m_afterConflict.reset();
		}
		if (result.Succeeded()) m_published.insert_or_assign(resource.ToString(), bytes);
		return result;
	}
	FileResult<std::unique_ptr<IFileWatch>> Watch(const Uri&, const platform::filesystem::FileWatchOptions&) override
	{
		return FileResult<std::unique_ptr<IFileWatch>>::Failure(EFileResultStatus::Unsupported);
	}

private:
	std::map<std::wstring, FileResult<FileContentSnapshot>, std::less<>> m_reads;
	std::map<std::wstring, FileBytes, std::less<>> m_published;
	FileConditionalReplaceResult m_defaultResult;
	std::deque<FileConditionalReplaceResult> m_results;
	std::optional<FileResult<FileContentSnapshot>> m_afterConflict;
	std::function<void()> m_onSourceRead;
	std::vector<std::wstring> m_readResources;
	std::deque<Attempt> m_attempts;
	std::size_t m_lastMaximumBytes = 0;
};

Uri WorkspaceUri(std::wstring_view value)
{
	auto parsed = Uri::Parse(value);
	EXPECT_TRUE(parsed.Value().has_value());
	return parsed.Value().value();
}

WorkspaceFoldersEditRequest WorkspaceRequest(const Uri& source, const Uri& target,
	std::initializer_list<WorkspaceFolderEdit> folders)
{
	return { source, target, folders };
}

ConfigurationDocumentEditRequest Request(std::optional<ConfigurationValue> value = ConfigurationValue(3))
{
	return { { EConfigurationDocumentScope::Profile, { L"profile-1" }, Resource() },
		"editor.tabSize", std::move(value) };
}

ConfigurationDocumentEditRequest LanguageRequest(std::optional<ConfigurationValue> value = ConfigurationValue(3))
{
	return { { EConfigurationDocumentScope::LanguageOverride, { L"profile-1", {}, {}, L"cpp" }, Resource() },
		"editor.tabSize", std::move(value) };
}

std::vector<config::ConfigurationDescriptor> Descriptors()
{
	return {
		{ "editor.tabSize", ConfigurationValue(4), { EConfigurationScope::Profile, EConfigurationScope::LanguageOverride } },
	};
}

SettingsWritebackRequest WritebackRequest(ConfigurationDocumentEditRequest edit)
{
	return { std::move(edit), "profile.settings", { EConfigurationScope::Profile, { L"profile-1" }, "profile.settings" } };
}

} // namespace

TEST(JsoncConfigurationEditor, ReplacesOnlyTheValueAndRetainsBomCrLfCommentsAndUnknownFields)
{
	FakeFileService files;
	const std::string document = std::string("\xef\xbb\xbf{")
		+ "\r\n  // keep this comment\r\n  \"unknown\": { \"nested\": true },\r\n  \"editor.tabSize\": 2, // keep this too\r\n}\r\n";
	files.Supply(Resource(), Snapshot(document));
	CJsoncConfigurationEditor editor(files);

	auto result = editor.Edit(Request(ConfigurationValue(4)));
	ASSERT_EQ(EConfigurationDocumentEditStatus::Applied, result.status);
	EXPECT_EQ(CJsoncConfigurationEditor::kMaximumInputBytes, files.LastMaximumBytes());
	EXPECT_EQ(1U, files.ReplaceCalls());
	EXPECT_EQ(EFileConditionalReplaceExpectation::Current, files.LastReplacement().options.Expectation());
	EXPECT_EQ(std::string("\xef\xbb\xbf{")
		+ "\r\n  // keep this comment\r\n  \"unknown\": { \"nested\": true },\r\n  \"editor.tabSize\": 4, // keep this too\r\n}\r\n", Text(files.LastReplacement().bytes));
}

TEST(JsoncConfigurationEditor, GenericTopLevelReplacementRetainsWorkspaceTriviaOutsideFolders)
{
	const std::string document = std::string("\xef\xbb\xbf{\r\n")
		+ "  // retain top-level comment\r\n"
		+ "  \"folders\": [ { \"path\": \"old\" } ], // replace only this value\r\n"
		+ "  \"settings\": { \"editor.tabSize\": 4 },\r\n"
		+ "  \"tasks\": { \"version\": \"2.0.0\" },\r\n"
		+ "}\r\n";
	const auto edited = CJsoncConfigurationEditor::ReplaceTopLevelObjectMember(document,
		"folders", "[ { \"path\": \"new\" } ]");
	ASSERT_TRUE(edited.has_value());
	EXPECT_EQ(std::string("\xef\xbb\xbf{\r\n")
		+ "  // retain top-level comment\r\n"
		+ "  \"folders\": [ { \"path\": \"new\" } ], // replace only this value\r\n"
		+ "  \"settings\": { \"editor.tabSize\": 4 },\r\n"
		+ "  \"tasks\": { \"version\": \"2.0.0\" },\r\n"
		+ "}\r\n", *edited);
}

TEST(JsoncConfigurationEditor, TopLevelReplacementSeparatesRejectedInputFromConsumedOutput)
{
	auto invalid = CJsoncConfigurationEditor::ReplaceTopLevelObjectMemberWithDiagnostics(
		R"({"folders":[]})", "folders", "[");
	EXPECT_TRUE(invalid.jsoncDiagnostic.has_value());
	EXPECT_FALSE(std::move(invalid).TakeDocument());

	auto unaddressed = CJsoncConfigurationEditor::ReplaceTopLevelObjectMemberWithDiagnostics(
		R"({"folders":[]})", "", "[]");
	EXPECT_FALSE(unaddressed.jsoncDiagnostic);
	EXPECT_FALSE(std::move(unaddressed).TakeDocument());

	auto edited = CJsoncConfigurationEditor::ReplaceTopLevelObjectMemberWithDiagnostics(
		R"({"folders":[]})", "folders", R"([{"path":"src"}])");
	EXPECT_FALSE(edited.jsoncDiagnostic);
	const auto output = std::move(edited).TakeDocument();
	ASSERT_TRUE(output.has_value());
	EXPECT_EQ(R"({"folders":[{"path":"src"}]})", *output);
	EXPECT_FALSE(std::move(edited).TakeDocument());
}

TEST(JsoncConfigurationEditor, WorkspaceFolderEditingUsesTheSharedJsoncPreservationPrimitive)
{
	FakeFileService files;
	const std::string document = std::string("\xef\xbb\xbf{\r\n")
		+ "  // retain\r\n"
		+ "  \"folders\": [],\r\n"
		+ "  \"settings\": { \"editor.tabSize\": 4 },\r\n"
		+ "}\r\n";
	auto source = Uri::Parse(L"file:///C:/Workspace/project.code-workspace");
	auto folder = Uri::Parse(L"file:///C:/Workspace/App");
	ASSERT_TRUE(source.Value().has_value());
	ASSERT_TRUE(folder.Value().has_value());
	files.Supply(*source.Value(), Snapshot(document));
	CWorkspaceEditingService editor(files);
	const auto result = editor.ReplaceFolders({ *source.Value(), *source.Value(),
		{ WorkspaceFolderEdit{ *folder.Value(), L"App" } } });
	ASSERT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());
	EXPECT_EQ(EFileConditionalReplaceExpectation::Current, files.LastReplacement().options.Expectation());
	const auto rewritten = Text(files.LastReplacement().bytes);
	EXPECT_NE(std::string::npos, rewritten.find("\xef\xbb\xbf{\r\n  // retain\r\n"));
	EXPECT_NE(std::string::npos, rewritten.find("\"settings\": { \"editor.tabSize\": 4 },\r\n"));
	EXPECT_NE(std::string::npos, rewritten.find("\"folders\": [\r\n    { \"path\": \"App\", \"name\": \"App\" }\r\n  ]"));
}

TEST(WorkspaceEditingService, PreservesAllNonFolderBytesAndSerializesTargetRelativePaths)
{
	FakeFileService files(9);
	const auto workspace = WorkspaceUri(L"file:///C:/Root/config/project.code-workspace");
	const std::string source = std::string("\xef\xbb\xbf{\r\n")
		+ "  // retain this exact comment\r\n"
		+ "  \"folders\": [ { \"path\": \"old\" } ], // folders trivia stays\r\n"
		+ "  \"settings\": { \"editor.tabSize\": 4 },\r\n"
		+ "  \"tasks\": { \"version\": \"2.0.0\" },\r\n"
		+ "  \"launch\": { \"configurations\": [] },\r\n"
		+ "  \"metadata\": { \"tags\": [] },\r\n"
		+ "  \"emoji\": \"\xf0\x9f\x98\x80\",\r\n"
		+ "  \"unknown\": [ 1, ],\r\n}\r\n";
	files.Supply(workspace, Snapshot(source));
	CWorkspaceEditingService service(files);

	const auto result = service.ReplaceFolders(WorkspaceRequest(workspace, workspace, {
		{ WorkspaceUri(L"file:///C:/Root/App"), L"App \"quoted\" \\ \U0001F600" },
		{ WorkspaceUri(L"file:///C:/Root/config/Child"), std::nullopt },
		{ WorkspaceUri(L"file:///C:/Root/config/EmptyName"), std::wstring{} },
		{ WorkspaceUri(L"file:///C:/Root/config/Controls"), L"line\n\t\x0001" },
	}));
	ASSERT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());
	EXPECT_EQ(EFileConditionalReplaceExpectation::Current, files.LastReplacement().options.Expectation());
	const std::string expected = std::string("\xef\xbb\xbf{\r\n")
		+ "  // retain this exact comment\r\n"
		+ "  \"folders\": [\r\n    { \"path\": \"../App\", \"name\": \"App \\\"quoted\\\" \\\\ \xf0\x9f\x98\x80\" },\r\n    { \"path\": \"Child\" },\r\n    { \"path\": \"EmptyName\", \"name\": \"\" },\r\n    { \"path\": \"Controls\", \"name\": \"line\\n\\t\\u0001\" }\r\n  ], // folders trivia stays\r\n"
		+ "  \"settings\": { \"editor.tabSize\": 4 },\r\n"
		+ "  \"tasks\": { \"version\": \"2.0.0\" },\r\n"
		+ "  \"launch\": { \"configurations\": [] },\r\n"
		+ "  \"metadata\": { \"tags\": [] },\r\n"
		+ "  \"emoji\": \"\xf0\x9f\x98\x80\",\r\n"
		+ "  \"unknown\": [ 1, ],\r\n}\r\n";
	EXPECT_EQ(expected, Text(files.LastReplacement().bytes));
}

TEST(WorkspaceEditingService, UsesPathOnlyForSameLocalFileAuthorityAndVolume)
{
	FakeFileService files(9);
	const auto workspace = WorkspaceUri(L"file:///C:/Root/project.code-workspace");
	files.Supply(workspace, Snapshot("{}"));
	CWorkspaceEditingService service(files);

	const auto result = service.ReplaceFolders(WorkspaceRequest(workspace, workspace, {
		{ WorkspaceUri(L"file:///D:/Other"), std::nullopt },
		{ WorkspaceUri(L"file://server/share/folder"), std::nullopt },
		{ WorkspaceUri(L"file://localhost/C:/Root/authority-different"), std::nullopt },
		{ WorkspaceUri(L"vscode-remote://ssh-remote+host/home/test"), std::nullopt },
	}));
	ASSERT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());
	const auto text = Text(files.LastReplacement().bytes);
	EXPECT_NE(std::string::npos, text.find("\"path\": \"D:/Other\""));
	EXPECT_NE(std::string::npos, text.find("\"uri\": \"file://server/share/folder\""));
	EXPECT_NE(std::string::npos, text.find("\"uri\": \"file://localhost/C:/Root/authority-different\""));
	EXPECT_NE(std::string::npos, text.find("\"uri\": \"vscode-remote://ssh-remote+host/home/test\""));
}

TEST(WorkspaceEditingService, CopiesSourceWithTargetCasAndNeverMutatesSource)
{
	FakeFileService files(9);
	const auto source = WorkspaceUri(L"file:///C:/Source/project.code-workspace");
	const auto target = WorkspaceUri(L"file:///C:/Target/project.code-workspace");
	const std::string original = "{\n  // source only\n  \"settings\": { \"keep\": true }\n}\n";
	files.Supply(source, Snapshot(original, 7));
	CWorkspaceEditingService service(files);

	auto result = service.ReplaceFolders(WorkspaceRequest(source, target, {
		{ WorkspaceUri(L"file:///C:/Source/App"), std::nullopt },
	}));
	ASSERT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());
	ASSERT_EQ(2U, files.ReadCalls());
	EXPECT_EQ(source.ToString(), files.ReadResource(0));
	EXPECT_EQ(target.ToString(), files.ReadResource(1));
	EXPECT_FALSE(files.Published(source));
	EXPECT_TRUE(files.Published(target));
	EXPECT_EQ(EFileConditionalReplaceExpectation::Missing, files.LastReplacement().options.Expectation());
	EXPECT_EQ(original, Text(files.Supplied(source).Bytes()));
	EXPECT_EQ(target.ToString(), files.LastReplacement().target);
	EXPECT_NE(std::string::npos, Text(files.LastReplacement().bytes).find("\"path\": \"../Source/App\""));

	files.Supply(target, Snapshot("{ \"old\": true }", 8));
	result = service.ReplaceFolders(WorkspaceRequest(source, target, {
		{ WorkspaceUri(L"file:///C:/Source/App"), std::nullopt },
	}));
	EXPECT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());
	EXPECT_EQ(EFileConditionalReplaceExpectation::Current, files.LastReplacement().options.Expectation());
}

TEST(WorkspaceEditingService, CreatesNoopsAndReportsReadWriteAndConflictTerminals)
{
	FakeFileService files(9);
	const auto workspace = WorkspaceUri(L"file:///C:/Root/project.code-workspace");
	CWorkspaceEditingService service(files);

	// Same source/target missing is the only missing-source creation case.
	auto result = service.ReplaceFolders(WorkspaceRequest(workspace, workspace, {}));
	ASSERT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());
	EXPECT_EQ(EFileConditionalReplaceExpectation::Missing, files.LastReplacement().options.Expectation());
	EXPECT_EQ("{\"folders\": []}", Text(files.LastReplacement().bytes));
	ASSERT_TRUE(result.Committed());
	EXPECT_EQ(Token(9), result.Committed()->Version());
	EXPECT_EQ(Text(files.LastReplacement().bytes), result.Committed()->Document());

	files.Supply(workspace, Snapshot("{ \"folders\": [] }"));
	const auto replacesBeforeNoop = files.ReplaceCalls();
	result = service.ReplaceFolders(WorkspaceRequest(workspace, workspace, {}));
	EXPECT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());
	EXPECT_EQ(replacesBeforeNoop, files.ReplaceCalls());
	ASSERT_TRUE(result.Committed());
	EXPECT_EQ(Token(7), result.Committed()->Version());
	EXPECT_EQ("{ \"folders\": [] }", result.Committed()->Document());

	files.RespondWith(FileConditionalReplaceResult::Conflict());
	result = service.ReplaceFolders(WorkspaceRequest(workspace, workspace, {
		{ WorkspaceUri(L"file:///C:/Root/App"), std::nullopt },
	}));
	EXPECT_EQ(EWorkspaceEditingOutcome::Failed, result.Outcome());
	EXPECT_FALSE(result.Committed());
	EXPECT_EQ(std::string::npos, result.Diagnostic().find("C:/Root"));

	files.Supply(workspace, FileResult<FileContentSnapshot>::Failure(EFileResultStatus::PermissionDenied, L"C:/private"));
	result = service.ReplaceFolders(WorkspaceRequest(workspace, workspace, {}));
	EXPECT_EQ(EWorkspaceEditingOutcome::Failed, result.Outcome());
	EXPECT_EQ(EFileResultStatus::PermissionDenied, result.FileStatus());
	EXPECT_EQ(std::string::npos, result.Diagnostic().find("private"));

	files.RespondWith(FileConditionalReplaceResult::Failure());
	files.Supply(workspace, Snapshot("{}"));
	result = service.ReplaceFolders(WorkspaceRequest(workspace, workspace, {}));
	EXPECT_EQ(EWorkspaceEditingOutcome::Failed, result.Outcome());
}

TEST(WorkspaceEditingService, AcceptsExactlySixtyFourFoldersAndRejectsOversizedOrUnreadableDocuments)
{
	FakeFileService files(9);
	const auto workspace = WorkspaceUri(L"file:///C:/Root/project.code-workspace");
	files.Supply(workspace, Snapshot("{}"));
	CWorkspaceEditingService service(files);

	std::vector<WorkspaceFolderEdit> sixtyFour;
	for (int index = 0; index != 64; ++index) {
		sixtyFour.push_back({ WorkspaceUri(L"file:///C:/Root/Folder" + std::to_wstring(index)), std::nullopt });
	}
	auto result = service.ReplaceFolders({ workspace, workspace, sixtyFour });
	ASSERT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());
	EXPECT_EQ(EFileConditionalReplaceExpectation::Current, files.LastReplacement().options.Expectation());
	EXPECT_NE(std::string::npos, Text(files.LastReplacement().bytes).find("Folder63"));

	const auto replacesBeforeOversize = files.ReplaceCalls();
	files.Supply(workspace, Snapshot(std::string(CJsoncConfigurationEditor::kMaximumInputBytes + 1U, ' ')));
	result = service.ReplaceFolders(WorkspaceRequest(workspace, workspace, {}));
	EXPECT_EQ(EWorkspaceEditingOutcome::Failed, result.Outcome());
	EXPECT_EQ(replacesBeforeOversize, files.ReplaceCalls());
	EXPECT_NE(std::string::npos, result.Diagnostic().find("byte limit"));

	const auto target = WorkspaceUri(L"file:///C:/Target/project.code-workspace");
	files.Supply(workspace, FileResult<FileContentSnapshot>::Failure(EFileResultStatus::NotFound));
	result = service.ReplaceFolders(WorkspaceRequest(workspace, target, {}));
	EXPECT_EQ(EWorkspaceEditingOutcome::Failed, result.Outcome());
	EXPECT_EQ(EFileResultStatus::NotFound, result.FileStatus());
	EXPECT_EQ(replacesBeforeOversize, files.ReplaceCalls());

	files.Supply(workspace, Snapshot("{}"));
	files.Supply(target, FileResult<FileContentSnapshot>::Failure(EFileResultStatus::PermissionDenied, L"C:/private/target"));
	result = service.ReplaceFolders(WorkspaceRequest(workspace, target, {}));
	EXPECT_EQ(EWorkspaceEditingOutcome::Failed, result.Outcome());
	EXPECT_EQ(EFileResultStatus::PermissionDenied, result.FileStatus());
	EXPECT_EQ(std::string::npos, result.Diagnostic().find("private"));
	EXPECT_EQ(replacesBeforeOversize, files.ReplaceCalls());
}

TEST(WorkspaceEditingService, RejectsInvalidJsoncUtf8SurrogatesAndBoundsButStablyDeduplicatesBeforePublish)
{
	FakeFileService files(9);
	const auto workspace = WorkspaceUri(L"file:///C:/Root/project.code-workspace");
	CWorkspaceEditingService service(files);
	files.Supply(workspace, Snapshot("{ \"folders\": [ }"));
	auto result = service.ReplaceFolders(WorkspaceRequest(workspace, workspace, {}));
	EXPECT_EQ(EWorkspaceEditingOutcome::Failed, result.Outcome());
	EXPECT_TRUE(result.JsoncDiagnostic().has_value());
	EXPECT_EQ(0U, files.ReplaceCalls());

	files.Supply(workspace, Snapshot(std::string("{ \"note\": \"") + char(0xff) + "\" }"));
	result = service.ReplaceFolders(WorkspaceRequest(workspace, workspace, {}));
	EXPECT_EQ(EWorkspaceEditingOutcome::Failed, result.Outcome());
	EXPECT_EQ(platform::serialization::EJsoncDiagnosticCode::InvalidUtf8, result.JsoncDiagnostic());
	EXPECT_EQ(0U, files.ReplaceCalls());

	files.Supply(workspace, Snapshot("{}"));
	result = service.ReplaceFolders(WorkspaceRequest(workspace, workspace, {
		{ WorkspaceUri(L"file:///C:/Root/App"), std::wstring(1, static_cast<wchar_t>(0xd800)) },
	}));
	EXPECT_EQ(EWorkspaceEditingOutcome::Failed, result.Outcome());

	const auto folder = WorkspaceUri(L"file:///C:/Root/App");
	result = service.ReplaceFolders(WorkspaceRequest(workspace, workspace, { { folder, std::nullopt }, { folder, std::nullopt } }));
	ASSERT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());
	const auto deduplicated = Text(files.LastReplacement().bytes);
	EXPECT_EQ(deduplicated.find("App"), deduplicated.rfind("App"));
	std::vector<WorkspaceFolderEdit> duplicateOverflow(65, WorkspaceFolderEdit{ folder, std::nullopt });
	result = service.ReplaceFolders({ workspace, workspace, std::move(duplicateOverflow) });
	EXPECT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());

	std::vector<WorkspaceFolderEdit> sixtyFive;
	for (int index = 0; index != 65; ++index) sixtyFive.push_back({ WorkspaceUri(L"file:///C:/Root/" + std::to_wstring(index)), std::nullopt });
	result = service.ReplaceFolders({ workspace, workspace, std::move(sixtyFive) });
	EXPECT_EQ(EWorkspaceEditingOutcome::Failed, result.Outcome());
	EXPECT_EQ(2U, files.ReplaceCalls());
}

TEST(WorkspaceEditingService, PreservesExistingLocationAndNameIntentWhileRebasingRelativePaths)
{
	FakeFileService files(9);
	const auto source = WorkspaceUri(L"file:///C:/Source/config/project.code-workspace");
	const auto target = WorkspaceUri(L"file:///C:/Target/project.code-workspace");
	files.Supply(source, Snapshot(R"({
  "folders": [
    { "path": "../Relative" },
    { "path": "D:/Absolute", "name": "" },
    { "uri": "vscode-remote://ssh-remote+host/home/project", "name": "Remote" }
  ],
  "settings": { "keep": true }
})"));
	CWorkspaceEditingService service(files);

	const auto result = service.ReplaceFolders(WorkspaceRequest(source, target, {
		{ WorkspaceUri(L"file:///C:/Source/Relative"), L"derived-must-not-persist" },
		{ WorkspaceUri(L"file:///D:/Absolute"), L"derived-must-not-replace-empty" },
		{ WorkspaceUri(L"vscode-remote://ssh-remote+host/home/project"), L"derived-must-not-replace-explicit" },
	}));
	ASSERT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());
	const auto text = Text(files.LastReplacement().bytes);
	EXPECT_NE(std::string::npos, text.find("{ \"path\": \"../Source/Relative\" }"));
	EXPECT_NE(std::string::npos, text.find("{ \"path\": \"D:/Absolute\", \"name\": \"\" }"));
	EXPECT_NE(std::string::npos, text.find("{ \"uri\": \"vscode-remote://ssh-remote+host/home/project\", \"name\": \"Remote\" }"));
	EXPECT_EQ(std::string::npos, text.find("derived-must"));
	EXPECT_NE(std::string::npos, text.find("\"settings\": { \"keep\": true }"));
	const auto reparsed = workbench::workspace::CWorkspaceConfigurationDocumentParser::Parse(text, target);
	ASSERT_TRUE(reparsed.Succeeded());
	ASSERT_EQ(3U, reparsed.document->folders.size());
	EXPECT_EQ(L"Absolute", reparsed.document->folders[1].displayName);
}

TEST(WorkspaceEditingService, PreservesAndReparsesUncFoldersWhenSavingAcrossShares)
{
	FakeFileService files(9);
	const auto source = WorkspaceUri(L"file://server/share/config/source.code-workspace");
	const auto target = WorkspaceUri(L"file://server/share/other/target.code-workspace");
	files.Supply(source, Snapshot(R"({
  "folders": [
    { "path": "../Project", "name": "" },
    { "path": "\\\\other\\share\\Repo" }
  ],
  "settings": { "keep": true }
})"));
	CWorkspaceEditingService service(files);

	const auto result = service.ReplaceFolders(WorkspaceRequest(source, target, {
		{ WorkspaceUri(L"file://server/share/Project"), L"must-not-replace-empty" },
		{ WorkspaceUri(L"file://other/share/Repo"), L"must-not-persist" },
	}));
	ASSERT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());
	const auto text = Text(files.LastReplacement().bytes);
	EXPECT_NE(std::string::npos, text.find("{ \"path\": \"//server/share/Project\", \"name\": \"\" }")) << text;
	EXPECT_NE(std::string::npos, text.find("{ \"path\": \"//other/share/Repo\" }")) << text;
	EXPECT_EQ(std::string::npos, text.find("must-not"));
	EXPECT_NE(std::string::npos, text.find("\"settings\": { \"keep\": true }"));

	const auto reparsed = workbench::workspace::CWorkspaceConfigurationDocumentParser::Parse(text, target);
	ASSERT_TRUE(reparsed.Succeeded()) << text;
	ASSERT_EQ(2U, reparsed.document->folders.size());
	EXPECT_EQ(L"file://server/share/Project", reparsed.document->folders[0].uri.ToString());
	EXPECT_EQ(L"Project", reparsed.document->folders[0].displayName);
	EXPECT_EQ(L"file://other/share/Repo", reparsed.document->folders[1].uri.ToString());
	EXPECT_EQ(L"Repo", reparsed.document->folders[1].displayName);
}

TEST(WorkspaceEditingService, KeepsPathSemanticsForSameRemoteSchemeAndAuthority)
{
	FakeFileService files(9);
	const auto source = WorkspaceUri(L"vscode-remote://ssh-remote+host/home/config/source.code-workspace");
	const auto target = WorkspaceUri(L"vscode-remote://ssh-remote+host/home/other/target.code-workspace");
	files.Supply(source, Snapshot(R"({ "folders": [ { "path": "../project" } ] })"));
	CWorkspaceEditingService service(files);

	const auto result = service.ReplaceFolders(WorkspaceRequest(source, target, {
		{ WorkspaceUri(L"vscode-remote://ssh-remote+host/home/project"), std::nullopt },
	}));
	ASSERT_EQ(EWorkspaceEditingOutcome::Succeeded, result.Outcome());
	EXPECT_NE(std::string::npos, Text(files.LastReplacement().bytes).find("\"path\": \"../project\""));
}

TEST(JsoncConfigurationEditor, InsertsAndRemovesWithoutReserializingNeighboringJsonc)
{
	FakeFileService files;
	CJsoncConfigurationEditor editor(files);
	files.Supply(Resource(), Snapshot("{\r\n  // preserve\r\n  \"unknown\": true\r\n}\r\n"));
	auto inserted = editor.Edit(Request(ConfigurationValue(3)));
	ASSERT_EQ(EConfigurationDocumentEditStatus::Applied, inserted.status);
	const auto insertedText = Text(files.LastReplacement().bytes);
	EXPECT_NE(std::string::npos, insertedText.find("// preserve\r\n  \"unknown\": true,\r\n  \"editor.tabSize\": 3"));

	files.Supply(Resource(), Snapshot("{\r\n  \"keep\": true,\r\n  \"editor.tabSize\": 2,\r\n  // neighboring comment\r\n  \"later\": false\r\n}\r\n", 8));
	auto removed = editor.Edit(Request(std::nullopt));
	ASSERT_EQ(EConfigurationDocumentEditStatus::Applied, removed.status);
	const auto removedText = Text(files.LastReplacement().bytes);
	EXPECT_EQ(std::string::npos, removedText.find("editor.tabSize"));
	EXPECT_NE(std::string::npos, removedText.find("\"keep\": true,"));
	EXPECT_NE(std::string::npos, removedText.find("// neighboring comment\r\n  \"later\": false"));
	EXPECT_TRUE(platform::serialization::CJsoncDocument::Parse(removedText).Succeeded());
}

TEST(JsoncConfigurationEditor, DoesNotWriteMalformedExistingDocument)
{
	FakeFileService files;
	files.Supply(Resource(), Snapshot("{ \"editor.tabSize\": 2, \"editor.tabSize\": 4 }"));
	CJsoncConfigurationEditor editor(files);

	auto result = editor.Edit(Request());
	EXPECT_EQ(EConfigurationDocumentEditStatus::ParseFailed, result.status);
	EXPECT_EQ(0U, files.ReplaceCalls());
}

TEST(JsoncConfigurationEditor, ReturnsConflictWithoutRetryOrOverwrite)
{
	FakeFileService files;
	files.Supply(Resource(), Snapshot("{ \"editor.tabSize\": 2 }"));
	files.RespondWith(FileConditionalReplaceResult::Conflict(L"contains an implementation path that must not escape"));
	CJsoncConfigurationEditor editor(files);

	auto result = editor.Edit(Request(ConfigurationValue(4)));
	EXPECT_EQ(EConfigurationDocumentEditStatus::Conflict, result.status);
	EXPECT_EQ(1U, files.ReadCalls());
	EXPECT_EQ(1U, files.ReplaceCalls());
}

TEST(JsoncConfigurationEditor, CreatesMissingDocumentWithExpectedMissingCas)
{
	FakeFileService files;
	CJsoncConfigurationEditor editor(files);

	auto result = editor.Edit(Request(ConfigurationValue(true)));
	ASSERT_EQ(EConfigurationDocumentEditStatus::Applied, result.status);
	ASSERT_EQ(1U, files.ReplaceCalls());
	EXPECT_EQ(EFileConditionalReplaceExpectation::Missing, files.LastReplacement().options.Expectation());
	EXPECT_EQ("{\n  \"editor.tabSize\": true\n}\n", Text(files.LastReplacement().bytes));
}

TEST(JsoncConfigurationEditor, EnforcesOutputBoundBeforePublishing)
{
	FakeFileService files;
	files.Supply(Resource(), Snapshot(std::string(CJsoncConfigurationEditor::kMaximumInputBytes - 2, ' ') + "{}"));
	CJsoncConfigurationEditor editor(files);

	auto result = editor.Edit(Request(ConfigurationValue(3)));
	EXPECT_EQ(EConfigurationDocumentEditStatus::OutputTooLarge, result.status);
	EXPECT_EQ(0U, files.ReplaceCalls());
}

TEST(JsoncConfigurationEditor, RejectsOversizedInputAndInvalidRequestsBeforePublishing)
{
	FakeFileService files;
	CJsoncConfigurationEditor editor(files);
	files.Supply(Resource(), Snapshot(std::string(CJsoncConfigurationEditor::kMaximumInputBytes + 1, ' ')));
	EXPECT_EQ(EConfigurationDocumentEditStatus::InputTooLarge, editor.Edit(Request()).status);
	EXPECT_EQ(0U, files.ReplaceCalls());

	const auto valid = Request();
	const ConfigurationDocumentEditRequest invalid{ valid.target, "invalid key", valid.value };
	EXPECT_EQ(EConfigurationDocumentEditStatus::InvalidRequest, editor.Edit(invalid).status);
	EXPECT_EQ(0U, files.ReplaceCalls());

	const ConfigurationDocumentEditRequest languageOverride{
		{ EConfigurationDocumentScope::Profile, LanguageRequest().target.target, Resource() }, valid.key, valid.value };
	EXPECT_EQ(EConfigurationDocumentEditStatus::InvalidRequest, editor.Edit(languageOverride).status);
	EXPECT_EQ(0U, files.ReplaceCalls());

	const ConfigurationDocumentEditRequest mismatchedWorkspace{
		{ EConfigurationDocumentScope::Workspace, valid.target.target, Resource() }, valid.key, valid.value };
	EXPECT_EQ(EConfigurationDocumentEditStatus::InvalidRequest, editor.Edit(mismatchedWorkspace).status);
	EXPECT_EQ(0U, files.ReplaceCalls());

	auto invalidUnicode = Request(ConfigurationValue(std::wstring(1, static_cast<wchar_t>(0xd800))));
	EXPECT_EQ(EConfigurationDocumentEditStatus::InvalidRequest, editor.Edit(invalidUnicode).status);
	EXPECT_EQ(0U, files.ReplaceCalls());
}

TEST(JsoncConfigurationEditor, SerializesValuesDeterministicallyWithJsonEscaping)
{
	FakeFileService files;
	CJsoncConfigurationEditor editor(files);

	auto result = editor.Edit(Request(ConfigurationValue(L"\"\\\n\u65e5")));
	ASSERT_EQ(EConfigurationDocumentEditStatus::Applied, result.status);
	EXPECT_EQ("{\n  \"editor.tabSize\": \"\\\"\\\\\\n\\u65E5\"\n}\n", Text(files.LastReplacement().bytes));
}

TEST(JsoncConfigurationEditor, ReportsDistinctTerminalFailuresAndNeverLeaksRequestDetails)
{
	FakeFileService files;
	CJsoncConfigurationEditor editor(files);
	const auto request = Request(ConfigurationValue(L"private-value"));

	files.Supply(Resource(), FileResult<FileContentSnapshot>::Failure(EFileResultStatus::PermissionDenied, L"C:/Sensitive/profile/settings.json"));
	auto readFailed = editor.Edit(request);
	EXPECT_EQ(EConfigurationDocumentEditStatus::ReadFailed, readFailed.status);
	files.Supply(Resource(), FileResult<FileContentSnapshot>::Failure(EFileResultStatus::Unsupported));
	EXPECT_EQ(EConfigurationDocumentEditStatus::Unsupported, editor.Edit(request).status);
	files.Supply(Resource(), FileResult<FileContentSnapshot>::Failure(EFileResultStatus::Failed));
	EXPECT_EQ(EConfigurationDocumentEditStatus::Failed, editor.Edit(request).status);
	files.Supply(Resource(), Snapshot("{ \"editor.tabSize\": 2 }"));
	files.RespondWith(FileConditionalReplaceResult::Unsupported());
	EXPECT_EQ(EConfigurationDocumentEditStatus::Unsupported, editor.Edit(request).status);
	files.RespondWith(FileConditionalReplaceResult::Failure());
	EXPECT_EQ(EConfigurationDocumentEditStatus::Failed, editor.Edit(request).status);
	files.RespondWith(FileConditionalReplaceResult::Success(Token(9)));
	auto removeMissing = Request(std::nullopt);
	files.Supply(Resource(), FileResult<FileContentSnapshot>::Failure(EFileResultStatus::NotFound));
	EXPECT_EQ(EConfigurationDocumentEditStatus::NoChange, editor.Edit(removeMissing).status);

	for (const auto& result : { readFailed, editor.Edit(request) }) {
		EXPECT_EQ(std::string::npos, result.Diagnostic().find("C:/Sensitive"));
		EXPECT_EQ(std::string::npos, result.Diagnostic().find("editor.tabSize"));
		EXPECT_EQ(std::string::npos, result.Diagnostic().find("private-value"));
	}
}

TEST(JsoncConfigurationEditor, EditsOnlyTheRequestedVsCodeLanguageOverrideMember)
{
	FakeFileService files;
	files.Supply(Resource(), Snapshot("{\r\n  // keep root trivia\r\n  \"[cpp]\": {\r\n    // keep override trivia\r\n    \"editor.tabSize\": 2,\r\n    \"unknown\": true,\r\n  },\r\n  \"editor.wordWrap\": \"off\",\r\n}\r\n"));
	CJsoncConfigurationEditor editor(files);

	auto result = editor.Edit(LanguageRequest(ConfigurationValue(4)));
	ASSERT_EQ(EConfigurationDocumentEditStatus::Applied, result.status);
	EXPECT_EQ("{\r\n  // keep root trivia\r\n  \"[cpp]\": {\r\n    // keep override trivia\r\n    \"editor.tabSize\": 4,\r\n    \"unknown\": true,\r\n  },\r\n  \"editor.wordWrap\": \"off\",\r\n}\r\n", Text(files.LastReplacement().bytes));
}

TEST(JsoncConfigurationEditor, CreatesMissingVsCodeLanguageOverrideAndRejectsCombinedSelectorEdits)
{
	FakeFileService files;
	CJsoncConfigurationEditor editor(files);

	auto created = editor.Edit(LanguageRequest(ConfigurationValue(4)));
	ASSERT_EQ(EConfigurationDocumentEditStatus::Applied, created.status);
	EXPECT_EQ("{\n  \"[cpp]\": {\n    \"editor.tabSize\": 4\n  }\n}\n", Text(files.LastReplacement().bytes));
	EXPECT_EQ(EFileConditionalReplaceExpectation::Missing, files.LastReplacement().options.Expectation());

	files.Supply(Resource(), Snapshot("{ \"[cpp][c]\": { \"editor.tabSize\": 2 } }"));
	const auto beforeCombined = files.ReplaceCalls();
	auto combined = editor.Edit(LanguageRequest(ConfigurationValue(4)));
	EXPECT_EQ(EConfigurationDocumentEditStatus::Unsupported, combined.status);
	EXPECT_EQ(beforeCombined, files.ReplaceCalls());
}

TEST(SettingsWritebackCoordinator, ReplaysOneCasConflictThenResnapshotsTheSameSourceOwner)
{
	FakeFileService files;
	files.Supply(Resource(), Snapshot("{ \"[cpp]\": { \"editor.tabSize\": 2 } }"));
	files.QueueResults({
		FileConditionalReplaceResult::Conflict(),
		FileConditionalReplaceResult::Success(Token(9)),
	});
	files.SupplyAfterConflict(Snapshot("{ // concurrent edit\n  \"[cpp]\": { \"editor.tabSize\": 3, \"external.setting\": true }\n}", 8));
	CConfigurationService configuration(Descriptors());
	CConfigurationFileSourceController sources(files, configuration);
	CSettingsWritebackCoordinator coordinator(files, sources);
	int sourceReads = 0;
	files.AllowSourceRead([&] {
		++sourceReads;
		EXPECT_FALSE(coordinator.IsStopped());
	});

	auto result = coordinator.Write(WritebackRequest(LanguageRequest(ConfigurationValue(4))));
	EXPECT_EQ(1, sourceReads);
	ASSERT_EQ(ESettingsWritebackStatus::Replayed, result.status);
	ASSERT_EQ(2U, result.attempts);
	EXPECT_TRUE(result.Edit().Succeeded());
	EXPECT_FALSE(result.Diagnostic().empty());
	ASSERT_EQ(2U, files.ReadCalls());
	ASSERT_EQ(2U, files.ReplaceCalls());
	EXPECT_EQ(Token(7), files.Replacement(0).options.ExpectedVersion());
	EXPECT_EQ(Token(8), files.Replacement(1).options.ExpectedVersion());
	EXPECT_NE(std::string::npos, Text(files.LastReplacement().bytes).find("\"external.setting\": true"));
	ASSERT_TRUE(result.Resnapshot().has_value());
	EXPECT_TRUE(result.Resnapshot()->Succeeded());

	const ConfigurationTarget target{ L"profile-1", {}, {}, L"cpp" };
	auto effective = configuration.ReadSnapshot({ "editor.tabSize" }, target);
	ASSERT_TRUE(effective.snapshot);
	EXPECT_EQ(4, std::get<std::int64_t>(effective.snapshot->values.front().Value()));
}

TEST(SettingsWritebackCoordinator, BoundsConflictsAndRejectsPostStopWritesWithoutIo)
{
	FakeFileService files;
	files.Supply(Resource(), Snapshot("{ \"editor.tabSize\": 2 }"));
	files.QueueResults({
		FileConditionalReplaceResult::Conflict(),
		FileConditionalReplaceResult::Conflict(),
	});
	CConfigurationService configuration(Descriptors());
	CConfigurationFileSourceController sources(files, configuration);
	CSettingsWritebackCoordinator coordinator(files, sources);

	auto conflicted = coordinator.Write(WritebackRequest(Request(ConfigurationValue(4))));
	EXPECT_EQ(ESettingsWritebackStatus::Conflict, conflicted.status);
	EXPECT_EQ(CSettingsWritebackCoordinator::kMaximumAttempts, conflicted.attempts);
	EXPECT_FALSE(conflicted.Edit().Succeeded());
	EXPECT_FALSE(conflicted.Resnapshot());
	EXPECT_EQ(2U, files.ReadCalls());
	EXPECT_EQ(2U, files.ReplaceCalls());

	EXPECT_EQ(ESettingsWritebackStatus::Stopped, coordinator.Stop().status);
	EXPECT_TRUE(coordinator.IsStopped());
	const auto readsBeforeStop = files.ReadCalls();
	const auto replacesBeforeStop = files.ReplaceCalls();
	auto stopped = coordinator.Write(WritebackRequest(Request(ConfigurationValue(4))));
	EXPECT_EQ(ESettingsWritebackStatus::Stopped, stopped.status);
	EXPECT_EQ(readsBeforeStop, files.ReadCalls());
	EXPECT_EQ(replacesBeforeStop, files.ReplaceCalls());
}

TEST(SettingsWritebackCoordinator, ReportsARejectedResnapshotInsteadOfApplyingTheRequestedValue)
{
	FakeFileService files;
	files.Supply(Resource(), Snapshot("{ \"editor.tabSize\": 2 }"));
	// Deliberately reject source reads: publication succeeds but the
	// semantic owner cannot read the file back and must expose that terminal state.
	CConfigurationService configuration(Descriptors());
	CConfigurationFileSourceController sources(files, configuration);
	CSettingsWritebackCoordinator coordinator(files, sources);

	auto result = coordinator.Write(WritebackRequest(Request(ConfigurationValue(7))));
	ASSERT_EQ(ESettingsWritebackStatus::ResnapshotRejected, result.status);
	ASSERT_TRUE(result.Resnapshot().has_value());
	EXPECT_FALSE(result.Resnapshot()->Succeeded());
	const ConfigurationTarget target{ L"profile-1" };
	auto effective = configuration.ReadSnapshot({ "editor.tabSize" }, target);
	ASSERT_TRUE(effective.snapshot);
	EXPECT_EQ(4, std::get<std::int64_t>(effective.snapshot->values.front().Value()));
}
