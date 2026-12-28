/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <sakura/storage/StorageTypes.h>
#include "workbench/layout/WorkbenchLayoutMementoCodec.h"

#include <algorithm>
#include <string>
#include <string_view>

namespace {

using workbench::layout::CWorkbenchLayoutMementoCodec;
using workbench::layout::EWorkbenchLayoutMementoCodecStatus;
using workbench::layout::EWorkbenchPanelAlignment;
using workbench::layout::EWorkbenchPartPosition;
using workbench::layout::EWorkbenchViewContainerLocation;
using workbench::layout::WorkbenchLayoutStateSnapshot;
using workbench::layout::WorkbenchPartState;
using workbench::layout::WorkbenchViewContainerState;
using workbench::layout::WorkbenchViewState;

WorkbenchLayoutStateSnapshot Sample()
{
	WorkbenchLayoutStateSnapshot snapshot;
	snapshot.SetSource(77, 88);
	snapshot.SetPanelAlignment(EWorkbenchPanelAlignment::Justify);
	snapshot.EditParts() = {
		{ "workbench.parts.panel", true, EWorkbenchPartPosition::Bottom, 240 },
		{ "workbench.parts.auxiliarybar", false, EWorkbenchPartPosition::Right, 321 },
		{ "workbench.parts.sidebar", true, EWorkbenchPartPosition::Left, 280 },
		{ "workbench.parts.editor", true, EWorkbenchPartPosition::Center, std::nullopt },
	};
	snapshot.EditContainers() = {
		{ "terminal", EWorkbenchViewContainerLocation::Panel, 30, true, "terminal" },
		{ "workbench.view.explorer", EWorkbenchViewContainerLocation::SideBar, -10, true,
			"workbench.explorer.fileView" },
		{ "sakura.extensionViews", EWorkbenchViewContainerLocation::AuxiliaryBar, 10, false, std::nullopt },
	};
	snapshot.EditViews() = {
		{ "terminal", "terminal", 10, true },
		{ "workbench.explorer.fileView", "workbench.view.explorer", 10, true },
		{ "outline", "workbench.view.explorer", 20, true },
	};
	snapshot.Selections().Select(EWorkbenchViewContainerLocation::SideBar, "workbench.view.explorer");
	snapshot.Selections().Select(EWorkbenchViewContainerLocation::Panel, "terminal");
	snapshot.Selections().Select(EWorkbenchViewContainerLocation::AuxiliaryBar, "sakura.extensionViews");
	snapshot.SetFocus({ "workbench.parts.sidebar", "workbench.view.explorer", "outline" });
	return snapshot;
}

} // namespace

TEST(WorkbenchLayoutMementoCodec, RoundTripIsDeterministicAndOmitsRuntimeCoordinates)
{
	auto first = Sample();
	auto second = first;
	std::ranges::reverse(second.EditParts());
	std::ranges::reverse(second.EditContainers());
	std::ranges::reverse(second.EditViews());
	second.SetSource(999, 1000);

	const auto encodedFirst = CWorkbenchLayoutMementoCodec::Encode(first);
	const auto encodedSecond = CWorkbenchLayoutMementoCodec::Encode(second);
	ASSERT_TRUE(encodedFirst.Succeeded()) << encodedFirst.Diagnostic();
	ASSERT_TRUE(encodedSecond.Succeeded()) << encodedSecond.Diagnostic();
	EXPECT_EQ(encodedFirst.Payload(), encodedSecond.Payload());
	EXPECT_EQ(std::string::npos, encodedFirst.Payload().find("generation"));
	EXPECT_EQ(std::string::npos, encodedFirst.Payload().find("revision"));
	EXPECT_EQ(std::string::npos, encodedFirst.Payload().find("hwnd"));
	EXPECT_EQ(std::string::npos, encodedFirst.Payload().find("maximized"));
	EXPECT_EQ(std::string::npos, encodedFirst.Payload().find("drag"));

	const auto decoded = CWorkbenchLayoutMementoCodec::Decode(encodedFirst.Payload());
	ASSERT_TRUE(decoded.Succeeded()) << decoded.Diagnostic();
	EXPECT_EQ(0U, decoded.Snapshot()->Generation());
	EXPECT_EQ(0U, decoded.Snapshot()->Revision());
	EXPECT_EQ(EWorkbenchPanelAlignment::Justify, decoded.Snapshot()->PanelAlignment());
	EXPECT_EQ("workbench.view.explorer", *decoded.Snapshot()->ActiveContainers().At(EWorkbenchViewContainerLocation::SideBar));
	EXPECT_EQ("terminal", *decoded.Snapshot()->ActiveContainers().At(EWorkbenchViewContainerLocation::Panel));
	EXPECT_EQ("sakura.extensionViews", *decoded.Snapshot()->ActiveContainers().At(EWorkbenchViewContainerLocation::AuxiliaryBar));
	const auto explorer = std::ranges::find(decoded.Snapshot()->Containers(),
		"workbench.view.explorer", &WorkbenchViewContainerState::ContainerId);
	ASSERT_NE(decoded.Snapshot()->Containers().end(), explorer);
	EXPECT_EQ(-10, explorer->Order());
	ASSERT_EQ(4U, decoded.Snapshot()->Parts().size());
	const auto panel = std::ranges::find(decoded.Snapshot()->Parts(), "workbench.parts.panel", &WorkbenchPartState::PartId);
	ASSERT_NE(decoded.Snapshot()->Parts().end(), panel);
	ASSERT_TRUE(panel->CommittedExtentDip().has_value());
	EXPECT_EQ(240U, *panel->CommittedExtentDip());
	EXPECT_EQ(EWorkbenchPartPosition::Bottom, panel->Position());

	const auto reencoded = CWorkbenchLayoutMementoCodec::Encode(*decoded.Snapshot());
	ASSERT_TRUE(reencoded.Succeeded());
	EXPECT_EQ(encodedFirst.Payload(), reencoded.Payload());
}

