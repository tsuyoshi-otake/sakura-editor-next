/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "env/CReadManager.h"
#include "doc/CDocFile.h"
#include "CEditApp.h"	// CAppExitException
#include "window/CEditWnd.h"
#include "env/DLLSHAREDATA.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "charset/CCodeMediator.h"
#include "io/CFileLoad.h"
#include "util/window.h"
#include "CSelectLang.h"
#include "debug/StartupTrace.h"
#include <atomic>
#include <algorithm>
#include <exception>
#include <future>
#include <utility>

namespace {

constexpr std::size_t kMinimumBytesPerReadPartition = 1024 * 1024;
constexpr int kMaximumReadThreadCount = 8;

class CStartupReadMetrics final
{
public:
	explicit CStartupReadMetrics(bool worker) noexcept
		: m_worker(worker)
		, m_enabled(CStartupTrace::IsCollectingStartupDocumentMetrics())
	{
		if (m_enabled && m_worker) {
			::QueryPerformanceCounter(&m_workerStart);
		}
	}

	~CStartupReadMetrics()
	{
		if (!m_enabled) {
			return;
		}
		CStartupTrace::AccumulateStartupDocumentSubphase(
			CStartupTrace::StartupDocumentSubphase::Decode, m_decodeTicks, m_decodedLines);
		CStartupTrace::AccumulateStartupDocumentSubphase(
			CStartupTrace::StartupDocumentSubphase::LineBuild, m_lineBuildTicks, m_movedLines);
		CStartupTrace::AccumulateStartupReadTransfer(0, m_movedLines);
		if (m_worker) {
			LARGE_INTEGER end{};
			::QueryPerformanceCounter(&end);
			CStartupTrace::AccumulateStartupReadWorker(end.QuadPart - m_workerStart.QuadPart);
		}
	}

	bool IsEnabled() const noexcept { return m_enabled; }
	void AddDecode(std::int64_t ticks, bool producedLine) noexcept
	{
		m_decodeTicks += ticks;
		if (producedLine) {
			++m_decodedLines;
		}
	}
	void AddLineBuild(std::int64_t ticks) noexcept
	{
		m_lineBuildTicks += ticks;
		++m_movedLines;
	}

	CStartupReadMetrics(const CStartupReadMetrics&) = delete;
	CStartupReadMetrics& operator=(const CStartupReadMetrics&) = delete;

private:
	LARGE_INTEGER m_workerStart{};
	std::int64_t m_decodeTicks{};
	std::int64_t m_decodedLines{};
	std::int64_t m_lineBuildTicks{};
	std::int64_t m_movedLines{};
	bool m_worker{};
	bool m_enabled{};
};

}

EConvertResult CReadManager::PartitionBatch::Run(
	std::span<const int> ranges, const Launcher& launch, const MainReader& main)
{
	m_started = 0;
	m_collected = 0;
	if (ranges.empty()) return RESULT_COMPLETE;

	// The futures are also destroyed before the flag if setup itself fails.
	std::atomic<bool> canceled = false;
	std::vector<std::future<EConvertResult>> workers;
	workers.reserve(ranges.size() - 1);
	std::exception_ptr failure;
	const auto onFailure = [&]() noexcept {
		canceled.store(true);
		if (!failure) failure = std::current_exception();
	};
	EConvertResult result = RESULT_COMPLETE;
	const auto collect = [&](EConvertResult status) {
		if (status == RESULT_FAILURE) canceled.store(true);
		if (status != RESULT_COMPLETE) result = status;
	};

	// A partial launch failure skips the main partition, but not collection.
	platform::foundation::CallbackBoundary::Invoke([&] {
		for (const int range : ranges.first(ranges.size() - 1)) {
			auto worker = launch(range, canceled);
			if (!worker.valid()) throw std::future_error(std::future_errc::no_state);
			workers.push_back(std::move(worker));
			++m_started;
		}
		collect(main(ranges.back(), canceled));
	}, onFailure);
	for (auto& worker : workers) {
		platform::foundation::CallbackBoundary::Invoke([&] { collect(worker.get()); }, onFailure);
		++m_collected;
	}
	if (failure) std::rethrow_exception(failure);
	return canceled.load() ? RESULT_FAILURE : result;
}

