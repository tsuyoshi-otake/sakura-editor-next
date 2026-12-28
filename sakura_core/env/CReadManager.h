/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CREADMANAGER_BF5A195D_BEA1_4508_8BC7_DB5316B5B66E_H_
#define SAKURA_CREADMANAGER_BF5A195D_BEA1_4508_8BC7_DB5316B5B66E_H_
#pragma once

#include "doc/CDocListener.h" // CProgressSubject
#include "charset/CCodeBase.h" // EConvertResult
#include "io/CFileLoad.h"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <span>

class CDocLineMgr;
class CEditWnd;
class CDocFile; // doc/CDocFile.h

class CReadManager : public CProgressSubject{
public:
	//	Nov. 12, 2000 genta 引数追加
	//	Jul. 26, 2003 ryoji BOM引数追加
	//! The initiating editor supplies settings and owns errors on the UI thread.
	//! No background reader borrows its window or accesses its settings.
	EConvertResult ReadFile_To_CDocLineMgr(
		const CEditWnd& owner, CDocLineMgr& lines, const SLoadInfo& load, CDocFile& file);

	//! A batch owns cancellation until every accepted worker has been observed.
	//! Non-empty ranges are supplied in reverse file order. Only the last range
	//! runs on the calling thread. A launch or read exception is rethrown after
	//! draining all workers, with actual lifecycle counts available on failure.
	class PartitionBatch final {
	public:
		using Launcher = std::function<std::future<EConvertResult>(int, std::atomic<bool>&)>;
		using MainReader = std::function<EConvertResult(int, std::atomic<bool>&)>;
		[[nodiscard]] EConvertResult Run(std::span<const int> ranges, const Launcher& launch, const MainReader& main);
		[[nodiscard]] std::int64_t Started() const noexcept { return m_started; }
		[[nodiscard]] std::int64_t Collected() const noexcept { return m_collected; }
	private:
		std::int64_t m_started = 0;
		std::int64_t m_collected = 0;
	};

	//! Chooses the maximum number of read partitions, including the main thread.
	//! This is independent of machine state so the policy remains directly testable.
	[[nodiscard]] static int SelectReadThreadCount(
		std::size_t fileSize, unsigned int hardwareConcurrency) noexcept;

private:
	EConvertResult ReadDocument(const CEditWnd& owner, CDocLineMgr& lines, const SLoadInfo& load,
		CDocFile& file, PartitionBatch& batch);
	EConvertResult ReadLines(
		bool				bRunInMainThread,
		CFileLoad&			cFileLoad,
		CDocLineMgr&		cDocLineMgr,
		std::atomic<bool>&	bCanceled
	);
};
#endif /* SAKURA_CREADMANAGER_BF5A195D_BEA1_4508_8BC7_DB5316B5B66E_H_ */