TEST(WorkbenchLayoutMementoCodec, AMementoWithoutAnOrderBaselineDecodesAsTheRetiredOne)
{
	// Every memento written before the baseline existed carries container orders
	// from whatever defaults shipped then. Decoding the missing field as zero -
	// rather than as the current baseline - is what lets hydration tell the two
	// apart and restore today's shipped order.
	auto encoded = CWorkbenchLayoutMementoCodec::Encode(Sample());
	ASSERT_TRUE(encoded.Succeeded()) << encoded.Diagnostic();
	const auto field = encoded.Payload().find("\"containerOrderBaseline\"");
	ASSERT_NE(std::string::npos, field);
	const auto after = encoded.Payload().find(',', field);
	ASSERT_NE(std::string::npos, after);
	auto legacy = encoded.Payload();
	legacy.erase(field, after + 1 - field);

	const auto decoded = CWorkbenchLayoutMementoCodec::Decode(legacy);
	ASSERT_TRUE(decoded.Succeeded()) << decoded.Diagnostic();
	EXPECT_EQ(0U, decoded.Snapshot()->ContainerOrderBaseline());

	const auto current = CWorkbenchLayoutMementoCodec::Decode(encoded.Payload());
	ASSERT_TRUE(current.Succeeded()) << current.Diagnostic();
	EXPECT_EQ(workbench::layout::kWorkbenchViewContainerOrderBaseline,
		current.Snapshot()->ContainerOrderBaseline());
}

TEST(WorkbenchLayoutMementoCodec, ANonNumericOrderBaselineIsCorruptRatherThanIgnored)
{
	auto encoded = CWorkbenchLayoutMementoCodec::Encode(Sample());
	ASSERT_TRUE(encoded.Succeeded()) << encoded.Diagnostic();
	const auto field = encoded.Payload().find("\"containerOrderBaseline\":");
	ASSERT_NE(std::string::npos, field);
	const auto value = field + std::string("\"containerOrderBaseline\":").size();
	const auto after = encoded.Payload().find(',', value);
	ASSERT_NE(std::string::npos, after);
	auto corrupt = encoded.Payload();
	corrupt.replace(value, after - value, "\"1\"");

	const auto decoded = CWorkbenchLayoutMementoCodec::Decode(corrupt);
	EXPECT_FALSE(decoded.Succeeded());
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, decoded.status);
}

TEST(WorkbenchLayoutMementoCodec, InvalidNumbersAndBooleanTypesDoNotPublishAPartialSnapshot)
{
	const auto encoded = CWorkbenchLayoutMementoCodec::Encode(Sample());
	ASSERT_TRUE(encoded.Succeeded());
	const auto reject = [&](std::string_view original, std::string_view replacement) {
		auto text = encoded.Payload();
		const auto where = text.find(original);
		ASSERT_NE(std::string::npos, where);
		text.replace(where, original.size(), replacement);
		const auto decoded = CWorkbenchLayoutMementoCodec::Decode(text);
		EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, decoded.status);
		EXPECT_FALSE(decoded.Snapshot());
	};
	reject(R"("visible":true)", R"("visible":1)");
	reject(R"("extentDip":240)", R"("extentDip":0)");
	reject(R"("extentDip":240)", R"("extentDip":4.5)");
	reject(R"("order":-10)", R"("order":-2147483649)");
	reject(R"("order":-10)", R"("order":2147483648)");
	reject(R"("formatVersion":2)", R"("formatVersion":false)");
}