int CReadManager::SelectReadThreadCount(
	std::size_t fileSize, unsigned int hardwareConcurrency) noexcept
{
	const auto availableThreads = (std::max)(1u, hardwareConcurrency);
	const std::size_t sizeLimitedThreads = fileSize == 0
		? 1
		: 1 + (fileSize - 1) / kMinimumBytesPerReadPartition;
	return static_cast<int>((std::min)({
		static_cast<std::size_t>(availableThreads),
		sizeLimitedThreads,
		static_cast<std::size_t>(kMaximumReadThreadCount),
	}));
}

/*!
	ファイルを読み込んで格納する（分割読み込みテスト版）
	@version	2.0
	@note	Windows用にコーディングしてある
	@retval	RESULT_COMPLETE	正常読み込み
	@retval	RESULT_LOSESOME	一部文字の変換に失敗
	@retval	RESULT_FAILURE	読み込み失敗またはキャンセル
	@date	2002/08/30 Moca 旧ReadFileを元に作成 ファイルアクセスに関する部分をCFileLoadで行う
	@date	2003/07/26 ryoji BOMの状態の取得を追加
*/
EConvertResult CReadManager::ReadFile_To_CDocLineMgr(
	const CEditWnd& owner, CDocLineMgr& lines, const SLoadInfo& load, CDocFile& file)
{
	PartitionBatch batch;
	const auto record = [&](EConvertResult result) noexcept {
		CStartupTrace::SetStartupReadWorkerLifecycle(batch.Started(), batch.Collected());
		CStartupTrace::SetStartupReadResult(
			static_cast<std::int64_t>(lines.GetLineCount()), static_cast<std::int64_t>(result));
	};
	return platform::foundation::CallbackBoundary::Invoke([&] {
		const auto result = ReadDocument(owner, lines, load, file, batch);
		record(result);
		return result;
	}, [&]() -> EConvertResult {
		// A failure during worker setup, joining or the final append must not
		// leave a partly published document or fabricate collection counts.
		const auto failure = std::current_exception();
		lines.DeleteAllLine();
		record(RESULT_FAILURE);
		std::rethrow_exception(failure);
	});
}

