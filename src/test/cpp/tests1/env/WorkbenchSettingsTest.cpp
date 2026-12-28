/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <gtest/gtest.h>

#include <tuple>

#include "env/CommonSetting.h"

TEST(WorkbenchSettings, MigratesLegacyOutlineExactlyOnce)
{
	CommonSetting_OutLine outline{};
	OutlineDockEditor(outline).Show(TRUE);
	OutlineDockEditor(outline).Resize(DOCKSIDE_RIGHT, 384, 0);

	CommonSetting_Workbench workbench{};
	workbench.m_bRightPanelVisible = FALSE;
	workbench.m_nRightPanelExtent96 = 260;
	workbench.m_bOutlineMigrationComplete = FALSE;

	EXPECT_TRUE(MigrateOutlineToWorkbench(outline, workbench));
	EXPECT_TRUE(workbench.m_bRightPanelVisible);
	EXPECT_EQ(384, workbench.m_nRightPanelExtent96);
	EXPECT_TRUE(workbench.m_bOutlineMigrationComplete);

	OutlineDockEditor(outline).Show(FALSE);
	OutlineDockEditor(outline).Resize(DOCKSIDE_RIGHT, 640, 0);
	EXPECT_FALSE(MigrateOutlineToWorkbench(outline, workbench));
	EXPECT_TRUE(workbench.m_bRightPanelVisible);
	EXPECT_EQ(384, workbench.m_nRightPanelExtent96);
}

TEST(WorkbenchSettings, UsesLegacyFloatingOutlineWidthWhenUndocked)
{
	CommonSetting_OutLine outline{};
	OutlineDockEditor(outline).Show(TRUE);
	OutlineDockEditor(outline).Resize(DOCKSIDE_RIGHT, 0, 0);
	outline.SaveFloatingBounds(0, 0, 312, 0);

	CommonSetting_Workbench workbench{};
	workbench.m_nRightPanelExtent96 = 260;
	workbench.m_bOutlineMigrationComplete = FALSE;

	EXPECT_TRUE(MigrateOutlineToWorkbench(outline, workbench));
	EXPECT_EQ(312, workbench.m_nRightPanelExtent96);
}

TEST(WorkbenchSettings, PreservesLegacyPhysicalWidthAcrossDpiMigration)
{
	for (const auto [sourceDpi, legacyPixels, expectedExtent96] : {
		std::tuple<unsigned int, int, int>{96, 384, 384},
		std::tuple<unsigned int, int, int>{144, 384, 256},
		std::tuple<unsigned int, int, int>{192, 384, 192},
	}) {
		CommonSetting_OutLine outline{};
		OutlineDockEditor(outline).Show(TRUE);
		OutlineDockEditor(outline).Resize(DOCKSIDE_RIGHT, legacyPixels, 0);

		CommonSetting_Workbench workbench{};
		workbench.m_nRightPanelExtent96 = 260;
		workbench.m_bOutlineMigrationComplete = FALSE;

		ASSERT_TRUE(MigrateOutlineToWorkbench(outline, workbench, sourceDpi));
		EXPECT_EQ(expectedExtent96, workbench.m_nRightPanelExtent96) << "source DPI " << sourceDpi;
		EXPECT_EQ(legacyPixels, static_cast<int>(workbench.m_nRightPanelExtent96 * sourceDpi / 96))
			<< "source DPI " << sourceDpi;
	}
}

TEST(WorkbenchSettings, Uses96DpiWhenTheMigrationSourceDpiIsUnavailable)
{
	CommonSetting_OutLine outline{};
	OutlineDockEditor(outline).Show(TRUE);
	OutlineDockEditor(outline).Resize(DOCKSIDE_RIGHT, 384, 0);

	CommonSetting_Workbench workbench{};
	workbench.m_nRightPanelExtent96 = 260;
	workbench.m_bOutlineMigrationComplete = FALSE;

	ASSERT_TRUE(MigrateOutlineToWorkbench(outline, workbench, 0));
	EXPECT_EQ(384, workbench.m_nRightPanelExtent96);
}
