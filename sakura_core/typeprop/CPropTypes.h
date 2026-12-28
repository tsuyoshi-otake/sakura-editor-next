/*!	@file
	@brief タイプ別設定ダイアログボックス

	@author Norio Nakatani
	@date 1998/05/08  新規作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000, jepro
	Copyright (C) 2001, MIK, asa-o
	Copyright (C) 2002, YAZAKI
	Copyright (C) 2003, genta
	Copyright (C) 2005, MIK, aroka, genta
	Copyright (C) 2006, fon
	Copyright (C) 2010, Uchi
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holders to use this code for other purpose.
*/

#ifndef SAKURA_CPROPTYPES_2A255D3D_78BC_4B7A_85F7_7BA7ABBF3DF2_H_
#define SAKURA_CPROPTYPES_2A255D3D_78BC_4B7A_85F7_7BA7ABBF3DF2_H_
#pragma once

#include "env/CSakuraEnvironment.h"
#include "prop/PropertyPage.h"
#include <optional>
#include <utility>
#include <vector>
#include "types/CType.h" // STypeConfig

class CPropTypes;

/*-----------------------------------------------------------------------
定数
-----------------------------------------------------------------------*/

//2007.11.29 kobake 変数の意味を明確にするため、nMethos を テンプレート化。
template <class TYPE>
struct TYPE_NAME_ID {
	const TYPE nMethod{};
	const int nNameId = 0;
};

//! Built-in resource ids have static storage. The registry owns the names supplied by plugins.
//! An open combo stores the id shown to the user, independent of later registry changes.
class TypeMethodList final {
public:
	explicit TypeMethodList(std::span<const TYPE_NAME_ID<int>> builtins,
		std::span<const WCHAR* const> nativeNames = {}) noexcept
		: m_builtins(builtins), m_nativeNames(nativeNames) {}
	void Add(int id, const WCHAR* name);
	void Remove(int id);
	[[nodiscard]] int Populate(cxx::WindowMessage::Handle combo, int current) const;
	[[nodiscard]] static std::optional<int> Selected(cxx::WindowMessage::Handle combo);

private:
	std::span<const TYPE_NAME_ID<int>> m_builtins;
	std::span<const WCHAR* const> m_nativeNames;
	std::vector<std::pair<int, std::wstring>> m_plugins;
};

//!< プロパティシート番号
enum PropTypeSheetOrder {
	ID_PROPTYPE_PAGENUM_SCREEN = 0,		//!< スクリーン
	ID_PROPTYPE_PAGENUM_COLOR,			//!< カラー
	ID_PROPTYPE_PAGENUM_WINDOW,			//!< ウィンドウ
	ID_PROPTYPE_PAGENUM_SUPPORT,		//!< 支援
	ID_PROPTYPE_PAGENUM_REGEX,			//!< 正規表現キーワード
	ID_PROPTYPE_PAGENUM_KEYHELP,		//!< ステータスバー
	ID_PROPTYPE_PAGENUM_MAX,
};

/*-----------------------------------------------------------------------
クラスの宣言
-----------------------------------------------------------------------*/
/*!
	@brief タイプ別設定ダイアログボックス

	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
*/
class CPropTypes : protected env::ShareDataClient {

public:
	//生成と破棄
	CPropTypes();
	~CPropTypes();
	void Create(HINSTANCE hInstApp, cxx::WindowMessage::Handle hwndParent);	//!< 初期化
	INT_PTR DoPropertySheet(int nPageNum);		//!< プロパティシートの作成

	//インターフェース	
	void SetTypeData( const STypeConfig& t ){ m_Types = t; }	//!< タイプ別設定データの設定  Jan. 23, 2005 genta
	void GetTypeData( STypeConfig& t ) const { t = m_Types; }	//!< タイプ別設定データの取得  Jan. 23, 2005 genta
	cxx::WindowMessage::Handle GetHwndParent()const { return m_hwndParent; }
	int GetPageNum() const noexcept { return m_nPageNum; }
	bool GetChangeKeyWordSet() const { return m_bChangeKeyWordSet; }

private:
	friend class TypeSettingsPage;
	friend class CPropTypesColor;
	friend class CPropTypesScreen;
	HINSTANCE m_hInstance = nullptr;
	cxx::WindowMessage::Handle m_hwndParent = nullptr;
	PropTypeSheetOrder m_nPageNum = ID_PROPTYPE_PAGENUM_SCREEN;
	STypeConfig m_Types;
	DWORD m_dwCustColors[16]{};
	bool m_bChangeKeyWordSet = false;
};

class TypeSettingsPage : public PropertyPage {
public:
	explicit TypeSettingsPage(CPropTypes& sheet) noexcept : m_sheet(sheet), m_Types(sheet.m_Types) {}

protected:
	CPropTypes& m_sheet;
	STypeConfig& m_Types;
	[[nodiscard]] HINSTANCE AppInstance() const noexcept { return m_sheet.m_hInstance; }
	void ActivatePage(PropTypeSheetOrder page) noexcept { m_sheet.m_nPageNum = page; }
	static void OnHelp(cxx::WindowMessage::Handle hwndParent, int page);
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        スクリーン                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CPropTypesScreen final : public TypeSettingsPage
{
public:
	using TypeSettingsPage::TypeSettingsPage;
private:
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);											//!< ダイアログデータの設定
	void GetData(cxx::WindowMessage::Handle hwndDlg);											//!< ダイアログデータの取得

public:
	static void AddOutlineMethod(int nMethod, const WCHAR* szName);	//!<アウトライン解析ルールの追加
	static void AddSIndentMethod(int nMethod, const WCHAR* szName);	//!<スマートインデントルールの追加
	static void RemoveOutlineMethod(int nMethod, const WCHAR* szName);	//!<アウトライン解析ルールの追加
	static void RemoveSIndentMethod(int nMethod, const WCHAR* szName);	//!<スマートインデントルールの追加

private:
	BOOL m_wasImeOpen = FALSE;
	HFONT m_hTypeFont = nullptr;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          ウィンドウ                         //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CPropTypesWindow final : public TypeSettingsPage
{
public:
	using TypeSettingsPage::TypeSettingsPage;
private:
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);											//!< ダイアログデータの設定
	void GetData(cxx::WindowMessage::Handle hwndDlg);											//!< ダイアログデータの取得

