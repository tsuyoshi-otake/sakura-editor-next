/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "workbench/commands/ApiCommandArguments.h"

#include "workbench/commands/CommandArgumentsJson.h"

#include <utility>

namespace workbench::commands {
namespace {

//! One element of the array, bounded. An over-long string fails the whole list.
[[nodiscard]] bool ReadBoundedString(std::string_view text, std::size_t& index, std::wstring& value)
{
	json::SkipWhitespace(text, index);
	// A UTF-16 code unit takes at most six JSON bytes (a \uXXXX escape).
	// Limit the decoder's input before it allocates, then check the decoded
	// length as well. Whitespace outside the two quotes consumes no budget.
	constexpr std::size_t kMaxEncoded = 2 + 6 * kMaximumApiCommandStringLength;
	std::size_t consumed = 0;
	if (!json::ReadWideString(text.substr(index, kMaxEncoded), consumed, value)
		|| value.size() > kMaximumApiCommandStringLength) return false;
	index += consumed;
	return true;
}

//!
//! @brief Consume the array separator, or report that the array ended.
//!
//! `more` is true when another element follows. Upstream's optional trailing
//! arguments are simply absent from the serialized array, so ending early is a
//! valid list rather than a truncated one.
//!
[[nodiscard]] bool ReadSeparatorOrEnd(std::string_view text, std::size_t& index, bool& more) noexcept
{
	json::SkipWhitespace(text, index);
	if (index >= text.size()) {
		return false;
	}
	if (text[index] == ']') {
		++index;
		more = false;
		return true;
	}
	if (text[index] != ',') {
		return false;
	}
	++index;
	more = true;
	return true;
}

//! `{}` or `{"override":<bool>}`. Any other member is a request this does not
//! understand, and acting on the part it did understand would be a guess.
[[nodiscard]] bool ReadShowOptions(std::string_view text, std::size_t& index, std::optional<bool>& value)
{
	if (!json::Expect(text, index, '{')) {
		return false;
	}
	json::SkipWhitespace(text, index);
	if (index < text.size() && text[index] == '}') {
		++index;
		value.reset();
		return true;
	}
	std::wstring key;
	if (!ReadBoundedString(text, index, key) || key != L"override") {
		return false;
	}
	if (!json::Expect(text, index, ':')) {
		return false;
	}
	json::SkipWhitespace(text, index);
	bool decoded = false;
	if (!json::ReadBoolean(text, index, decoded)) {
		return false;
	}
	value = decoded;
	return json::Expect(text, index, '}');
}

// The optional display string is always last, for both commands.
[[nodiscard]] bool ReadOptionalCaption(std::string_view text, std::size_t index, bool more, std::wstring& caption)
{
	if (more && (!ReadBoundedString(text, index, caption) || !json::Expect(text, index, ']'))) return false;
	return json::AtEnd(text, index);
}

} // namespace

std::string BuildApiDiffArguments(const ApiDiffArguments& arguments)
{
	std::string json;
	json += '[';
	json::AppendQuoted(json, arguments.originalUri);
	json += ',';
	json::AppendQuoted(json, arguments.modifiedUri);
	json += ',';
	json::AppendQuoted(json, arguments.title);
	json += ']';
	return json;
}

std::optional<ApiDiffArguments> ParseApiDiffArguments(std::string_view argumentsJson)
{
	std::size_t index = 0;
	if (!json::Expect(argumentsJson, index, '[')) {
		return std::nullopt;
	}

	std::wstring original;
	std::wstring modified;
	std::wstring title;
	if (!ReadBoundedString(argumentsJson, index, original)) {
		return std::nullopt;
	}
	bool more = false;
	if (!ReadSeparatorOrEnd(argumentsJson, index, more) || !more) {
		// A comparison needs both sides. One URI is not a shorter `vscode.diff`.
		return std::nullopt;
	}
	if (!ReadBoundedString(argumentsJson, index, modified)) {
		return std::nullopt;
	}
	if (!ReadSeparatorOrEnd(argumentsJson, index, more)) {
		return std::nullopt;
	}
	if (!ReadOptionalCaption(argumentsJson, index, more, title)) return std::nullopt;
	return std::optional<ApiDiffArguments>(std::in_place, std::move(original), std::move(modified), std::move(title));
}

std::string BuildApiOpenArguments(const ApiOpenArguments& arguments)
{
	std::string json;
	json += '[';
	json::AppendQuoted(json, arguments.resourceUri);
	json += ',';
	// `JSON.stringify({ override: undefined })` is `{}`, so an absent override
	// travels as an empty object rather than as a member whose value is null.
	if (arguments.overrideEditor.has_value()) {
		json += "{\"override\":";
		json += *arguments.overrideEditor ? "true" : "false";
		json += '}';
	} else {
		json += "{}";
	}
	json += ',';
	json::AppendQuoted(json, arguments.label);
	json += ']';
	return json;
}

std::optional<ApiOpenArguments> ParseApiOpenArguments(std::string_view argumentsJson)
{
	std::size_t index = 0;
	if (!json::Expect(argumentsJson, index, '[')) {
		return std::nullopt;
	}

	std::wstring resource;
	std::optional<bool> editorOverride;
	std::wstring label;
	if (!ReadBoundedString(argumentsJson, index, resource)) {
		return std::nullopt;
	}
	bool more = false;
	if (!ReadSeparatorOrEnd(argumentsJson, index, more)) {
		return std::nullopt;
	}
	if (more) {
		if (!ReadShowOptions(argumentsJson, index, editorOverride)) {
			return std::nullopt;
		}
		if (!ReadSeparatorOrEnd(argumentsJson, index, more)) {
			return std::nullopt;
		}
	}
	if (!ReadOptionalCaption(argumentsJson, index, more, label)) return std::nullopt;
	return std::optional<ApiOpenArguments>(std::in_place, std::move(resource), editorOverride, std::move(label));
}

} // namespace workbench::commands
