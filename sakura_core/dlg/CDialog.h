/*!	@file
	@brief Dialog Box基底クラスヘッダーファイル

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2002, YAZAKI
	Copyright (C) 2003, MIK
	Copyright (C) 2005, MIK
	Copyright (C) 2006, ryoji
	Copyright (C) 2011, nasukoji
	Copyright (C) 2012, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CDIALOG_17C8C15C_881C_4C1F_B953_CB11FCC8B70B_H_
#define SAKURA_CDIALOG_17C8C15C_881C_4C1F_B953_CB11FCC8B70B_H_
#pragma once

#include "cxx/WindowMessage.hpp"
#include "cxx/ResourceHolder.hpp"
#include "env/CSakuraEnvironment.h"
#include <string>

class CRecent;
class CFontAutoDeleter;

enum EAnchorStyle
{
	ANCHOR_NONE              = 0,
	ANCHOR_LEFT              = 1,
	ANCHOR_RIGHT             = 2,
	ANCHOR_LEFT_RIGHT        = 3,
	ANCHOR_TOP               = 4,
	ANCHOR_TOP_LEFT          = 5,
	ANCHOR_TOP_RIGHT         = 6,
	ANCHOR_TOP_LEFT_RIGHT    = 7,
	ANCHOR_BOTTOM            = 8,
	ANCHOR_BOTTOM_LEFT       = 9,
	ANCHOR_BOTTOM_RIGHT      = 10,
	ANCHOR_BOTTOM_LEFT_RIGHT = 11,
	ANCHOR_TOP_BOTTOM        = 12,
	ANCHOR_TOP_BOTTOM_LEFT   = 13,
	ANCHOR_TOP_BOTTOM_RIGHT  = 14,
	ANCHOR_ALL               = 15
};

struct SAnchorList
{
	int id;
	EAnchorStyle anchor;
};

/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/
/*!
	@brief ダイアログウィンドウを扱うクラス

	ダイアログボックスを作るときにはここから継承させる．

	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
*/
class CDialog : protected env::ShareDataClient {