EConvertResult CReadManager::ReadDocument(const CEditWnd& owner, CDocLineMgr& lines,
	const SLoadInfo& sLoadInfo, CDocFile& file, PartitionBatch& batch)
{
	LPCWSTR pszPath = sLoadInfo.cFilePath.c_str();

	// 文字コード種別
	const STypeConfigMini* type = nullptr;
	if( !CDocTypeManager().GetTypeConfigMini( sLoadInfo.nType, &type ) ){
		return RESULT_FAILURE;
	}
	ECodeType	eCharCode = sLoadInfo.eCharCode;
	if (CODE_AUTODETECT == eCharCode) {
		CCodeMediator cmediator( type->Encoding() );
		eCharCode = cmediator.CheckKanjiCodeOfFile( pszPath );
	}
	if (!IsValidCodeOrCPType( eCharCode )) {
		eCharCode = type->Encoding().DefaultCode();	// 2011.01.24 ryoji デフォルト文字コード
	}
	// FileOpen replaces the type default with the marker detected on disk.
	bool bBom = type->Encoding().BomFor(eCharCode);
	file.SetCodeSet(eCharCode, bBom);

	/* 既存データのクリア */
	lines.DeleteAllLine();

	/* 処理中のユーザー操作を可能にする */
	if( !::BlockingHook( nullptr ) ){
		return RESULT_FAILURE; //######INTERRUPT
	}

	EConvertResult eRet = RESULT_COMPLETE;

	try{
		CFileLoad cfl( type->Encoding() );

		bool bBigFile;
#ifdef _WIN64
		bBigFile = true;
#else
		bBigFile = false;
#endif
		// ファイルを開く
		// ファイルを閉じるにはFileCloseメンバ又はデストラクタのどちらかで処理できます
		//	Jul. 28, 2003 ryoji BOMパラメータ追加
		cfl.FileOpen( pszPath, bBigFile, eCharCode, owner.GetShareData()->CommonSettings().m_sFile.GetAutoMIMEdecode(), &bBom );
		file.SetLoadedBom( bBom );

		/* ファイル時刻の取得 */
		FILETIME	FileTime;
		if( cfl.GetFileTime( nullptr, nullptr, &FileTime ) ){
			file.SetFileTime( FileTime );
		}

		// File size constrains parallelism before allocating per-partition state.
		// The actual line-boundary scan below can reduce this further.
		const int nThreadCount = SelectReadThreadCount(
			static_cast<std::size_t>(cfl.GetFileSize()), std::thread::hardware_concurrency());

		std::vector<CFileLoad> vecThreadFileLoads( nThreadCount );
		std::vector<CDocLineMgr> vecThreadDocLineMgrs( nThreadCount );
		std::vector<int> activePartitions;

		size_t nOffsetBegin = cfl.GetNextLineOffset( (size_t)cfl.GetFileSize() );
		for( int i = nThreadCount - 1; 0 <= i; i-- ){
			// 分担する範囲を決める
			const size_t nOffsetEnd = nOffsetBegin;
			nOffsetBegin = cfl.GetNextLineOffset( (size_t)((double)cfl.GetFileSize() / nThreadCount * i) );

			if( nOffsetBegin == nOffsetEnd ){
				continue;
			}

			vecThreadFileLoads[i].Prepare( cfl, nOffsetBegin, nOffsetEnd );
			vecThreadDocLineMgrs[i].SetMemoryResource(lines.GetMemoryResource());
			activePartitions.push_back(i);
		}

		// The lowest non-empty range remains on the calling thread. Every other
		// partition is a real line-aligned range and may run concurrently.
		const auto launchedWorkers = activePartitions.empty() ? 0 : activePartitions.size() - 1;
		CStartupTrace::SetStartupReadDecision(
			static_cast<std::int64_t>(cfl.GetFileSize()),
			static_cast<std::int64_t>(activePartitions.size()),
			static_cast<std::int64_t>(launchedWorkers));
		eRet = batch.Run(activePartitions,
			[&](int range, std::atomic<bool>& canceled) {
				return std::async(std::launch::async, &CReadManager::ReadLines, this, false,
					std::ref(vecThreadFileLoads[range]), std::ref(vecThreadDocLineMgrs[range]), std::ref(canceled));
			},
			[&](int range, std::atomic<bool>& canceled) {
				return ReadLines(true, vecThreadFileLoads[range], vecThreadDocLineMgrs[range], canceled);
			});
		if (eRet == RESULT_FAILURE) throw CAppExitException();

		// 各スレッドの処理結果を読み込み順に集約
		for( int i = 0; i < nThreadCount; i++ ){
			lines.AppendAsMove( vecThreadDocLineMgrs[i] );
		}

		cfl.FileClose();
	}
	catch(const CAppExitException&){
		//WM_QUITが発生した
		lines.DeleteAllLine();
		return RESULT_FAILURE;
	}
	catch( const CError_FileOpen& ex ){
		eRet = RESULT_FAILURE;
		if (ex.Reason() == CError_FileOpen::TOO_BIG) {
			// ファイルサイズが大きすぎる (32bit 版の場合は 2GB あたりが上限)
			ErrorMessage(
				owner.GetHwnd(),
				LS(STR_ERR_DLGDOCLM_TOOBIG),
				pszPath
			);
		}
		else if( !fexist( pszPath )){
			// ファイルがない
			ErrorMessage(
				owner.GetHwnd(),
				LS(STR_ERR_DLGDOCLM1),	//Mar. 24, 2001 jepro 若干修正
				pszPath
			);
		}
		else if( -1 == _waccess( pszPath, 4 )){
			// 読み込みアクセス権がない
			ErrorMessage(
				owner.GetHwnd(),
				LS(STR_ERR_DLGDOCLM2),
				pszPath
			 );
		}
		else{
			ErrorMessage(
				owner.GetHwnd(),
				LS(STR_ERR_DLGDOCLM3),
				pszPath
			 );
		}
	}
	catch( const CError_FileRead& ){
		eRet = RESULT_FAILURE;
		ErrorMessage(
			owner.GetHwnd(),
			LS(STR_ERR_DLGDOCLM4),
			pszPath
		 );
		/* 既存データのクリア */
		lines.DeleteAllLine();
	}

	NotifyProgress(0);
	/* 処理中のユーザー操作を可能にする */
	if( !::BlockingHook( nullptr ) ){
		lines.DeleteAllLine();
		return RESULT_FAILURE; //####INTERRUPT
	}

	return eRet;
}

