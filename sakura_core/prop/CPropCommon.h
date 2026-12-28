/*!	@file
	@brief 共通設定ダイアログボックスの処理

	@author	Norio Nakatani
	@date 1998/12/24 新規作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000, genta, jepro
	Copyright (C) 2001, genta
	Copyright (C) 2002, YAZAKI, aroka, Moca
	Copyright (C) 2005, MIK, Moca, aroka
	Copyright (C) 2006, ryoji
	Copyright (C) 2007, genta, ryoji
	Copyright (C) 2010, Uchi
	Copyright (C) 2013, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CPROPCOMMON_82053028_AB71_4E4C_AE50_0E46E173828C_H_
#define SAKURA_CPROPCOMMON_82053028_AB71_4E4C_AE50_0E46E173828C_H_
#pragma once

#include "func/CFuncLookup.h"
#include "env/CommonSetting.h"
#include "env/CSakuraEnvironment.h"
#include <array>
#include <memory>
#include <span>
#include "util/WindowTimer.h"
#include "prop/PropertyPage.h"

struct DLLSHAREDATA;
class CImageListMgr;
class CSMacroMgr;
class CMenuDrawer;// 2002/2/10 aroka to here

/*! プロパティシート番号
	@date 2008.6.22 Uchi #define -> enum に変更	
	@date 2008.6.22 Uchi順序変更 Win,Toolbar,Tab,Statusbarの順に、File,FileName 順に
*/
enum PropComSheetOrder {
	ID_PROPCOM_PAGENUM_GENERAL = 0,		//!< 全般
	ID_PROPCOM_PAGENUM_WIN,				//!< ウィンドウ
	ID_PROPCOM_PAGENUM_MAINMENU,		//!< メインメニュー
	ID_PROPCOM_PAGENUM_TOOLBAR,			//!< ツールバー
	ID_PROPCOM_PAGENUM_TAB,				//!< タブバー
	ID_PROPCOM_PAGENUM_STATUSBAR,		//!< ステータスバー
	ID_PROPCOM_PAGENUM_EDIT,			//!< 編集
	ID_PROPCOM_PAGENUM_FILE,			//!< ファイル
	ID_PROPCOM_PAGENUM_FILENAME,		//!< ファイル名表示
	ID_PROPCOM_PAGENUM_BACKUP,			//!< バックアップ
	ID_PROPCOM_PAGENUM_FORMAT,			//!< 書式
	ID_PROPCOM_PAGENUM_GREP,			//!< 検索
	ID_PROPCOM_PAGENUM_KEYBOARD,		//!< キー割り当て
	ID_PROPCOM_PAGENUM_CUSTMENU,		//!< カスタムメニュー
	ID_PROPCOM_PAGENUM_KEYWORD,			//!< 強調キーワード
	ID_PROPCOM_PAGENUM_HELPER,			//!< 支援
	ID_PROPCOM_PAGENUM_MACRO,			//!< マクロ
	ID_PROPCOM_PAGENUM_PLUGIN,			//!< プラグイン
	ID_PROPCOM_PAGENUM_MAX,
};
/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/
/*!
	@brief 共通設定ダイアログボックスクラス

	1つのダイアログボックスに複数のプロパティページが入った構造に
	なっており、Dialog procedureとEvent Dispatcherがページごとにある．

	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
*/
class CPropCommon : protected env::ShareDataClient
{
public:
	/*
	||  Constructors
	*/
	CPropCommon();
	~CPropCommon();
	//	Sep. 29, 2001 genta マクロクラスを渡すように;
//@@@ 2002.01.03 YAZAKI m_tbMyButtonなどをCShareDataからCMenuDrawerへ移動したことによる修正。
	void Create( cxx::WindowMessage::Handle hwndParent, CImageListMgr* pcIcons, CMenuDrawer* pMenuDrawer );	/* 初期化 */

	/*
	||  Attributes & Operations
	*/
	INT_PTR DoPropertySheet(int nPageNum, bool bTrayProc);	/* プロパティシートの作成 */

