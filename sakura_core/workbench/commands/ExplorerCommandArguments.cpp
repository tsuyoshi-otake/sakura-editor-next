/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "workbench/commands/ExplorerCommandArguments.h"

#include "workbench/commands/CommandArgumentsJson.h"

#include <utility>

namespace workbench::commands {

std::string BuildExplorerResourceArguments(const ExplorerResourceArguments& arguments)
{
	std::string json;
	json += '[';
	json::AppendQuoted(json, arguments.resourceUri);
	json += ']';
	return json;
}

std::optional<ExplorerResourceArguments> ParseExplorerResourceArguments(std::string_view argumentsJson)
{
	std::size_t index = 0;
	if (!json::Expect(argumentsJson, index, '[')) {
		return std::nullopt;
	}

	// Even fully escaped JSON needs at most six bytes per UTF-16 unit,
	// plus two quotes. Bound the decoder before allocating the operand,
	// without counting whitespace outside the string against its size.
	json::SkipWhitespace(argumentsJson, index);
	const auto encoded = argumentsJson.substr(index, 6 * kMaximumExplorerCommandStringLength + 2);
	std::wstring resourceUri;
	std::size_t consumed = 0;
	if (!json::ReadWideString(encoded, consumed, resourceUri)) return std::nullopt;
	index += consumed;
	if (resourceUri.empty() || resourceUri.size() > kMaximumExplorerCommandStringLength) {
		// An empty resource is a command with no operand, which is not a
		// shorter request - it is no request at all.
		return std::nullopt;
	}
	json::SkipWhitespace(argumentsJson, index);
	if (index >= argumentsJson.size() || argumentsJson[index] != ']') {
		// A second element is upstream's multi-select list, which this
		// contract deliberately does not define; see the header.
		return std::nullopt;
	}
	++index;
	if (!json::AtEnd(argumentsJson, index)) return std::nullopt;
	return std::optional<ExplorerResourceArguments>(std::in_place, std::move(resourceUri));
}

} // namespace workbench::commands