/*!
	ファイルから行データを読み込む
	@param[in]		bMainThread	メインスレッドで実行しているかどうか
	@param[in]		cFileLoad	ファイル読み込みクラス
	@param[out]		cDocLineMgr	読み込んだ行データを格納
	@param[in,out]	bCanceled	処理中断フラグ
	@returns	読み込み処理結果
*/
EConvertResult CReadManager::ReadLines(
	bool				bMainThread,
	CFileLoad&			cFileLoad,
	CDocLineMgr&		cDocLineMgr,
	std::atomic<bool>&	bCanceled
)
{
	CEol			cEol;
	CNativeW		cUnicodeBuffer;
	constexpr DWORD timeInterval = 33;
	auto			nextTime = GetTickCount64() + timeInterval;
	EConvertResult	eRet = RESULT_COMPLETE;
	CStartupReadMetrics startupMetrics(!bMainThread);

	while( true ){
		LARGE_INTEGER decodeStart{};
		if (startupMetrics.IsEnabled()) {
			::QueryPerformanceCounter(&decodeStart);
		}
		const EConvertResult eRead = cFileLoad.ReadLine(&cUnicodeBuffer, &cEol);
		if (startupMetrics.IsEnabled()) {
			LARGE_INTEGER decodeEnd{};
			::QueryPerformanceCounter(&decodeEnd);
			startupMetrics.AddDecode(
				decodeEnd.QuadPart - decodeStart.QuadPart, eRead != RESULT_FAILURE);
		}
		if (eRead == RESULT_FAILURE) {
			break;
		}
		if( eRead == RESULT_LOSESOME ){
			eRet = RESULT_LOSESOME;
		}

		if( bCanceled.load() ){
			break;
		}

		LARGE_INTEGER lineBuildStart{};
		if (startupMetrics.IsEnabled()) {
			::QueryPerformanceCounter(&lineBuildStart);
		}
		CDocEditAgent(&cDocLineMgr).AddLineStrXMove(&cUnicodeBuffer);
		if (startupMetrics.IsEnabled()) {
			LARGE_INTEGER lineBuildEnd{};
			::QueryPerformanceCounter(&lineBuildEnd);
			startupMetrics.AddLineBuild(lineBuildEnd.QuadPart - lineBuildStart.QuadPart);
		}

		if( bMainThread ){
			// 経過通知
			const auto currTime = GetTickCount64();
			if( currTime >= nextTime ){
				nextTime += timeInterval;
				NotifyProgress( cFileLoad.GetPercent() );
				// 処理中のユーザー操作を可能にする
				if( !::BlockingHook( nullptr ) ){
					// 中断検知
					bCanceled.store( true );
					eRet = RESULT_FAILURE;
					break;
				}
			}
		}
	}

	return eRet;
}