	// 2002.12.11 Moca 追加
	[[nodiscard]] bool InitData(const int* tempTypeKeywordSet = nullptr, const WCHAR* name = nullptr, const WCHAR* exts = nullptr );	//!< DLLSHAREDATAから一時データ領域に設定を複製する
	[[nodiscard]] bool ApplyData(int* tempTypeKeywordSet = nullptr );	//!< 一時データ領域からにDLLSHAREDATA設定をコピーする
	[[nodiscard]] int GetPageNum() const noexcept { return m_nPageNum; }
	[[nodiscard]] cxx::WindowMessage::Handle ParentWindow() const noexcept { return m_hwndParent; }
	[[nodiscard]] bool AppliedTabsGrouped() const noexcept;

protected:
	cxx::WindowMessage::Handle m_hwndParent = nullptr;
	PropComSheetOrder m_nPageNum = ID_PROPCOM_PAGENUM_GENERAL;
	int					m_nKeywordSet1 = -1;
	//	Oct. 16, 2000 genta
	CImageListMgr*	m_pcIcons = nullptr;	//	Image List
	
	//	Oct. 2, 2001 genta 外部マクロ追加に伴う，対応部分の別クラス化
	//	Oct. 15, 2001 genta Lookupはダイアログボックス内で別インスタンスを作るように
	//	(検索対象として，設定用common領域を指すようにするため．)
	CFuncLookup			m_cLookup;

	CMenuDrawer*		m_pcMenuDrawer = nullptr;
	/*
	|| ダイアログデータ
	*/
	CommonSetting	m_Common;

	// 2005.01.13 MIK セット数増加
	class KeywordAssignments final {
	public:
		KeywordAssignments(int typeId, const int* indices);
		[[nodiscard]] int TypeId() const noexcept { return m_typeId; }
		[[nodiscard]] bool IsTemporary() const noexcept { return m_typeId == -1; }
		[[nodiscard]] bool Uses(int set) const noexcept;
		void Remove(int set) noexcept;
		void CopyTo(int* indices) const noexcept;

	private:
		int m_typeId;
		std::array<int, MAX_KEYWORDSET_PER_TYPE> m_indices;
	};
	std::vector<KeywordAssignments> m_keywordAssignments;
	WCHAR			m_tempTypeName[MAX_TYPES_NAME]{};	//!< タイプ属性：名称
	WCHAR			m_tempTypeExts[MAX_TYPES_EXTS]{};	//!< タイプ属性：拡張子リスト
	bool m_bTrayProc = false;

private:
	bool m_initialized = false;
	friend class CommonSettingsPage;
	friend class CPropKeyword;
	friend class CPropToolbar;
	friend class CPropPlugin;
};

//! All pages edit one draft. Controls, timers and transient selections belong to their own page.
class CommonSettingsPage : public PropertyPage {
public:
	explicit CommonSettingsPage(CPropCommon& sheet) noexcept : m_sheet(sheet), m_Common(sheet.m_Common) {}

protected:
	CPropCommon& m_sheet;
	CommonSetting& m_Common;
	void ActivatePage(PropComSheetOrder page) noexcept { m_sheet.m_nPageNum = page; }
	[[nodiscard]] CFuncLookup& Lookup() noexcept { return m_sheet.m_cLookup; }
	static void StartPageRefresh(cxx::WindowMessage::Handle page, sakura::win32::WindowTimer& timer);
	static void OnHelp(cxx::WindowMessage::Handle hwndParent, int page);
};

//==============================================================
//!	全般ページ
class CPropGeneral final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	void GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	BOOL m_wasImeOpen = FALSE;
};

//==============================================================
//!	ファイルページ
class CPropFile final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	void GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	//	Aug. 21, 2000 genta
	static void EnableFilePropInput(cxx::WindowMessage::Handle hwndDlg);	//	ファイル設定のON/OFF

	BOOL m_wasImeOpen = FALSE;
};

//==============================================================
//!	キー割り当てページ
class CPropKeybind final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定

	void Import(cxx::WindowMessage::Handle hwndDlg);	//!< インポートする
	void Export(cxx::WindowMessage::Handle hwndDlg);	//!< エクスポートする

	void ChangeKeyList(cxx::WindowMessage::Handle hwndDlg); /* キーリストをチェックボックスの状態に合わせて更新する*/

	sakura::win32::WindowTimer m_keybindRefresh;
};

