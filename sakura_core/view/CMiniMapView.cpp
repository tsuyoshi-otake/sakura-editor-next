/*! @file */
/*
	Copyright (C) 2012, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "view/CMiniMapView.h"

#include "window/CEditWnd.h"

BOOL CMiniMapView::Create()
{
	auto& frame = Frame();
	if (!frame.GetDocument() || !frame.GetHwnd()) return FALSE;
	return CEditView::Create(frame.GetHwnd(), frame.GetDocument(), -1, FALSE, true);
}