/*!	@file
	@brief ファイルの自動保存

	@author genta
	@date 2000
*/
/*
	Copyright (C) 2000-2001, genta
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CAUTOSAVEAGENT_AB1DD112_42B8_4A93_8E04_C2889F16DC53_H_
#define SAKURA_CAUTOSAVEAGENT_AB1DD112_42B8_4A93_8E04_C2889F16DC53_H_
#pragma once

#include <Windows.h>
#include <functional>
#include <utility>
#include "_main/global.h"
#include "doc/CDocListener.h"

struct CommonSetting_Backup;

/*! @class CPassiveTimer CAutoSave.h
	基準時刻からの経過時間が設定間隔を過ぎたかどうかを判定する。
	頻繁に呼び出されるタイマーが既に別の場所にあるとき、それよりも間隔が広くて
	間隔の厳密さが要求されない用途に利用可能。
	ファイルの自動保存で使っている。
	@author genta
*/
class CPassiveTimer {
public:
	explicit CPassiveTimer(std::function<DWORD()> tick = ::GetTickCount) : m_tick(std::move(tick)) {}

	//! 無効から有効に変わる時だけ、次の実行までの時間を測り直す。
	void Configure(const CommonSetting_Backup& settings);

	//! 保存中の設定変更はそのまま残す。例外や再入があっても次回は終了時刻から測る。
	template<class Action>
	void RunIfDue(Action&& action)
	{
		if (m_running || !m_enabled || m_tick() - m_lastTick < m_interval) return;
		class Run final {
		public:
			explicit Run(CPassiveTimer& timer) : m_timer(timer) { m_timer.m_running = true; }
			~Run()
			{
				m_timer.m_lastTick = m_timer.m_tick();
				m_timer.m_running = false;
			}
			Run(const Run&) = delete;
			Run& operator=(const Run&) = delete;
		private:
			CPassiveTimer& m_timer;
		} run(*this);
		std::forward<Action>(action)();
	}

private:
	std::function<DWORD()> m_tick;
	DWORD m_lastTick = 0;
	DWORD m_interval = 0;
	bool m_enabled = false;
	bool m_running = false;
};

class CAutoSaveAgent : public CDocListenerEx{
public:
	void CheckAutoSave();
	void ReloadAutoSaveParam();	//!< 設定をSharedAreaから読み出す

private:
	CPassiveTimer m_cPassiveTimer;
};
#endif /* SAKURA_CAUTOSAVEAGENT_AB1DD112_42B8_4A93_8E04_C2889F16DC53_H_ */
