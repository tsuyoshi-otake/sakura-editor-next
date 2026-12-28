/*! @file
	@brief ファイルの自動保存

	@author genta
	@date 2000
*/
/*
	Copyright (C) 2000-2001, genta
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib

*/
#include "StdAfx.h"
#include "agent/CAutoSaveAgent.h"
#include "doc/CEditDoc.h"
#include "env/CommonSetting.h"
#include <sakura/shareddata/SharedDataCapabilities.h>

//	From Here Aug. 21, 2000 genta
//
//	自動保存を行うかどうかのチェック
//
void CAutoSaveAgent::CheckAutoSave()
{
	m_cPassiveTimer.RunIfDue([this] {
		auto* doc = GetListeningDoc();
		if (!doc || !doc->m_cDocEditor.IsModified()) return;
		// 名前のない文書は自動保存時に保存ダイアログを開かない。
		if (!doc->m_cDocFile.GetFilePathClass().IsValidPath()) return;
		doc->m_cDocFileOperation.FileSave();
	});
}

void CAutoSaveAgent::ReloadAutoSaveParam()
{
	m_cPassiveTimer.Configure(legacy::shareddata::RequireSharedDataCapabilities().Settings().BackupSettings());
}

void CPassiveTimer::Configure(const CommonSetting_Backup& settings)
{
	constexpr int millisecondsPerMinute = 60 * 1000;
	constexpr int maxMinutes = INT_MAX / millisecondsPerMinute;
	static_assert(maxMinutes == 35791);

	const auto minutes = std::clamp(settings.GetAutoBackupInterval(), 1, maxMinutes);
	m_interval = static_cast<DWORD>(minutes * millisecondsPerMinute);
	const bool enable = settings.IsAutoBackupEnabled();
	if (enable && !m_enabled) m_lastTick = m_tick();
	m_enabled = enable;
}
