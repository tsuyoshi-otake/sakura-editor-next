/*
	Copyright (C) 2021-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"
#include "doc/logic/CDocLineMgr.h"
#include "doc/CDocReader.h"
#include "docplus/CBookmarkManager.h"

#include <array>
#include <cstdlib>
#include <memory>
#include <string_view>

TEST(CDocLineMgr, LegacyBookmarksStopAtTheFirstStringTerminator)
{
	CDocLineMgr lines;
	auto* first = lines.AddNewLine();
	auto* middle = lines.AddNewLine();
	auto* last = lines.AddNewLine();
	ASSERT_NE(nullptr, first);
	ASSERT_NE(nullptr, middle);
	ASSERT_NE(nullptr, last);

	// Adjacent storage deliberately looks like another valid line number.
	wchar_t entries[] = L" , 0, , 2\0" L"1,";
	CBookmarkManager manager(&lines);
	manager.SetBookMarks(entries);
	EXPECT_TRUE(CBookmarkGetter(first).IsBookmarked());
	EXPECT_FALSE(CBookmarkGetter(middle).IsBookmarked());
	EXPECT_TRUE(CBookmarkGetter(last).IsBookmarked());

	manager.ResetAllBookMark();
	wchar_t compressed[] = L":001";
	manager.SetBookMarks(compressed);
	EXPECT_TRUE(CBookmarkGetter(first).IsBookmarked());
	EXPECT_FALSE(CBookmarkGetter(middle).IsBookmarked());
	EXPECT_TRUE(CBookmarkGetter(last).IsBookmarked());
}

TEST(CDocLineMgr, ReaderPreservesEmbeddedNullsAndNormalizesEveryLineEnd)
{
	CDocLineMgr lines;
	CDocReader reader(lines);
	using Data = std::unique_ptr<wchar_t, decltype(&std::free)>;
	int count = -1;
	Data empty(reader.GetAllData(&count), &std::free);
	ASSERT_NE(nullptr, empty);
	EXPECT_EQ(0, count);
	EXPECT_EQ(L'\0', *empty);

	lines.AddNewLine()->SetDocLineString(L"a\0b\n", 4, false);
	lines.AddNewLine()->SetDocLineString(L"\r\n", 2, false);
	lines.AddNewLine()->SetDocLineString(L"x", 1, false);
	Data data(reader.GetAllData(&count), &std::free);
	ASSERT_NE(nullptr, data);
	constexpr wchar_t expected[] = L"a\0b\r\n\r\nx\r\n";
	ASSERT_EQ(static_cast<int>(std::size(expected)) - 1, count);
	EXPECT_EQ(std::wstring_view(expected, count), std::wstring_view(data.get(), count));
	EXPECT_EQ(L'\0', data.get()[count]);
	CLogicInt length(17);
	EXPECT_EQ(nullptr, reader.GetLineStr(CLogicInt(3), &length));
	EXPECT_EQ(CLogicInt(0), length);
}

TEST(CDocLineMgr, ListManipulations)
{
	CDocLineMgr m;

	// 初期状態。行数0。
	EXPECT_EQ(m.GetLineCount(), 0);
	EXPECT_EQ(m.GetLine(CLogicInt(0)), nullptr);
	EXPECT_EQ(m.GetLine(CLogicInt(1)), nullptr);
	EXPECT_EQ(m.GetDocLineTop(), nullptr);
	EXPECT_EQ(m.GetDocLineBottom(), nullptr);

	// 1行追加する。行数1。
	CDocLine* a = m.AddNewLine();
	ASSERT_NE(a, nullptr);
	a->SetDocLineString(L"A", 1, false);
	EXPECT_EQ(m.GetLineCount(), 1);
	EXPECT_EQ(m.GetLine(CLogicInt(0)), a);
	EXPECT_EQ(m.GetLine(CLogicInt(1)), nullptr);
	EXPECT_EQ(m.GetDocLineTop(), a);
	EXPECT_EQ(m.GetDocLineBottom(), a);

	// 先頭に1行入れる。行数2。
	CDocLine* b = m.InsertNewLine(m.GetDocLineTop());
	ASSERT_NE(b, nullptr);
	b->SetDocLineString(L"B", 1, false);
	EXPECT_EQ(m.GetLineCount(), 2);
	EXPECT_EQ(m.GetLine(CLogicInt(0)), b);
	EXPECT_EQ(m.GetLine(CLogicInt(1)), a);
	EXPECT_EQ(m.GetLine(CLogicInt(2)), nullptr);
	EXPECT_EQ(m.GetDocLineTop(), b);
	EXPECT_EQ(m.GetDocLineBottom(), a);

	// 中間に1行入れる。行数3。
	CDocLine* c = m.InsertNewLine(m.GetDocLineBottom());
	ASSERT_NE(c, nullptr);
	c->SetDocLineString(L"C", 1, false);
	EXPECT_EQ(m.GetLineCount(), 3);
	EXPECT_EQ(m.GetLine(CLogicInt(0)), b);
	EXPECT_EQ(m.GetLine(CLogicInt(1)), c);
	EXPECT_EQ(m.GetLine(CLogicInt(2)), a);
	EXPECT_EQ(m.GetDocLineTop(), b);
	EXPECT_EQ(m.GetDocLineBottom(), a);

	// 末尾に1行追加する。行数4。
	CDocLine* d = m.InsertNewLine(nullptr);
	ASSERT_NE(d, nullptr);
	d->SetDocLineString(L"D", 1, false);
	EXPECT_EQ(m.GetLineCount(), 4);
	EXPECT_EQ(m.GetLine(CLogicInt(0)), b);
	EXPECT_EQ(m.GetLine(CLogicInt(1)), c);
	EXPECT_EQ(m.GetLine(CLogicInt(2)), a);
	EXPECT_EQ(m.GetLine(CLogicInt(3)), d);
	EXPECT_EQ(m.GetDocLineTop(), b);
	EXPECT_EQ(m.GetDocLineBottom(), d);

	// 末尾に1行追加する。行数5。
	CDocLine* e = m.AddNewLine();
	ASSERT_NE(e, nullptr);
	e->SetDocLineString(L"E", 1, false);
	EXPECT_EQ(m.GetLineCount(), 5);
	EXPECT_EQ(m.GetLine(CLogicInt(0)), b);
	EXPECT_EQ(m.GetLine(CLogicInt(1)), c);
	EXPECT_EQ(m.GetLine(CLogicInt(2)), a);
	EXPECT_EQ(m.GetLine(CLogicInt(4)), e);
	EXPECT_EQ(m.GetLine(CLogicInt(3)), d);
	EXPECT_EQ(m.GetDocLineTop(), b);
	EXPECT_EQ(m.GetDocLineBottom(), e);

	// 先頭の1行を削除する。行数4。
	m.DeleteLine(b);
	EXPECT_EQ(m.GetLineCount(), 4);
	EXPECT_EQ(m.GetLine(CLogicInt(0)), c);
	EXPECT_EQ(m.GetLine(CLogicInt(1)), a);
	EXPECT_EQ(m.GetLine(CLogicInt(2)), d);
	EXPECT_EQ(m.GetLine(CLogicInt(3)), e);
	EXPECT_EQ(m.GetDocLineTop(), c);
	EXPECT_EQ(m.GetDocLineBottom(), e);

	// 順送り先の a を削除すると、次は生きている d から読む。
	CDocReader reader(m);
	int length = -1;
	ASSERT_STREQ(reader.GetFirstLinrStr(&length), L"C");
	EXPECT_EQ(length, 1);
	m.DeleteLine(a);
	EXPECT_STREQ(reader.GetNextLinrStr(&length), L"D");
	EXPECT_STREQ(reader.GetNextLinrStr(&length), L"E");
	EXPECT_EQ(reader.GetNextLinrStr(&length), nullptr);
	EXPECT_EQ(length, 0);
	EXPECT_EQ(m.GetLineCount(), 3);
	EXPECT_EQ(m.GetLine(CLogicInt(0)), c);
	EXPECT_EQ(m.GetLine(CLogicInt(1)), d);
	EXPECT_EQ(m.GetLine(CLogicInt(2)), e);
	EXPECT_EQ(m.GetDocLineTop(), c);
	EXPECT_EQ(m.GetDocLineBottom(), e);

	// 末尾の1行を削除する。行数2。
	m.DeleteLine(e);
	EXPECT_EQ(m.GetLineCount(), 2);
	EXPECT_EQ(m.GetLine(CLogicInt(0)), c);
	EXPECT_EQ(m.GetLine(CLogicInt(1)), d);
	EXPECT_EQ(m.GetDocLineTop(), c);
	EXPECT_EQ(m.GetDocLineBottom(), d);

	// すべて削除する。行数0。
	m.DeleteAllLine();
	EXPECT_EQ(m.GetLineCount(), 0);
	EXPECT_EQ(m.GetLine(CLogicInt(0)), nullptr);
	EXPECT_EQ(m.GetLine(CLogicInt(1)), nullptr);
	EXPECT_EQ(m.GetDocLineTop(), nullptr);
	EXPECT_EQ(m.GetDocLineBottom(), nullptr);

	// 最後の行を DeleteLine で削除するケース。
	m.DeleteLine(m.AddNewLine());
	EXPECT_EQ(m.GetLineCount(), 0);
	EXPECT_EQ(m.GetLine(CLogicInt(0)), nullptr);
	EXPECT_EQ(m.GetLine(CLogicInt(1)), nullptr);
	EXPECT_EQ(m.GetDocLineTop(), nullptr);
	EXPECT_EQ(m.GetDocLineBottom(), nullptr);

	// A reader partition shares the pool. Clearing the main list must
	// preserve live partition data, even when the pool spans many blocks.
	CDocLineMgr partition;
	partition.SetMemoryResource(m.GetMemoryResource());
	auto* retained = partition.AddNewLine();
	retained->SetDocLineString(L"retained", 8, false);
	for (int i = 0; i < 4096; ++i) m.AddNewLine();
	MEMORY_BASIC_INFORMATION block{};
	ASSERT_NE(0u, ::VirtualQuery(retained, &block, sizeof(block)));
	ASSERT_EQ(MEM_COMMIT, block.State);
	void* const firstBlock = block.AllocationBase;
	m.DeleteAllLine();
	EXPECT_STREQ(L"retained", partition.GetDocLineTop()->GetPtr());

	// Recycle a slot while the partition still owns its line, then retire
	// all blocks without destroying either manager or the shared resource.
	m.AddNewLine();
	partition.DeleteAllLine();
	ASSERT_NE(0u, ::VirtualQuery(firstBlock, &block, sizeof(block)));
	EXPECT_EQ(MEM_COMMIT, block.State);
	m.DeleteAllLine();
	ASSERT_NE(0u, ::VirtualQuery(firstBlock, &block, sizeof(block)));
	EXPECT_EQ(MEM_FREE, block.State);
	partition.AddNewLine()->SetDocLineString(L"again", 5, false);
	partition.AddNewLine()->SetDocLineString(L"moved", 5, false);
	ASSERT_EQ(partition.GetLine(CLogicInt(0)), partition.GetDocLineTop());
	m.AppendAsMove(partition);
	EXPECT_EQ(partition.GetCachedLine(CLogicInt(0)), nullptr);
	EXPECT_EQ(partition.ReadNextLine(), nullptr);
	EXPECT_STREQ(L"again", m.GetDocLineTop()->GetPtr());
	EXPECT_EQ(reader.GetNextLinrStr(&length), nullptr);
	EXPECT_EQ(length, 0);
}

TEST(CDocLineMgr, RandomAccess)
{
	std::array<CDocLine*, 100> lines;
	CDocLineMgr m;
	for (int i = 0; i < lines.size(); ++i)
		lines[i] = m.AddNewLine();

	EXPECT_EQ(m.GetLine(CLogicInt(10)), lines[10]);
	EXPECT_EQ(m.GetLine(CLogicInt(90)), lines[90]);
	EXPECT_EQ(m.GetLine(CLogicInt(60)), lines[60]);
	EXPECT_EQ(m.GetLine(CLogicInt(70)), lines[70]);

	// Editing earlier in the list must not reuse the cached node at its old index.
	auto* inserted = m.InsertNewLine(lines[20]);
	EXPECT_EQ(m.GetLine(CLogicInt(70)), lines[69]);
	EXPECT_EQ(m.GetLine(CLogicInt(71)), lines[70]);
	m.DeleteLine(inserted);
	EXPECT_EQ(m.GetLine(CLogicInt(71)), lines[71]);
	EXPECT_EQ(m.GetLine(CLogicInt(70)), lines[70]);

	// Failed lookups leave the sequential position alone. Removing a cached
	// line and then its successor must not expose either recycled slot.
	EXPECT_EQ(m.GetLine(CLogicInt(-1)), nullptr);
	EXPECT_EQ(m.GetLine(CLogicInt(100)), nullptr);
	EXPECT_EQ(m.ReadNextLine(), lines[71]);
	m.DeleteLine(lines[70]);
	m.DeleteLine(lines[72]);
	m.AddNewLine();
	EXPECT_EQ(m.ReadNextLine(), lines[73]);
	EXPECT_EQ(m.GetLine(CLogicInt(70)), lines[71]);
	EXPECT_EQ(m.GetLine(CLogicInt(71)), lines[73]);
}
