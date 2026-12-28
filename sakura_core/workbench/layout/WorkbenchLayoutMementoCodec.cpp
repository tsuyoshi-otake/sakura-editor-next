/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"

#include "workbench/layout/WorkbenchLayoutMementoCodec.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <sakura/storage/StorageTypes.h>

#include <picojson/picojson.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <set>
#include <utility>

namespace workbench::layout {
namespace {

constexpr std::array kPersistedLocations{
	std::pair{ "sideBar", EWorkbenchViewContainerLocation::SideBar },
	std::pair{ "panel", EWorkbenchViewContainerLocation::Panel },
	std::pair{ "auxiliaryBar", EWorkbenchViewContainerLocation::AuxiliaryBar },
};

using JsonArray = picojson::array;
using JsonObject = picojson::object;
using JsonValue = picojson::value;

// Preserve the failure status even if the original error was an allocation
// failure and no storage remains for its diagnostic.
std::string FailureDiagnostic(std::string_view text) noexcept
{
	return platform::foundation::CallbackBoundary::Invoke(
		[text] { return std::string(text); }, []() noexcept { return std::string{}; });
}

WorkbenchLayoutMementoEncodeResult EncodeFailure(
	EWorkbenchLayoutMementoCodecStatus status, std::string_view diagnostic) noexcept
{
	return { status, {}, FailureDiagnostic(diagnostic) };
}

WorkbenchLayoutMementoDecodeResult DecodeFailure(
	EWorkbenchLayoutMementoCodecStatus status, std::string_view diagnostic) noexcept
{
	return { status, std::nullopt, FailureDiagnostic(diagnostic) };
}

bool IsValidStableId(std::string_view value) noexcept
{
	if (!IsValidWorkbenchLayoutId(value)
		|| !platform::storage::IsValidStorageUtf8(value, false)) {
		return false;
	}
	return std::none_of(value.begin(), value.end(), [](char character) {
		const auto byte = static_cast<unsigned char>(character);
		return byte < 0x20 || byte == 0x7f;
	});
}

bool IsValidPosition(EWorkbenchPartPosition value) noexcept
{
	return value == EWorkbenchPartPosition::Top || value == EWorkbenchPartPosition::Left
		|| value == EWorkbenchPartPosition::Center || value == EWorkbenchPartPosition::Right
		|| value == EWorkbenchPartPosition::Bottom;
}

bool IsValidLocation(EWorkbenchViewContainerLocation value) noexcept
{
	return value == EWorkbenchViewContainerLocation::SideBar
		|| value == EWorkbenchViewContainerLocation::Panel
		|| value == EWorkbenchViewContainerLocation::AuxiliaryBar;
}

bool IsValidPanelAlignment(EWorkbenchPanelAlignment value) noexcept
{
	return value == EWorkbenchPanelAlignment::Left || value == EWorkbenchPanelAlignment::Center
		|| value == EWorkbenchPanelAlignment::Right || value == EWorkbenchPanelAlignment::Justify;
}

template <class Item, class IdSelector>
bool HasUniqueValidIds(const std::vector<Item>& items, IdSelector select)
{
	std::set<std::string, std::less<>> ids;
	for (const auto& item : items) {
		const auto& id = select(item);
		if (!IsValidStableId(id) || !ids.emplace(id).second) return false;
	}
	return true;
}

bool IsValidSnapshot(const WorkbenchLayoutStateSnapshot& snapshot)
{
	if (snapshot.SchemaVersion() != kWorkbenchLayoutStateSchemaVersion
		|| snapshot.Parts().size() > kMaximumWorkbenchLayoutMementoParts
		|| snapshot.Containers().size() > kMaximumWorkbenchLayoutMementoContainers
		|| snapshot.Views().size() > kMaximumWorkbenchLayoutMementoViews
		|| !IsValidPanelAlignment(snapshot.PanelAlignment())
		|| !HasUniqueValidIds(snapshot.Parts(), [](const WorkbenchPartState& item) -> const std::string& { return item.PartId(); })
		|| !HasUniqueValidIds(snapshot.Containers(), [](const WorkbenchViewContainerState& item) -> const std::string& { return item.ContainerId(); })
		|| !HasUniqueValidIds(snapshot.Views(), [](const WorkbenchViewState& item) -> const std::string& { return item.ViewId(); })) {
		return false;
	}
	if (!std::ranges::all_of(snapshot.Parts(), [](const auto& part) {
		const auto extent = part.CommittedExtentDip();
		return IsValidPosition(part.Position()) && (!extent || (*extent != 0 && *extent <= kMaximumWorkbenchLayoutMementoExtentDip));
	})) return false;
	if (!std::ranges::all_of(snapshot.Containers(), [](const auto& container) {
		return IsValidLocation(container.Location())
			&& (!container.ActiveViewId() || IsValidStableId(*container.ActiveViewId()));
	})) return false;
	if (!std::ranges::all_of(snapshot.Views(), [](const auto& view) {
		return IsValidStableId(view.ContainerId());
	})) return false;
	std::set<std::string, std::less<>> activeContainerIds;
	for (const auto& item : kPersistedLocations) {
		const auto& active = snapshot.ActiveContainers().At(item.second);
		if (active && (!IsValidStableId(*active)
			|| !activeContainerIds.emplace(*active).second)) return false;
	}
	return (!snapshot.Focus().PartId() || IsValidStableId(*snapshot.Focus().PartId()))
		&& (!snapshot.Focus().ContainerId() || IsValidStableId(*snapshot.Focus().ContainerId()))
		&& (!snapshot.Focus().ViewId() || IsValidStableId(*snapshot.Focus().ViewId()));
}

const char* PositionText(EWorkbenchPartPosition value) noexcept
{
	switch (value) {
	case EWorkbenchPartPosition::Top: return "top";
	case EWorkbenchPartPosition::Left: return "left";
	case EWorkbenchPartPosition::Center: return "center";
	case EWorkbenchPartPosition::Right: return "right";
	case EWorkbenchPartPosition::Bottom: return "bottom";
	}
	return "";
}

const char* LocationText(EWorkbenchViewContainerLocation value) noexcept
{
	switch (value) {
	case EWorkbenchViewContainerLocation::SideBar: return "sidebar";
	case EWorkbenchViewContainerLocation::Panel: return "panel";
	case EWorkbenchViewContainerLocation::AuxiliaryBar: return "auxiliarybar";
	}
	return "";
}

const char* AlignmentText(EWorkbenchPanelAlignment value) noexcept
{
	switch (value) {
	case EWorkbenchPanelAlignment::Left: return "left";
	case EWorkbenchPanelAlignment::Center: return "center";
	case EWorkbenchPanelAlignment::Right: return "right";
	case EWorkbenchPanelAlignment::Justify: return "justify";
	}
	return "";
}

std::optional<EWorkbenchPartPosition> ParsePosition(std::string_view value) noexcept
{
	if (value == "top") return EWorkbenchPartPosition::Top;
	if (value == "left") return EWorkbenchPartPosition::Left;
	if (value == "center") return EWorkbenchPartPosition::Center;
	if (value == "right") return EWorkbenchPartPosition::Right;
	if (value == "bottom") return EWorkbenchPartPosition::Bottom;
	return std::nullopt;
}

std::optional<EWorkbenchViewContainerLocation> ParseLocation(std::string_view value) noexcept
{
	if (value == "sidebar") return EWorkbenchViewContainerLocation::SideBar;
	if (value == "panel") return EWorkbenchViewContainerLocation::Panel;
	if (value == "auxiliarybar") return EWorkbenchViewContainerLocation::AuxiliaryBar;
	return std::nullopt;
}

std::optional<EWorkbenchPanelAlignment> ParseAlignment(std::string_view value) noexcept
{
	if (value == "left") return EWorkbenchPanelAlignment::Left;
	if (value == "center") return EWorkbenchPanelAlignment::Center;
	if (value == "right") return EWorkbenchPanelAlignment::Right;
	if (value == "justify") return EWorkbenchPanelAlignment::Justify;
	return std::nullopt;
}

const JsonValue* Find(const JsonObject& object, const std::string& key) noexcept
{
	const auto found = object.find(key);
	return found == object.end() ? nullptr : &found->second;
}

bool ReadRequiredString(const JsonObject& object, const std::string& key, std::string& value)
{
	const auto* field = Find(object, key);
	if (field == nullptr || !field->is<std::string>()) return false;
	value = field->get<std::string>();
	return IsValidStableId(value);
}

bool ReadRequiredBoolean(const JsonValue* field, bool& value)
{
	if (!field || !field->is<bool>()) return false;
	value = field->get<bool>();
	return true;
}

// Check the JSON type and the complete destination range before publishing
// an integer. In particular, a negative order is valid but a negative size
// or baseline is not.
template<class Integer>
bool ReadInteger(const JsonValue* field, Integer minimum, Integer maximum, Integer& value)
{
	if (!field || !field->is<double>()) return false;
	const auto number = field->get<double>();
	if (!std::isfinite(number) || number < static_cast<double>(minimum)
		|| number > static_cast<double>(maximum) || std::floor(number) != number) return false;
	value = static_cast<Integer>(number);
	return true;
}

bool ReadOptionalString(const JsonObject& object, const std::string& key, std::optional<std::string>& value)
{
	const auto* field = Find(object, key);
	if (field == nullptr || field->is<picojson::null>()) {
		value.reset();
		return true;
	}
	if (!field->is<std::string>() || !IsValidStableId(field->get<std::string>())) return false;
	value = field->get<std::string>();
	return true;
}

bool ReadOptionalExtent(const JsonValue* field, std::optional<std::uint32_t>& value)
{
	if (field == nullptr || field->is<picojson::null>()) {
		value.reset();
		return true;
	}
	std::uint32_t extent = 0;
	if (!ReadInteger(field, 1u, kMaximumWorkbenchLayoutMementoExtentDip, extent)) return false;
	value = extent;
	return true;
}

bool HasBoundedJsonNesting(std::string_view payload) noexcept
{
	std::size_t depth = 0;
	bool inString = false;
	bool escaped = false;
	for (const char character : payload) {
		if (inString) {
			if (escaped) {
				escaped = false;
			} else if (character == '\\') {
				escaped = true;
			} else if (character == '"') {
				inString = false;
			}
			continue;
		}
		if (character == '"') {
			inString = true;
		} else if (character == '{' || character == '[') {
			if (++depth > kMaximumWorkbenchLayoutMementoDepth) return false;
		} else if (character == '}' || character == ']') {
			if (depth == 0) return false;
			--depth;
		}
	}
	return !inString && !escaped && depth == 0;
}

bool IsJsonWhitespace(char character) noexcept
{
	return character == ' ' || character == '\t' || character == '\r' || character == '\n';
}

JsonObject EncodePart(const WorkbenchPartState& part)
{
	JsonObject result;
	if (part.CommittedExtentDip()) result["extentDip"] = JsonValue(static_cast<double>(*part.CommittedExtentDip()));
	result["id"] = JsonValue(part.PartId());
	result["position"] = JsonValue(PositionText(part.Position()));
	result["visible"] = JsonValue(part.Visible());
	return result;
}

JsonObject EncodeContainer(const WorkbenchViewContainerState& container)
{
	JsonObject result;
	if (container.ActiveViewId()) result["activeViewId"] = JsonValue(*container.ActiveViewId());
	result["id"] = JsonValue(container.ContainerId());
	result["location"] = JsonValue(LocationText(container.Location()));
	result["order"] = JsonValue(static_cast<double>(container.Order()));
	result["visible"] = JsonValue(container.Visible());
	return result;
}

JsonObject EncodeView(const WorkbenchViewState& view)
{
	JsonObject result;
	result["containerId"] = JsonValue(view.ContainerId());
	result["id"] = JsonValue(view.ViewId());
	result["order"] = JsonValue(static_cast<double>(view.Order()));
	result["visible"] = JsonValue(view.Visible());
	return result;
}

template <class Item, class IdSelector>
void SortByStableId(std::vector<Item>& items, IdSelector select)
{
	std::ranges::sort(items, {}, select);
}

} // namespace

WorkbenchLayoutMementoEncodeResult CWorkbenchLayoutMementoCodec::Encode(
	const WorkbenchLayoutStateSnapshot& snapshot) noexcept
{
	try {
		if (!IsValidSnapshot(snapshot)) {
			return EncodeFailure(EWorkbenchLayoutMementoCodecStatus::InvalidSnapshot,
				"layout snapshot failed memento validation");
		}

		auto parts = snapshot.parts;
		auto containers = snapshot.containers;
		auto views = snapshot.views;
		SortByStableId(parts, &WorkbenchPartState::partId);
		SortByStableId(containers, &WorkbenchViewContainerState::containerId);
		SortByStableId(views, &WorkbenchViewState::viewId);

		JsonArray encodedParts;
		encodedParts.reserve(parts.size());
		for (const auto& part : parts) encodedParts.emplace_back(EncodePart(part));
		JsonArray encodedContainers;
		encodedContainers.reserve(containers.size());
		for (const auto& container : containers) encodedContainers.emplace_back(EncodeContainer(container));
		JsonArray encodedViews;
		encodedViews.reserve(views.size());
		for (const auto& view : views) encodedViews.emplace_back(EncodeView(view));

		JsonObject focus;
		if (snapshot.focus.partId) focus["partId"] = JsonValue(*snapshot.focus.partId);
		if (snapshot.focus.containerId) focus["containerId"] = JsonValue(*snapshot.focus.containerId);
		if (snapshot.focus.viewId) focus["viewId"] = JsonValue(*snapshot.focus.viewId);
		JsonObject activeContainers;
		for (const auto& [key, location] : kPersistedLocations) {
			const auto& selected = snapshot.activeContainers.At(location);
			if (selected) activeContainers[key] = JsonValue(*selected);
		}

		JsonObject root;
		root["activeContainers"] = JsonValue(std::move(activeContainers));
		root["containerOrderBaseline"] =
			JsonValue(static_cast<double>(snapshot.containerOrderBaseline));
		root["containers"] = JsonValue(std::move(encodedContainers));
		root["focus"] = JsonValue(std::move(focus));
		root["formatVersion"] = JsonValue(static_cast<double>(kWorkbenchLayoutMementoFormatVersion));
		root["panelAlignment"] = JsonValue(AlignmentText(snapshot.panelAlignment));
		root["parts"] = JsonValue(std::move(encodedParts));
		root["views"] = JsonValue(std::move(encodedViews));
		auto payload = JsonValue(std::move(root)).serialize(false);
		if (payload.size() > platform::storage::kMaximumStorageStringBytes) {
			return EncodeFailure(EWorkbenchLayoutMementoCodecStatus::PayloadTooLarge,
				"layout memento exceeds the storage value limit");
		}
		return { EWorkbenchLayoutMementoCodecStatus::Succeeded, std::move(payload), {} };
	} catch (const std::exception&) {
		// This block only builds JSON values and strings from the given snapshot;
		// its sole failure mode is a standard allocation/format exception.
		return EncodeFailure(EWorkbenchLayoutMementoCodecStatus::InvalidSnapshot,
			"layout memento encoding failed");
	}
}

// Build the complete snapshot before publishing it through the no-throw boundary.
struct CWorkbenchLayoutMementoCodec::Reader final {
	const std::string_view payload;