TEST(WorkbenchLayoutMementoCodec, UnknownStableIdsRoundTripWithoutRegistryMaterialization)
{
	auto snapshot = Sample();
	snapshot.EditContainers().push_back({ "publisher.future.container", EWorkbenchViewContainerLocation::AuxiliaryBar,
		901, false, "publisher.future.view" });
	snapshot.EditViews().push_back({ "publisher.future.view", "publisher.future.container", 902, false });

	const auto encoded = CWorkbenchLayoutMementoCodec::Encode(snapshot);
	ASSERT_TRUE(encoded.Succeeded());
	const auto decoded = CWorkbenchLayoutMementoCodec::Decode(encoded.Payload());
	ASSERT_TRUE(decoded.Succeeded());
	EXPECT_NE(decoded.Snapshot()->Containers().end(), std::ranges::find(
		decoded.Snapshot()->Containers(), "publisher.future.container", &WorkbenchViewContainerState::ContainerId));
	EXPECT_NE(decoded.Snapshot()->Views().end(), std::ranges::find(
		decoded.Snapshot()->Views(), "publisher.future.view", &WorkbenchViewState::ViewId));
}

TEST(WorkbenchLayoutMementoCodec, DuplicateSemanticIdsAreRejectedAtomically)
{
	const std::string payload = R"json({
		"formatVersion":1,"panelAlignment":"center","focus":{},
		"parts":[
			{"id":"workbench.parts.editor","position":"center","visible":true},
			{"id":"workbench.parts.editor","position":"center","visible":false}
		],"containers":[],"views":[]
	})json";
	const auto decoded = CWorkbenchLayoutMementoCodec::Decode(payload);
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, decoded.status);
	EXPECT_FALSE(decoded.Snapshot().has_value());
}

TEST(WorkbenchLayoutMementoCodec, UnsupportedSchemaIsDistinctFromCorruptPayload)
{
	const auto unsupported = CWorkbenchLayoutMementoCodec::Decode(
		R"json({"formatVersion":3,"activeContainers":{},"panelAlignment":"center","focus":{},"parts":[],"containers":[],"views":[]})json");
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::UnsupportedSchema, unsupported.status);
	EXPECT_FALSE(unsupported.Snapshot().has_value());

	const auto corrupt = CWorkbenchLayoutMementoCodec::Decode(
		R"json({"formatVersion":"one","panelAlignment":"center","focus":{},"parts":[],"containers":[],"views":[]})json");
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, corrupt.status);
	EXPECT_FALSE(corrupt.Snapshot().has_value());
}

TEST(WorkbenchLayoutMementoCodec, LegacyV1DecodesWithoutActiveIntentAndReencodesAsCanonicalV2)
{
	const auto legacy = CWorkbenchLayoutMementoCodec::Decode(R"json({
		"formatVersion":1,"panelAlignment":"center","focus":{},
		"parts":[],"containers":[],"views":[]
	})json");
	ASSERT_TRUE(legacy.Succeeded()) << legacy.Diagnostic();
	EXPECT_FALSE(legacy.Snapshot()->ActiveContainers().At(EWorkbenchViewContainerLocation::SideBar));
	EXPECT_FALSE(legacy.Snapshot()->ActiveContainers().At(EWorkbenchViewContainerLocation::Panel));
	EXPECT_FALSE(legacy.Snapshot()->ActiveContainers().At(EWorkbenchViewContainerLocation::AuxiliaryBar));

	const auto upgraded = CWorkbenchLayoutMementoCodec::Encode(*legacy.Snapshot());
	ASSERT_TRUE(upgraded.Succeeded()) << upgraded.Diagnostic();
	EXPECT_NE(std::string::npos, upgraded.Payload().find(R"json("formatVersion":2)json"));
	EXPECT_NE(std::string::npos, upgraded.Payload().find(R"json("activeContainers":{})json"));
}

