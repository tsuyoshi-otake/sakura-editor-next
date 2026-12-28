/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include <gtest/gtest.h>

#include "workbench/statusbar/StatusbarViewModel.h"
#include "workbench/statusbar/StatusbarVisibilityMementoCodec.h"

namespace {

using workbench::statusbar::EStatusbarEntryAlignment;
using workbench::statusbar::StatusbarViewModel;
using workbench::statusbar::StatusbarVisibilityMementoCodec;

TEST(StatusbarViewModel, HiddenStateUsesStableIdsAndSurvivesEntryRefresh)
{
	StatusbarViewModel model;
	ASSERT_TRUE(model.SetEntries({
		{ "status.notifications", L"通知", EStatusbarEntryAlignment::Right, true },
		{ "publisher.extension.item", L"拡張項目", EStatusbarEntryAlignment::Left, true },
	}));
	EXPECT_TRUE(model.IsVisible("status.notifications"));
	ASSERT_TRUE(model.SetHidden("status.notifications", true));
	EXPECT_FALSE(model.IsVisible("status.notifications"));

	ASSERT_TRUE(model.SetEntries({
		{ "status.notifications", L"Notifications", EStatusbarEntryAlignment::Right, true },
	}));
	EXPECT_FALSE(model.IsVisible("status.notifications"));
	ASSERT_TRUE(model.Toggle("status.notifications"));
	EXPECT_TRUE(model.IsVisible("status.notifications"));
}

TEST(StatusbarViewModel, PublishedVisibilityIsStableAcrossRefreshAndRejectedRestore)
{
	StatusbarViewModel model;
	ASSERT_TRUE(model.SetEntries({ { "status.host", L"Remote" } }));
	ASSERT_TRUE(model.RestoreHiddenIds({ "status.zoom", "status.host" }));
	const auto before = model.Snapshot();
	ASSERT_FALSE(model.RestoreHiddenIds({ "status.host", "status.host" }));
	EXPECT_EQ(before.HiddenIds(), model.Snapshot().HiddenIds());
	ASSERT_TRUE(model.Toggle("status.host"));
	ASSERT_TRUE(model.SetEntries({ { "status.host", L"Changed", EStatusbarEntryAlignment::Right, false } }));
	const auto after = model.Snapshot();
	ASSERT_EQ(1u, before.Entries().size());
	ASSERT_EQ(1u, after.Entries().size());
	EXPECT_EQ(L"Remote", before.Entries().front().Name());
	EXPECT_EQ(EStatusbarEntryAlignment::Right, after.Entries().front().Alignment());
	EXPECT_EQ(std::vector<std::string>({ "status.host", "status.zoom" }), before.HiddenIds());
	EXPECT_FALSE(before.IsVisible("status.host"));
	EXPECT_TRUE(after.IsVisible("status.host"));
	EXPECT_FALSE(after.IsVisible("status.host", after.Entries().front().ProviderVisible()));
	EXPECT_FALSE(after.IsVisible("status.zoom"));
}

TEST(StatusbarViewModel, RejectsDuplicateStableIdsAndHonorsProviderVisibility)
{
	StatusbarViewModel model;
	EXPECT_FALSE(model.SetEntries({
		{ "same.id", L"A", EStatusbarEntryAlignment::Left, true },
		{ "same.id", L"B", EStatusbarEntryAlignment::Right, true },
	}));
	EXPECT_FALSE(model.IsVisible("same.id", false));
}

TEST(StatusbarVisibilityMementoCodec, RoundTripsCanonicalHiddenIdsAndRejectsInvalidPayloads)
{
	const std::vector<std::string> hidden{ "status.notifications", "publisher.extension.item" };
	const auto encoded = StatusbarVisibilityMementoCodec::Encode(hidden);
	ASSERT_TRUE(encoded.has_value());
	const auto decoded = StatusbarVisibilityMementoCodec::Decode(*encoded);
	ASSERT_TRUE(decoded.has_value());
	EXPECT_EQ(hidden, *decoded);

	EXPECT_FALSE(StatusbarVisibilityMementoCodec::Encode({ std::string(513, 'x') }).has_value());
	EXPECT_FALSE(StatusbarVisibilityMementoCodec::Decode(R"(["ok",23])").has_value());
	EXPECT_FALSE(StatusbarVisibilityMementoCodec::Decode(R"(["ok","invalid\u0000id"])").has_value());
	EXPECT_FALSE(StatusbarVisibilityMementoCodec::Encode({ "duplicate", "duplicate" }).has_value());
	EXPECT_FALSE(StatusbarVisibilityMementoCodec::Decode("[\"duplicate\",\"duplicate\"]").has_value());
	EXPECT_FALSE(StatusbarVisibilityMementoCodec::Decode("{\"hidden\":[]}").has_value());
}

} // namespace
