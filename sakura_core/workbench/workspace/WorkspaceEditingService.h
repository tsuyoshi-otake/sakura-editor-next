/*! @file
 * @brief Bounded, UI-independent edits of VS Code .code-workspace documents.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "config/editing/CJsoncConfigurationEditor.h"
#include <sakura/filesystem/IFileService.h>
#include <sakura/uri/UriIdentity.h>
#include "workbench/workspace/WorkspaceConfigurationDocumentParser.h"
#include "workbench/workspace/WorkspaceFolderLimits.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace workbench::workspace {

enum class EWorkspaceEditingOutcome : std::uint8_t {
	Succeeded,
	Cancelled,
	Failed,
};

struct WorkspaceFolderEdit final {
	const platform::uri::Uri uri;
	//! An omitted name stays omitted.  In particular, do not manufacture a
	//! display name while copying a workspace document.
	const std::optional<std::wstring> label;
};

struct WorkspaceFoldersEditRequest final {
	const platform::uri::Uri source;
	const platform::uri::Uri target;
	const std::vector<WorkspaceFolderEdit> folders;
};

class WorkspaceEditingResult final {
	using FileStatusCode = platform::filesystem::EFileResultStatus;
	using JsoncCode = platform::serialization::EJsoncDiagnosticCode;
	using VersionToken = platform::filesystem::FileVersionToken;
public:
	//! Exact bytes and provider version accepted by the CAS (or read together
	//! for a no-op). Runtime acceptance must use the pair without another read.
	class Commit final {
	public:
		Commit(const VersionToken& version, std::string document) noexcept
			: m_version(version), m_document(std::move(document)) {}
		[[nodiscard]] const VersionToken& Version() const noexcept { return m_version; }
		[[nodiscard]] const std::string& Document() const noexcept { return m_document; }
	private:
		VersionToken m_version;
		std::string m_document;
	};

	[[nodiscard]] static WorkspaceEditingResult Succeeded(const VersionToken& version,
		std::string document, std::string diagnostic) noexcept
	{
		return { Commit(version, std::move(document)), std::move(diagnostic), {}, {} };
	}
	[[nodiscard]] static WorkspaceEditingResult Failed(std::string diagnostic,
		std::optional<FileStatusCode> fileStatus = {}, std::optional<JsoncCode> jsoncDiagnostic = {}) noexcept
	{
		return { {}, std::move(diagnostic), fileStatus, jsoncDiagnostic };
	}

	[[nodiscard]] EWorkspaceEditingOutcome Outcome() const noexcept
	{
		return m_committed ? EWorkspaceEditingOutcome::Succeeded : EWorkspaceEditingOutcome::Failed;
	}
	[[nodiscard]] const std::optional<Commit>& Committed() const noexcept { return m_committed; }
	[[nodiscard]] std::optional<FileStatusCode> FileStatus() const noexcept { return m_fileStatus; }
	[[nodiscard]] std::optional<JsoncCode> JsoncDiagnostic() const noexcept { return m_jsoncDiagnostic; }
	[[nodiscard]] const std::string& Diagnostic() const noexcept { return m_diagnostic; }

private:
	WorkspaceEditingResult(std::optional<Commit> commit, std::string diagnostic,
		std::optional<FileStatusCode> fileStatus, std::optional<JsoncCode> jsoncDiagnostic) noexcept
		: m_committed(std::move(commit)), m_diagnostic(std::move(diagnostic)),
		  m_fileStatus(fileStatus), m_jsoncDiagnostic(jsoncDiagnostic) {}

	std::optional<Commit> m_committed;
	std::string m_diagnostic;
	std::optional<FileStatusCode> m_fileStatus;
	std::optional<JsoncCode> m_jsoncDiagnostic;
};

class IWorkspaceEditingService {
public:
	virtual ~IWorkspaceEditingService() = default;
	virtual WorkspaceEditingResult ReplaceFolders(const WorkspaceFoldersEditRequest& request) = 0;
};

/*! A one-read/one-CAS editor. It delegates all JSONC lexical handling and
 * UTF-8 validation to CJsoncConfigurationEditor/CJsoncDocument.  The only
 * bytes it changes in an existing source document are the folders value. */