TEST(WorkbenchLayoutMementoCodec, V2RequiresBoundedUniqueActiveContainerIds)
{
	const auto missing = CWorkbenchLayoutMementoCodec::Decode(
		R"json({"formatVersion":2,"panelAlignment":"center","focus":{},"parts":[],"containers":[],"views":[]})json");
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, missing.status);

	const auto malformed = CWorkbenchLayoutMementoCodec::Decode(
		R"json({"formatVersion":2,"activeContainers":[],"panelAlignment":"center","focus":{},"parts":[],"containers":[],"views":[]})json");
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, malformed.status);

	const auto invalidId = CWorkbenchLayoutMementoCodec::Decode(
		R"json({"formatVersion":2,"activeContainers":{"sideBar":""},"panelAlignment":"center","focus":{},"parts":[],"containers":[],"views":[]})json");
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, invalidId.status);

	const auto duplicate = CWorkbenchLayoutMementoCodec::Decode(
		R"json({"formatVersion":2,"activeContainers":{"sideBar":"same.container","panel":"same.container"},"panelAlignment":"center","focus":{},"parts":[],"containers":[],"views":[]})json");
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, duplicate.status);
}

TEST(WorkbenchLayoutMementoCodec, ParserRejectsTrailingInputAndExcessiveNesting)
{
	const auto trailing = CWorkbenchLayoutMementoCodec::Decode(
		R"json({"formatVersion":1,"panelAlignment":"center","focus":{},"parts":[],"containers":[],"views":[]} false)json");
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, trailing.status);

	std::string nested = R"json({"formatVersion":1,"panelAlignment":"center","focus":{},"parts":[],"containers":[],"views":[],"future":)json";
	nested.append(workbench::layout::kMaximumWorkbenchLayoutMementoDepth + 1, '[');
	nested += "0";
	nested.append(workbench::layout::kMaximumWorkbenchLayoutMementoDepth + 1, ']');
	nested += "}";
	const auto deep = CWorkbenchLayoutMementoCodec::Decode(nested);
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, deep.status);
}

TEST(WorkbenchLayoutMementoCodec, InvalidUtf8AndNumericFieldsFailClosed)
{
	std::string invalidUtf8 = R"json({"formatVersion":1,"panelAlignment":"center","focus":{},"parts":[],"containers":[],"views":[],"x":")json";
	invalidUtf8.push_back(static_cast<char>(0xc0));
	invalidUtf8 += R"json("})json";
	const auto badUtf8 = CWorkbenchLayoutMementoCodec::Decode(invalidUtf8);
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, badUtf8.status);

	const auto fractionalOrder = CWorkbenchLayoutMementoCodec::Decode(R"json({
		"formatVersion":1,"panelAlignment":"center","focus":{},"parts":[],
		"containers":[{"id":"terminal","location":"panel","order":1.5,"visible":true}],"views":[]
	})json");
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, fractionalOrder.status);

	const auto zeroExtent = CWorkbenchLayoutMementoCodec::Decode(R"json({
		"formatVersion":1,"panelAlignment":"center","focus":{},
		"parts":[{"id":"workbench.parts.panel","position":"bottom","visible":true,"extentDip":0}],
		"containers":[],"views":[]
	})json");
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::CorruptPayload, zeroExtent.status);
}

TEST(WorkbenchLayoutMementoCodec, PayloadLimitsAreTerminal)
{
	const std::string oversized(platform::storage::kMaximumStorageStringBytes + 1, ' ');
	const auto decoded = CWorkbenchLayoutMementoCodec::Decode(oversized);
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::PayloadTooLarge, decoded.status);

	auto snapshot = Sample();
	for (std::size_t index = 0; index < 600; ++index) {
		std::string id = "publisher." + std::to_string(index) + ".";
		id.append(130, 'x');
		snapshot.EditViews().push_back({ std::move(id), "terminal", static_cast<std::int32_t>(index), true });
	}
	const auto encoded = CWorkbenchLayoutMementoCodec::Encode(snapshot);
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::PayloadTooLarge, encoded.status);
	EXPECT_TRUE(encoded.Payload().empty());
}

TEST(WorkbenchLayoutMementoCodec, InvalidSnapshotDoesNotProduceAPartialPayload)
{
	auto snapshot = Sample();
	snapshot.EditParts().push_back(snapshot.EditParts().front());
	const auto encoded = CWorkbenchLayoutMementoCodec::Encode(snapshot);
	EXPECT_EQ(EWorkbenchLayoutMementoCodecStatus::InvalidSnapshot, encoded.status);
	EXPECT_TRUE(encoded.Payload().empty());
}
