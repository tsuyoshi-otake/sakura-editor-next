/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CPROPERTYMANAGER_E2156683_CAC9_4255_82A2_749A0D1D383A_H_
#define SAKURA_CPROPERTYMANAGER_E2156683_CAC9_4255_82A2_749A0D1D383A_H_
#pragma once

#include "cxx/WindowMessage.hpp"
#include "prop/CPropCommon.h"
#include "typeprop/CPropTypes.h"

class CImageListMgr;
class CMenuDrawer;

class CPropertyManager{
public:
	void Create( cxx::WindowMessage::Handle, CImageListMgr*, CMenuDrawer* );

	/*
	|| その他
	*/
	bool OpenPropertySheet( cxx::WindowMessage::Handle hWnd, int nPageNum, bool bTrayProc );	/* 共通設定 */
	bool OpenPropertySheetTypes( cxx::WindowMessage::Handle hWnd, int nPageNum, CTypeConfig nSettingType );	/* タイプ別設定 */

private:
	cxx::WindowMessage::Handle m_hwndOwner = nullptr;
	CImageListMgr*	m_pImageList = nullptr;
	CMenuDrawer*	m_pMenuDrawer = nullptr;

	int				m_nPropComPageNum = -1;
	int				m_nPropTypePageNum = -1;
};
#endif /* SAKURA_CPROPERTYMANAGER_E2156683_CAC9_4255_82A2_749A0D1D383A_H_ */