class CWorkspaceEditingService final : public IWorkspaceEditingService {
public:
	explicit CWorkspaceEditingService(platform::filesystem::IFileService& files) noexcept : m_files(files) {}

	WorkspaceEditingResult ReplaceFolders(const WorkspaceFoldersEditRequest& request) override
	{
		if (!IsWorkspaceResource(request.source) || !IsWorkspaceResource(request.target)) {
			return WorkspaceEditingResult::Failed("workspace resource is invalid");
		}
		bool invalidFolder = false;
		auto folders = NormalizeFolders(request.folders, invalidFolder);
		if (invalidFolder) return WorkspaceEditingResult::Failed("workspace folder URI or label is invalid");
		if (folders.size() > kMaximumWorkspaceFolders) return WorkspaceEditingResult::Failed("workspace folder limit exceeded");

		const bool writesSource = platform::uri::UriIdentityService::IsEqual(request.source, request.target);
		const auto source = m_files.ReadVersioned(request.source, { kMaximumInputBytes });
		const bool sourceMissing = source.Status() == platform::filesystem::EFileResultStatus::NotFound;
		if ((!source.Succeeded() || !source.Value()) && !(sourceMissing && writesSource)) {
			return WorkspaceEditingResult::Failed("workspace source read failed", source.Status());
		}
		if (!sourceMissing && source.Value()->Bytes().size() > kMaximumInputBytes) {
			return WorkspaceEditingResult::Failed("workspace source exceeds the byte limit");
		}

		const std::string sourceDocument = sourceMissing ? "{}" : ToText(source.Value()->Bytes());
		const auto sourceMetadata = ReadSourceFolderMetadata(sourceDocument, request.source);
		const auto replacement = RenderFolders(request.target, folders, sourceMetadata, DetectLineEnding(sourceDocument));
		if (!replacement) return WorkspaceEditingResult::Failed("workspace folder serialization is invalid");
		auto planned = config::editing::CJsoncConfigurationEditor::ReplaceTopLevelObjectMemberWithDiagnostics(
			sourceDocument, "folders", *replacement);
		const auto diagnostic = planned.jsoncDiagnostic;
		auto document = std::move(planned).TakeDocument();
		if (!document) {
			return WorkspaceEditingResult::Failed("workspace JSONC document is malformed or cannot preserve trivia",
				std::nullopt, diagnostic);
		}
		if (document->size() > kMaximumOutputBytes) return WorkspaceEditingResult::Failed("workspace output exceeds the byte limit");
		if (writesSource && !sourceMissing && *document == sourceDocument) {
			return WorkspaceEditingResult::Succeeded(source.Value()->Version(), std::move(*document), "workspace folders already match");
		}

		auto expectation = TargetExpectation(request.target, writesSource, sourceMissing, source);
		if (auto* failure = std::get_if<WorkspaceEditingResult>(&expectation)) return std::move(*failure);
		// Prepare all storage for success before committing the bytes to the provider.
		std::string successMessage = "workspace folders updated";
		const auto published = m_files.ConditionalAtomicReplace(request.target, ToBytes(*document),
			std::get<ReplaceOptions>(expectation));
		switch (published.Status()) {
		case platform::filesystem::EFileConditionalReplaceStatus::Succeeded:
			if (!published.CommittedVersion()) return WorkspaceEditingResult::Failed("workspace publish did not identify its committed version");
			return WorkspaceEditingResult::Succeeded(*published.CommittedVersion(), std::move(*document), std::move(successMessage));
		case platform::filesystem::EFileConditionalReplaceStatus::Conflict:
			return WorkspaceEditingResult::Failed("workspace changed before publish");
		case platform::filesystem::EFileConditionalReplaceStatus::Unsupported:
			return WorkspaceEditingResult::Failed("workspace conditional replace is unsupported");
		case platform::filesystem::EFileConditionalReplaceStatus::Failed:
			return WorkspaceEditingResult::Failed("workspace conditional replace failed");
		}
		return WorkspaceEditingResult::Failed("workspace conditional replace failed");
	}

private:
	using FileReadResult = platform::filesystem::FileResult<platform::filesystem::FileContentSnapshot>;
	using ReplaceOptions = platform::filesystem::FileConditionalReplaceOptions;
	enum class ESourceFolderLocation : std::uint8_t { RelativePath, AbsolutePath, Uri };
	struct SourceFolderMetadata final {
		SourceFolderMetadata(ESourceFolderLocation source, std::optional<std::wstring> name) noexcept
			: location(source), label(std::move(name)) {}

