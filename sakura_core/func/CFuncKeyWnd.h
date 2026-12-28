/*!	@file
	@brief ファンクションキーウィンドウ

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, YAZAKI, aroka
	Copyright (C) 2006, aroka
	Copyright (C) 2007, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#ifndef SAKURA_CFUNCKEYWND_2EB0FD88_ABBB_4280_BEEA_46E8468E4550_H_
#define SAKURA_CFUNCKEYWND_2EB0FD88_ABBB_4280_BEEA_46E8468E4550_H_
#pragma once

#include "window/CWnd.h"
#include "util/WindowTimer.h"
#include "cxx/WindowMessage.hpp"
#include <array>
#include "env/CSakuraEnvironment.h"
#include "Funccode_enum.h"

class CEditDoc; // 2002/2/10 aroka

//! ファンクションキーウィンドウ
//	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
class CFuncKeyWnd final : public CWnd, private env::ShareDataClient
{
public:
	/*
	||  Constructors
	*/
	CFuncKeyWnd();
	~CFuncKeyWnd() override;
	/*
	|| メンバ関数
	*/
	cxx::WindowMessage::Handle Open(HINSTANCE, cxx::WindowMessage::Handle, CEditDoc*, bool);	/* ウィンドウ オープン */
	void Close( void );	/* ウィンドウ クローズ */
	void SizeBox_ONOFF(bool bSizeBox);	/* サイズボックスの表示／非表示切り替え */
	void Timer_ONOFF(bool bStart); /* 更新の開始／停止 20060126 aroka */
	/*
	|| メンバ変数
	*/
private:
	sakura::win32::WindowTimer m_updateTimer;
	// 20060126 aroka すべてPrivateにして、初期化順序に合わせて並べ替え
	CEditDoc*		m_pcEditDoc = nullptr;
	void RefreshKeys();
	int				m_nCurrentKeyState = -1;
	WCHAR			m_szFuncNameArr[12][256];
	std::array<cxx::WindowMessage::Handle, 12> m_hwndButtonArr{};
	HFONT			m_hFont;	/*!< 表示用フォント */
	bool			m_bSizeBox = false;
	cxx::WindowMessage::Handle m_hwndSizeBox = nullptr;
	int				m_nTimerCount = 0;
	static constexpr int kDefaultButtonGroupSize = 4;
	int				m_nButtonGroupNum; // Openで設定値を反映
	EFunctionCode	m_nFuncCodeArr[12]; // Open->CreateButtonsで毎回初期化
protected:
	/*
	|| 実装ヘルパ系
	*/
	void CreateButtons( void );	/* ボタンの生成 */
	int CalcButtonSize( void );	/* ボタンのサイズを計算 */

	/* 仮想関数 */

	/* 仮想関数 メッセージ処理 詳しくは実装を参照 */
	LRESULT OnTimer(cxx::WindowMessage::Handle, UINT, cxx::WindowMessage::Word, cxx::WindowMessage::Long) override;	// WM_TIMERタイマーの処理
	LRESULT OnCommand(cxx::WindowMessage::Handle, UINT, cxx::WindowMessage::Word, cxx::WindowMessage::Long) override;	// WM_COMMAND処理
	LRESULT OnSize(cxx::WindowMessage::Handle, UINT, cxx::WindowMessage::Word, cxx::WindowMessage::Long) override;// WM_SIZE処理
	LRESULT OnDestroy(cxx::WindowMessage::Handle, UINT, cxx::WindowMessage::Word, cxx::WindowMessage::Long) override;// WM_DESTROY処理
};
#endif /* SAKURA_CFUNCKEYWND_2EB0FD88_ABBB_4280_BEEA_46E8468E4550_H_ */
