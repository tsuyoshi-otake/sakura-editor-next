/*! @file */
/*
	Copyright (C) 2012, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CAUTOSCROLLWND_F588E196_7D77_4DFA_AAB0_A2D95FFB8849_H_
#define SAKURA_CAUTOSCROLLWND_F588E196_7D77_4DFA_AAB0_A2D95FFB8849_H_
#pragma once

#include "CWnd.h"

class CEditView;
class CMyPoint;

class CAutoScrollWnd final: public CWnd
{
public:
	CAutoScrollWnd();
	~CAutoScrollWnd() override;

	cxx::WindowMessage::Handle Create(HINSTANCE hInstance, CEditView& view, bool vertical,
		bool horizontal, const CMyPoint& point);
	void Close();
	LRESULT DispatchEvent(cxx::WindowMessage::Handle window, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long param) override;

private:
	void Paint(cxx::WindowMessage::Handle window) const;
	HBITMAP m_hCenterImg = nullptr;
	CEditView* m_cView = nullptr;
};
#endif /* SAKURA_CAUTOSCROLLWND_F588E196_7D77_4DFA_AAB0_A2D95FFB8849_H_ */
