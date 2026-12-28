/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <gtest/gtest.h>

#include <string>

#include "env/CAppNodeManager.h"
#include "env/EditNodeFixture.h"
#include "env/CFileNameManager.h"

namespace {

//! The untitled editor's own name, without a number.
std::wstring BaseName()
{
	return GetUntitledDocumentName(0);
}

TEST(UntitledDocumentName, NumbersTheEditorTheWayVSCodeDoes)
{
	//	VS Code builds `untitled:Untitled-<n>` and shows the URI's basename, so the
	//	number is part of the editor's name rather than a suffix a caption appends.
	EXPECT_EQ(BaseName() + L"-1", GetUntitledDocumentName(1));
	EXPECT_EQ(BaseName() + L"-2", GetUntitledDocumentName(2));
	EXPECT_EQ(BaseName() + L"-12", GetUntitledDocumentName(12));
}

TEST(UntitledDocumentName, AnUnnumberedEditorKeepsTheBareName)
{
	//	Zero is what EditNode::GetSafeId returns for "no node", and a node that has
	//	not been given a number yet also holds zero. Neither may print `Untitled-0`.
	EXPECT_EQ(BaseName(), GetUntitledDocumentName(0));
	EXPECT_EQ(BaseName(), GetUntitledDocumentName(-1));
}

//! Number allocation is a property of this node array alone. Each test
//! owns an independent array without attaching to the live editor's mapping.
class UntitledNumberAllocation : public ::testing::Test
{
protected:
	//! Adds an untitled editor holding @a nNumber.
	const EditNode& AddUntitled(int nNumber)
	{
		return EditNodeFixture::Append(nodes, EditNodeFixture::Node(nullptr, 0, 0, nNumber));
	}

	//! Adds a saved editor, which owns a path and therefore no untitled number.
	void AddSaved(int nNumber)
	{
		auto node = EditNodeFixture::Node(nullptr, 0, 0, nNumber);
		EXPECT_TRUE(node.UpdateTabDetails(L"", L"C:/work/saved.txt", false));
		EditNodeFixture::Append(nodes, node);
	}

	SShare_Nodes nodes{};
};

TEST_F(UntitledNumberAllocation, AnOpenUntitledEditorOwnsItsNumber)
{
	AddUntitled(1);

	EXPECT_FALSE(CAppNodeManager::IsUntitledNumberFree(nodes, 1, nullptr));
	EXPECT_TRUE(CAppNodeManager::IsUntitledNumberFree(nodes, 2, nullptr));
}

TEST_F(UntitledNumberAllocation, ClosingTheLowestEditorFreesItsNumberAgain)
{
	//	VS Code hands out the lowest free number, so closing Untitled-1 while
	//	Untitled-2 stays open makes the next new file Untitled-1, not Untitled-3.
	AddUntitled(2);

	EXPECT_TRUE(CAppNodeManager::IsUntitledNumberFree(nodes, 1, nullptr));
	EXPECT_FALSE(CAppNodeManager::IsUntitledNumberFree(nodes, 2, nullptr));
	EXPECT_TRUE(CAppNodeManager::IsUntitledNumberFree(nodes, 3, nullptr));
}

TEST_F(UntitledNumberAllocation, ASavedEditorNoLongerHoldsItsNumber)
{
	//	Once a document has a path it is named by that path, so the number it used
	//	to carry goes back into the pool.
	AddSaved(1);

	EXPECT_TRUE(CAppNodeManager::IsUntitledNumberFree(nodes, 1, nullptr));
}

TEST_F(UntitledNumberAllocation, AnEditorDoesNotBlockTheNumberItAlreadyHolds)
{
	//	The excluded node is the one asking. Without the exclusion an open editor
	//	would find its own number taken and rename itself on every query.
	const EditNode& self = AddUntitled(1);

	EXPECT_TRUE(CAppNodeManager::IsUntitledNumberFree(nodes, 1, &self));
	EXPECT_FALSE(CAppNodeManager::IsUntitledNumberFree(nodes, 1, nullptr));
}

TEST_F(UntitledNumberAllocation, TheFirstGapIsTheNumberTheNextEditorTakes)
{
	AddUntitled(1);
	AddUntitled(3);
	AddSaved(2);

	int nNumber = 1;
	while (!CAppNodeManager::IsUntitledNumberFree(nodes, nNumber, nullptr)) {
		nNumber++;
	}
	EXPECT_EQ(2, nNumber);
	EXPECT_EQ(nNumber, CAppNodeManager::LowestFreeUntitledNumber(nodes, nullptr));
}

TEST_F(UntitledNumberAllocation, FullListAndExcludedEditorMatchTheFirstGap)
{
	for (int number = 1; number <= MAX_EDITWINDOWS; ++number) AddUntitled(number);
	EXPECT_EQ(MAX_EDITWINDOWS + 1, CAppNodeManager::LowestFreeUntitledNumber(nodes, nullptr));
	const auto& requester = *nodes.At(MAX_EDITWINDOWS / 2);
	EXPECT_EQ(requester.GetId(), CAppNodeManager::LowestFreeUntitledNumber(nodes, &requester));
	EXPECT_FALSE(CAppNodeManager::IsUntitledNumberFree(nodes, requester.GetId(), nullptr));
}

TEST_F(UntitledNumberAllocation, DuplicatesInvalidIdsAndSavedFilesCannotHideTheFirstGap)
{
	AddUntitled(-1);
	AddUntitled(0);
	AddUntitled(1);
	AddUntitled(1);
	AddSaved(2);
	AddUntitled(MAX_EDITWINDOWS + 9);
	EXPECT_EQ(2, CAppNodeManager::LowestFreeUntitledNumber(nodes, nullptr));
	EXPECT_EQ(2, CAppNodeManager::LowestFreeUntitledNumber(nodes, nodes.At(2)));
	EXPECT_FALSE(CAppNodeManager::IsUntitledNumberFree(nodes, MAX_EDITWINDOWS + 9, nullptr));
}

} // namespace
