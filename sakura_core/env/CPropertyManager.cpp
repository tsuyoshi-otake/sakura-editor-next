/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "env/CPropertyManager.h"
#include "env/DLLSHAREDATA.h"
#include "env/SharedDataWin32Adapter.h"
#include "env/CDocTypeManager.h"
#include "apiwrap/StdApi.h"
#include <memory>
#include "config/system_constants.h"

void CPropertyManager::Create( cxx::WindowMessage::Handle hwndOwner, CImageListMgr* pImageList, CMenuDrawer* pMenuDrawer )
{
	m_hwndOwner = hwndOwner;
	m_pImageList = pImageList;
	m_pMenuDrawer = pMenuDrawer;

	m_nPropComPageNum = -1;
	m_nPropTypePageNum = -1;
}

/*! 共通設定 プロパティシート */
bool CPropertyManager::OpenPropertySheet( cxx::WindowMessage::Handle hWnd, int nPageNum, bool bTrayProc )
{
	bool bRet;
	auto pcPropCommon = std::make_unique<CPropCommon>();
	pcPropCommon->Create( m_hwndOwner, m_pImageList, m_pMenuDrawer );

	// 2002.12.11 Moca この部分で行われていたデータのコピーをCPropCommonに移動・関数化
	// 共通設定の一時設定領域にSharaDataをコピーする
	if (!pcPropCommon->InitData()) return false;

	if( nPageNum != -1 ){
		m_nPropComPageNum = nPageNum;
	}

	/* プロパティシートの作成 */
	if (pcPropCommon->DoPropertySheet(m_nPropComPageNum, bTrayProc) > 0) {

		// 2002.12.11 Moca この部分で行われていたデータのコピーをCPropCommonに移動・関数化
		// ShareData に 設定を適用・コピーする
		// 2007.06.20 ryoji グループ化に変更があったときはグループIDをリセットする
		const bool grouped = pcPropCommon->AppliedTabsGrouped();

		// 印刷中にキーワードを上書きしないように
		const auto lock = CShareDataLockCounter::Acquire(pcPropCommon->ParentWindow());
		if (!lock) {
			m_nPropComPageNum = pcPropCommon->GetPageNum();
			return false;
		}

		// 共通設定の反映後に個別の型の更新に失敗しても、反映済みの設定は通知する。
		bRet = pcPropCommon->ApplyData();
		// note: 基本的にここで適用しないで、MYWM_CHANGESETTINGからたどって適用してください。
		// 自ウィンドウには最後に通知されます。大抵は、OnChangeSetting にあります。
		// ここでしか適用しないと、ほかのウィンドウが変更されません。

		if (grouped != pcPropCommon->AppliedTabsGrouped()) {
			CAppNodeManager::getInstance()->ResetGroupId();
		}

		/* アクセラレータテーブルの再作成 */
		legacy::shareddata::win32::NotifyRequiredTraySettingsChanged();

		/* 設定変更を反映させる */
		/* 全編集ウィンドウへメッセージをポストする */
		CAppNodeGroupHandle(0).SendMessageToAllEditors(
			MYWM_CHANGESETTING,
			0,
			PM_CHANGESETTING_ALL,
			hWnd
		);

	}else{
		bRet = false;
	}

	// 最後にアクセスしたシートを覚えておく
	m_nPropComPageNum = pcPropCommon->GetPageNum();


	return bRet;
}

/*! タイプ別設定 プロパティシート */
bool CPropertyManager::OpenPropertySheetTypes( cxx::WindowMessage::Handle hWnd, int nPageNum, CTypeConfig nSettingType )
{
	bool bRet;
	auto pcPropTypes = std::make_unique<CPropTypes>();
	pcPropTypes->Create( G_AppInstance(), m_hwndOwner );

	auto pType = std::make_unique<STypeConfig>();
	CDocTypeManager types;
	if (!types.GetTypeConfig(nSettingType, *pType)) return false;
	pcPropTypes->SetTypeData(*pType);
	// Mar. 31, 2003 genta メモリ削減のためポインタに変更しProperySheet内で取得するように

	if( nPageNum != -1 ){
		m_nPropTypePageNum = nPageNum;
	}

	/* プロパティシートの作成 */
	if (pcPropTypes->DoPropertySheet(m_nPropTypePageNum) > 0) {
		// 2013.06.10 Moca 印刷終了まで待機する
		const auto lock = CShareDataLockCounter::Acquire(pcPropTypes->GetHwndParent());
		if (!lock) {
			m_nPropTypePageNum = pcPropTypes->GetPageNum();
			return false;
		}

		pcPropTypes->GetTypeData(*pType);

		if (!types.SetTypeConfig(nSettingType, *pType)) {
			m_nPropTypePageNum = pcPropTypes->GetPageNum();
			return false;
		}

		/* アクセラレータテーブルの再作成 */
		// ::SendMessageAny( GetDllShareData().Endpoints().m_hwndTray, MYWM_CHANGESETTING,  0, PM_CHANGESETTING_ALL );

		/* 設定変更を反映させる */
		/* 全編集ウィンドウへメッセージをポストする */
		CAppNodeGroupHandle(0).SendMessageToAllEditors(
			MYWM_CHANGESETTING,
			cxx::WindowMessage::ToWord(nSettingType.GetIndex()),
			PM_CHANGESETTING_TYPE,
			hWnd
		);
		if( pcPropTypes->GetChangeKeyWordSet() ){
			CAppNodeGroupHandle(0).SendMessageToAllEditors(
				WM_COMMAND,
				MAKELONG( F_REDRAW, 0 ),
				0,
				hWnd
			);
		}

		bRet = true;
	}else{
		bRet = false;
	}

	// 最後にアクセスしたシートを覚えておく
	m_nPropTypePageNum = pcPropTypes->GetPageNum();


	return bRet;
}
