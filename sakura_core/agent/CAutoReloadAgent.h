/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CAUTORELOADAGENT_6340340B_4677_4748_8240_689427F4AE3D_H_
#define SAKURA_CAUTORELOADAGENT_6340340B_4677_4748_8240_689427F4AE3D_H_
#pragma once

#include "doc/CDocListener.h"

// ファイルが更新された場合に再読込を行うかどうかのフラグ
enum WatchUpdate {
	WU_QUERY,	//!< 再読込を行うかどうかダイアログボックスで問い合わせる
	WU_NOTIFY,	//!< 更新されたことをステータスバーで通知
	WU_NONE,	//!< 更新監視を行わない
	WU_AUTOLOAD,//!< 更新され未編集の場合に再ロード
};

class CAutoReloadAgent : public CDocListenerEx{
public:
	CAutoReloadAgent();
	void OnAfterSave(const SSaveInfo& sSaveInfo) override;

	// A modal reload and each nested save own one pause. Unwinding one of
	// those operations must never lift another operation's pause.
	class WatchPause final {
	public:
		explicit WatchPause(CAutoReloadAgent& watcher) noexcept : m_watcher(watcher) { ++m_watcher.m_nPauseCount; }
		WatchPause(const WatchPause&) = delete;
		WatchPause& operator=(const WatchPause&) = delete;
		~WatchPause() { --m_watcher.m_nPauseCount; }
	private:
		CAutoReloadAgent& m_watcher;
	};
	[[nodiscard]] bool IsPausing() const noexcept { return m_nPauseCount > 0; }

	void ResetWatchMode() noexcept { m_eWatchUpdate = WU_QUERY; m_nDelayCount = 0; }
	void CheckFileTimeStamp();	// ファイルのタイムスタンプのチェック処理

private:
	bool CanCheckActiveDocument() const;
	bool _IsFileUpdatedByOther(FILETIME* pNewFileTime) const;

	WatchUpdate m_eWatchUpdate;	//!< 更新監視方法
	int m_nPauseCount;	//これが1以上の場合は監視をしない
	int m_nDelayCount;	//未編集で再ロード時の遅延カウンタ
};
#endif /* SAKURA_CAUTORELOADAGENT_6340340B_4677_4748_8240_689427F4AE3D_H_ */
