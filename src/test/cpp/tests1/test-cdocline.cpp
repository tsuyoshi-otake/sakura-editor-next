/*
	Copyright (C) 2021-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"
#include "doc/layout/CLayout.h"
#include "doc/layout/CLayoutMgr.h"
#include "doc/logic/CDocLine.h"
#include "doc/logic/CDocLineMgr.h"
#include "env/CReadManager.h"
#include <array>
#include <stdexcept>

#include <string_view>
#include <utility>

TEST(CReadManager, SelectReadThreadCount)
{
	EXPECT_EQ(1, CReadManager::SelectReadThreadCount(0, 0));
	EXPECT_EQ(1, CReadManager::SelectReadThreadCount(128 * 1024 * 1024, 0));
	EXPECT_EQ(1, CReadManager::SelectReadThreadCount(1, 64));
	EXPECT_EQ(1, CReadManager::SelectReadThreadCount(1024 * 1024, 64));
	EXPECT_EQ(2, CReadManager::SelectReadThreadCount(1024 * 1024 + 1, 64));
	EXPECT_EQ(4, CReadManager::SelectReadThreadCount(16 * 1024 * 1024, 4));
	EXPECT_EQ(8, CReadManager::SelectReadThreadCount(128 * 1024 * 1024, 64));
}

TEST(CReadManager, LaunchFailureCancelsAndCollectsOnlyAcceptedWorkers)
{
	CReadManager::PartitionBatch batch;
	constexpr std::array ranges{ 4, 3, 2, 0 };
	bool observedCancel = false;
	bool mainRan = false;
	const auto launch = [&](int range, std::atomic<bool>& cancel) {
		if (range != 4) throw std::runtime_error("launch");
		return std::async(std::launch::deferred, [&]() -> EConvertResult {
			observedCancel = cancel.load();
			throw std::logic_error("later worker failure");
		});
	};
	const auto main = [&](int, std::atomic<bool>&) {
		mainRan = true;
		return RESULT_COMPLETE;
	};
	EXPECT_THROW((void)batch.Run(ranges, launch, main), std::runtime_error);
	EXPECT_FALSE(mainRan);
	EXPECT_TRUE(observedCancel);
	EXPECT_EQ(1, batch.Started());
	EXPECT_EQ(1, batch.Collected());
}

TEST(CReadManager, RejectsAWorkerWithoutAResultBeforeStartingMain)
{
	CReadManager::PartitionBatch batch;
	constexpr std::array ranges{ 1, 0 };
	const auto launch = [](int, std::atomic<bool>&) {
		return std::future<EConvertResult>{};
	};
	bool mainRan = false;
	const auto main = [&](int, std::atomic<bool>&) {
		mainRan = true;
		return RESULT_COMPLETE;
	};
	EXPECT_THROW((void)batch.Run(ranges, launch, main), std::future_error);
	EXPECT_FALSE(mainRan);
	EXPECT_EQ(0, batch.Started());
	EXPECT_EQ(0, batch.Collected());
}

TEST(CReadManager, MainFailureDrainsEveryWorkerAndPreservesTheFirstException)
{
	CReadManager::PartitionBatch batch;
	constexpr std::array ranges{ 6, 2, 0 };
	int canceledWorkers = 0;
	const auto launch = [&](int range, std::atomic<bool>& cancel) {
		return std::async(std::launch::deferred, [&, range] {
			if (cancel.load()) ++canceledWorkers;
			if (range == 6) throw std::logic_error("worker");
			return RESULT_COMPLETE;
		});
	};
	const auto main = [](int, std::atomic<bool>&) -> EConvertResult {
		throw std::runtime_error("main");
	};
	EXPECT_THROW((void)batch.Run(ranges, launch, main), std::runtime_error);
	EXPECT_EQ(2, canceledWorkers);
	EXPECT_EQ(2, batch.Started());
	EXPECT_EQ(2, batch.Collected());
}

TEST(CReadManager, WorkerFailureStopsPublicationAndStillCollectsLaterWorkers)
{
	CReadManager::PartitionBatch batch;
	constexpr std::array ranges{ 5, 3, 1 };
	bool canceled = false;
	const auto launch = [&](int range, std::atomic<bool>& cancel) {
		return std::async(std::launch::deferred, [&, range] {
			if (range == 5) throw std::runtime_error("worker");
			canceled = cancel.load();
			return RESULT_LOSESOME;
		});
	};
	const auto main = [](int range, std::atomic<bool>&) {
		EXPECT_EQ(1, range);
		return RESULT_COMPLETE;
	};
	EXPECT_THROW((void)batch.Run(ranges, launch, main), std::runtime_error);
	EXPECT_TRUE(canceled);
	EXPECT_EQ(2, batch.Started());
	EXPECT_EQ(2, batch.Collected());
}

TEST(CReadManager, CancellationOutranksLossAndAnEmptyReadResetsTheCounts)
{
	CReadManager::PartitionBatch batch;
	constexpr std::array ranges{ 2, 0 };
	const auto launch = [](int, std::atomic<bool>&) {
		return std::async(std::launch::deferred, [] { return RESULT_LOSESOME; });
	};
	EXPECT_EQ(RESULT_FAILURE, batch.Run(ranges, launch, [](int, std::atomic<bool>&) {
		return RESULT_FAILURE;
	}));
	EXPECT_EQ(1, batch.Collected());
	EXPECT_EQ(RESULT_LOSESOME, batch.Run(ranges, launch, [](int, std::atomic<bool>&) {
		return RESULT_COMPLETE;
	}));
	EXPECT_EQ(RESULT_COMPLETE, batch.Run({}, {}, {}));
	EXPECT_EQ(0, batch.Started());
	EXPECT_EQ(0, batch.Collected());
}

TEST(CDocLine, WrappedLayoutBorrowsOnlyTheRequestedLogicalSegment)
{
	CDocLine line;
	line.SetDocLineString(L"abcd", 4, false);
	CLayoutMgr manager;
	CLayout layout(&line, CLogicPoint(2, 7), CLogicInt(2), COLORIDX_TEXT, CLayoutInt(0), nullptr);
	EXPECT_EQ(CLogicInt(-1), CLayout::GetLogicLineNo_Safe(nullptr));
	EXPECT_EQ(CLogicInt(7), CLayout::GetLogicLineNo_Safe(&layout));
	EXPECT_EQ(&line, layout.GetDocLineRef());
	const auto segment = layout.GetStringRef();
	EXPECT_EQ(2, segment.GetLength());
	EXPECT_EQ(line.GetPtr() + 2, segment.GetPtr());
	EXPECT_EQ(CLayoutInt(2), layout.CalcLayoutOffset(manager));
	EXPECT_EQ(CLayoutInt(5), layout.CalcLayoutOffset(manager, CLogicInt(1), CLayoutInt(4)));
}

TEST(CDocLine, IsEmptyLine)
{
	{
		CDocLine line;
		EXPECT_TRUE(line.IsEmptyLine());
	}
	{
		CDocLine line;
		line.SetDocLineString(L"空行ではない\n", 6, false);
		EXPECT_FALSE(line.IsEmptyLine());
	}
	{
		CDocLine line;
		line.SetDocLineString(L" \t\r\n", 4, false);
		EXPECT_TRUE(line.IsEmptyLine());
	}
}

TEST(CDocLine, GetLengthWithoutEOL)
{
	{
		CDocLine line;
		EXPECT_EQ(line.GetLengthWithoutEOL(), CLogicInt(0));
	}
	{
		CDocLine line;
		line.SetDocLineString(L"改行がありません", 8, false);
		EXPECT_EQ(line.GetLengthWithoutEOL(), CLogicInt(8));
	}
	{
		CDocLine line;
		line.SetDocLineString(L"LFがあります\n", 8, false);
		EXPECT_EQ(line.GetLengthWithoutEOL(), CLogicInt(7));
	}
	{
		CDocLine line;
		line.SetDocLineString(L"CRLFがあります\r\n", 11, false);
		EXPECT_EQ(line.GetLengthWithoutEOL(), CLogicInt(9));
	}
}

TEST(CDocLine, GetPtr)
{
	{
		CDocLine line;
		EXPECT_EQ(nullptr, line.GetPtr());
	}
	{
		constexpr std::wstring_view s = L"てきとうなもじれつ";
		static_assert(std::in_range<int>(s.size()));
		CDocLine line;
		line.SetDocLineString(s.data(), static_cast<int>(s.size()), false);
		EXPECT_STREQ(line.GetPtr(), s.data());
	}
}

TEST(CDocLine, GetLengthWithEOL)
{
	{
		CDocLine line;
		EXPECT_EQ(line.GetLengthWithEOL(), CLogicInt(0));
	}
	{
		CDocLine line;
		line.SetDocLineString(L"改行がありません", 8, false);
		EXPECT_EQ(line.GetLengthWithEOL(), CLogicInt(8));
	}
	{
		CDocLine line;
		line.SetDocLineString(L"LFがあります\n", 8, false);
		EXPECT_EQ(line.GetLengthWithEOL(), CLogicInt(8));
	}
	{
		CDocLine line;
		line.SetDocLineString(L"CRLFがあります\r\n", 11, false);
		EXPECT_EQ(line.GetLengthWithEOL(), CLogicInt(11));
	}
}

TEST(CDocLine, GetDocLineStrWithEOL)
{
	{
		CDocLine line;
		line.SetDocLineString(L"もじれつ", 4, false);
		CLogicInt n(123);
		EXPECT_EQ(line.GetDocLineStrWithEOL(&n), line.GetPtr());
		EXPECT_EQ(n, line.GetLengthWithEOL());

		n = 123;
		EXPECT_EQ(CDocLine::GetDocLineStrWithEOL_Safe(&line, &n), line.GetPtr());
		EXPECT_EQ(n, line.GetLengthWithEOL());

		// USE_STRICT_INT 定義時は別の関数が呼ばれる
		int n2 = 123;
		EXPECT_EQ(line.GetDocLineStrWithEOL(&n2), line.GetPtr());
		EXPECT_EQ(n2, static_cast<int>(line.GetLengthWithEOL()));
	}
	{
		CLogicInt n(123);
		EXPECT_EQ(CDocLine::GetDocLineStrWithEOL_Safe(nullptr, &n), nullptr);
		EXPECT_EQ(n, CLogicInt(0));

		const CDocLineMgr empty;
		n = CLogicInt(123);
		EXPECT_EQ(nullptr, CDocLine::GetDocLineStrWithEOL_Safe(empty.GetLine(CLogicInt(0)), &n));
		EXPECT_EQ(CLogicInt(0), n);
	}
}

TEST(CDocLine, GetStringRefWithEOL)
{
	{
		CDocLine line;
		line.SetDocLineString(L"もじれつ", 4, false);
		CStringRef ref = line.GetStringRefWithEOL();
		EXPECT_EQ(ref.GetPtr(), line.GetPtr());
		EXPECT_EQ(ref.GetLength(), line.GetLengthWithEOL());

		ref = CDocLine::GetStringRefWithEOL_Safe(&line);
		EXPECT_EQ(ref.GetPtr(), line.GetPtr());
		EXPECT_EQ(ref.GetLength(), line.GetLengthWithEOL());
	}
	{
		CStringRef ref = CDocLine::GetStringRefWithEOL_Safe(nullptr);
		EXPECT_EQ(ref.GetPtr(), nullptr);
		EXPECT_EQ(ref.GetLength(), 0);

		const CDocLineMgr empty;
		ref = CDocLine::GetStringRefWithEOL_Safe(empty.GetLine(CLogicInt(-1)));
		EXPECT_EQ(nullptr, ref.GetPtr());
		EXPECT_EQ(0, ref.GetLength());
	}
}


TEST(CDocLine, GetEol)
{
	{
		CDocLine line;
		CEol eol;
		EXPECT_EQ(line.GetEol(), eol);
	}
	{
		CDocLine line;
		line.SetDocLineString(L"\n", 1, false);
		CEol eol(EEolType::line_feed);
		EXPECT_EQ(line.GetEol(), eol);
	}
}

TEST(CDocLine, SetEol)
{
	// 改行コードを再設定するテスト
	CDocLine line;
	line.SetDocLineString(L"てすと", 3, false);
	EXPECT_STREQ(line.GetPtr(), L"てすと");

	line.SetEol(CEol(EEolType::cr_and_lf), nullptr);
	EXPECT_STREQ(line.GetPtr(), L"てすと\r\n");

	line.SetEol(CEol(EEolType::line_feed), nullptr);
	EXPECT_STREQ(line.GetPtr(), L"てすと\n");

	line.SetEol(CEol(EEolType::none), nullptr);
	EXPECT_STREQ(line.GetPtr(), L"てすと");
}

TEST(CDocLine, GetDocLineData)
{
	const CNativeW data(L"データ\n");
	CDocLine line;
	line.SetDocLineString(data, false);
	EXPECT_EQ(line._GetDocLineDataWithEOL(), data);
	EXPECT_EQ(line._GetDocLineData(), data);
}

TEST(CDocLine, SetDocLineStringMove)
{
	CNativeW data(L"データ\r\n");
	const wchar_t* originalPtr = data.GetStringPtr();

	CDocLine line;
	line.SetDocLineStringMove(&data, false);
	EXPECT_EQ(line.GetPtr(), originalPtr);
	EXPECT_EQ(line.GetEol(), CEol(EEolType::cr_and_lf));
	EXPECT_EQ(data.GetStringPtr(), nullptr);
}

TEST(CDocLine, GetPrevAndNextLine)
{
	CDocLine line;
	EXPECT_EQ(line.GetPrevLine(), nullptr);
	EXPECT_EQ(line.GetNextLine(), nullptr);

	CDocLine prev;
	CDocLine next;
	line._SetPrevLine(&prev);
	EXPECT_EQ(line.GetPrevLine(), &prev);
	line._SetNextLine(&next);
	EXPECT_EQ(line.GetNextLine(), &next);
}