		const ESourceFolderLocation location;
		const std::optional<std::wstring> label;
	};
	using SourceFolders = std::unordered_map<std::wstring, SourceFolderMetadata>;
	static constexpr std::size_t kMaximumInputBytes = config::editing::CJsoncConfigurationEditor::kMaximumInputBytes;
	static constexpr std::size_t kMaximumOutputBytes = config::editing::CJsoncConfigurationEditor::kMaximumOutputBytes;
	platform::filesystem::IFileService& m_files;

	static bool IsWorkspaceResource(const platform::uri::Uri& resource) noexcept
	{
		return !resource.Scheme().empty() && !resource.Path().empty()
			&& !resource.Query() && !resource.Fragment();
	}
	static std::vector<WorkspaceFolderEdit> NormalizeFolders(
		const std::vector<WorkspaceFolderEdit>& folders, bool& invalid)
	{
		invalid = false;
		std::vector<WorkspaceFolderEdit> result;
		const auto capacity = (std::min)(folders.size(), kMaximumWorkspaceFolders + 1U);
		result.reserve(capacity);
		std::unordered_set<std::wstring> identities;
		identities.reserve(capacity);
		for (const auto& folder : folders) {
			if (!IsWorkspaceResource(folder.uri)
				|| (folder.label && !IsValidLabel(*folder.label))) {
				invalid = true;
				return {};
			}
			auto identity = platform::uri::UriIdentityService::MakeComparisonKey(folder.uri);
			if (identity.empty()) {
				invalid = true;
				return {};
			}
			// Keep validating after overflow so an invalid folder retains diagnostic precedence.
			if (result.size() > kMaximumWorkspaceFolders || !identities.insert(std::move(identity)).second) continue;
			result.push_back(folder);
		}
		return result;
	}
	static bool IsValidLabel(std::wstring_view value) noexcept
	{
		return value.size() <= 256U && IsWellFormedUtf16(value);
	}
	static bool IsWellFormedUtf16(std::wstring_view value) noexcept
	{
		for (std::size_t index = 0; index < value.size(); ++index) {
			const auto unit = static_cast<std::uint32_t>(value[index]);
			if (unit >= 0xd800U && unit <= 0xdbffU) {
				if (++index == value.size()) return false;
				const auto low = static_cast<std::uint32_t>(value[index]);
				if (low < 0xdc00U || low > 0xdfffU) return false;
			} else if (unit >= 0xdc00U && unit <= 0xdfffU) return false;
		}
		return true;
	}
	static std::string ToText(const platform::filesystem::FileBytes& bytes)
	{
		return { bytes.begin(), bytes.end() };
	}
	static platform::filesystem::FileBytes ToBytes(std::string_view text)
	{
		return { text.begin(), text.end() };
	}
	static std::string_view DetectLineEnding(std::string_view document) noexcept
	{
		return document.find("\r\n") != std::string_view::npos ? "\r\n" : "\n";
	}
	static bool IsAbsoluteWorkspacePath(std::wstring_view path) noexcept
	{
		return (!path.empty() && (path.front() == L'/' || path.front() == L'\\'))
			|| (path.size() >= 3U && path[1] == L':' && (path[2] == L'/' || path[2] == L'\\'));
	}
	static SourceFolders ReadSourceFolderMetadata(
		std::string_view document, const platform::uri::Uri& workspaceConfigUri)
	{
		SourceFolders result;
		const auto parsed = platform::serialization::CJsoncDocument::Parse(document);
		if (!parsed.Succeeded()) return result;
		const auto* root = std::get_if<platform::serialization::JsoncValue::Object>(&parsed.Document()->Value());
		if (root == nullptr) return result;
		const auto member = root->find(L"folders");
		if (member == root->end()) return result;
		const auto* entries = std::get_if<platform::serialization::JsoncValue::Array>(&member->second.Value());
		if (entries == nullptr) return result;
		for (const auto& entry : *entries) {
			const auto* object = std::get_if<platform::serialization::JsoncValue::Object>(&entry.Value());
			if (object == nullptr) continue;
			const auto path = object->find(L"path");
			const auto uri = object->find(L"uri");
			if ((path == object->end()) == (uri == object->end())) continue;
			std::optional<platform::uri::Uri> resolved;
			ESourceFolderLocation location = ESourceFolderLocation::Uri;
			if (path != object->end()) {
				const auto* raw = std::get_if<std::wstring>(&path->second.Value());
				if (raw == nullptr) continue;
				resolved = CWorkspaceConfigurationDocumentParser::ResolveFolderPath(workspaceConfigUri, *raw);
				location = IsAbsoluteWorkspacePath(*raw)
					? ESourceFolderLocation::AbsolutePath : ESourceFolderLocation::RelativePath;
			} else {
				const auto* raw = std::get_if<std::wstring>(&uri->second.Value());
				if (raw == nullptr) continue;
				const auto resource = platform::uri::Uri::Parse(*raw);
				if (resource) resolved = CWorkspaceConfigurationDocumentParser::NormalizeFolderUri(*resource.Value());
			}
			if (!resolved) continue;
			auto identity = platform::uri::UriIdentityService::MakeComparisonKey(*resolved);
			if (identity.empty() || result.contains(identity)) continue;
			std::optional<std::wstring> label;
			if (const auto name = object->find(L"name"); name != object->end()) {
				if (const auto* raw = std::get_if<std::wstring>(&name->second.Value())) label = *raw;
			}
			result.try_emplace(std::move(identity), location, std::move(label));
		}
		return result;
	}
	static bool IsLocalFileUri(const platform::uri::Uri& uri) noexcept
	{
		return _wcsicmp(uri.Scheme().c_str(), L"file") == 0
			&& (uri.Authority().empty() || _wcsicmp(uri.Authority().c_str(), L"localhost") == 0);
	}
	static bool HasSameFileAuthority(const platform::uri::Uri& left, const platform::uri::Uri& right) noexcept
	{
		return IsLocalFileUri(left) && IsLocalFileUri(right)
			&& _wcsicmp(left.Authority().c_str(), right.Authority().c_str()) == 0;
	}
	static bool HasSameSchemeAndAuthority(const platform::uri::Uri& left, const platform::uri::Uri& right) noexcept
	{
		return _wcsicmp(left.Scheme().c_str(), right.Scheme().c_str()) == 0
			&& _wcsicmp(left.Authority().c_str(), right.Authority().c_str()) == 0;
	}
	static bool IsUncPath(std::wstring_view path) noexcept
	{
		return path.size() >= 2U && ((path[0] == L'\\' && path[1] == L'\\') || (path[0] == L'/' && path[1] == L'/'));
	}
	static std::wstring NormalizeAbsoluteWindowsPath(std::wstring path)
	{
		std::replace(path.begin(), path.end(), L'\\', L'/');
		if (path.size() >= 2U && path[1] == L':' && path[0] >= L'a' && path[0] <= L'z') {
			path[0] = static_cast<wchar_t>(path[0] - L'a' + L'A');
		}
		return path;
	}
	static std::optional<std::wstring> SerializePath(const platform::uri::Uri& target, const platform::uri::Uri& folder)
	{
		if (!HasSameFileAuthority(target, folder)) {
			if (!HasSameSchemeAndAuthority(target, folder) || _wcsicmp(folder.Scheme().c_str(), L"file") == 0) {
				return std::nullopt;
			}
			const auto separator = target.Path().find_last_of(L'/');
			if (separator == std::wstring::npos) return std::nullopt;
			const auto directory = std::filesystem::path(target.Path().substr(0, separator + 1U));
			const auto relative = std::filesystem::path(folder.Path()).lexically_relative(directory);
			if (relative.empty() || relative.is_absolute()) return std::nullopt;
			return relative.generic_wstring();
		}
		const auto targetPath = target.ToWindowsPath();
		const auto folderPath = folder.ToWindowsPath();
		if (!targetPath.Value() || !folderPath.Value() || IsUncPath(*folderPath.Value())) return std::nullopt;
		const auto directory = std::filesystem::path(*targetPath.Value()).parent_path();
		if (directory.empty()) return std::nullopt;
		const auto folderFilesystemPath = std::filesystem::path(*folderPath.Value());
		if (_wcsicmp(folderFilesystemPath.root_name().c_str(), directory.root_name().c_str()) != 0) {
			return NormalizeAbsoluteWindowsPath(*folderPath.Value());
		}
		const auto relative = folderFilesystemPath.lexically_relative(directory);
		if (!relative.empty() && !relative.is_absolute() && !IsUncPath(relative.native())) {
			return relative.generic_wstring();
		}
		return NormalizeAbsoluteWindowsPath(*folderPath.Value());
	}
	static std::optional<std::wstring> SerializeAbsolutePath(const platform::uri::Uri& folder)
	{
		if (_wcsicmp(folder.Scheme().c_str(), L"file") == 0) {
			const auto path = folder.ToWindowsPath();
			if (!path.Value()) return std::nullopt;
			return NormalizeAbsoluteWindowsPath(*path.Value());
		}
		if (!folder.Path().empty() && folder.Path().front() == L'/') return folder.Path();
		return std::nullopt;
	}
	static bool AppendUtf8(std::string& target, std::uint32_t codePoint)
	{
		if (codePoint > 0x10ffffU || (codePoint >= 0xd800U && codePoint <= 0xdfffU)) return false;
		if (codePoint <= 0x7fU) target.push_back(static_cast<char>(codePoint));
		else if (codePoint <= 0x7ffU) {
			target.push_back(static_cast<char>(0xc0U | (codePoint >> 6U)));
			target.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
		} else if (codePoint <= 0xffffU) {
			target.push_back(static_cast<char>(0xe0U | (codePoint >> 12U)));
			target.push_back(static_cast<char>(0x80U | ((codePoint >> 6U) & 0x3fU)));
			target.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
		} else {
			target.push_back(static_cast<char>(0xf0U | (codePoint >> 18U)));
			target.push_back(static_cast<char>(0x80U | ((codePoint >> 12U) & 0x3fU)));
			target.push_back(static_cast<char>(0x80U | ((codePoint >> 6U) & 0x3fU)));
			target.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
		}
		return true;
	}
	static std::optional<std::string> QuoteJson(std::wstring_view value)
	{
		if (!IsWellFormedUtf16(value)) return std::nullopt;
		std::string result;
		result.push_back('"');
		for (std::size_t index = 0; index < value.size(); ++index) {
			const auto unit = static_cast<std::uint32_t>(value[index]);
			if (unit == L'"' || unit == L'\\') { result.push_back('\\'); result.push_back(static_cast<char>(unit)); }
			else if (unit == L'\b') result += "\\b";
			else if (unit == L'\f') result += "\\f";
			else if (unit == L'\n') result += "\\n";
			else if (unit == L'\r') result += "\\r";
			else if (unit == L'\t') result += "\\t";
			else if (unit <= 0x1fU) {
				static constexpr char hex[] = "0123456789abcdef";
				result += "\\u00";
				result.push_back(hex[(unit >> 4U) & 0x0fU]);
				result.push_back(hex[unit & 0x0fU]);
			}
			else {
				std::uint32_t codePoint = unit;
				if (unit >= 0xd800U && unit <= 0xdbffU) {
					if (++index == value.size()) return std::nullopt;
					const auto low = static_cast<std::uint32_t>(value[index]);
					if (low < 0xdc00U || low > 0xdfffU) return std::nullopt;
					codePoint = 0x10000U + ((unit - 0xd800U) << 10U) + (low - 0xdc00U);
				} else if (unit >= 0xdc00U && unit <= 0xdfffU) return std::nullopt;
				if (!AppendUtf8(result, codePoint)) return std::nullopt;
			}
		}
		result.push_back('"');
		return result;
	}
	static std::optional<std::string> RenderFolders(const platform::uri::Uri& target,
		const std::vector<WorkspaceFolderEdit>& folders,
		const SourceFolders& sourceMetadata, std::string_view eol)
	{
		std::string result = "[";
		if (folders.empty()) return result + "]";
		result += eol;
		for (std::size_t index = 0; index < folders.size(); ++index) {
			const auto identity = platform::uri::UriIdentityService::MakeComparisonKey(folders[index].uri);
			const auto metadata = sourceMetadata.find(identity);
			std::optional<std::wstring> location;
			if (metadata == sourceMetadata.end()) {
				location = SerializePath(target, folders[index].uri);
			} else if (metadata->second.location == ESourceFolderLocation::RelativePath) {
				location = SerializePath(target, folders[index].uri);
				if (!location && _wcsicmp(folders[index].uri.Scheme().c_str(), L"file") == 0) {
					location = SerializeAbsolutePath(folders[index].uri);
				}
			} else if (metadata->second.location == ESourceFolderLocation::AbsolutePath
				&& (_wcsicmp(folders[index].uri.Scheme().c_str(), L"file") == 0
					|| HasSameSchemeAndAuthority(target, folders[index].uri))) {
				location = SerializeAbsolutePath(folders[index].uri);
			}
			const auto serializedLocation = QuoteJson(location ? *location : folders[index].uri.ToString());
			if (!serializedLocation) return std::nullopt;
			result += "    { \"";
			result += location ? "path" : "uri";
			result += "\": ";
			result += *serializedLocation;
			const auto& labelValue = metadata != sourceMetadata.end() ? metadata->second.label : folders[index].label;
			if (labelValue) {
				const auto label = QuoteJson(*labelValue);
				if (!label) return std::nullopt;
				result += ", \"name\": ";
				result += *label;
			}
			result += " }";
			if (index + 1U != folders.size()) result.push_back(',');
			result += eol;
		}
		return result + "  ]";
	}
	std::variant<ReplaceOptions, WorkspaceEditingResult> TargetExpectation(const platform::uri::Uri& target, bool writesSource,
		bool sourceMissing, const FileReadResult& source)
	{
		if (writesSource) {
			if (sourceMissing) return ReplaceOptions::ForMissing();
			return ReplaceOptions::ForCurrent(source.Value()->Version());
		}
		const auto targetRead = m_files.ReadVersioned(target, { kMaximumInputBytes });
		if (targetRead.Status() == platform::filesystem::EFileResultStatus::NotFound) {
			return ReplaceOptions::ForMissing();
		}
		if (!targetRead.Succeeded() || !targetRead.Value()) {
			return WorkspaceEditingResult::Failed("workspace target read failed", targetRead.Status());
		}
		if (targetRead.Value()->Bytes().size() > kMaximumInputBytes) {
			return WorkspaceEditingResult::Failed("workspace target exceeds the byte limit");
		}
		return ReplaceOptions::ForCurrent(targetRead.Value()->Version());
	}
};

} // namespace workbench::workspace
