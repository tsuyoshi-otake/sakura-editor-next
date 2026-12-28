/*! @file */
/*
Copyright (C) 2026, Sakura Editor Organization

SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "senp/SenpManagementService.h"

#include "senp/SenpChildJob.h"

#include <sakura/serialization/JsoncDocument.h>

#include <sakura/foundation/CallbackBoundary.h>
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <mutex>
#include "platform/foundation/NativeWorkerThread.h"
#include <new>
#include <span>
#include <utility>
#include <variant>

namespace senp {
namespace {

using platform::serialization::JsoncValue;

//! One embedded built-in package's resource identity. Immutable once
//! constructed: the table below is the sole source of this mapping.
class BuiltInResource final {
public:
	constexpr BuiltInResource(std::wstring_view id, int packageResource, int hashResource,
		bool installedByDefault) noexcept
		: m_id(id), m_packageResource(packageResource), m_hashResource(hashResource),
		m_installedByDefault(installedByDefault)
	{
	}

	[[nodiscard]] constexpr std::wstring_view Id() const noexcept { return m_id; }
	[[nodiscard]] constexpr int PackageResource() const noexcept { return m_packageResource; }
	[[nodiscard]] constexpr int HashResource() const noexcept { return m_hashResource; }
	[[nodiscard]] constexpr bool InstalledByDefault() const noexcept { return m_installedByDefault; }

private:
	std::wstring_view m_id;
	int m_packageResource;
	int m_hashResource;
	bool m_installedByDefault;
};

// Keep this table as the package-management boundary for built-ins. Adding a
// built-in does not change the installer or runtime service contract.
constexpr std::array kBuiltInResources{
	BuiltInResource{ L"sakura-indent-rainbow", 39000, 39001, true },
	BuiltInResource{ L"sakura-core-language-basics", 39002, 39003, true },
	BuiltInResource{ L"sakura-shell-language-basics", 39004, 39005, true },
	BuiltInResource{ L"sakura-database-language-basics", 39006, 39007, true },
	BuiltInResource{ L"sakura-infrastructure-language-basics", 39008, 39009, true },
	BuiltInResource{ L"sakura-configuration-language-basics", 39010, 39011, true },
	BuiltInResource{ L"sakura-legacy-language-basics", 39012, 39013, true },
	BuiltInResource{ L"sakura-projects", 39014, 39015, true },
	// Installed by default on the owner's decision (#337), so an update brings
	// them into existing profiles too. Without a GitHub connection their Views
	// show the failed read with a Retry row, never placeholder data.
	BuiltInResource{ L"sakura-github-pull-requests", 39016, 39017, true },
	BuiltInResource{ L"sakura-github-actions", 39018, 39019, true },
};
constexpr DWORD kToolTimeoutMilliseconds = 30'000;
constexpr std::size_t kMaximumToolOutputBytes = 4U * 1024U * 1024U;

class ScopedHandle final {
public:
	ScopedHandle() = default;
	explicit ScopedHandle(HANDLE value) noexcept : m_value(value) {}
	~ScopedHandle() { Reset(); }
	ScopedHandle(const ScopedHandle&) = delete;
	ScopedHandle& operator=(const ScopedHandle&) = delete;
	ScopedHandle(ScopedHandle&& other) noexcept : m_value(std::exchange(other.m_value, nullptr)) {}
	ScopedHandle& operator=(ScopedHandle&& other) noexcept
	{
		if (this != &other) Reset(std::exchange(other.m_value, nullptr));
		return *this;
	}
	void Reset(HANDLE value = nullptr) noexcept
	{
		if (m_value != nullptr && m_value != INVALID_HANDLE_VALUE) ::CloseHandle(m_value);
		m_value = value;
	}
	[[nodiscard]] HANDLE Get() const noexcept { return m_value; }
	[[nodiscard]] HANDLE* Put() noexcept { return &m_value; }

private:
	HANDLE m_value = nullptr;
};

std::wstring QuoteArgument(std::wstring_view value)
{
	if (!value.empty() && value.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
		return std::wstring(value);
	}
	std::wstring result(1, L'\"');
	std::size_t slashes = 0;
	for (const wchar_t ch : value) {
		if (ch == L'\\') {
			++slashes;
			continue;
		}
		if (ch == L'\"') {
			result.append(slashes * 2 + 1, L'\\');
			result.push_back(ch);
			slashes = 0;
			continue;
		}
		result.append(slashes, L'\\');
		slashes = 0;
		result.push_back(ch);
	}
	result.append(slashes * 2, L'\\');
	result.push_back(L'\"');
	return result;
}

std::wstring ExecutableDirectory()
{
	std::array<wchar_t, 32768> path{};
	const DWORD length = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
	if (length == 0 || length >= path.size()) return {};
	return std::filesystem::path(std::wstring(path.data(), length)).parent_path().native();
}

using ProcessResult = detail::ToolResult;

//! Each reader owns the stream it drains and publishes the captured bytes
//! only after joining. An unsuccessful read cannot look like a complete list.
class ToolPipeReader final {
public:
	explicit ToolPipeReader(ScopedHandle pipe) noexcept : m_pipe(std::move(pipe)) {}
	ToolPipeReader(const ToolPipeReader&) = delete;
	ToolPipeReader& operator=(const ToolPipeReader&) = delete;
	void Start() {
		m_worker = platform::foundation::CNativeWorkerThread::Start<ToolPipeReader, &ToolPipeReader::Read>(this);
	}
	void Join() noexcept {
		const auto joined = m_worker.Join();
		if (joined.status != SakuraWorkerThreadStatus::Ok || joined.outcome != SakuraWorkerBodyOutcome::Completed)
			m_truncated = true;
	}
	[[nodiscard]] bool Truncated() const noexcept { return m_truncated; }
	[[nodiscard]] std::string Take() noexcept { return std::move(m_text); }
private:
	void Read() noexcept { detail::ReadPipeBounded(m_pipe.Get(), m_text, m_truncated); }
	ScopedHandle m_pipe;
	std::string m_text;
	bool m_truncated{};
	// Join before destructing the stream or its destination on every exit.
	platform::foundation::CNativeWorkerThread m_worker;
};

ProcessResult RunToolImpl(const std::vector<std::wstring>& arguments)
{
	const auto directory = ExecutableDirectory();
	if (directory.empty()) return {};
	const auto executable = std::filesystem::path(directory) / L"sakura-senp-tool.exe";
	if (!std::filesystem::is_regular_file(executable)) return {};
	std::wstring commandLine = QuoteArgument(executable.native());
	for (const auto& argument : arguments) {
		commandLine.push_back(L' ');
		commandLine += QuoteArgument(argument);
	}

	// Child-side handles are created non-inheritable; the inherit flag is set
	// only for the minimal window around CreateProcessW below.
	SECURITY_ATTRIBUTES security{ sizeof(security), nullptr, FALSE };
	ScopedHandle outputRead;
	ScopedHandle outputWrite;
	ScopedHandle errorRead;
	ScopedHandle errorWrite;
	ScopedHandle nullInput;
	if (!::CreatePipe(outputRead.Put(), outputWrite.Put(), &security, 0)
		|| !::CreatePipe(errorRead.Put(), errorWrite.Put(), &security, 0)) return {};
	nullInput.Reset(::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
		&security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
	if (nullInput.Get() == nullptr || nullInput.Get() == INVALID_HANDLE_VALUE) return {};

	ScopedHandle job(::CreateJobObjectW(nullptr, nullptr));
	if (job.Get() == nullptr || job.Get() == INVALID_HANDLE_VALUE
		|| !ConfigureChildJob(job.Get(), kPackageToolJobLimits)) return {};

	const auto process = detail::LaunchSenpChildProcess(executable.native(), commandLine,
		{ nullInput.Get(), outputWrite.Get(), errorWrite.Get() },
		CREATE_NO_WINDOW, job.Get());
	outputWrite.Reset();
	errorWrite.Reset();
	nullInput.Reset();
	if (!process) return {};
	ScopedHandle processHandle(process->hProcess);
	ScopedHandle processThread(process->hThread);
	ToolPipeReader output(std::move(outputRead)), error(std::move(errorRead));
	// The kill-on-close job must unwind BEFORE the readers. If either Start
	// throws, the child loses its write ends before any started reader joins.
	ScopedHandle runningJob(std::move(job));
	output.Start();
	error.Start();
	const bool timedOut = ::WaitForSingleObject(processHandle.Get(), kToolTimeoutMilliseconds) != WAIT_OBJECT_0;
	if (timedOut) {
		if (!::TerminateJobObject(runningJob.Get(), ERROR_TIMEOUT))
			(void)::TerminateProcess(processHandle.Get(), ERROR_TIMEOUT);
		runningJob.Reset();
		(void)::WaitForSingleObject(processHandle.Get(), 1000);
	}
	DWORD exitCode = static_cast<DWORD>(E_FAIL);
	(void)::GetExitCodeProcess(processHandle.Get(), &exitCode);
	output.Join();
	error.Join();
	return { exitCode, output.Take(), error.Take(), timedOut, output.Truncated(), error.Truncated() };
}

ProcessResult RunTool(const std::vector<std::wstring>& arguments,
	const detail::SenpServiceHooks& hooks)
{
	if (hooks.runTool) return hooks.runTool(arguments);
	return RunToolImpl(arguments);
}

std::optional<std::vector<std::byte>> EmbeddedResourceImpl(int id)
{
	const HMODULE module = ::GetModuleHandleW(nullptr);
	const HRSRC found = ::FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
	if (found == nullptr) return std::nullopt;
	const DWORD size = ::SizeofResource(module, found);
	const HGLOBAL loaded = ::LoadResource(module, found);
	const auto* bytes = static_cast<const std::byte*>(::LockResource(loaded));
	if (size == 0 || bytes == nullptr) return std::nullopt;
	return std::vector<std::byte>(bytes, bytes + size);
}

std::optional<std::vector<std::byte>> EmbeddedResource(int id,
	const detail::SenpServiceHooks& hooks)
{
	if (hooks.embeddedResource) return hooks.embeddedResource(id);
	return EmbeddedResourceImpl(id);
}

//! Own a temporary file only after this operation has opened it. Failed
//! writes, failed publication and exceptions from an injected tool all
//! discard that file. The cache target itself is never a cleanup candidate.
class TemporaryPackageFile final {
public:
	explicit TemporaryPackageFile(std::filesystem::path path) : m_path(std::move(path)) {}
	TemporaryPackageFile(TemporaryPackageFile&& other) noexcept
		: m_path(std::move(other.m_path)), m_owned(std::exchange(other.m_owned, false)) {}
	~TemporaryPackageFile() { if (m_owned) ::DeleteFileW(m_path.c_str()); }

	[[nodiscard]] bool Write(std::span<const std::byte> bytes) {
		std::error_code error;
		std::filesystem::create_directories(m_path.parent_path(), error);
		if (error) return false;
		std::ofstream output(m_path, std::ios::binary | std::ios::trunc);
		if (!output) return false;
		m_owned = true;
		output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		output.close();
		return output.good();
	}
	void Publish(const std::filesystem::path& target) noexcept {
		std::error_code error;
		std::filesystem::rename(m_path, target, error);
		if (!error) m_owned = false;
	}
	[[nodiscard]] const std::wstring& Name() const noexcept { return m_path.native(); }

private:
	std::filesystem::path m_path;
	bool m_owned{};
};

std::wstring Utf8ToWide(std::string_view value)
{
	if (value.empty()) return {};
	const int length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		value.data(), static_cast<int>(value.size()), nullptr, 0);
	if (length <= 0) return {};
	std::wstring result(static_cast<std::size_t>(length), L'\0');
	if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
		static_cast<int>(value.size()), result.data(), length) != length) return {};
	return result;
}

const std::wstring* StringMember(const JsoncValue::Object& object, std::wstring_view name)
{
	const auto found = object.find(name);
	return found == object.end() ? nullptr : std::get_if<std::wstring>(&found->second.Value());
}

const bool* BoolMember(const JsoncValue::Object& object, std::wstring_view name)
{
	const auto found = object.find(name);
	return found == object.end() ? nullptr : std::get_if<bool>(&found->second.Value());
}

const std::int64_t* IntegerMember(const JsoncValue::Object& object, std::wstring_view name)
{
	const auto found = object.find(name);
	return found == object.end() ? nullptr : std::get_if<std::int64_t>(&found->second.Value());
}

const JsoncValue::Object* ObjectMember(const JsoncValue::Object& object, std::wstring_view name)
{
	const auto found = object.find(name);
	return found == object.end() ? nullptr : std::get_if<JsoncValue::Object>(&found->second.Value());
}

const JsoncValue::Array* ArrayMember(const JsoncValue::Object& object, std::wstring_view name)
{
	const auto found = object.find(name);
	return found == object.end() ? nullptr : std::get_if<JsoncValue::Array>(&found->second.Value());
}

bool ParseStringArray(const JsoncValue::Object& object, std::wstring_view name,
	std::vector<std::wstring>& target)
{
	const auto* values = ArrayMember(object, name);
	if (values == nullptr || values->size() > 256) return false;
	target.reserve(values->size());
	for (const auto& value : *values) {
		const auto* text = std::get_if<std::wstring>(&value.Value());
		if (text == nullptr) return false;
		target.push_back(*text);
	}
	return true;
}

bool ParseLanguageContributions(const JsoncValue::Object& contributes,
	std::vector<LanguageContribution>& target)
{
	const auto* languages = ArrayMember(contributes, L"languages");
	if (languages == nullptr || languages->size() > 64) return false;
	target.reserve(languages->size());
	for (const auto& value : *languages) {
		const auto* object = std::get_if<JsoncValue::Object>(&value.Value());
		if (object == nullptr) return false;
		const auto* id = StringMember(*object, L"id");
		if (id == nullptr) return false;
		std::vector<std::wstring> aliases, extensions, filenames, patterns, mimetypes;
		if (!ParseStringArray(*object, L"aliases", aliases)
			|| !ParseStringArray(*object, L"extensions", extensions)
			|| !ParseStringArray(*object, L"filenames", filenames)
			|| !ParseStringArray(*object, L"filenamePatterns", patterns)
			|| !ParseStringArray(*object, L"mimetypes", mimetypes)) return false;
		const auto* firstLine = StringMember(*object, L"firstLine");
		const auto* configuration = StringMember(*object, L"configuration");
		target.emplace_back(*id, std::move(aliases), std::move(extensions), std::move(filenames),
			std::move(patterns), std::move(mimetypes), firstLine ? *firstLine : std::wstring{},
			configuration ? *configuration : std::wstring{});
	}
	return true;
}

bool ParseGrammarContributions(const JsoncValue::Object& contributes,
	std::vector<GrammarContribution>& target)
{
	const auto* grammars = ArrayMember(contributes, L"grammars");
	if (grammars == nullptr || grammars->size() > 128) return false;
	target.reserve(grammars->size());
	for (const auto& value : *grammars) {
		const auto* object = std::get_if<JsoncValue::Object>(&value.Value());
		if (object == nullptr) return false;
		const auto* scopeName = StringMember(*object, L"scopeName");
		const auto* path = StringMember(*object, L"path");
		if (scopeName == nullptr || path == nullptr) return false;
		const auto* language = StringMember(*object, L"language");
		std::vector<std::wstring> injectTo;
		if (!ParseStringArray(*object, L"injectTo", injectTo)) return false;
		target.emplace_back(language ? *language : std::wstring{}, *scopeName, *path, std::move(injectTo));
	}
	return true;
}

bool ParseWorkbenchViewContributions(const JsoncValue::Object& contributes,
	std::vector<ViewContainerContribution>& containers,
	std::vector<ViewContribution>& views)
{
	const auto* viewContainers = ObjectMember(contributes, L"viewsContainers");
	const auto* activitybar = viewContainers == nullptr ? nullptr : ArrayMember(*viewContainers, L"activitybar");
	const auto* viewMap = ObjectMember(contributes, L"views");
	if (viewContainers == nullptr || activitybar == nullptr || viewMap == nullptr
		|| activitybar->size() > 32 || viewMap->size() > 32) return false;

	containers.reserve(activitybar->size());
	for (const auto& value : *activitybar) {
		const auto* object = std::get_if<JsoncValue::Object>(&value.Value());
		if (object == nullptr) return false;
		const auto* id = StringMember(*object, L"id");
		const auto* title = StringMember(*object, L"title");
		const auto* icon = StringMember(*object, L"icon");
		const auto* order = IntegerMember(*object, L"order");
		if (id == nullptr || title == nullptr || icon == nullptr || order == nullptr
			|| *order < -10'000 || *order > 10'000) return false;
		containers.emplace_back(*id, *title, *icon, static_cast<std::int32_t>(*order));
	}

	for (const auto& [containerId, value] : *viewMap) {
		const auto* entries = std::get_if<JsoncValue::Array>(&value.Value());
		if (entries == nullptr || entries->empty() || entries->size() > 32) return false;
		for (const auto& entry : *entries) {
			const auto* object = std::get_if<JsoncValue::Object>(&entry.Value());
			if (object == nullptr) return false;
			const auto* id = StringMember(*object, L"id");
			const auto* title = StringMember(*object, L"name");
			const auto* provider = StringMember(*object, L"provider");
			const auto* order = IntegerMember(*object, L"order");
			if (id == nullptr || title == nullptr || provider == nullptr || order == nullptr
				|| *order < -10'000 || *order > 10'000 || views.size() >= 128) return false;
			views.emplace_back(*id, containerId, *title, *provider, static_cast<std::int32_t>(*order));
		}
	}
	return true;
}

bool IsAsciiAlphanumeric(const wchar_t ch) noexcept
{
	return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9');
}

//! The same `$(codicon)` form the package tool accepts for a command icon.
bool ValidThemeIcon(std::wstring_view value) noexcept
{
	return value.size() >= 4 && value.size() <= 132 && value.starts_with(L"$(") && value.ends_with(L')')
		&& std::ranges::all_of(value.substr(2, value.size() - 3),
			[](const wchar_t ch) { return IsAsciiAlphanumeric(ch) || ch == L'-'; });
}

bool ValidEffectIdentifier(std::wstring_view value) noexcept
{
	return !value.empty() && value.size() <= 160 && IsAsciiAlphanumeric(value.front())
		&& IsAsciiAlphanumeric(value.back())
		&& std::ranges::all_of(value, [](const wchar_t ch) {
			return IsAsciiAlphanumeric(ch) || ch == L'.' || ch == L'-' || ch == L'_' || ch == L':';
		});
}

std::wstring_view TrimAsciiSpace(std::wstring_view value) noexcept
{
	const auto space = [](const wchar_t ch) { return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n'; };
	while (!value.empty() && space(value.front())) value.remove_prefix(1);
	while (!value.empty() && space(value.back())) value.remove_suffix(1);
	return value;
}

//! The Views a `view/title` item's `when` names: `view == <id>` clauses joined
//! by `||`, mirroring the package tool's `view_title_when_views`. Anything else
//! is refused rather than evaluated as a partial context-key expression.
std::optional<std::vector<std::wstring>> ViewTitleWhenViews(std::wstring_view when)
{
	if (when.size() > 1024) return std::nullopt;
	std::vector<std::wstring> views;
	for (std::size_t start = 0;;) {
		const auto split = when.find(L"||", start);
		auto clause = TrimAsciiSpace(when.substr(start, split == std::wstring_view::npos ? split : split - start));
		if (!clause.starts_with(L"view")) return std::nullopt;
		clause = TrimAsciiSpace(clause.substr(4));
		if (!clause.starts_with(L"==")) return std::nullopt;
		const auto view = TrimAsciiSpace(clause.substr(2));
		if (!ValidEffectIdentifier(view) || std::ranges::find(views, view) != views.end()) return std::nullopt;
		views.emplace_back(view);
		if (split == std::wstring_view::npos) return views;
		start = split + 2;
	}
}

//! The package tool's `valid_package_image_path`: a bounded relative `.svg`/`.png`
//! path of `[A-Za-z0-9._-]` segments with no empty, `.` or `..` segment.
bool ValidPackageImagePath(std::wstring_view value) noexcept
{
	if (value.size() > 260 || !(value.ends_with(L".svg") || value.ends_with(L".png"))) return false;
	for (std::size_t start = 0;;) {
		const auto split = value.find(L'/', start);
		const auto segment = value.substr(start, split == std::wstring_view::npos ? split : split - start);
		if (segment.empty() || segment == L"." || segment == L".."
			|| !std::ranges::all_of(segment, [](const wchar_t ch) {
				return IsAsciiAlphanumeric(ch) || ch == L'.' || ch == L'_' || ch == L'-';
			})) return false;
		if (split == std::wstring_view::npos) return true;
		start = split + 1;
	}
}

//! A `view/item/context` item's `when`, mirroring the package tool's
//! `view_item_when`: `&&`-joined `viewItem =~ /token/`, `viewItem == token` and
//! at most one `view == <id>`, with at least one `viewItem` clause.
std::optional<ViewItemMenuContribution> ViewItemWhen(std::wstring_view when)
{
	if (when.size() > 1024) return std::nullopt;
	const auto token = [](std::wstring_view value) {
		return !value.empty() && value.size() <= 256 && std::ranges::all_of(value, [](const wchar_t ch) {
			return IsAsciiAlphanumeric(ch) || ch == L'_' || ch == L'-';
		});
	};
	ViewItemMenuContribution parsed;
	for (std::size_t start = 0;;) {
		const auto split = when.find(L"&&", start);
		auto clause = TrimAsciiSpace(when.substr(start, split == std::wstring_view::npos ? split : split - start));
		if (clause.starts_with(L"viewItem")) {
			clause = TrimAsciiSpace(clause.substr(8));
			if (clause.starts_with(L"=~")) {
				auto pattern = TrimAsciiSpace(clause.substr(2));
				if (pattern.size() < 2 || pattern.front() != L'/' || pattern.back() != L'/') return std::nullopt;
				pattern = pattern.substr(1, pattern.size() - 2);
				if (!token(pattern) || std::ranges::find(parsed.Contains(), pattern) != parsed.Contains().end())
					return std::nullopt;
				parsed.AddContains(std::wstring(pattern));
			} else if (clause.starts_with(L"==")) {
				const auto value = TrimAsciiSpace(clause.substr(2));
				if (!token(value) || std::ranges::find(parsed.Equals(), value) != parsed.Equals().end()) return std::nullopt;
				parsed.AddEquals(std::wstring(value));
			} else return std::nullopt;
		} else {
			if (!clause.starts_with(L"view")) return std::nullopt;
			clause = TrimAsciiSpace(clause.substr(4));
			if (!clause.starts_with(L"==")) return std::nullopt;
			const auto view = TrimAsciiSpace(clause.substr(2));
			if (!ValidEffectIdentifier(view) || !parsed.Views().empty()) return std::nullopt;
			parsed.AddView(std::wstring(view));
		}
		if (split == std::wstring_view::npos) break;
		start = split + 2;
	}
	if (parsed.Contains().empty() && parsed.Equals().empty()) return std::nullopt;
	return parsed;
}

bool ParseRuntimeContribution(const JsoncValue::Object& manifest,
	const JsoncValue::Object& contributes, RuntimeContribution& target, bool compatible = true)
{
	const auto* schema = IntegerMember(manifest, L"schemaVersion");
	if (!schema || (*schema != 1 && *schema != 2)) return false;
	std::vector<std::wstring> events, capabilities;
	std::wstring runtimeAbi;
	if (!ParseStringArray(manifest, L"activationEvents", events)
		|| !ParseStringArray(manifest, L"capabilities", capabilities)) return false;
	const auto* runtime = ObjectMember(manifest, L"runtime");
	const auto runtimeMember = manifest.find(L"runtime");
	if (!runtime && runtimeMember != manifest.end()
		&& !std::holds_alternative<std::monostate>(runtimeMember->second.Value())) return false;
	if (runtime) {
		const auto* abi = StringMember(*runtime, L"abi");
		const auto* module = StringMember(*runtime, L"module");
		// Schema 1 has one frozen world. Which schema-2 world this build runs is
		// sakura_senp's decision, delivered as `compatible`; only its shape is checked here.
		constexpr std::wstring_view v1Abi = L"sakura:senp/extension@1.0.0";
		constexpr std::wstring_view prefix = L"sakura:senp/extension@";
		if (!abi || !module || *module != L"module/extension.wasm"
			|| (*schema == 1 && *abi != v1Abi)
			|| (*schema == 2 && (*abi == v1Abi || abi->size() > 64 || !abi->starts_with(prefix)
				|| abi->size() == prefix.size()))) return false;
		runtimeAbi = *abi;
	} else if (*schema == 2 || !events.empty() || !capabilities.empty()) return false;
	target = { static_cast<std::uint32_t>(*schema), std::move(runtimeAbi), std::move(events),
		std::move(capabilities), compatible };
	const auto* commands = ArrayMember(contributes, L"commands");
	// Older v1 package tools predate this default-empty member.
	if (!commands) return *schema == 1 && !contributes.contains(L"commands") && !contributes.contains(L"menus");
	if (commands->size() > 128 || (*schema == 1 && !commands->empty())) return false;
	for (const auto& entry : *commands) {
		const auto* object = std::get_if<JsoncValue::Object>(&entry.Value());
		const auto* icon = object ? StringMember(*object, L"icon") : nullptr;
		if (!object || object->size() != (icon ? 3u : 2u)) return false;
		const auto* command = StringMember(*object, L"command");
		const auto* title = StringMember(*object, L"title");
		if (!command || command->empty() || command->size() > 160 || !title || title->empty() || title->size() > 160
			|| (icon && !ValidThemeIcon(*icon) && !ValidPackageImagePath(*icon))
			|| std::ranges::any_of(target.Commands(), [&](const auto& prior) { return prior.Command() == *command; })) return false;
		target.AddCommand({ *command, *title, icon ? *icon : std::wstring{} });
	}
	const auto menusMember = contributes.find(L"menus");
	if (menusMember == contributes.end()) return true;
	const auto* menus = std::get_if<JsoncValue::Object>(&menusMember->second.Value());
	if (!menus || *schema != 2 || menus->empty()
		|| std::ranges::any_of(*menus, [](const auto& member) {
			return member.first != L"view/title" && member.first != L"view/item/context";
		})) return false;
	const auto* viewTitle = ArrayMember(*menus, L"view/title");
	const auto* viewItem = ArrayMember(*menus, L"view/item/context");
	if ((menus->contains(L"view/title") && (!viewTitle || viewTitle->empty() || viewTitle->size() > 64))
		|| (menus->contains(L"view/item/context") && (!viewItem || viewItem->empty() || viewItem->size() > 64)))
		return false;
	if (viewItem) {
		for (const auto& entry : *viewItem) {
			const auto* object = std::get_if<JsoncValue::Object>(&entry.Value());
			if (!object || object->size() != 3) return false;
			const auto* command = StringMember(*object, L"command");
			const auto* when = StringMember(*object, L"when");
			const auto* group = StringMember(*object, L"group");
			const auto declared = command ? std::ranges::find(target.Commands(), *command, &CommandContribution::Command)
				: target.Commands().end();
			if (declared == target.Commands().end() || declared->Icon().empty() || !when || !group || *group != L"inline")
				return false;
			auto item = ViewItemWhen(*when);
			if (!item) return false;
			// One command appears once per View; an item without a View clause covers all of them.
			if (std::ranges::any_of(target.ViewItemContext(), [&](const auto& prior) {
				return prior.Command() == *command
					&& (prior.Views().empty() || item->Views().empty() || prior.Views() == item->Views());
			})) return false;
			item->SetCommand(*command);
			target.AddViewItemContext(std::move(*item));
		}
	}
	if (!viewTitle) return true;
	for (const auto& entry : *viewTitle) {
		const auto* object = std::get_if<JsoncValue::Object>(&entry.Value());
		if (!object || object->size() != 3) return false;
		const auto* command = StringMember(*object, L"command");
		const auto* when = StringMember(*object, L"when");
		const auto* group = StringMember(*object, L"group");
		const auto declared = command ? std::ranges::find(target.Commands(), *command, &CommandContribution::Command)
			: target.Commands().end();
		// A title button draws a codicon only; a package image path is an inline row action's.
		if (declared == target.Commands().end() || !ValidThemeIcon(declared->Icon()) || !when || !group
			|| *group != L"navigation")
			return false;
		auto views = ViewTitleWhenViews(*when);
		if (!views) return false;
		if (std::ranges::any_of(target.ViewTitle(), [&](const auto& prior) {
			return prior.Command() == *command && std::ranges::any_of(*views, [&](const auto& view) {
				return std::ranges::find(prior.Views(), view) != prior.Views().end();
			});
		})) return false;
		target.AddViewTitle(ViewTitleMenuContribution(*command, std::move(*views)));
	}
	return true;
}

} // namespace

void detail::ReadPipeBounded(void* pipe, std::string& target, bool& overflow) noexcept
{
	std::array<char, 16384> buffer{};
	for (;;) {
		DWORD read = 0;
		if (!::ReadFile(static_cast<HANDLE>(pipe), buffer.data(),
			static_cast<DWORD>(buffer.size()), &read, nullptr) || read == 0) break;
		const auto room = kMaximumToolOutputBytes > target.size()
			? kMaximumToolOutputBytes - target.size() : 0;
		const auto copy = std::min<std::size_t>(room, read);
		if (copy < read) overflow = true;
		try {
			target.append(buffer.data(), copy);
		} catch (const std::bad_alloc&) {
			// Incomplete output must not be decoded. Continue draining so the
			// child cannot block indefinitely on its full pipe.
			overflow = true;
			while (::ReadFile(static_cast<HANDLE>(pipe), buffer.data(), static_cast<DWORD>(buffer.size()),
				&read, nullptr) && read != 0) {}
			break;
		}
	}
}

std::vector<std::wstring_view> EmbeddedBuiltInExtensionIds()
{
	std::vector<std::wstring_view> ids;
	ids.reserve(kBuiltInResources.size());
	std::ranges::transform(kBuiltInResources, std::back_inserter(ids), &BuiltInResource::Id);
	return ids;
}

bool StartupInstallsBuiltIn(std::wstring_view extensionId,
	bool explicitlyUninstalled, bool installedAsBuiltIn) noexcept
{
	if (explicitlyUninstalled) return false;
	const auto builtIn = std::ranges::find(kBuiltInResources, extensionId, &BuiltInResource::Id);
	return builtIn != kBuiltInResources.end()
		&& (builtIn->InstalledByDefault() || installedAsBuiltIn);
}

namespace {

constexpr std::wstring_view kInvalidRowCode = L"invalidRow";
// One line per profile state entry; the producer bounds those at MAX_ENTRIES
// in rust/senp/sakura_senp/src/lib.rs. More lines can only be a corrupt stream.
constexpr std::size_t kMaximumListingLines = 256;
constexpr std::size_t kInvalidFieldBound = 128;
constexpr std::size_t kInvalidMessageBound = 1024;

std::wstring BoundedInvalidText(const std::wstring* value, std::size_t bound)
{
	if (value == nullptr) return {};
	return value->substr(0, bound);
}

//! The descriptor for a `kind:"invalid"` line, or for a line the decoder could
//! not read: it carries no contributions, is not enabled, and owns no runtime.
ExtensionDescriptor InvalidDescriptor(std::wstring_view id, std::wstring_view trust,
	std::wstring_view code, std::wstring_view message, std::wstring_view stateName = {})
{
	return ExtensionDescriptor({
		.id = id,
		.displayName = id.empty() ? std::wstring_view(L"invalid package") : id,
		.description = message,
		.installed = true,
		.trust = trust,
		.invalidCode = code,
		.invalidMessage = message,
		.stateName = stateName,
	});
}

std::optional<ExtensionDescriptor> DecodeInstalledObject(const JsoncValue::Object& object)
{
	const auto manifestMember = object.find(L"manifest");
	const auto* manifest = manifestMember == object.end()
		? nullptr : std::get_if<JsoncValue::Object>(&manifestMember->second.Value());
	const auto* archive = StringMember(object, L"archiveSha256");
	const auto* enabled = BoolMember(object, L"enabled");
	const auto* signedPackage = BoolMember(object, L"signed");
	const auto* trust = StringMember(object, L"trust");
	const auto* extensionPath = StringMember(object, L"extensionPath");
	const auto* modulePath = StringMember(object, L"modulePath");
	const auto* compatible = BoolMember(object, L"compatible");
	const auto moduleSha256Member = object.find(L"moduleSha256");
	const auto* moduleSha256 = moduleSha256Member == object.end()
		? nullptr : std::get_if<std::wstring>(&moduleSha256Member->second.Value());
	if (manifest == nullptr || archive == nullptr || enabled == nullptr || compatible == nullptr
		|| signedPackage == nullptr || trust == nullptr || extensionPath == nullptr) {
		return std::nullopt;
	}
	const auto isLowerSha256 = [](std::wstring_view value) noexcept {
		return value.size() == 64 && std::ranges::all_of(value, [](wchar_t ch) {
			return (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f');
		});
	};
	if (modulePath != nullptr) {
		if (modulePath->empty() || moduleSha256 == nullptr || !isLowerSha256(*moduleSha256)) {
			return std::nullopt;
		}
	} else if (moduleSha256Member == object.end()
		|| !std::holds_alternative<std::monostate>(moduleSha256Member->second.Value())) {
		return std::nullopt;
	}
	const auto* id = StringMember(*manifest, L"id");
	const auto* displayName = StringMember(*manifest, L"displayName");
	const auto* version = StringMember(*manifest, L"version");
	const auto* publisher = StringMember(*manifest, L"publisher");
	const auto* description = StringMember(*manifest, L"description");
	const auto contributesMember = manifest->find(L"contributes");
	const auto* contributes = contributesMember == manifest->end() ? nullptr
		: std::get_if<JsoncValue::Object>(&contributesMember->second.Value());
	const auto decorationsMember = contributes == nullptr ? JsoncValue::Object::const_iterator{}
		: contributes->find(L"editorDecorations");
	const auto* decorations = contributes == nullptr || decorationsMember == contributes->end()
		? nullptr : std::get_if<JsoncValue::Array>(&decorationsMember->second.Value());
	std::vector<LanguageContribution> languages;
	std::vector<GrammarContribution> grammars;
	std::vector<ViewContainerContribution> viewContainers;
	std::vector<ViewContribution> views;
	RuntimeContribution runtime;
	if (id == nullptr || displayName == nullptr || version == nullptr
		|| publisher == nullptr || description == nullptr || archive->size() != 64
		|| decorations == nullptr || contributes == nullptr
		|| !ParseLanguageContributions(*contributes, languages)
		|| !ParseGrammarContributions(*contributes, grammars)
		|| !ParseWorkbenchViewContributions(*contributes, viewContainers, views)
		|| !ParseRuntimeContribution(*manifest, *contributes, runtime, *compatible)) return std::nullopt;
	return ExtensionDescriptor({
		.id = *id,
		.displayName = *displayName,
		.version = *version,
		.publisher = *publisher,
		.description = *description,
		.extensionPath = *extensionPath,
		.modulePath = modulePath == nullptr ? std::wstring{} : *modulePath,
		.moduleSha256 = moduleSha256 == nullptr ? std::wstring{} : *moduleSha256,
		.archiveSha256 = *archive,
		.installed = true,
		.builtIn = *trust == L"builtin",
		.enabled = *enabled,
		.signedPackage = *signedPackage,
		.contributesIndentDecorations = !decorations->empty(),
		.trust = *trust,
	}, std::move(languages), std::move(grammars), std::move(viewContainers), std::move(views), std::move(runtime));
}

ExtensionDescriptor DecodeInstalledLine(std::string_view line)
{
	const auto parsed = platform::serialization::CJsoncDocument::Parse(line);
	const auto* object = parsed.Succeeded()
		? std::get_if<JsoncValue::Object>(&parsed.Document()->Value()) : nullptr;
	if (object == nullptr) {
		return InvalidDescriptor({}, {}, kInvalidRowCode,
			L"listing line is not a JSON object");
	}
	const auto* kind = StringMember(*object, L"kind");
	if (kind != nullptr && *kind == L"invalid") {
		const auto code = BoundedInvalidText(StringMember(*object, L"code"), kInvalidFieldBound);
		return InvalidDescriptor(
			BoundedInvalidText(StringMember(*object, L"id"), kInvalidFieldBound),
			BoundedInvalidText(StringMember(*object, L"trust"), kInvalidFieldBound),
			code.empty() ? kInvalidRowCode : std::wstring_view(code),
			BoundedInvalidText(StringMember(*object, L"message"), kInvalidMessageBound),
			BoundedInvalidText(StringMember(*object, L"state"), kInvalidFieldBound));
	}
	// Rows must say what they are: a missing or unknown kind never decodes as
	// installed.
	if (kind == nullptr || *kind != L"installed") {
		return InvalidDescriptor({}, {}, kInvalidRowCode,
			L"listing row kind is missing or unknown");
	}
	auto decoded = DecodeInstalledObject(*object);
	if (!decoded) {
		return InvalidDescriptor({}, {}, kInvalidRowCode,
			L"listing row could not be decoded");
	}
	return std::move(*decoded);
}

} // namespace

std::optional<std::vector<ExtensionDescriptor>> DecodeInstalledExtensions(std::string_view output)
{
	// `list` emits JSON Lines: one complete object per package. Each line is
	// decoded on its own, so one bad row degrades to an invalid descriptor
	// instead of discarding the whole listing.
	std::vector<ExtensionDescriptor> result;
	for (std::size_t offset = 0; offset <= output.size();) {
		const auto newline = output.find('\n', offset);
		auto line = output.substr(offset, newline == std::string_view::npos
			? newline : newline - offset);
		offset = newline == std::string_view::npos ? output.size() + 1 : newline + 1;
		while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
			line.remove_suffix(1);
		}
		if (!line.empty()) {
			// A stream longer than the producer's own bound is not a listing to
			// truncate and trust: the whole reload fails and keeps its snapshot.
			if (result.size() >= kMaximumListingLines) return std::nullopt;
			result.push_back(DecodeInstalledLine(line));
		}
		if (newline == std::string_view::npos) break;
	}
	return result;
}

namespace {

std::optional<std::vector<std::wstring>> ParseUninstalled(std::string_view json)
{
	const auto parsed = platform::serialization::CJsoncDocument::Parse(json);
	if (!parsed.Succeeded()) return std::nullopt;
	const auto* array = std::get_if<JsoncValue::Array>(&parsed.Document()->Value());
	if (array == nullptr || array->size() > 256) return std::nullopt;
	std::vector<std::wstring> result;
	result.reserve(array->size());
	for (const auto& value : *array) {
		const auto* id = std::get_if<std::wstring>(&value.Value());
		if (id == nullptr || id->empty() || id->size() > 128
			|| std::ranges::find(result, *id) != result.end()) return std::nullopt;
		result.push_back(*id);
	}
	return result;
}

} // namespace

std::optional<ExtensionDescriptor> DecodeBuiltInExtension(std::string_view json)
{
	const auto parsed = platform::serialization::CJsoncDocument::Parse(json);
	if (!parsed.Succeeded()) return std::nullopt;
	const auto* object = std::get_if<JsoncValue::Object>(&parsed.Document()->Value());
	if (object == nullptr) return std::nullopt;
	const auto manifestMember = object->find(L"manifest");
	const auto* manifest = manifestMember == object->end()
		? nullptr : std::get_if<JsoncValue::Object>(&manifestMember->second.Value());
	const auto* archive = StringMember(*object, L"archiveSha256");
	const auto* signedPackage = BoolMember(*object, L"signed");
	if (manifest == nullptr || archive == nullptr || archive->size() != 64
		|| signedPackage == nullptr) return std::nullopt;
	const auto* id = StringMember(*manifest, L"id");
	const auto* displayName = StringMember(*manifest, L"displayName");
	const auto* version = StringMember(*manifest, L"version");
	const auto* publisher = StringMember(*manifest, L"publisher");
	const auto* description = StringMember(*manifest, L"description");
	const auto contributesMember = manifest->find(L"contributes");
	const auto* contributes = contributesMember == manifest->end() ? nullptr
		: std::get_if<JsoncValue::Object>(&contributesMember->second.Value());
	const auto decorationsMember = contributes == nullptr ? JsoncValue::Object::const_iterator{}
		: contributes->find(L"editorDecorations");
	const auto* decorations = contributes == nullptr || decorationsMember == contributes->end()
		? nullptr : std::get_if<JsoncValue::Array>(&decorationsMember->second.Value());
	std::vector<LanguageContribution> languages;
	std::vector<GrammarContribution> grammars;
	std::vector<ViewContainerContribution> viewContainers;
	std::vector<ViewContribution> views;
	RuntimeContribution runtime;
	if (id == nullptr || displayName == nullptr || version == nullptr
		|| publisher == nullptr || description == nullptr || decorations == nullptr
		|| contributes == nullptr || !ParseLanguageContributions(*contributes, languages)
		|| !ParseGrammarContributions(*contributes, grammars)
		|| !ParseWorkbenchViewContributions(*contributes, viewContainers, views)
		|| !ParseRuntimeContribution(*manifest, *contributes, runtime)) {
		return std::nullopt;
	}
	return ExtensionDescriptor({
		.id = *id,
		.displayName = *displayName,
		.version = *version,
		.publisher = *publisher,
		.description = *description,
		.archiveSha256 = *archive,
		.installed = false,
		.builtIn = true,
		.enabled = false,
		.signedPackage = *signedPackage,
		.contributesIndentDecorations = !decorations->empty(),
		.trust = L"builtin",
	}, std::move(languages), std::move(grammars), std::move(viewContainers), std::move(views), std::move(runtime));
}

namespace {

class StagedBuiltInPackage final {
public:
	StagedBuiltInPackage(TemporaryPackageFile file, std::wstring hash)
		: m_file(std::move(file)), m_hash(std::move(hash)) {}
	[[nodiscard]] const std::wstring& Path() const noexcept { return m_file.Name(); }
	[[nodiscard]] const std::wstring& Hash() const noexcept { return m_hash; }
private:
	TemporaryPackageFile m_file;
	std::wstring m_hash;
};

std::optional<StagedBuiltInPackage> StageBuiltInPackage(
	const BuiltInResource& builtIn, std::wstring_view installRoot, std::wstring& diagnostic,
	const detail::SenpServiceHooks& hooks)
{
	const auto package = EmbeddedResource(builtIn.PackageResource(), hooks);
	const auto hashBytes = EmbeddedResource(builtIn.HashResource(), hooks);
	if (!package || !hashBytes) {
		diagnostic = L"Built-in SENP resources are missing: " + std::wstring(builtIn.Id());
		return std::nullopt;
	}
	std::string hash(reinterpret_cast<const char*>(hashBytes->data()), hashBytes->size());
	while (!hash.empty() && (hash.back() == '\r' || hash.back() == '\n')) hash.pop_back();
	if (hash.size() != 64) {
		diagnostic = L"Built-in SENP hash resource is invalid: " + std::wstring(builtIn.Id());
		return std::nullopt;
	}
	TemporaryPackageFile staging(std::filesystem::path(installRoot) / L"staging"
		/ (std::wstring(builtIn.Id()) + L"." + std::to_wstring(::GetCurrentProcessId()) + L".senp"));
	if (!staging.Write(*package)) {
		diagnostic = L"Built-in SENP package could not be staged: " + std::wstring(builtIn.Id());
		return std::nullopt;
	}
	return StagedBuiltInPackage{ std::move(staging), Utf8ToWide(hash) };
}

std::wstring ProcessDiagnostic(const ProcessResult& result, std::wstring_view fallback)
{
	if (!result.Launched()) return L"sakura-senp-tool.exe is unavailable";
	if (result.TimedOut()) return L"SENP package operation timed out";
	const auto error = Utf8ToWide(result.Error());
	return error.empty() ? std::wstring(fallback) : error;
}

} // namespace

//! A single hand-off from a read (possibly asynchronous) to publication.
//! The status and payload of each tool run stay together until validation.
class CWin32SenpManagementService::InstalledListings final {
public:
	InstalledListings(detail::ToolResult installed, detail::ToolResult uninstalled) noexcept
		: m_installed(std::move(installed))
		, m_uninstalled(std::move(uninstalled))
	{
	}

	[[nodiscard]] const auto& Installed() const noexcept { return m_installed; }
	[[nodiscard]] const auto& Uninstalled() const noexcept { return m_uninstalled; }

private:
	detail::ToolResult m_installed;
	detail::ToolResult m_uninstalled;
};

//! Catalog, tombstones, startup retries and their published revision form
//! one transaction. Tool runs and injected callbacks always run outside it.
class CWin32SenpManagementService::PackageState final {
	friend class CWin32SenpManagementService;
	std::mutex mutex;
	ManagementSnapshot snapshot;
	std::vector<ExtensionDescriptor> builtInCatalog;
	std::vector<std::wstring> uninstalledBuiltIns;
	//! Built-in ids whose last Start could not install them. A later Start
	//! retries exactly these instead of answering AlreadyReady.
	std::vector<std::wstring> failedBuiltIns;

	bool Stopped() const noexcept { return snapshot.State() == EManagementState::Stopped; }
	ManagementOperationResult StoppedResult() const
	{
		return { EManagementOperationStatus::Stopped, snapshot };
	}
};

CWin32SenpManagementService::CWin32SenpManagementService(std::wstring profileRoot)
	: CWin32SenpManagementService(std::move(profileRoot), {})
{
}

CWin32SenpManagementService::CWin32SenpManagementService(std::wstring profileRoot,
	detail::SenpServiceHooks hooks)
	: m_profileRoot(std::move(profileRoot))
	, m_installRoot((std::filesystem::path(m_profileRoot) / L"senp").native())
	, m_packages(std::make_unique<PackageState>())
	, m_hooks(std::move(hooks))
{
}

CWin32SenpManagementService::~CWin32SenpManagementService()
{
	Stop();
}

ManagementOperationResult CWin32SenpManagementService::Terminal(
	EManagementOperationStatus status, std::wstring diagnostic)
{
	std::lock_guard lock(m_packages->mutex);
	if (m_packages->Stopped()) return m_packages->StoppedResult();
	if (!diagnostic.empty()) m_packages->snapshot.m_diagnostic = std::move(diagnostic);
	return { status, m_packages->snapshot };
}

bool CWin32SenpManagementService::IsStopped() const noexcept
{
	std::lock_guard lock(m_packages->mutex);
	return m_packages->Stopped();
}

ManagementOperationResult CWin32SenpManagementService::Start()
{
	std::vector<std::wstring> retry;
	{
		std::lock_guard lock(m_packages->mutex);
		if (m_packages->Stopped()) return m_packages->StoppedResult();
		if (m_packages->snapshot.m_state == EManagementState::Ready
			|| m_packages->snapshot.m_state == EManagementState::ReadyWithDiagnostics) {
			// A Start that previously lost built-in installs does not answer
			// AlreadyReady: exactly those ids are attempted again.
			if (m_packages->failedBuiltIns.empty()) return { EManagementOperationStatus::AlreadyReady, m_packages->snapshot };
			retry = m_packages->failedBuiltIns;
		}
	}
	// The installed listings do not depend on the catalog, only their adoption
	// does, so on the window startup path (#413) they are read beside the
	// catalog inspections. An injected runner keeps the one-call-at-a-time order.
	std::future<InstalledListings> listing;
	if (!m_hooks.runTool && !IsStopped()) {
		listing = std::async(std::launch::async, [this] { return ReadInstalledListings(true); });
	}
	if (retry.empty()) {
		const auto catalog = LoadBuiltInCatalog();
		// Leaving here joins the listing run: no tool process outlives Start.
		if (!catalog.Succeeded()) return catalog;
	}
	auto loaded = listing.valid() ? AdoptInstalledListings(listing.get()) : ReloadInstalled();
	if (!loaded.Succeeded()) return loaded;
	// A built-in tracks the product that bundles it, as VS Code's built-in
	// extensions do. An offered (not installed-by-default) built-in the user
	// installed is refreshed too, never installed on their behalf: a copy left
	// by an earlier build may target a runtime ABI this host cannot run (#299).
	std::vector<std::wstring> failed;
	for (const auto& builtIn : kBuiltInResources) {
		if (!retry.empty()
			&& std::ranges::find(retry, builtIn.Id()) == retry.end()) continue;
		bool current = false;
		bool explicitlyUninstalled = false;
		bool installedAsBuiltIn = false;
		{
			std::lock_guard lock(m_packages->mutex);
			if (m_packages->Stopped()) return m_packages->StoppedResult();
			const auto installed = std::ranges::find(m_packages->snapshot.m_extensions,
				builtIn.Id(), &ExtensionDescriptor::Id);
			const auto candidate = std::ranges::find(m_packages->builtInCatalog,
				builtIn.Id(), &ExtensionDescriptor::Id);
			installedAsBuiltIn = installed != m_packages->snapshot.m_extensions.end() && installed->Installed()
				&& installed->BuiltIn();
			// `current` requires the built-in trust class too: a same-id
			// developer/publisher copy of identical bytes is a different trust
			// class and startup must replace it with the embedded package.
			current = installed != m_packages->snapshot.m_extensions.end() && installed->Installed()
				&& installed->BuiltIn()
				&& candidate != m_packages->builtInCatalog.end()
				&& installed->ArchiveSha256() == candidate->ArchiveSha256();
			explicitlyUninstalled = std::ranges::find(m_packages->uninstalledBuiltIns,
				builtIn.Id()) != m_packages->uninstalledBuiltIns.end();
		}
		if (current) continue;
		if (!StartupInstallsBuiltIn(builtIn.Id(), explicitlyUninstalled, installedAsBuiltIn)) continue;
		// One failing built-in never stops the reconciliation: every package is
		// attempted once per Start and the failures are named in the diagnostic.
		loaded = InstallBuiltInPackage(builtIn.Id());
		if (!loaded.Succeeded()) failed.emplace_back(builtIn.Id());
	}
	if (!failed.empty()) {
		std::wstring diagnostic = L"Built-in SENP packages could not be installed:";
		for (const auto& id : failed) {
			diagnostic.push_back(L' ');
			diagnostic += id;
		}
		std::lock_guard lock(m_packages->mutex);
		if (m_packages->Stopped()) return m_packages->StoppedResult();
		m_packages->failedBuiltIns = std::move(failed);
		m_packages->snapshot.m_diagnostic = std::move(diagnostic);
		m_packages->snapshot.m_state = EManagementState::ReadyWithDiagnostics;
		++m_packages->snapshot.m_revision;
		return { EManagementOperationStatus::Succeeded, m_packages->snapshot };
	}
	{
		std::lock_guard lock(m_packages->mutex);
		if (m_packages->Stopped()) return m_packages->StoppedResult();
		m_packages->failedBuiltIns.clear();
	}
	return loaded;
}

std::string detail::EncodeBuiltInCatalogCache(std::string_view key, const std::vector<std::string>& lines)
{
	std::string text(key);
	text.push_back('\n');
	for (const auto& line : lines) {
		text += line;
		text.push_back('\n');
	}
	return text;
}

std::optional<std::vector<std::string>> detail::DecodeBuiltInCatalogCache(
	std::string_view text, std::string_view key, std::size_t count)
{
	// The first line is the key the entries were inspected under; a record
	// written for any other executable, tool or embedded package set is not read.
	if (key.empty() || key.find('\n') != std::string_view::npos
		|| text.size() <= key.size() || !text.starts_with(key) || text[key.size()] != '\n') return std::nullopt;
	text.remove_prefix(key.size() + 1);
	std::vector<std::string> lines;
	while (!text.empty()) {
		const auto end = text.find('\n');
		// Every entry is one complete, newline-terminated line: a cut file is no record.
		if (end == std::string_view::npos || end == 0 || lines.size() == count) return std::nullopt;
		lines.emplace_back(text.substr(0, end));
		text.remove_prefix(end + 1);
	}
	if (lines.size() != count) return std::nullopt;
	return lines;
}

std::string detail::EncodeInstalledListingsCache(
	std::string_view key, std::string_view installed, std::string_view uninstalled)
{
	std::string text(key);
	text.push_back('\n');
	for (const auto part : { installed, uninstalled }) {
		text += std::to_string(part.size());
		text.push_back('\n');
		text += part;
	}
	return text;
}

std::optional<std::pair<std::string, std::string>> detail::DecodeInstalledListingsCache(
	std::string_view text, std::string_view key)
{
	if (key.empty() || key.find('\n') != std::string_view::npos
		|| text.size() <= key.size() || !text.starts_with(key) || text[key.size()] != '\n') return std::nullopt;
	text.remove_prefix(key.size() + 1);
	std::array<std::string, 2> parts;
	for (auto& part : parts) {
		const auto end = text.find('\n');
		if (end == std::string_view::npos || end == 0 || end > 9) return std::nullopt;
		std::size_t size = 0;
		for (const char ch : text.substr(0, end)) {
			if (ch < '0' || ch > '9') return std::nullopt;
			size = size * 10 + static_cast<std::size_t>(ch - '0');
		}
		text.remove_prefix(end + 1);
		// The bytes a count promises must all be there: a cut file is no record.
		if (text.size() < size) return std::nullopt;
		part.assign(text.substr(0, size));
		text.remove_prefix(size);
	}
	if (!text.empty()) return std::nullopt;
	return std::pair{ std::move(parts[0]), std::move(parts[1]) };
}

std::string detail::InstalledStoreStamp(std::wstring_view installRoot)
{
	// A partial stamp must never authorize reuse. Allocation or conversion
	// failure invalidates the cache key just like an unreadable entry.
	return platform::foundation::CallbackBoundary::Invoke([&]() -> std::string {
		constexpr std::size_t kMaximumEntries = 20000;
		std::vector<std::string> entries;
		for (const wchar_t* name : { L"profiles", L"uninstalled", L"content" }) {
			const auto directory = std::filesystem::path(installRoot) / name;
			std::error_code error;
			const auto status = std::filesystem::symlink_status(directory, error);
			if (status.type() == std::filesystem::file_type::not_found) continue;
			if (error || status.type() != std::filesystem::file_type::directory) return {};
			std::filesystem::recursive_directory_iterator walk(directory, error);
			for (; !error && walk != std::filesystem::recursive_directory_iterator(); walk.increment(error)) {
				const auto type = walk->symlink_status(error).type();
				if (error) return {};
				const bool file = type == std::filesystem::file_type::regular;
				// A link, junction or device is the tool's to refuse, never to cache.
				if (!file && type != std::filesystem::file_type::directory) return {};
				const auto entry = walk->path().lexically_relative(installRoot).generic_u8string();
				std::string line(reinterpret_cast<const char*>(entry.data()), entry.size());
				if (line.find_first_of("\n|") != std::string::npos || entries.size() == kMaximumEntries) return {};
				if (file) {
					const auto size = walk->file_size(error);
					if (error) return {};
					const auto written = walk->last_write_time(error);
					if (error) return {};
					line += ":" + std::to_string(size) + "." + std::to_string(written.time_since_epoch().count());
				} else {
					line += "/";
				}
				entries.push_back(std::move(line));
			}
			if (error) return {};
		}
		std::ranges::sort(entries);
		std::string stamp = "store";
		for (const auto& entry : entries) {
			stamp.push_back('|');
			stamp += entry;
		}
		return stamp;
	}, []() noexcept { return std::string{}; });
}

namespace {

constexpr std::size_t kMaximumCatalogCacheBytes = 4U * 1024U * 1024U;

std::string FileIdentity(const std::filesystem::path& path)
{
	std::error_code error;
	const auto size = std::filesystem::file_size(path, error);
	if (error) return {};
	const auto written = std::filesystem::last_write_time(path, error);
	if (error) return {};
	return std::to_string(size) + "." + std::to_string(written.time_since_epoch().count());
}

std::string EmbeddedHash(const BuiltInResource& builtIn, const detail::SenpServiceHooks& hooks)
{
	const auto bytes = EmbeddedResource(builtIn.HashResource(), hooks);
	if (!bytes) return {};
	std::string hash(reinterpret_cast<const char*>(bytes->data()), bytes->size());
	while (!hash.empty() && (hash.back() == '\r' || hash.back() == '\n')) hash.pop_back();
	const bool hex = std::ranges::all_of(hash, [](char ch) {
		return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
	});
	return hash.size() == 64 && hex ? hash : std::string{};
}

std::filesystem::path SelfExecutable()
{
	std::array<wchar_t, 32768> path{};
	const DWORD length = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
	if (length == 0 || length >= path.size()) return {};
	return std::filesystem::path(std::wstring(path.data(), length));
}

//! Names everything a listing of `installRoot` depends on: the tool that
//! produces it, the root its paths are reported under, and every file it
//! reads. Empty when any part cannot be read, which disables the cache.
std::string InstalledListingsCacheKey(const std::wstring& installRoot)
{
	const auto executable = SelfExecutable();
	if (executable.empty()) return {};
	const auto tool = FileIdentity(executable.parent_path() / L"sakura-senp-tool.exe");
	const auto stamp = detail::InstalledStoreStamp(installRoot);
	const auto where = std::filesystem::path(installRoot).generic_u8string();
	const std::string root(reinterpret_cast<const char*>(where.data()), where.size());
	if (tool.empty() || stamp.empty() || root.find('\n') != std::string::npos) return {};
	return "sakura-senp-installed-listings/1|tool=" + tool + "|root=" + root + "|" + stamp;
}

bool Completed(const detail::ToolResult& result) noexcept
{
	return result.Launched() && !result.TimedOut() && result.ExitCode() == 0 && !result.OutputTruncated();
}

//! Names everything an `inspect-builtin` result depends on: this executable,
//! the tool that produces the result, and each embedded archive. Empty when
//! any part cannot be read, which disables the cache for this start.
std::string BuiltInCatalogCacheKey(const detail::SenpServiceHooks& hooks)
{
	const auto executable = SelfExecutable();
	if (executable.empty()) return {};
	const auto self = FileIdentity(executable);
	const auto tool = FileIdentity(executable.parent_path() / L"sakura-senp-tool.exe");
	if (self.empty() || tool.empty()) return {};
	std::string key = "sakura-senp-builtin-catalog/1|exe=" + self + "|tool=" + tool;
	for (const auto& builtIn : kBuiltInResources) {
		const auto hash = EmbeddedHash(builtIn, hooks);
		if (hash.empty()) return {};
		key.push_back('|');
		std::ranges::transform(builtIn.Id(), std::back_inserter(key),
			[](wchar_t ch) { return static_cast<char>(ch); });
		key.push_back('=');
		key += hash;
	}
	return key;
}

std::optional<std::string> ReadBoundedFile(const std::filesystem::path& path)
{
	std::ifstream input(path, std::ios::binary);
	if (!input) return std::nullopt;
	std::string text;
	constexpr std::size_t kChunkBytes = 64U * 1024U;
	while (input && text.size() <= kMaximumCatalogCacheBytes) {
		const std::size_t offset = text.size();
		text.resize(offset + kChunkBytes);
		input.read(text.data() + offset, static_cast<std::streamsize>(kChunkBytes));
		text.resize(offset + static_cast<std::size_t>(input.gcount()));
	}
	if (input.bad() || text.size() > kMaximumCatalogCacheBytes) return std::nullopt;
	return text;
}

//! The cached catalog, or nothing when the record is absent, cut, written
//! under another key, or does not describe exactly the embedded archives.
std::optional<std::vector<ExtensionDescriptor>> ReadCachedBuiltInCatalog(
	const std::filesystem::path& path, const std::string& key)
{
	const auto text = ReadBoundedFile(path);
	if (!text) return std::nullopt;
	const auto lines = detail::DecodeBuiltInCatalogCache(*text, key, kBuiltInResources.size());
	if (!lines) return std::nullopt;
	std::vector<ExtensionDescriptor> catalog;
	catalog.reserve(kBuiltInResources.size());
	for (std::size_t index = 0; index < kBuiltInResources.size(); ++index) {
		const auto& builtIn = kBuiltInResources[index];
		auto extension = DecodeBuiltInExtension((*lines)[index]);
		// The archive digest is checked against the embedded one again here, so
		// an entry can only stand for the package this executable carries.
		if (!extension || extension->Id() != builtIn.Id()
			|| extension->ArchiveSha256() != Utf8ToWide(EmbeddedHash(builtIn, {}))) return std::nullopt;
		catalog.push_back(std::move(*extension));
	}
	return catalog;
}

//! Publishes the record with a rename so a concurrent window never reads a
//! half-written one. A failed write only costs the next start its inspections.
void WriteBuiltInCatalogCache(const std::filesystem::path& path, const std::string& text) noexcept
{
	// Publication is optional. A failed attempt leaves the current cache and
	// the in-memory catalog intact and the temporary file is retired locally.
	auto prepared = platform::foundation::CallbackBoundary::Invoke([&]() -> std::optional<TemporaryPackageFile> {
		auto temporary = path;
		temporary += L"." + std::to_wstring(::GetCurrentProcessId()) + L".tmp";
		TemporaryPackageFile record(std::move(temporary));
		if (!record.Write(std::as_bytes(std::span(text)))) return std::nullopt;
		return record;
	}, []() noexcept { return std::optional<TemporaryPackageFile>{}; });
	if (prepared) prepared->Publish(path);
}

} // namespace

ManagementOperationResult CWin32SenpManagementService::LoadBuiltInCatalog()
{
	// Every editor window pays for this on its startup path (#413), and an
	// inspection result depends only on this executable, the tool and the
	// embedded archives. The results are therefore kept beside the install
	// root under a key naming all three and reused until any of them changes.
	// An injected runner or resource source always inspects.
	const auto cachePath = std::filesystem::path(m_installRoot) / L"builtin-catalog.cache";
	const auto cacheKey = m_hooks.runTool || m_hooks.embeddedResource
		? std::string{} : BuiltInCatalogCacheKey(m_hooks);
	if (!cacheKey.empty()) {
		if (auto cached = ReadCachedBuiltInCatalog(cachePath, cacheKey)) {
			std::lock_guard lock(m_packages->mutex);
			if (m_packages->Stopped()) return m_packages->StoppedResult();
			m_packages->builtInCatalog = std::move(*cached);
			return { EManagementOperationStatus::Succeeded, m_packages->snapshot };
		}
	}

	// The inspections are independent read-only tool runs, so they are launched
	// together and joined; the results are then judged in table order, which
	// keeps the catalog all-or-nothing and the first-failure diagnostic stable.
	// Staging failures have no process result. Keeping the alternatives
	// disjoint makes a failed stage impossible to classify as a tool exit.
	using Inspection = std::variant<std::wstring, ProcessResult>;
	const auto inspect = [this](const BuiltInResource& builtIn) -> Inspection {
		std::wstring diagnostic;
		const auto staged = StageBuiltInPackage(builtIn, m_installRoot, diagnostic, m_hooks);
		if (!staged) return diagnostic;
		return RunTool({ L"inspect-builtin", staged->Path(), staged->Hash() }, m_hooks);
	};
	std::vector<Inspection> inspections;
	inspections.reserve(kBuiltInResources.size());
	// An injected runner or resource source stands in for the process boundary
	// and is not required to be thread-safe, so it is driven one call at a time.
	if (m_hooks.runTool || m_hooks.embeddedResource) {
		for (const auto& builtIn : kBuiltInResources) {
			inspections.push_back(inspect(builtIn));
			// Sequential runs stop at the first failure, as the judge below does.
			const auto* result = std::get_if<ProcessResult>(&inspections.back());
			if (!result || !Completed(*result)) break;
		}
	} else {
		std::vector<std::future<Inspection>> running;
		running.reserve(kBuiltInResources.size());
		for (const auto& builtIn : kBuiltInResources) {
			running.push_back(std::async(std::launch::async, inspect, std::cref(builtIn)));
		}
		// Join every run before judging any: no tool process outlives this call.
		for (auto& run : running) run.wait();
		for (auto& run : running) inspections.push_back(run.get());
	}

	std::vector<ExtensionDescriptor> catalog;
	catalog.reserve(kBuiltInResources.size());
	for (std::size_t index = 0; index < kBuiltInResources.size(); ++index) {
		const auto& builtIn = kBuiltInResources[index];
		auto& inspection = inspections[index];
		if (auto* diagnostic = std::get_if<std::wstring>(&inspection)) {
			std::lock_guard lock(m_packages->mutex);
			if (m_packages->Stopped()) return m_packages->StoppedResult();
			m_packages->snapshot.m_state = EManagementState::Failed;
			++m_packages->snapshot.m_revision;
			m_packages->snapshot.m_diagnostic = std::move(*diagnostic);
			return { EManagementOperationStatus::Unavailable, m_packages->snapshot };
		}
		const auto& inspected = std::get<ProcessResult>(inspection);
		if (!inspected.Launched() || inspected.TimedOut() || inspected.ExitCode() != 0
			|| inspected.OutputTruncated()) {
			std::lock_guard lock(m_packages->mutex);
			if (m_packages->Stopped()) return m_packages->StoppedResult();
			m_packages->snapshot.m_state = EManagementState::Failed;
			++m_packages->snapshot.m_revision;
			m_packages->snapshot.m_diagnostic = ProcessDiagnostic(inspected, L"Built-in SENP package was rejected");
			return { EManagementOperationStatus::Failed, m_packages->snapshot };
		}
		auto extension = DecodeBuiltInExtension(inspected.Output());
		if (!extension || extension->Id() != builtIn.Id()) {
			std::lock_guard lock(m_packages->mutex);
			if (m_packages->Stopped()) return m_packages->StoppedResult();
			m_packages->snapshot.m_state = EManagementState::Failed;
			++m_packages->snapshot.m_revision;
			m_packages->snapshot.m_diagnostic = L"Built-in SENP package metadata is invalid";
			return { EManagementOperationStatus::Failed, m_packages->snapshot };
		}
		catalog.push_back(std::move(*extension));
	}
	if (!cacheKey.empty()) {
		std::vector<std::string> lines;
		lines.reserve(inspections.size());
		bool singleLines = true;
		for (const auto& inspection : inspections) {
			auto line = std::get<ProcessResult>(inspection).Output();
			while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
			singleLines = singleLines && !line.empty() && line.find('\n') == std::string::npos;
			lines.push_back(std::move(line));
		}
		if (singleLines) {
			WriteBuiltInCatalogCache(cachePath, detail::EncodeBuiltInCatalogCache(cacheKey, lines));
		}
	}
	std::lock_guard lock(m_packages->mutex);
	if (m_packages->Stopped()) return m_packages->StoppedResult();
	m_packages->builtInCatalog = std::move(catalog);
	return { EManagementOperationStatus::Succeeded, m_packages->snapshot };
}

CWin32SenpManagementService::InstalledListings CWin32SenpManagementService::ReadInstalledListings(bool allowCached) const
{
	// An injected runner is serial. Do not invoke a second tool after a failed listing.
	if (m_hooks.runTool) {
		auto installed = RunTool({ L"list", m_installRoot }, m_hooks);
		if (!Completed(installed)) return { std::move(installed), {} };
		return { std::move(installed), RunTool({ L"list-uninstalled", m_installRoot }, m_hooks) };
	}
	// Every editor window pays for the two runs on its startup path (#413), and
	// their output depends only on the tool and on the files of the store. A
	// start therefore reuses the output recorded under a key naming the tool and
	// the path, size and write time of every one of those files; any change to
	// the store, by this product or by hand, is another key and runs the tool.
	// A reload always runs it and refreshes the record.
	const auto cachePath = std::filesystem::path(m_installRoot) / L"installed-listings.cache";
	const auto cacheKey = m_hooks.embeddedResource ? std::string{} : InstalledListingsCacheKey(m_installRoot);
	if (allowCached && !cacheKey.empty()) {
		if (const auto text = ReadBoundedFile(cachePath)) {
			if (auto cached = detail::DecodeInstalledListingsCache(*text, cacheKey)) {
				return { detail::ToolResult{ 0, std::move(cached->first) },
					detail::ToolResult{ 0, std::move(cached->second) } };
			}
		}
	}
	auto uninstalled = std::async(std::launch::async, [this] {
		return RunTool({ L"list-uninstalled", m_installRoot }, m_hooks);
	});
	InstalledListings listings{ RunTool({ L"list", m_installRoot }, m_hooks), uninstalled.get() };
	// Recorded only when the store did not change under the two runs.
	if (!cacheKey.empty() && Completed(listings.Installed()) && Completed(listings.Uninstalled())
		&& InstalledListingsCacheKey(m_installRoot) == cacheKey) {
		WriteBuiltInCatalogCache(cachePath, detail::EncodeInstalledListingsCache(
			cacheKey, listings.Installed().Output(), listings.Uninstalled().Output()));
	}
	return listings;
}

ManagementOperationResult CWin32SenpManagementService::ReloadInstalled()
{
	if (IsStopped()) return Terminal(EManagementOperationStatus::Stopped);
	return AdoptInstalledListings(ReadInstalledListings(false));
}

ManagementOperationResult CWin32SenpManagementService::AdoptInstalledListings(
	const InstalledListings& listings)
{
	if (IsStopped()) return Terminal(EManagementOperationStatus::Stopped);
	const auto failedListing = [&](const ProcessResult& result, std::wstring fallback) {
		std::lock_guard lock(m_packages->mutex);
		if (m_packages->Stopped()) return m_packages->StoppedResult();
		m_packages->snapshot.m_state = m_packages->snapshot.m_extensions.empty()
			? EManagementState::Failed : EManagementState::ReadyWithDiagnostics;
		++m_packages->snapshot.m_revision;
		m_packages->snapshot.m_diagnostic = ProcessDiagnostic(result, std::move(fallback));
		return ManagementOperationResult{ EManagementOperationStatus::Failed, m_packages->snapshot };
	};
	const auto& listed = listings.Installed();
	// A truncated stream is a typed failure, never a partial listing to parse.
	if (!listed.Launched() || listed.TimedOut() || listed.ExitCode() != 0) {
		return failedListing(listed, L"Installed SENP extensions could not be read");
	}
	if (listed.OutputTruncated()) {
		return failedListing(listed,
			L"Installed SENP extension listing exceeded the 4 MiB output budget");
	}
	const auto& listedUninstalled = listings.Uninstalled();
	if (!listedUninstalled.Launched() || listedUninstalled.TimedOut()
		|| listedUninstalled.ExitCode() != 0) {
		return failedListing(listedUninstalled,
			L"Uninstalled SENP extension preferences could not be read");
	}
	if (listedUninstalled.OutputTruncated()) {
		return failedListing(listedUninstalled,
			L"Uninstalled SENP extension preferences exceeded the 4 MiB output budget");
	}
	auto parsed = DecodeInstalledExtensions(listed.Output());
	auto parsedUninstalled = ParseUninstalled(listedUninstalled.Output());
	if (!parsed || !parsedUninstalled) {
		std::lock_guard lock(m_packages->mutex);
		if (m_packages->Stopped()) return m_packages->StoppedResult();
		m_packages->snapshot.m_state = m_packages->snapshot.m_extensions.empty()
			? EManagementState::Failed : EManagementState::ReadyWithDiagnostics;
		++m_packages->snapshot.m_revision;
		m_packages->snapshot.m_diagnostic = L"SENP package-state output is invalid";
		return { EManagementOperationStatus::Failed, m_packages->snapshot };
	}
	std::lock_guard lock(m_packages->mutex);
	if (m_packages->Stopped()) return m_packages->StoppedResult();
	auto extensions = std::move(*parsed);
	for (const auto& candidate : m_packages->builtInCatalog) {
		const auto installed = std::ranges::find(extensions, candidate.Id(), &ExtensionDescriptor::Id);
		if (installed == extensions.end()) extensions.push_back(candidate);
	}
	std::ranges::sort(extensions, {}, &ExtensionDescriptor::DisplayName);
	m_packages->uninstalledBuiltIns = std::move(*parsedUninstalled);
	m_packages->snapshot.m_extensions = std::move(extensions);
	m_packages->snapshot.m_diagnostic.clear();
	m_packages->snapshot.m_state = EManagementState::Ready;
	++m_packages->snapshot.m_revision;
	return { EManagementOperationStatus::Succeeded, m_packages->snapshot };
}

ManagementOperationResult CWin32SenpManagementService::InstallDeveloperPackage(
	std::wstring_view packagePath, bool enable)
{
	if (packagePath.empty() || packagePath.size() >= 32768 || IsStopped()) {
		return Terminal(IsStopped() ? EManagementOperationStatus::Stopped
			: EManagementOperationStatus::InvalidRequest);
	}
	const std::filesystem::path package(packagePath);
	if (package.extension() != L".senp" || !std::filesystem::is_regular_file(package)) {
		return Terminal(EManagementOperationStatus::InvalidRequest, L"Select a regular .senp package");
	}
	const auto installed = RunTool({ L"install-dev", package.native(), m_installRoot }, m_hooks);
	if (!installed.Launched() || installed.TimedOut() || installed.ExitCode() != 0
		|| installed.OutputTruncated()) {
		return Terminal(EManagementOperationStatus::Failed,
			ProcessDiagnostic(installed, L"Developer SENP package was rejected"));
	}
	if (enable) {
		const auto parsed = platform::serialization::CJsoncDocument::Parse(installed.Output());
		const auto* root = parsed.Succeeded()
			? std::get_if<JsoncValue::Object>(&parsed.Document()->Value()) : nullptr;
		const auto manifestMember = root == nullptr ? JsoncValue::Object::const_iterator{}
			: root->find(L"manifest");
		const auto* manifest = root == nullptr || manifestMember == root->end()
			? nullptr : std::get_if<JsoncValue::Object>(&manifestMember->second.Value());
		const auto* id = manifest == nullptr ? nullptr : StringMember(*manifest, L"id");
		if (id == nullptr) return Terminal(EManagementOperationStatus::Failed, L"SENP install result is invalid");
		const auto enabled = RunTool({ L"set-enabled", m_installRoot, *id, L"true" }, m_hooks);
		if (!enabled.Launched() || enabled.TimedOut() || enabled.ExitCode() != 0) {
			return Terminal(EManagementOperationStatus::Failed,
				ProcessDiagnostic(enabled, L"Developer SENP extension could not be enabled"));
		}
	}
	return ReloadInstalled();
}

ManagementOperationResult CWin32SenpManagementService::InstallBuiltInPackage(
	std::wstring_view extensionId)
{
	if (extensionId.empty() || IsStopped()) {
		return Terminal(IsStopped() ? EManagementOperationStatus::Stopped
			: EManagementOperationStatus::InvalidRequest);
	}
	const auto builtIn = std::ranges::find(kBuiltInResources, extensionId, &BuiltInResource::Id);
	if (builtIn == kBuiltInResources.end()) {
		return Terminal(EManagementOperationStatus::InvalidRequest,
			L"The built-in SENP extension is unavailable");
	}
	{
		std::lock_guard lock(m_packages->mutex);
		if (m_packages->Stopped()) return m_packages->StoppedResult();
		const auto installed = std::ranges::find(m_packages->snapshot.m_extensions,
			extensionId, &ExtensionDescriptor::Id);
		const auto candidate = std::ranges::find(m_packages->builtInCatalog,
			extensionId, &ExtensionDescriptor::Id);
		// Same trust class too: a developer/publisher copy of identical bytes
		// is not "already installed": it must be replaced with built-in trust.
		if (installed != m_packages->snapshot.m_extensions.end() && installed->Installed()
			&& installed->BuiltIn()
			&& candidate != m_packages->builtInCatalog.end()
			&& installed->ArchiveSha256() == candidate->ArchiveSha256()) {
			return { EManagementOperationStatus::AlreadyReady, m_packages->snapshot };
		}
	}
	std::wstring diagnostic;
	auto staged = StageBuiltInPackage(*builtIn, m_installRoot, diagnostic, m_hooks);
	if (!staged) return Terminal(EManagementOperationStatus::Failed, std::move(diagnostic));
	const auto installed = RunTool({
		L"install-builtin", staged->Path(), m_installRoot, staged->Hash(),
	}, m_hooks);
	staged.reset();
	if (!installed.Launched() || installed.TimedOut() || installed.ExitCode() != 0 || installed.OutputTruncated()) {
		return Terminal(EManagementOperationStatus::Failed,
			ProcessDiagnostic(installed, L"Built-in SENP package was rejected"));
	}
	return ReloadInstalled();
}

ManagementOperationResult CWin32SenpManagementService::UninstallBuiltInPackage(
	std::wstring_view extensionId)
{
	if (extensionId.empty() || IsStopped()) {
		return Terminal(IsStopped() ? EManagementOperationStatus::Stopped
			: EManagementOperationStatus::InvalidRequest);
	}
	const auto builtIn = std::ranges::find(kBuiltInResources, extensionId, &BuiltInResource::Id);
	if (builtIn == kBuiltInResources.end()) {
		return Terminal(EManagementOperationStatus::InvalidRequest,
			L"The built-in SENP extension is unavailable");
	}
	std::wstring archiveSha256;
	{
		std::lock_guard lock(m_packages->mutex);
		if (m_packages->Stopped()) return m_packages->StoppedResult();
		const auto installed = std::ranges::find(m_packages->snapshot.m_extensions,
			extensionId, &ExtensionDescriptor::Id);
		const auto candidate = std::ranges::find(m_packages->builtInCatalog,
			extensionId, &ExtensionDescriptor::Id);
		if (installed == m_packages->snapshot.m_extensions.end() || !installed->Installed()) {
			if (std::ranges::find(m_packages->uninstalledBuiltIns, extensionId)
				!= m_packages->uninstalledBuiltIns.end()) {
				return { EManagementOperationStatus::AlreadyReady, m_packages->snapshot };
			}
			return { EManagementOperationStatus::InvalidRequest, m_packages->snapshot };
		}
		if (!installed->BuiltIn() || installed->Trust() != L"builtin"
			|| candidate == m_packages->builtInCatalog.end()
			|| installed->ArchiveSha256() != candidate->ArchiveSha256()) {
			return { EManagementOperationStatus::InvalidRequest, m_packages->snapshot };
		}
		archiveSha256 = installed->ArchiveSha256();
	}
	const auto uninstalled = RunTool({
		L"uninstall-builtin", m_installRoot, std::wstring(extensionId), archiveSha256,
	}, m_hooks);
	if (!uninstalled.Launched() || uninstalled.TimedOut() || uninstalled.ExitCode() != 0) {
		return Terminal(EManagementOperationStatus::Failed,
			ProcessDiagnostic(uninstalled, L"Built-in SENP extension could not be uninstalled"));
	}
	return ReloadInstalled();
}

ManagementOperationResult CWin32SenpManagementService::SetExtensionEnabled(
	std::wstring_view extensionId, bool enabled)
{
	if (extensionId.empty() || extensionId.size() > 128 || IsStopped()) {
		return Terminal(IsStopped() ? EManagementOperationStatus::Stopped
			: EManagementOperationStatus::InvalidRequest);
	}
	{
		std::lock_guard lock(m_packages->mutex);
		if (m_packages->Stopped()) return m_packages->StoppedResult();
		const auto installed = std::ranges::find(m_packages->snapshot.m_extensions,
			extensionId, &ExtensionDescriptor::Id);
		if (installed == m_packages->snapshot.m_extensions.end() || !installed->Installed()
			|| installed->BuiltIn() || !installed->InvalidCode().empty()) {
			return { EManagementOperationStatus::InvalidRequest, m_packages->snapshot };
		}
	}
	const auto result = RunTool({
		L"set-enabled", m_installRoot, std::wstring(extensionId), enabled ? L"true" : L"false",
	}, m_hooks);
	if (!result.Launched() || result.TimedOut() || result.ExitCode() != 0) {
		return Terminal(EManagementOperationStatus::Failed,
			ProcessDiagnostic(result, L"SENP extension could not change enable state"));
	}
	return ReloadInstalled();
}

ManagementOperationResult CWin32SenpManagementService::UninstallPackage(
	std::wstring_view stateName)
{
	if (stateName.empty() || stateName.size() > 256 || IsStopped()) {
		return Terminal(IsStopped() ? EManagementOperationStatus::Stopped
			: EManagementOperationStatus::InvalidRequest);
	}
	const auto uninstalled = RunTool({
		L"uninstall", m_installRoot, std::wstring(stateName),
	}, m_hooks);
	if (!uninstalled.Launched() || uninstalled.TimedOut() || uninstalled.ExitCode() != 0) {
		return Terminal(EManagementOperationStatus::Failed,
			ProcessDiagnostic(uninstalled, L"SENP extension could not be uninstalled"));
	}
	return ReloadInstalled();
}

ManagementOperationResult CWin32SenpManagementService::Refresh()
{
	return ReloadInstalled();
}

void CWin32SenpManagementService::Stop() noexcept
{
	std::lock_guard lock(m_packages->mutex);
	if (m_packages->Stopped()) return;
	m_packages->snapshot.m_state = EManagementState::Stopped;
	++m_packages->snapshot.m_revision;
}

ManagementSnapshot CWin32SenpManagementService::Snapshot() const
{
	std::lock_guard lock(m_packages->mutex);
	return m_packages->snapshot;
}

std::uint64_t CWin32SenpManagementService::Revision() const
{
	std::lock_guard lock(m_packages->mutex);
	return m_packages->snapshot.m_revision;
}

} // namespace senp