	using Me = CDialog;

public:
	/*
	||  Constructors
	*/
	explicit CDialog( bool bSizable = false, bool bCheckShareData = true );
	CDialog(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CDialog(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	virtual ~CDialog();
	/*
	||  Attributes & Operations
	*/
	// WM_INITDIALOG binds only this dialog. Derived dialogs own their typed inputs.
	virtual INT_PTR DispatchEvent(cxx::WindowMessage::Handle dialog, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long value);
	INT_PTR DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent, int resource);
	cxx::WindowMessage::Handle DoModeless(HINSTANCE instance, cxx::WindowMessage::Handle parent,
		int resource, int show);
	cxx::WindowMessage::Handle DoModeless(HINSTANCE instance, cxx::WindowMessage::Handle parent,
		LPCDLGTEMPLATE layout, int show);
	void CloseDialog(INT_PTR nModalRetVal);

	//! GetHwnd() is already bound. Call the base after preparing the controls.
	virtual BOOL OnInitDialog();
	virtual void SetDialogPosSize();
	virtual BOOL OnDestroy( void );
	virtual BOOL OnNotify([[maybe_unused]] NMHDR* pNMHDR) { return FALSE; }
	virtual BOOL OnSize(bool maximized = false);
	virtual BOOL OnMinMaxInfo(MINMAXINFO&) { return FALSE; }
	virtual BOOL OnDrawItem(const DRAWITEMSTRUCT&) { return TRUE; }
	virtual HBRUSH OnListBoxColor(cxx::WindowMessage::Handle, HDC) { return nullptr; }
	virtual BOOL OnTimer(UINT_PTR) { return TRUE; }
	virtual int GetData( void ){return 1;}/* ダイアログデータの取得 */
	virtual void SetData( void ){return;}/* ダイアログデータの設定 */
	virtual BOOL OnBnClicked(int wID);
	virtual BOOL OnStnClicked( [[maybe_unused]] int wID ) { return FALSE; }
	//! WM_COMMAND identifies a control by both its actual source and its dialog ID.
	struct ControlSource final {
		constexpr ControlSource(cxx::WindowMessage::Handle source, int controlId) noexcept
			: sender(source), id(controlId) {}
		const cxx::WindowMessage::Handle sender;
		const int id;
	};
	virtual BOOL OnEnChange(ControlSource) { return FALSE; }
	virtual BOOL OnEnSetFocus(ControlSource) { return FALSE; }
	virtual BOOL OnEnKillFocus(ControlSource) { return FALSE; }
	virtual BOOL OnLbnSelChange(ControlSource) { return FALSE; }
	virtual BOOL OnLbnDblclk(int) { return FALSE; }
	virtual BOOL OnCbnSelChange(ControlSource) { return FALSE; }
	virtual BOOL OnCbnEditChange(ControlSource) { return FALSE; }
	virtual BOOL OnCbnDropDown(ControlSource control);
	static BOOL OnCbnDropDown(cxx::WindowMessage::Handle combo, bool scrollBar);
	virtual BOOL OnCbnSelEndOk(ControlSource control);

	virtual BOOL OnActivate(bool) { return FALSE; }
	virtual BOOL OnContextMenu(cxx::WindowMessage::Handle source, POINT screen);
	virtual LPVOID GetHelpIdTable(void);	//@@@ 2002.01.18 add

	void ResizeItem(const SAnchorList& control, const POINT& original, const POINT& current,
		const RECT& originalRect, bool update = true);
	void GetItemClientRect(int id, RECT& rect);

	//! @brief コンボボックスに履歴削除・単語削除の機能を追加する
	//!
	//! @param hwndCtl コンボボックスのハンドル。CBS_DROPDOWNLISTスタイルのコンボボックスには対応していません。
	//! @param recent 編集コントロールが破棄されるまで有効な履歴
	static void SetComboBoxDeleter(cxx::WindowMessage::Handle combo, CRecent& recent);
public:

	static bool DirectoryUp(WCHAR* szDir);

public:
	[[nodiscard]] cxx::WindowMessage::Handle GetHwnd() const noexcept { return m_hWnd; }

protected:
	HINSTANCE		m_hInstance = nullptr;	/* アプリケーションインスタンスのハンドル */
	cxx::WindowMessage::Handle m_hwndParent = nullptr;	/* オーナーウィンドウのハンドル */
private:
	static LRESULT CALLBACK SubEditProc(cxx::WindowMessage::Handle edit, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long value, UINT_PTR subclass, DWORD_PTR context);
	static INT_PTR CALLBACK DialogProc(cxx::WindowMessage::Handle dialog, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long value);
	void PrepareDialog(HINSTANCE instance, cxx::WindowMessage::Handle parent, bool modal) noexcept;
	cxx::WindowMessage::Handle ShowModeless(cxx::WindowMessage::Handle created, int show);
	BOOL OnCommand(int id, int notification, cxx::WindowMessage::Handle source);
	BOOL OnPopupHelp(const HELPINFO& help);
	cxx::WindowMessage::Handle m_hWnd = nullptr;
	bool m_receiveNotifications = false;
	HFONT			m_hFontDialog = nullptr;	// ダイアログに設定されているフォント(破棄禁止)
	cxx::ResourceHolder<&::DestroyWindow> m_sizeBox;
	const bool m_bSizable;		// 構築時に決まるサイズ変更の可否

protected:
	BOOL			m_bModal = FALSE;
	int				m_nShowCmd = SW_SHOW;		//	最大化/最小化
	int				m_nWidth = -1;
	int				m_nHeight = -1;
	int				m_xPos = -1;
	int				m_yPos = -1;
	//! Shared settings store screen bounds while the dialog keeps an origin and size.
	void RestoreSavedBounds(RECT bounds) noexcept;
	void SaveBounds(RECT& bounds) const noexcept;
	//! WINDOWPLACEMENT はタスクバーの位置を除いたワークスペース座標を使う。
	void FitToWorkspace(const RECT& monitor, const RECT& work) noexcept;

	void CreateSizeBox( void );
	//! Only dialogs which need callbacks during setup opt in before the base call.
	void EnableDialogNotifications() noexcept { m_receiveNotifications = true; }
	static BOOL LimitResize(MINMAXINFO& limits, POINT initial, POINT maxScale) noexcept;
	static POINT MessagePoint(cxx::WindowMessage::Long packed) noexcept;

	[[nodiscard]] cxx::WindowMessage::Handle GetItemHwnd(int id) const noexcept
	{
		return m_hWnd ? ::GetDlgItem(m_hWnd, id) : nullptr;
	}

	// コントロールに画面のフォントを設定	2012/11/27 Uchi
	void SetMainFont(int id, CFontAutoDeleter& owner);
	// このダイアログに設定されているフォントを取得
	HFONT GetDialogFont() { return m_hFontDialog; }
};

class CEditDoc;
class CEditView;

//! The editor owns the document throughout the modeless session. Its panes can
//! detach during callbacks, so only resolve a view through the owning document.
class CModelessViewDialog : public CDialog
{
public:
	void ChangeView(CEditView& source) noexcept;
protected:
	[[nodiscard]] CEditView* BoundView() const noexcept;
	void RefreshHistoryCombo(int id, const std::wstring& text);
	[[nodiscard]] cxx::WindowMessage::Handle ShowForView(HINSTANCE instance,
		cxx::WindowMessage::Handle parent, int resource, int show);
	BOOL OnDestroy() override;
private:
	void ClearView() noexcept;
	CEditDoc* m_sourceDocument = nullptr;
	const CEditView* m_sourceView = nullptr;
};

#endif /* SAKURA_CDIALOG_17C8C15C_881C_4C1F_B953_CB11FCC8B70B_H_ */
