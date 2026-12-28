/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"

#include "workbench/statusbar/StatusbarVisibilityMementoCodec.h"

#include <sakura/storage/StorageTypes.h>
#include "workbench/statusbar/StatusbarViewModel.h"

#include <picojson/picojson.h>

#include <exception>
#include <unordered_set>

namespace workbench::statusbar {

std::optional<std::string> StatusbarVisibilityMementoCodec::Encode(
	const std::vector<std::string>& hiddenIds) noexcept
{
	try {
		if (hiddenIds.size() > kMaximumStatusbarEntries) return std::nullopt;
		picojson::array values;
		values.reserve(hiddenIds.size());
		// The input owns every string through serialization.
		std::unordered_set<std::string_view> unique;
		unique.reserve(hiddenIds.size());
		for (const auto& id : hiddenIds) {
			if (!StatusbarViewModel::IsValidId(id) || !unique.emplace(id).second) return std::nullopt;
			values.emplace_back(id);
		}
		const std::string payload = picojson::value(std::move(values)).serialize();
		if (payload.size() > platform::storage::kMaximumStorageStringBytes) return std::nullopt;
		return payload;
	} catch (const std::exception&) {
		return std::nullopt;
	}
}

std::optional<std::vector<std::string>> StatusbarVisibilityMementoCodec::Decode(
	std::string_view payload) noexcept
{
	try {
		if (payload.empty() || payload.size() > platform::storage::kMaximumStorageStringBytes) return std::nullopt;
		picojson::value root;
		auto begin = payload.begin();
		const auto end = payload.end();
		const std::string error = picojson::parse(root, begin, end);
		if (!error.empty() || !root.is<picojson::array>()) return std::nullopt;
		const auto& array = root.get<picojson::array>();
		if (array.size() > kMaximumStatusbarEntries) return std::nullopt;
		std::vector<std::string> result;
		result.reserve(array.size());
		// The parse tree stays alive until all ids have been validated.
		std::unordered_set<std::string_view> unique;
		unique.reserve(array.size());
		for (const auto& value : array) {
			if (!value.is<std::string>()) return std::nullopt;
			const auto& id = value.get<std::string>();
			if (!StatusbarViewModel::IsValidId(id) || !unique.emplace(id).second) return std::nullopt;
			result.push_back(id);
		}
		return result;
	} catch (const std::exception&) {
		return std::nullopt;
	}
}

} // namespace workbench::statusbar
