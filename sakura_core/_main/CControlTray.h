/*!	@file
	@brief 常駐部

	タスクトレイアイコンの管理，タスクトレイメニューのアクション，
	MRU、キー割り当て、共通設定、編集ウィンドウの管理など

	@author Norio Nakatani
	@date 1998/05/13 新規作成
	@date 2001/06/03 N.Nakatani grep単語単位で検索を実装するときのためにコマンドラインオプションの処理追加
	@date 2007/10/23 kobake     クラス名、ファイル名変更: CEditApp→CControlTray
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000, jepro
	Copyright (C) 2001, Stonee, aroka, genta
	Copyright (C) 2002, MIK, YAZAKI, aroka
	Copyright (C) 2003, genta
	Copyright (C) 2006, ryoji
	Copyright (C) 2007, ryoji
	Copyright (C) 2018-2026, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CCONTROLTRAY_E9E24D69_3511_4EC1_A29A_1D119F68004A_H_
#define SAKURA_CCONTROLTRAY_E9E24D69_3511_4EC1_A29A_1D119F68004A_H_
#pragma once

#include <Windows.h>
#include <cstdint>
#include <memory>
#include "cxx/WindowMessage.hpp"
#include "uiparts/CMenuDrawer.h"
#include "util/WindowTimer.h"
#include "uiparts/CImageListMgr.h" // 2002/2/10 aroka
#include "dlg/CDlgGrep.h" // 2002/2/10 aroka

struct SLoadInfo;
struct EditInfo;
struct DLLSHAREDATA;
class CProjectWindowLaunch;
class CPropertyManager;
class CShareData;

enum class EOpenNewEditorOutcome : std::uint8_t {
	Succeeded,
	Failed,
	FailedChildStopped,
	FailedChildOwnershipTransferred,
};

//! A failed handshake can leave a live successor using the staged workspace.
//! Its sole observation handle follows the result through modal reentry, then
//! passes to the process-lifetime owner, including during stack unwinding.
class OpenNewEditorResult final {
public:
	OpenNewEditorResult() = default;
	[[nodiscard]] bool Succeeded() const noexcept { return m_outcome == EOpenNewEditorOutcome::Succeeded; }
	[[nodiscard]] bool ChildUnresolved() const noexcept { return static_cast<bool>(m_unresolved); }

private:
	friend class CControlTray;

	struct RetainOnExit {
		void operator()(HANDLE process) const noexcept;
	};
	EOpenNewEditorOutcome m_outcome = EOpenNewEditorOutcome::Failed;
	std::unique_ptr<void, RetainOnExit> m_unresolved;
};

//!	常駐部の管理
/*!
	タスクトレイアイコンの管理，タスクトレイメニューのアクション，
	MRU、キー割り当て、共通設定、編集ウィンドウの管理など
	
	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
*/
class CControlTray
{
private:
	/*!
	 * トレイアイコン再登録要求のメッセージID。
	 *
	 * Windows エクスプローラーが再起動したときに送出される。
	 *
	 * 独自メッセージは、システムグローバルな領域に登録される。
	 * 同じ名前に対しては、同じメッセージIDが返される仕様なので
	 * init only のグローバル定数とみなすことができる。
	 *
	 * @date 2001/04/24 genta
	 */
	static inline const UINT gm_uMsgTaskbarCreated = ::RegisterWindowMessageW(L"TaskbarCreated");

public:
	/*
	||  Constructors
	*/
	//! The control process initializes the mapping before creation and owns it through tray destruction.
	explicit CControlTray(CShareData& owner);
	~CControlTray();

	/*
	|| メンバ関数
	*/
	cxx::WindowMessage::Handle Create(HINSTANCE hInstance);	/* 作成 */
	bool CreateTrayIcon();	// 20010412 by aroka
	LRESULT DispatchEvent(cxx::WindowMessage::Handle hWnd, UINT Msg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam);	/* メッセージ処理 */

	void	ExecCommand(cxx::WindowMessage::Handle hWnd, EFunctionCode funcCode);

	void	MessageLoop() const;	/* メッセージループ */
	void OnDestroy( void );		/* WM_DESTROY 処理 */	// 2006.07.09 ryoji
	int	CreatePopUpMenu_L( void );	/* ポップアップメニュー(トレイ左ボタン) */
	int	CreatePopUpMenu_R( void );	/* ポップアップメニュー(トレイ右ボタン) */