	[[nodiscard]] WorkbenchLayoutMementoDecodeResult operator()() const
	{
		if (payload.size() > platform::storage::kMaximumStorageStringBytes) {
			return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::PayloadTooLarge,
				"layout memento exceeds the storage value limit");
		}
		if (!platform::storage::IsValidStorageUtf8(payload, false) || !HasBoundedJsonNesting(payload)) {
			return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
				"layout memento is not bounded valid UTF-8 JSON");
		}

		JsonValue rootValue;
		std::string parseError;
		auto position = picojson::parse(rootValue, payload.begin(), payload.end(), &parseError);
		while (position != payload.end() && IsJsonWhitespace(*position)) ++position;
		if (!parseError.empty() || position != payload.end() || !rootValue.is<JsonObject>()) {
			return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
				"layout memento JSON is malformed");
		}
		const auto& root = rootValue.get<JsonObject>();
		std::uint32_t formatVersion = 0;
		if (!ReadInteger(Find(root, "formatVersion"), 0u, UINT32_MAX, formatVersion)) {
			return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
				"layout memento formatVersion is invalid");
		}
		if (formatVersion != kWorkbenchLayoutMementoLegacyFormatVersion
			&& formatVersion != kWorkbenchLayoutMementoFormatVersion) {
			return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::UnsupportedSchema,
				"layout memento formatVersion is unsupported");
		}

		const auto* partsValue = Find(root, "parts");
		const auto* containersValue = Find(root, "containers");
		const auto* viewsValue = Find(root, "views");
		const auto* alignmentValue = Find(root, "panelAlignment");
		const auto* focusValue = Find(root, "focus");
		const auto* activeContainersValue = Find(root, "activeContainers");
		if (partsValue == nullptr || !partsValue->is<JsonArray>()
			|| containersValue == nullptr || !containersValue->is<JsonArray>()
			|| viewsValue == nullptr || !viewsValue->is<JsonArray>()
			|| alignmentValue == nullptr || !alignmentValue->is<std::string>()
			|| focusValue == nullptr || !focusValue->is<JsonObject>()
			|| (formatVersion == kWorkbenchLayoutMementoFormatVersion
				&& (activeContainersValue == nullptr || !activeContainersValue->is<JsonObject>()))) {
			return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
				"layout memento root fields are invalid");
		}
		if (partsValue->get<JsonArray>().size() > kMaximumWorkbenchLayoutMementoParts
			|| containersValue->get<JsonArray>().size() > kMaximumWorkbenchLayoutMementoContainers
			|| viewsValue->get<JsonArray>().size() > kMaximumWorkbenchLayoutMementoViews) {
			return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
				"layout memento contribution count is invalid");
		}

		WorkbenchLayoutStateSnapshot snapshot;
		snapshot.SetSchemaVersion(kWorkbenchLayoutStateSchemaVersion);
		// Absent in every memento written before the baseline existed, and those
		// are exactly the ones whose container orders must not be believed.
		snapshot.SetContainerOrderBaseline(0);
		if (const auto* baseline = Find(root, "containerOrderBaseline");
			baseline && !ReadInteger(baseline, 0u, UINT32_MAX, snapshot.containerOrderBaseline)) {
			return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
				"layout memento containerOrderBaseline is invalid");
		}
		snapshot.generation = 0;
		snapshot.revision = 0;
		const auto alignment = ParseAlignment(alignmentValue->get<std::string>());
		if (!alignment) {
			return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
				"layout memento panel alignment is invalid");
		}
		snapshot.SetPanelAlignment(*alignment);
		if (formatVersion == kWorkbenchLayoutMementoFormatVersion) {
			const auto& activeContainers = activeContainersValue->get<JsonObject>();
			for (const auto& [key, location] : kPersistedLocations) {
				std::optional<std::string> selected;
				if (!ReadOptionalString(activeContainers, key, selected)) {
					return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
						"layout memento active container fields are invalid");
				}
				snapshot.Selections().Select(location, std::move(selected));
			}
		}

		for (const auto& value : partsValue->get<JsonArray>()) {
			if (!value.is<JsonObject>()) return DecodeFailure(
				EWorkbenchLayoutMementoCodecStatus::CorruptPayload, "layout memento part is invalid");
			const auto& object = value.get<JsonObject>();
			WorkbenchPartState part;
			std::string positionText;
			if (!ReadRequiredString(object, "id", part.partId)
				|| !ReadRequiredString(object, "position", positionText)
				|| !ReadRequiredBoolean(Find(object, "visible"), part.visible)
				|| !ReadOptionalExtent(Find(object, "extentDip"), part.committedExtentDip)) {
				return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
					"layout memento part fields are invalid");
			}
			const auto positionValue = ParsePosition(positionText);
			if (!positionValue) return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
				"layout memento part position is invalid");
			part.position = *positionValue;
			snapshot.EditParts().emplace_back(std::move(part));
		}

		for (const auto& value : containersValue->get<JsonArray>()) {
			if (!value.is<JsonObject>()) return DecodeFailure(
				EWorkbenchLayoutMementoCodecStatus::CorruptPayload, "layout memento container is invalid");
			const auto& object = value.get<JsonObject>();
			WorkbenchViewContainerState container;
			std::string locationText;
			if (!ReadRequiredString(object, "id", container.containerId)
				|| !ReadRequiredString(object, "location", locationText)
				|| !ReadInteger(Find(object, "order"), kMinimumWorkbenchLayoutMementoOrder,
					kMaximumWorkbenchLayoutMementoOrder, container.order)
				|| !ReadRequiredBoolean(Find(object, "visible"), container.visible)
				|| !ReadOptionalString(object, "activeViewId", container.activeViewId)) {
				return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
					"layout memento container fields are invalid");
			}
			const auto location = ParseLocation(locationText);
			if (!location) return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
				"layout memento container location is invalid");
			container.location = *location;
			snapshot.EditContainers().emplace_back(std::move(container));
		}

		for (const auto& value : viewsValue->get<JsonArray>()) {
			if (!value.is<JsonObject>()) return DecodeFailure(
				EWorkbenchLayoutMementoCodecStatus::CorruptPayload, "layout memento view is invalid");
			const auto& object = value.get<JsonObject>();
			WorkbenchViewState view;
			if (!ReadRequiredString(object, "id", view.viewId)
				|| !ReadRequiredString(object, "containerId", view.containerId)
				|| !ReadInteger(Find(object, "order"), kMinimumWorkbenchLayoutMementoOrder,
					kMaximumWorkbenchLayoutMementoOrder, view.order)
				|| !ReadRequiredBoolean(Find(object, "visible"), view.visible)) {
				return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
					"layout memento view fields are invalid");
			}
			snapshot.EditViews().emplace_back(std::move(view));
		}

		const auto& focus = focusValue->get<JsonObject>();
		if (!ReadOptionalString(focus, "partId", snapshot.focus.partId)
			|| !ReadOptionalString(focus, "containerId", snapshot.focus.containerId)
			|| !ReadOptionalString(focus, "viewId", snapshot.focus.viewId)) {
			return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
				"layout memento focus fields are invalid");
		}
		if (!IsValidSnapshot(snapshot)) {
			return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
				"layout memento contains invalid or duplicate stable state");
		}
		SortByStableId(snapshot.parts, &WorkbenchPartState::partId);
		SortByStableId(snapshot.containers, &WorkbenchViewContainerState::containerId);
		SortByStableId(snapshot.views, &WorkbenchViewState::viewId);
		return { EWorkbenchLayoutMementoCodecStatus::Succeeded, std::move(snapshot), {} };
	}
};

WorkbenchLayoutMementoDecodeResult CWorkbenchLayoutMementoCodec::Decode(std::string_view payload) noexcept
{
	return platform::foundation::CallbackBoundary::Invoke(Reader{ payload }, []() noexcept {
		return DecodeFailure(EWorkbenchLayoutMementoCodecStatus::CorruptPayload,
			"layout memento decoding failed");
	});
}

} // namespace workbench::layout