//==============================================================
//!	ツールバーページ
class CPropToolbar final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	void GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	void DrawToolBarItemList(DRAWITEMSTRUCT* pDis);	/* ツールバーボタンリストのアイテム描画 */

	sakura::win32::WindowTimer m_toolbarRefresh;
	int m_listItemHeight = 0;
};

//==============================================================
//!	キーワードページ
class CPropKeyword final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
	[[nodiscard]] bool EditTypeKeywords(cxx::WindowMessage::Handle owner,
		std::span<int, MAX_KEYWORDSET_PER_TYPE> sets, const WCHAR* name, const WCHAR* extensions);
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定

	void SetKeyWordSet(cxx::WindowMessage::Handle hwndDlg, int nIdx);	/* 指定キーワードセットの設定 */
	void DispKeywordCount( cxx::WindowMessage::Handle hwndDlg );

	void Edit_List_KeyWord(cxx::WindowMessage::Handle hwndDlg, cxx::WindowMessage::Handle hwndLIST_KEYWORD);		//!< リスト中で選択されているキーワードを編集する
	void Delete_List_KeyWord(cxx::WindowMessage::Handle hwndDlg, cxx::WindowMessage::Handle hwndLIST_KEYWORD);	//!< リスト中で選択されているキーワードを削除する
	void Import_List_KeyWord(cxx::WindowMessage::Handle hwndDlg, cxx::WindowMessage::Handle hwndLIST_KEYWORD);	//!< リスト中のキーワードをインポートする
	void Export_List_KeyWord(cxx::WindowMessage::Handle hwndDlg, cxx::WindowMessage::Handle hwndLIST_KEYWORD);	//!< リスト中のキーワードをエクスポートする
	void Clean_List_KeyWord(cxx::WindowMessage::Handle hwndDlg, cxx::WindowMessage::Handle hwndLIST_KEYWORD);		//!< リスト中のキーワードを整理する 2005.01.26 Moca

	sakura::win32::WindowTimer m_keywordRefresh;
};

//==============================================================
//!	カスタムメニューページ
class CPropCustmenu final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	void SetDataMenuList(cxx::WindowMessage::Handle hwndDlg, int nIdx);
	void Import(cxx::WindowMessage::Handle hwndDlg);	//!< カスタムメニュー設定をインポートする
	void Export(cxx::WindowMessage::Handle hwndDlg);	//!< カスタムメニュー設定をエクスポートする

	sakura::win32::WindowTimer m_customMenuRefresh;
	int m_specialFuncsNum = -1;
};

//==============================================================
//!	書式ページ
class CPropFormat final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	int  GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	void ChangeDateExample( cxx::WindowMessage::Handle hwndDlg );
	void ChangeTimeExample( cxx::WindowMessage::Handle hwndDlg );

	//	Sept. 10, 2000 JEPRO	次行を追加
	static void EnableFormatPropInput( cxx::WindowMessage::Handle hwndDlg );	//	書式設定のON/OFF
};

//==============================================================
//!	支援ページ
class CPropHelper final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	void GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	HFONT m_hKeywordHelpFont = nullptr;
};

//==============================================================
//!	バックアップページ
class CPropBackup final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	int  GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	//	Aug. 16, 2000 genta
	static void EnableBackupInput(cxx::WindowMessage::Handle hwndDlg);	//	バックアップ設定のON/OFF
	//	20051107 aroka
	void UpdateBackupFile(cxx::WindowMessage::Handle hwndDlg);	//	バックアップファイルの詳細設定
};

//==============================================================
//!	ウィンドウページ
class CPropWin final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	void GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	//	Sept. 9, 2000 JEPRO		次行を追加
	static void EnableWinPropInput( cxx::WindowMessage::Handle hwndDlg) ;	//	ウィンドウ設定のON/OFF

	BOOL m_wasImeOpen = FALSE;
};

//==============================================================
//!	タブ動作ページ
class CPropTab final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	void GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	static void EnableTabPropInput(cxx::WindowMessage::Handle hwndDlg);

	HFONT m_hTabFont = nullptr;
};

//==============================================================
//!	編集ページ
class CPropEdit final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	int  GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	static void EnableEditPropInput( cxx::WindowMessage::Handle hwndDlg );
};

