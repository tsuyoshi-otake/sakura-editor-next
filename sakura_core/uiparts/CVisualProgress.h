/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CVISUALPROGRESS_A9390FAB_E0F3_4EA2_8A6C_1ACB3143DD3F_H_
#define SAKURA_CVISUALPROGRESS_A9390FAB_E0F3_4EA2_8A6C_1ACB3143DD3F_H_
#pragma once

#include <memory>
#include "doc/CDocListener.h"
#include "cxx/WindowMessage.hpp"
#include "util/design_template.h"
class CWaitCursor;
class CEditWnd;

class CVisualProgress final : public CDocListenerEx, public CProgressListener{
public:
	//コンストラクタ・デストラクタ
	CVisualProgress();
	~CVisualProgress() override;

	//ロード前後
	void OnBeforeLoad(SLoadInfo* sLoadInfo) override;
	void OnAfterLoad(const SLoadInfo& sLoadInfo) override;
	ELoadFinalizationStatus OnFinalLoad(ELoadResult result) override;

	//セーブ前後
	void OnBeforeSave(const SSaveInfo& sSaveInfo) override;
	void OnFinalSave(ESaveResult eSaveResult) override;

	//プログレス受信
	void OnProgress(int nPer) override;

private:
	[[nodiscard]] CEditWnd* FindOwner() const noexcept;
	[[nodiscard]] bool StillOwnsControl(const CEditWnd* expected, cxx::WindowMessage::Handle control) const noexcept;
	[[nodiscard]] bool FileOperationActive() const noexcept { return m_loading || m_saving; }
	void Begin(bool& active);
	void End(bool& active);

	std::unique_ptr<CWaitCursor> m_pcWaitCursor;
	cxx::WindowMessage::Handle m_control = nullptr;
	int m_lastPercent = -1;
	bool m_loading = false;
	bool m_saving = false;

	DISALLOW_COPY_AND_ASSIGN(CVisualProgress);
};
#endif /* SAKURA_CVISUALPROGRESS_A9390FAB_E0F3_4EA2_8A6C_1ACB3143DD3F_H_ */