	static void SetCombobox(cxx::WindowMessage::Handle hwndWork, const int* nIds, int nCount, int select);
	static void EnableTypesPropInput( cxx::WindowMessage::Handle hwndDlg );						//!< タイプ別設定のON/OFF

	BOOL m_wasImeOpen = FALSE;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                          カラー                             //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CPropTypesColor final : public TypeSettingsPage
{
public:
	using TypeSettingsPage::TypeSettingsPage;
private:
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);											//!< ダイアログデータの設定
	void SetDataKeyword(cxx::WindowMessage::Handle hwndDlg);									//!< セット名コンボボックスの値セット
	void GetData(cxx::WindowMessage::Handle hwndDlg);											//!< ダイアログデータの取得
	bool Import(cxx::WindowMessage::Handle hwndDlg);											//!< インポート
	bool Export(cxx::WindowMessage::Handle hwndDlg);											//!< エクスポート
	static LRESULT APIENTRY ColorList_SubclassProc( cxx::WindowMessage::Handle hwnd, UINT uMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam, UINT_PTR uIdSubclass, DWORD_PTR dwRefData );

	void DrawColorListItem( DRAWITEMSTRUCT* );				//!< 色種別リスト オーナー描画
	static void EnableTypesPropInput( cxx::WindowMessage::Handle hwndDlg );				//!< タイプ別設定のカラー設定のON/OFF
	void RearrangeKeywordSet(cxx::WindowMessage::Handle hwndDlg);						//!< キーワードセット再配置  Jan. 23, 2005 genta
	static void DrawColorButton(DRAWITEMSTRUCT* pDis, COLORREF cColor);		//!< 色ボタンの描画
	static bool SelectColor(cxx::WindowMessage::Handle hwndParent, ColorInfo& info,
		SColorAttr::Channel channel, DWORD* pCustColors);	//!< 色選択ダイアログ

private:
	BOOL m_wasImeOpen = FALSE;
	int m_nSet[MAX_KEYWORDSET_PER_TYPE]{};
	int m_nCurrentColorType = 0;
	int m_bgColorSampleLeft = 0;
	int m_bgColorSampleRight = 0;
	int m_fgColorSampleLeft = 0;
	int m_fgColorSampleRight = 0;
	std::shared_ptr<class CViewFont> m_pViewFont;
	UINT m_uFocusBorderWidth = 1;
	UINT m_uFocusBorderHeight = 1;
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                           支援                              //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CPropTypesSupport final : public TypeSettingsPage
{
public:
	using TypeSettingsPage::TypeSettingsPage;
private:
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);											//!< ダイアログデータの設定
	int  GetData(cxx::WindowMessage::Handle hwndDlg);											//!< ダイアログデータの取得
public:
	static void AddHokanMethod(int nMethod, const WCHAR* szName);	//!<補完種別の追加
	static void RemoveHokanMethod(int nMethod, const WCHAR* szName);	//!<補完種別の追加
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                    正規表現キーワード                       //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CPropTypesRegex final : public TypeSettingsPage
{
public:
	using TypeSettingsPage::TypeSettingsPage;
private:
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);											//!< ダイアログデータの設定
	void SetDataKeywordList(cxx::WindowMessage::Handle hwndDlg);								//!< ダイアログデータの設定リスト部分
	void GetData(cxx::WindowMessage::Handle hwndDlg);											//!< ダイアログデータの取得
	bool Import(cxx::WindowMessage::Handle hwndDlg);											//!< インポート
	bool Export(cxx::WindowMessage::Handle hwndDlg);											//!< エクスポート
	int m_previousIndex = -1;
	BOOL RegexKakomiCheck(const wchar_t *s);	//@@@ 2001.11.17 add MIK

	bool CheckKeywordList(cxx::WindowMessage::Handle hwndDlg, const WCHAR* szNewKeyWord, int nUpdateItem);
};

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                     キーワードヘルプ                        //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
class CPropTypesKeyHelp final : public TypeSettingsPage
{
public:
	using TypeSettingsPage::TypeSettingsPage;
private:
	INT_PTR DispatchEvent(const Event& event) override;
	void SetData(cxx::WindowMessage::Handle hwndDlg);											//!< ダイアログデータの設定
	int  GetData(cxx::WindowMessage::Handle hwndDlg);											//!< ダイアログデータの取得
	bool Import(cxx::WindowMessage::Handle hwndDlg);											//!< インポート
	bool Export(cxx::WindowMessage::Handle hwndDlg);											//!< エクスポート
};

#endif /* SAKURA_CPROPTYPES_2A255D3D_78BC_4B7A_85F7_7BA7ABBF3DF2_H_ */