//==============================================================
//!	検索ページ
class CPropGrep final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	int  GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	static void SetRegexpVersion(cxx::WindowMessage::Handle hwndDlg); // 2007.08.12 genta バージョン表示
};

//==============================================================
//!	マクロページ
class CPropMacro final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	void GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	static void InitDialog( cxx::WindowMessage::Handle hwndDlg );//!< Macroページの初期化
	//	To Here Jun. 2, 2001 genta
	static void SetMacro2List_Macro( cxx::WindowMessage::Handle hwndDlg );//!< Macroデータの設定
	static void SelectBaseDir_Macro( cxx::WindowMessage::Handle hwndDlg );//!< Macroディレクトリの選択
	static void SelectDir_Python(cxx::WindowMessage::Handle hwndDlg);//!< Pythonディレクトリの選択
	static void OnFileDropdown_Macro( cxx::WindowMessage::Handle hwndDlg );//!< ファイルドロップダウンが開かれるとき
	void CheckListPosition_Macro( cxx::WindowMessage::Handle hwndDlg );//!< リストビューのFocus位置確認
	static int CALLBACK DirCallback_Macro( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Long lParam, cxx::WindowMessage::Long lpData );

	int nLastPos_Macro = 0;
	BOOL m_wasImeOpen = FALSE;
};

//==============================================================
//!	ファイル名表示ページ
class CPropFileName final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	void GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	static int SetListViewItem_FILENAME( cxx::WindowMessage::Handle hListView, int, LPWSTR, LPWSTR, bool );//!<ListViewのアイテムを設定
	static void GetListViewItem_FILENAME( cxx::WindowMessage::Handle hListView, int, LPWSTR, LPWSTR );//!<ListViewのアイテムを取得
	static int MoveListViewItem_FILENAME( cxx::WindowMessage::Handle hListView, int, int );//!<ListViewのアイテムを移動する

	int m_nLastPos_FILENAME = 0;
	BOOL m_wasImeOpen = FALSE;
};

//==============================================================
//!	ステータスバーページ
class CPropStatusbar final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	int  GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得
};

//==============================================================
//!	プラグインページ
class CPropPlugin final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
	static std::wstring GetReadMeFile(const std::wstring& sName);	//	Readme ファイルの取得
	bool BrowseReadMe(const std::wstring& sReadMeName);		//	Readme ファイルの表示
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	int  GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得

	void SetData_LIST(cxx::WindowMessage::Handle hwndDlg);
	static void InitDialog( cxx::WindowMessage::Handle hwndDlg );	//!< Pluginページの初期化
	static void EnablePluginPropInput(cxx::WindowMessage::Handle hwndDlg);
};

//==============================================================
//!	メインメニューページ
class CPropMainMenu final : public CommonSettingsPage
{
public:
	using CommonSettingsPage::CommonSettingsPage;
private:
	//! Message Handler
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの設定
	int  GetData(cxx::WindowMessage::Handle hwndDlg);	//!< ダイアログデータの取得
	void Import(cxx::WindowMessage::Handle hwndDlg);	//!< メニュー設定をインポートする
	void Export(cxx::WindowMessage::Handle hwndDlg);	//!< メニュー設定をエクスポートする

	class MenuCheck;
	bool GetDataTree(cxx::WindowMessage::Handle hwndTree, HTREEITEM htiTrg, int nLevel, bool& hasOptions, CommonSetting_MainMenu& menu);

	bool Check_MainMenu(cxx::WindowMessage::Handle hwndTree, std::wstring& sErrMsg);						// メニューの検査
	bool Check_MainMenu_Sub(cxx::WindowMessage::Handle hwndTree, HTREEITEM htiTrg, int nLevel, std::wstring& sErrMsg, MenuCheck& check);	// メニューの検査
	static LRESULT CALLBACK TreeViewProc(cxx::WindowMessage::Handle hwndTree, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR uIdSubclass, DWORD_PTR dwRefData);

	sakura::win32::WindowTimer m_mainMenuRefresh;
	class MainMenuDraft;
	// モーダル子画面を開いたイベントは、復帰まで元の編集中データを保持する。
	std::shared_ptr<MainMenuDraft> m_mainMenuDraft;
};
#endif /* SAKURA_CPROPCOMMON_82053028_AB71_4E4C_AE50_0E46E173828C_H_ */
