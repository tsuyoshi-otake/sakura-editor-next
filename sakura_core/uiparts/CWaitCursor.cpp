/*!	@file
	@brief 砂時計カーソル

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include "CWaitCursor.h"

/*!
	現在のカーソルを保存し、カーソルを砂時計にする
*/
CWaitCursor::CWaitCursor(cxx::WindowMessage::Handle owner, bool enable)
	: m_bEnable(enable)
{
	if (!enable) return;
	// Nested waits on the same window borrow the outer scope's capture.
	if (owner && ::GetCapture() != owner) {
		::SetCapture(owner);
		if (::GetCapture() == owner) m_capture = owner;
	}
	m_hCursor = ::LoadCursor(nullptr, IDC_WAIT);
	if (m_hCursor) m_hCursorOld = ::SetCursor(m_hCursor);
}

/*!
	カーソル形状を元に戻す
*/
CWaitCursor::~CWaitCursor()
{
	if (m_capture && ::GetCapture() == m_capture) ::ReleaseCapture();
	if (m_hCursor && ::GetCursor() == m_hCursor) ::SetCursor(m_hCursorOld);
}
