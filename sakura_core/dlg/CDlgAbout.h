/*!	@file
	@brief バージョン情報ダイアログ

	@author Norio Nakatani
	@date 1998/05/22 作成
	@date 1999/12/05 再作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000, genta
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CDLGABOUT_7F887984_7DEB_42C7_AB87_7CE7D9801700_H_
#define SAKURA_CDLGABOUT_7F887984_7DEB_42C7_AB87_7CE7D9801700_H_
#pragma once

#include "dlg/CDialog.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include <string>

class CDlgAbout final : public CDialog
{
public:
	int DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent);	/* モーダルダイアログの表示 */
protected:
	BOOL OnInitDialog() override;
	BOOL OnBnClicked(int wID) override;
	BOOL OnStnClicked(int wID) override;
	LPVOID GetHelpIdTable(void) override;	//@@@ 2002.01.18 add
private:
	// The modal dialog outlives its static controls. Each link owns its
	// underline font and uses the subclass API's per-control context slot.
	class Link final {
	public:
		void Attach(const CDlgAbout& dialog, int id);
	private:
		static LRESULT CALLBACK Proc(cxx::WindowMessage::Handle control, UINT message,
			cxx::WindowMessage::Word word, cxx::WindowMessage::Long param, UINT_PTR id, DWORD_PTR context);
		static void SizeToText(cxx::WindowMessage::Handle control, const wchar_t* text);
		cxx::ResourceHolder<&::DeleteObject, HFONT> m_font;
		bool m_highlighted = false;
	};

	std::wstring m_fullVersionInfo;
	cxx::ResourceHolder<&::DeleteObject, HFONT> m_headingFont;
	cxx::ResourceHolder<&::DeleteObject, HFONT> m_sectionFont;
	Link m_UrlUrWnd;
	Link m_UrlGitWnd;
	Link m_UrlBuildLinkWnd;
	Link m_UrlGitHubCommitWnd;
	Link m_UrlGitHubPRWnd;
};
#endif /* SAKURA_CDLGABOUT_7F887984_7DEB_42C7_AB87_7CE7D9801700_H_ */
