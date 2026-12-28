/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CBACKUPAGENT_26C06E20_DC8E_4AAD_BA63_F1872A2D7FFA_H_
#define SAKURA_CBACKUPAGENT_26C06E20_DC8E_4AAD_BA63_F1872A2D7FFA_H_
#pragma once

#include "doc/CDocListener.h"
#include "cxx/WindowMessage.hpp"

struct CommonSetting_Backup;

class CBackupAgent : public CDocListenerEx{
public:
	ECallbackResult OnPreBeforeSave(SSaveInfo* pSaveInfo) override;

	static bool FormatBackUpPath(WCHAR*, size_t, const WCHAR*, const CommonSetting_Backup&);	//!< バックアップパスの作成 2005.11.21 aroka

private:
	enum class BackupResult { Skipped, Created, Cancelled, CopyFailed };
	static BackupResult MakeBackUp(const WCHAR* target_file, const CommonSetting_Backup& settings,
		cxx::WindowMessage::Handle owner);
};

#endif /* SAKURA_CBACKUPAGENT_26C06E20_DC8E_4AAD_BA63_F1872A2D7FFA_H_ */