	//ウィンドウ管理
	static bool OpenNewEditor(							//!< 新規編集ウィンドウの追加 ver 0
		HINSTANCE			hInstance,					//!< [in] インスタンスID (実は未使用)
		cxx::WindowMessage::Handle				hWndParent,					//!< [in] 親ウィンドウハンドル．エラーメッセージ表示用
		const SLoadInfo&	sLoadInfo,					//!< [in]
		const WCHAR*		szCmdLineOption	= nullptr,		//!< [in] 追加のコマンドラインオプション
		bool				sync			= false,	//!< [in] trueなら新規エディタの起動まで待機する
		const WCHAR*		pszCurDir		= nullptr,		//!< [in] 新規エディタのカレントディレクトリ
		bool				bNewWindow		= false,		//!< [in] 新規エディタをウインドウで開く
		bool				terminateOnSyncFailure = false
	);
	//! Typed Workspace transition path.  When child quiescence cannot be proven,
	//! the caller retains its staged file while the result keeps the process alive.
	static OpenNewEditorResult OpenNewEditorWithResult(
		HINSTANCE hInstance,
		cxx::WindowMessage::Handle hWndParent,
		const SLoadInfo& sLoadInfo,
		const WCHAR* szCmdLineOption = nullptr,
		bool sync = false,
		const WCHAR* pszCurDir = nullptr,
		bool bNewWindow = false,
		bool terminateOnSyncFailure = false,
		CProjectWindowLaunch* project = nullptr
	);
	static bool OpenNewEditor2(						//!< 新規編集ウィンドウの追加 ver 1
		HINSTANCE		hInstance,
		cxx::WindowMessage::Handle			hWndParent,
		const EditInfo*	pfi,
		bool			bViewMode,
		bool			sync		= false,
		bool			bNewWindow	= false
	);
	static void ActiveNextWindow(cxx::WindowMessage::Handle hwndParent);
	static void ActivePrevWindow(cxx::WindowMessage::Handle hwndParent);

	static BOOL CloseAllEditor( BOOL bCheckConfirm, cxx::WindowMessage::Handle hWndFrom, BOOL bExit, int nGroup );	/* すべてのウィンドウを閉じる */	//Oct. 7, 2000 jepro 「編集ウィンドウの全終了」という説明を左記のように変更	// 2006.12.25, 2007.02.13 ryoji 引数追加
	static void TerminateApplication( cxx::WindowMessage::Handle hWndFrom );	/* サクラエディタの全終了 */	// 2006.12.25 ryoji 引数追加

public:
	cxx::WindowMessage::Handle GetTrayHwnd() const{ return m_hWnd; }

	/*
	|| 実装ヘルパ系
	*/
	static void DoGrepCreateWindow(HINSTANCE hinst, cxx::WindowMessage::Handle, CDlgGrep& cDlgGrep);
protected:
	void	DoGrep();	//Stonee, 2001/03/21
	BOOL TrayMessage(DWORD message, HICON icon, const WCHAR* tip) const;
	void RegisterTrayHotKey();
	void OnNewEditor(bool bNewWindow); //!< 2003.05.30 genta 新規ウィンドウ作成処理を切り出し


private:
	CShareData& m_owner;
	DLLSHAREDATA* const m_pShareData;
	sakura::win32::WindowTimer m_editCheckTimer;
	WORD m_hotKeyMods{};
	WORD m_hotKeyCode{};
	bool m_leftDoubleClick{};
	int CleanupInvalidEditWindows(bool requestShutdownWhenEmpty);
	bool	OnSetTypeSetting(size_t index);
	bool	OnGetTypeSetting(size_t index);
	bool	OnAddTypeSetting(size_t index);
	bool	OnDelTypeSetting(size_t index);

public:	// テストできないのでアクセス権変更
	/*
	|| メンバ変数
	*/
	CMenuDrawer		m_cMenuDrawer;
	std::unique_ptr<CPropertyManager> m_pcPropertyManager;
	bool			m_bUseTrayMenu = false;			//トレイメニュー表示中
	HINSTANCE		m_hInstance = nullptr;
	cxx::WindowMessage::Handle			m_hWnd = nullptr;
	BOOL			m_bCreatedTrayIcon = FALSE;		//!< トレイにアイコンを作った

	CDlgGrep		m_cDlgGrep;				// Jul. 2, 2001 genta
	int				m_nCurSearchKeySequence = -1;

	CImageListMgr	m_hIcons;

	SFilePath		m_szLanguageDll;
};

#endif /* SAKURA_CCONTROLTRAY_E9E24D69_3511_4EC1_A29A_1D119F68004A_H_ */
