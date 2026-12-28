/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "debug/runtime/LocalDebugLaunch.h"

#include "util/string_ex.h"

#include <algorithm>
#include <filesystem>
#include <variant>

namespace debug::runtime {
namespace {

using Value = platform::serialization::JsoncValue;
constexpr std::size_t kMaximumArgumentLength = 32'767;

template<class T>
const T* Field(const Value::Object& object, const wchar_t* key)
{
	const auto entry = object.find(key);
	return entry == object.end() ? nullptr : std::get_if<T>(&entry->second.Value());
}

bool SupportedField(std::wstring_view name)
{
	return name == L"program" || name == L"cwd" || name == L"args" || name == L"console"
		|| name == L"stopOnEntry" || name == L"justMyCode" || name == L"redirectOutput"
		|| name == L"name" || name == L"type" || name == L"request" || name == L"presentation"
		|| name == L"linux" || name == L"osx" || name == L"windows";
}

std::optional<std::wstring> Expand(std::wstring_view text, const std::wstring& folder, const std::wstring& file)
{
	std::wstring result;
	constexpr std::wstring_view root = L"${workspaceFolder}";
	constexpr std::wstring_view current = L"${file}";
	while (!text.empty()) {
		const auto offset = text.find(L"${");
		result.append(text.substr(0, offset));
		if (offset == std::wstring_view::npos) break;
		text.remove_prefix(offset);
		if (text.starts_with(root) && IsLocalSourcePath(folder)) {
			result += folder;
			text.remove_prefix(root.size());
		}
		else if (text.starts_with(current) && IsLocalSourcePath(file)) {
			result += file;
			text.remove_prefix(current.size());
		}
		else return std::nullopt;
		if (result.size() > kMaximumArgumentLength) return std::nullopt;
	}
	if (result.size() > kMaximumArgumentLength || result.find(L'\0') != std::wstring::npos) return std::nullopt;
	return result;
}

std::optional<std::wstring> Source(const std::wstring* text, const std::wstring& folder,
	const std::wstring& file)
{
	if (!text || text->empty()) return std::nullopt;
	auto expanded = Expand(*text, folder, file);
	if (!expanded) return std::nullopt;
	std::filesystem::path path(*expanded);
	if (!path.has_root_name() && !path.has_root_directory() && IsLocalSourcePath(folder)) {
		path = std::filesystem::path(folder) / path;
	}
	if (!IsLocalSourcePath(path.native())) return std::nullopt;
	return path.lexically_normal().native();
}

} // namespace

bool IsLocalSourcePath(std::wstring_view path) noexcept
{
	return path.size() >= 3 && path.size() <= kMaximumArgumentLength
		&& ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'))
		&& path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')
		&& path.find_first_of(L":*?\"<>|", 2) == std::wstring_view::npos
		&& path.find(L'\0') == std::wstring_view::npos;
}

std::string QuoteDapString(std::wstring_view value)
{
	constexpr char digits[] = "0123456789abcdef";
	std::string quoted = "\"";
	for (const auto ch : wcstou8s(value)) {
		const auto byte = static_cast<unsigned char>(ch);
		if (byte < 0x20) {
			quoted += "\\u00";
			quoted += digits[byte >> 4];
			quoted += digits[byte & 0x0f];
		}
		else {
			if (ch == '"' || ch == '\\') quoted += '\\';
			quoted += ch;
		}
	}
	quoted += '"';
	return quoted;
}

std::optional<LocalDebugLaunch> ResolveLocalDebugLaunch(const launch::LaunchConfiguration& input,
	const std::wstring& folder, const std::wstring& file, std::wstring& error)
{
	error.clear();
	if (input.Request() != L"launch" || (input.Type() != L"debugpy" && input.Type() != L"python")) {
		error = L"Choose a local Python launch configuration (debugpy).";
		return std::nullopt;
	}
	auto options = input.Raw();
	if (options.contains(L"windows")) {
		const auto* overrides = Field<Value::Object>(input.Raw(), L"windows");
		if (!overrides) {
			error = L"Expected a Windows launch configuration object.";
			return std::nullopt;
		}
		for (const auto& [key, value] : *overrides) {
			if (key == L"type" || key == L"request" || key == L"windows") {
				error = L"Invalid Windows launch override: " + key;
				return std::nullopt;
			}
			options.insert_or_assign(key, value);
		}
	}
	const auto unsupported = std::ranges::find_if_not(options, [](const auto& option) {
		return SupportedField(option.first);
	});
	if (unsupported != options.end()) {
		error = L"Unsupported debugpy launch property: " + unsupported->first;
		return std::nullopt;
	}
	const auto* console = Field<std::wstring>(options, L"console");
	const auto* redirect = Field<bool>(options, L"redirectOutput");
	if ((options.contains(L"console") && (!console || *console != L"internalConsole")) ||
		(options.contains(L"redirectOutput") && (!redirect || !*redirect))) {
		error = L"Local Python debugging requires internalConsole with output redirection.";
		return std::nullopt;
	}
	const auto program = Source(Field<std::wstring>(options, L"program"), folder, file);
	if (!program) {
		error = L"Cannot resolve the local Python program. Check program and the active file.";
		return std::nullopt;
	}
	const auto cwd = options.contains(L"cwd")
		? Source(Field<std::wstring>(options, L"cwd"), folder, file)
		: std::optional<std::wstring>(IsLocalSourcePath(folder) ? folder : std::filesystem::path(*program).parent_path().native());
	if (!cwd) {
		error = L"Cannot resolve the local Python working directory.";
		return std::nullopt;
	}
	std::string json = R"({"type":"debugpy","request":"launch","console":"internalConsole","redirectOutput":true,"subProcess":false)";
	json += R"(,"name":)" + QuoteDapString(input.Name()) + R"(,"program":)" + QuoteDapString(*program)
		+ R"(,"cwd":)" + QuoteDapString(*cwd);
	for (const auto* name : { L"stopOnEntry", L"justMyCode" }) {
		if (!options.contains(name)) continue;
		const auto* flag = Field<bool>(options, name);
		if (!flag) {
			error = std::wstring(L"Expected a boolean for ") + name;
			return std::nullopt;
		}
		json += "," + QuoteDapString(name) + (*flag ? ":true" : ":false");
	}
	if (options.contains(L"args")) {
		const auto* args = Field<Value::Array>(options, L"args");
		if (!args) {
			error = L"Expected an array of string arguments for Python.";
			return std::nullopt;
		}
		json += R"(,"args":[)";
		bool first = true;
		for (const auto& arg : *args) {
			const auto* source = std::get_if<std::wstring>(&arg.Value());
			const auto resolved = source ? Expand(*source, folder, file) : std::nullopt;
			if (!resolved) {
				error = L"Cannot resolve a Python launch argument.";
				return std::nullopt;
			}
			if (!first) json += ',';
			first = false;
			json += QuoteDapString(*resolved);
			if (json.size() > 512 * 1024) {
				error = L"Python launch arguments exceed the allowed size.";
				return std::nullopt;
			}
		}
		json += ']';
	}
	json += '}';
	return LocalDebugLaunch{ input.Name(), std::move(json) };
}

} // namespace debug::runtime
