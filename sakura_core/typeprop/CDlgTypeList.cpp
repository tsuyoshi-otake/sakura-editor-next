/*!	@file
	@brief ファイルタイプ一覧ダイアログ

	@author Norio Nakatani
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000-2001, genta
	Copyright (C) 2001, Stonee
	Copyright (C) 2002, MIK
	Copyright (C) 2006, ryoji
	Copyright (C) 2010, Uchi, Beta.Ito, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/
#include "StdAfx.h"
#include "types/CType.h" // use CDlgTypeList定義
#include "_main/global.h"
#include "CSelectLang.h"
#include "func/Funccode.h"
#include "typeprop/CDlgTypeList.h"
#include "typeprop/CImpExpManager.h"	// 2010/4/24 Uchi
#include "env/CAppNodeManager.h"
#include "sakura/shareddata/SharedDataCapabilities.h"
#include "env/CDocTypeManager.h"
#include "util/shell.h"
#include "util/window.h"
#include "util/RegKey.h"
#include "util/string_ex2.h"
#include <algorithm>
#include <memory>
#include "apiwrap/StdApi.h"
#include "apiwrap/StdControl.h"
#include "sakura_rc.h"
#include "sakura.hh"
#include "config/system_constants.h"
#include "config/app_constants.h"

#define BUFFER_SIZE 1024
#define ACTION_NAME	(L"SakuraEditor")
#define PROGID_BACKUP_NAME	(L"SakuraEditorBackup")
#define ACTION_BACKUP_PATH	(L"\\ShellBackup")

//関数プロトタイプ
int CopyRegistry(HKEY srcRoot, const std::wstring& srcPath, HKEY destRoot, const std::wstring& destPath);
int DeleteRegistry(HKEY root, const std::wstring& path);
int RegistExt(LPCWSTR sExt, bool bDefProg);
int UnregistExt(LPCWSTR sExt);
int CheckExt(LPCWSTR sExt, bool *pbRMenu, bool *pbDblClick);

//内部使用定数
static const int PROP_TEMPCHANGE_FLAG = 0x10000;

// タイプ別設定一覧 CDlgTypeList.cpp	//@@@ 2002.01.07 add start MIK
const DWORD p_helpids[] = {	//12700
	IDC_BUTTON_TEMPCHANGE,	HIDC_TL_BUTTON_TEMPCHANGE,	//一時適用
	IDOK,					HIDOK_TL,					//設定
	IDCANCEL,				HIDCANCEL_TL,				//キャンセル
	IDC_BUTTON_HELP,		HIDC_TL_BUTTON_HELP,		//ヘルプ
	IDC_LIST_TYPES,			HIDC_TL_LIST_TYPES,			//リスト
	IDC_BUTTON_IMPORT,		HIDC_TL_BUTTON_IMPORT,		//インポート
	IDC_BUTTON_EXPORT,		HIDC_TL_BUTTON_EXPORT,		//エクスポート
	IDC_BUTTON_INITIALIZE,	HIDC_TL_BUTTON_INIT,		//初期化
	IDC_BUTTON_COPY_TYPE,	HIDC_BUTTON_COPY_TYPE,		//複製
	IDC_BUTTON_UP_TYPE,		HIDC_BUTTON_UP_TYPE,		//↑
	IDC_BUTTON_DOWN_TYPE,	HIDC_BUTTON_DOWN_TYPE,		//↓
	IDC_BUTTON_ADD_TYPE,	HIDC_BUTTON_ADD_TYPE,		//追加
	IDC_BUTTON_DEL_TYPE,	HIDC_BUTTON_DEL_TYPE,		//削除
	IDC_CHECK_EXT_RMENU,	HIDC_TL_CHECK_RMENU,		//右クリックメニューに追加
	IDC_CHECK_EXT_DBLCLICK,	HIDC_TL_CHECK_DBLCLICK,		//ダブルクリックで開く
//	IDC_STATIC,				-1,
	0, 0
};	//@@@ 2002.01.07 add end MIK

/* モーダルダイアログの表示 */
std::optional<CDlgTypeList::Selection> CDlgTypeList::DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent,
	CTypeConfig initialType, bool allowTemporary)
{
	m_nSettingType = initialType;
	m_bAlertFileAssociation = true;
	m_bEnableTempChange = allowTemporary;
	const auto result = static_cast<int>(CDialog::DoModal(instance, parent, IDD_TYPELIST));
	if (result == -1) return std::nullopt;
	return Selection{ CTypeConfig(result & ~PROP_TEMPCHANGE_FLAG), (result & PROP_TEMPCHANGE_FLAG) != 0 };
}

BOOL CDlgTypeList::OnLbnDblclk( int wID )
{
	switch( wID ){
	case IDC_LIST_TYPES:
		//	Nov. 29, 2000	genta
		//	動作変更: 指定タイプの設定ダイアログ→一時的に別の設定を適用
		return OnBnClicked(IDC_BUTTON_TEMPCHANGE);
	default:
		break;
	}
	return FALSE;
}

BOOL CDlgTypeList::OnBnClicked( int wID )
{
	switch( wID ){
	case IDC_BUTTON_HELP:
		/* 「タイプ別設定一覧」のヘルプ */
		//Stonee, 2001/03/12 第四引数を、機能番号からヘルプトピック番号を調べるようにした
		MyWinHelp( GetHwnd(), HELP_CONTEXT, ::FuncID_To_HelpContextID(F_TYPE_LIST) );	// 2006.10.10 ryoji MyWinHelpに変更に変更
		return TRUE;
	//	Nov. 29, 2000	From Here	genta
	//	適用する型の一時的変更
	case IDC_BUTTON_TEMPCHANGE:
		::EndDialog(
			GetHwnd(),
			SelectedType()
			| PROP_TEMPCHANGE_FLAG
		);
		return TRUE;
	//	Nov. 29, 2000	To Here
	case IDOK:
		::EndDialog( GetHwnd(), SelectedType() );
		return TRUE;
	case IDCANCEL:
		::EndDialog( GetHwnd(), -1 );
		return TRUE;
	case IDC_BUTTON_IMPORT:
		Import();
		return TRUE;
	case IDC_BUTTON_EXPORT:
		Export();
		return TRUE;
	case IDC_BUTTON_INITIALIZE:
		InitializeType();
		return TRUE;
	case IDC_BUTTON_COPY_TYPE:
		CopyType();
		return TRUE;
	case IDC_BUTTON_UP_TYPE:
		MoveType(-1);
		return TRUE;
	case IDC_BUTTON_DOWN_TYPE:
		MoveType(1);
		return TRUE;
	case IDC_BUTTON_ADD_TYPE:
		if( const int index = AppendType(); index >= 0 ) SetData(index);
		return TRUE;
	case IDC_CHECK_EXT_RMENU:
	case IDC_CHECK_EXT_DBLCLICK:
		ChangeFileAssociation(wID);
		return TRUE;
	case IDC_BUTTON_DEL_TYPE:
		DelType();
		return TRUE;
	default:
		break;
	}
	/* 基底クラスメンバ */
	return CDialog::OnBnClicked( wID );
}

BOOL CDlgTypeList::OnActivate(bool active)
{
	if (!active) return FALSE;
	SetData(-1);
	return TRUE;
}

int CDlgTypeList::TypeCount() const noexcept
{
	// CDialog borrows the process mapping. A single refresh uses one bounded count.
	const auto settings = legacy::shareddata::OpenSharedDataCapabilities(*m_pShareData).Settings();
	return std::clamp(settings.Snapshot().TypeCount(), 0, static_cast<int>(MAX_TYPES));
}

int CDlgTypeList::SelectedType()
{
	const int index = ApiWrap::List_GetCurSel(GetItemHwnd(IDC_LIST_TYPES));
	return index >= 0 && index < TypeCount() ? index : -1;
}

BOOL CDlgTypeList::OnLbnSelChange(ControlSource control)
{
	if( control.id != IDC_LIST_TYPES || control.sender != GetItemHwnd(IDC_LIST_TYPES) ) return FALSE;
	const int index = ApiWrap::List_GetCurSel(control.sender);
	const int count = TypeCount();
	const STypeConfigMini* type = nullptr;
	if( index < 0 || index >= count || !CDocTypeManager().GetTypeConfigMini(CTypeConfig(index), &type) ){
		return TRUE;
	}
	const auto menu = GetItemHwnd(IDC_CHECK_EXT_RMENU);
	const auto dblClick = GetItemHwnd(IDC_CHECK_EXT_DBLCLICK);
	const bool hasExtensions = type->Extensions()[0] != L'\0';
	if( hasExtensions && !m_bRegistryChecked[index] ){
		WCHAR extensions[MAX_TYPES_EXTS]{};
		wcscpy(extensions, type->Extensions());
		m_bExtRMenu[index] = true;
		m_bExtDblClick[index] = true;
		WCHAR* context = nullptr;
		for( auto ext = wcstok_s(extensions, CDocTypeManager::m_typeExtSeps, &context); ext;
			ext = wcstok_s(nullptr, CDocTypeManager::m_typeExtSeps, &context) ){
			if( wcspbrk(ext, CDocTypeManager::m_typeExtWildcards) ) continue;
			bool registered, isDefault;
			CheckExt(ext, &registered, &isDefault);
			m_bExtRMenu[index] &= registered;
			m_bExtDblClick[index] &= isDefault;
		}
		m_bRegistryChecked[index] = true;
	}
	DlgItem_Enable(GetHwnd(), IDC_BUTTON_UP_TYPE, index > 1);
	DlgItem_Enable(GetHwnd(), IDC_BUTTON_DOWN_TYPE, index > 0 && index < count - 1);
	DlgItem_Enable(GetHwnd(), IDC_BUTTON_DEL_TYPE, index > 0);
	::EnableWindow(menu, hasExtensions);
	::EnableWindow(dblClick, hasExtensions && m_bExtRMenu[index]);
	ApiWrap::BtnCtl_SetCheck(menu, hasExtensions && m_bExtRMenu[index]);
	ApiWrap::BtnCtl_SetCheck(dblClick, hasExtensions && m_bExtDblClick[index]);
	return TRUE;
}

void CDlgTypeList::ChangeFileAssociation(int wID)
{
	const int index = SelectedType();
	const STypeConfigMini* current = nullptr;
	if( index < 0 || !CDocTypeManager().GetTypeConfigMini(CTypeConfig(index), &current) ) return;
	// The confirmation dialog can pump another activation and rebuild the list.
	const STypeConfigMini selected = *current;
	const auto button = GetItemHwnd(wID);
	const bool checked = ApiWrap::BtnCtl_GetCheck(button) != FALSE;
	if( !AlertFileAssociation() ){
		SetData(-1);
		return;
	}
	const int confirmed = SelectedType();
	if( confirmed != index || !CDocTypeManager().GetTypeConfigMini(CTypeConfig(index), &current)
			|| !current->HasSameAssociation(selected) ){
		SetData(-1);
		return;
	}
	WCHAR extensions[MAX_TYPES_EXTS]{};
	wcscpy(extensions, selected.Extensions());
	const bool remove = wID == IDC_CHECK_EXT_RMENU && !checked;
	WCHAR* context = nullptr;
	for( auto ext = wcstok_s(extensions, CDocTypeManager::m_typeExtSeps, &context); ext;
		ext = wcstok_s(nullptr, CDocTypeManager::m_typeExtSeps, &context) ){
		if( wcspbrk(ext, CDocTypeManager::m_typeExtWildcards) ) continue;
		const int error = remove ? UnregistExt(ext) : RegistExt(ext, checked);
		if( error != ERROR_SUCCESS ){
			WCHAR buf[BUFFER_SIZE]{};
			::FormatMessage(FORMAT_MESSAGE_FROM_SYSTEM, nullptr, error, 0, buf, int(std::size(buf)), nullptr);
			const auto message = remove ? LS(STR_DLGTYPELIST_ERR2) : LS(STR_DLGTYPELIST_ERR1);
			::MessageBox(GetHwnd(), (std::wstring(message) + buf).c_str(), GSTR_APPNAME, MB_OK);
			// Some extensions may already have changed. Read the actual registry state.
			SetData(-1);
			return;
		}
	}
	// Activation while the warning was open may have restored the previous check.
	ApiWrap::BtnCtl_SetCheck(button, checked);
	if( wID == IDC_CHECK_EXT_RMENU ){
		m_bExtRMenu[index] = checked;
		const auto dblClick = GetItemHwnd(IDC_CHECK_EXT_DBLCLICK);
		::EnableWindow(dblClick, checked);
		ApiWrap::BtnCtl_SetCheck(dblClick, checked);
	}
	m_bExtDblClick[index] = checked;
}

/* ダイアログデータの設定 */
void CDlgTypeList::SetData( void )
{
	SetData(m_nSettingType.GetIndex());
}

void CDlgTypeList::SetData( int selIdx )
{
	const int count = TypeCount();
	WCHAR	szText[64 + MAX_TYPES_EXTS + 10];
	int		nExtent = 0;
	const auto hwndList = GetItemHwnd(IDC_LIST_TYPES);
	HDC		hDC = ::GetDC( hwndList );
	HFONT	hFont = (HFONT)::SendMessageAny(hwndList, WM_GETFONT, 0, 0);
	HFONT	hFontOld = (HFONT)::SelectObject(hDC, hFont);

	if( -1 == selIdx ){
		selIdx = ApiWrap::List_GetCurSel( hwndList );
		if( -1 == selIdx ){
			selIdx = 0;
		}
	}
	ApiWrap::List_ResetContent( hwndList );	/* リストを空にする */
	std::ranges::fill(m_bRegistryChecked, false);
	for( int nIdx = 0; nIdx < count; ++nIdx ){
		const STypeConfigMini* type = nullptr;
		if( !CDocTypeManager().GetTypeConfigMini( CTypeConfig(nIdx), &type ) ){
			// A removed slot must not shift the remaining list indices.
			break;
		}
		if( type->Extensions()[0] != L'\0' ){		/* タイプ属性：拡張子リスト */
			auto_sprintf( szText, L"%s ( %s )",
				type->Name(),	/* タイプ属性：名称 */
				type->Extensions()	/* タイプ属性：拡張子リスト */
			);
		}else{
			auto_sprintf( szText, L"%s",
				type->Name()	/* タイプ属性：拡称 */
			);
		}
		ApiWrap::List_AddString( hwndList, szText );

		if (SIZE sizeExtent; ::GetTextExtentPoint32W(hDC, PSZ_ARGS(szText), &sizeExtent) && sizeExtent.cx > nExtent) {
			nExtent = sizeExtent.cx;
		}
	}
	::SelectObject(hDC, hFontOld);
	::ReleaseDC( hwndList, hDC );
	ApiWrap::List_SetHorizontalExtent( hwndList, nExtent + 8 );
	ApiWrap::List_SetCurSel( hwndList, std::min(selIdx, count - 1) );

	OnLbnSelChange({ hwndList, IDC_LIST_TYPES });
	DlgItem_Enable( GetHwnd(), IDC_BUTTON_TEMPCHANGE, m_bEnableTempChange );
	DlgItem_Enable( GetHwnd(), IDC_BUTTON_COPY_TYPE, count < MAX_TYPES );
	DlgItem_Enable( GetHwnd(), IDC_BUTTON_ADD_TYPE, count < MAX_TYPES );
	return;
}

//@@@ 2002.01.18 add start
LPVOID CDlgTypeList::GetHelpIdTable(void)
{
	return (LPVOID)p_helpids;
}
//@@@ 2002.01.18 add end

// The dialog can be opened by either an editor view or the tray. Notify the
// originating editor last when the owner belongs to an editor frame.
static void SendChangeSetting(cxx::WindowMessage::Handle owner, e_PM_CHANGESETTING_SELECT kind, int index = 0)
{
	CAppNodeGroupHandle(0).SendMessageToAllEditors(MYWM_CHANGESETTING,
		cxx::WindowMessage::ToWord(index), cxx::WindowMessage::ToLong(kind), MyGetAncestor(owner, GA_ROOT));
}

// タイプ別設定インポート
//		2010/4/12 Uchi
bool CDlgTypeList::Import()
{
	const auto hwndList = GetItemHwnd(IDC_LIST_TYPES);
	const int selectedIndex = SelectedType();
	if( selectedIndex < 0 ) return false;
	STypeConfig type;
	// ベースのデータは基本
	if( !CDocTypeManager().GetTypeConfig(CTypeConfig(0), type) ) return false;

	CImpExpType	cImpExpType( selectedIndex, type, hwndList );
	const STypeConfigMini* typeMini = nullptr;
	if( !CDocTypeManager().GetTypeConfigMini( CTypeConfig(selectedIndex), &typeMini ) ){
		return false;
	}
	const int selectedId = typeMini->Id();

	// インポート
	cImpExpType.SetBaseName( type.Name() );
	if (!cImpExpType.ImportUI( G_AppInstance(), GetHwnd() )) {
		// インポートをしていない
		return false;
	}
	const bool bAdd = cImpExpType.IsAddType();
	// UIを表示している間にずれているかもしれないのでindex再取得
	const int nIdx = bAdd ? AppendType() : CDocTypeManager().GetDocumentTypeOfId(selectedId).GetIndex();
	if (nIdx < 0) return false;
	type.SetIndex(nIdx);
	type.RefreshRegexRevision();
	// 適用
	if( !CDocTypeManager().SetTypeConfig(CTypeConfig(nIdx), type) ){
		SetData(-1);
		return false;
	}
	if( !bAdd ){
		SendChangeSetting(m_hwndParent, PM_CHANGESETTING_TYPE, nIdx);
	}

	// リスト再初期化
	SetData(nIdx);

	return true;
}

// タイプ別設定エクスポート
//		2010/4/12 Uchi
bool CDlgTypeList::Export()
{
	const auto hwndList = GetItemHwnd(IDC_LIST_TYPES);
	int nIdx = SelectedType();
	if( nIdx < 0 ) return false;
	STypeConfig types;
	if( !CDocTypeManager().GetTypeConfig(CTypeConfig(nIdx), types) ) return false;

	CImpExpType	cImpExpType( nIdx, types, hwndList );

	// エクスポート
	cImpExpType.SetBaseName( types.Name() );
	if (!cImpExpType.ExportUI( G_AppInstance(), GetHwnd() )) {
		// エクスポートをしていない
		return false;
	}

	return true;
}

/*! タイプ別設定初期化
	@date 2010/4/12 Uchi
	@date 2016.03.09 Moca 基本の初期化をサポート。基本の時は内蔵設定に戻す動作にする

	@retval true  正常
	@retval false 異常
*/
bool CDlgTypeList::InitializeType( void )
{
	int iDocType = SelectedType();
	if( iDocType < 0 ) return false;
	const STypeConfigMini* typeMini;
	if( !CDocTypeManager().GetTypeConfigMini(CTypeConfig(iDocType), &typeMini) ){
		// なんかエラーだった
		return false;
	}
	const STypeConfigMini selected = *typeMini;
	if( selected.Extensions()[0] != L'\0' || iDocType == 0 ){
		const int nRet = ::MYMESSAGEBOX(
			GetHwnd(),
			MB_YESNO | MB_ICONQUESTION,
			GSTR_APPNAME,
			LS(STR_DLGTYPELIST_INIT1),
			selected.Name() );
		if (nRet != IDYES) {
			return false;
		}
	}

	iDocType = CDocTypeManager().GetDocumentTypeOfId(selected.Id()).GetIndex();
	if( -1 == iDocType ){
		return false;
	}
//	_DefaultConfig(&types);		//規定値をコピー
	auto type = std::make_unique<STypeConfig>();
	if( 0 != iDocType ){
		if( !CDocTypeManager().GetTypeConfig(CTypeConfig(0), *type) ) return false;	// 基本をコピー

		// 同じ名前にならないように数字をつける
		WCHAR proposed[MAX_TYPES_NAME]{};
		::wcscpy_s(proposed, type->Name());
		int nNameNum = iDocType + 1;
		bool bUpdate = true;
		const int count = TypeCount();
		for(int i = 1; i < count; i++){
			if( bUpdate ){
				auto_sprintf( proposed, LS(STR_DLGTYPELIST_SETNAME), nNameNum );
				nNameNum++;
				bUpdate = false;
			}
			if( iDocType == i ){
				continue;
			}
			const STypeConfigMini* typeMini2 = nullptr;
			if( !CDocTypeManager().GetTypeConfigMini( CTypeConfig(i), &typeMini2 ) ){
				continue;
			}
			if( wcscmp(typeMini2->Name(), proposed) == 0 ){
				i = 0;
				bUpdate = true;
			}
		}
		type->SetName(proposed);
		type->SetExtensions(L"");
		type->SetIdentity(iDocType, (::GetTickCount() & 0x3fffffff) + iDocType * 0x10000);
		type->RefreshRegexRevision();
	}else{
		// 2016.03.09 基本の初期化
		CType_Basis basis;
		basis.InitTypeConfig(0, *type);
	}

	if( !CDocTypeManager().SetTypeConfig(CTypeConfig(iDocType), *type) ) return false;

	SendChangeSetting(m_hwndParent, PM_CHANGESETTING_TYPE, iDocType);

	// リスト再初期化
	SetData(iDocType);

	InfoMessage( GetHwnd(), LS(STR_DLGTYPELIST_INIT2), type->Name() );

	return true;
}

bool CDlgTypeList::CopyType()
{
	const int nNewTypeIndex = TypeCount();
	const int iDocType = SelectedType();
	STypeConfig type;
	if( iDocType < 0 || nNewTypeIndex >= MAX_TYPES
			|| !CDocTypeManager().GetTypeConfig(CTypeConfig(iDocType), type) ) return false;
	WCHAR proposed[MAX_TYPES_NAME]{};
	::wcscpy_s(proposed, type.Name());
	// 名前に2等を付ける
	int n = 1;
	bool bUpdate = true;
	for(int i = 0; i < nNewTypeIndex; i++){
		if( bUpdate ){
			WCHAR* p = nullptr;
			for(int k = (int)wcslen(proposed) - 1; 0 <= k; k--){
				if( WCODE::Is09(proposed[k]) ){
					p = &proposed[k];
				}else{
					break;
				}
			}
			if( p ){
				n = _wtoi(p) + 1;
				*p = L'\0';
			}else{
				n++;
			}
			WCHAR szNum[12];
			auto_sprintf( szNum, L"%d", n );
			auto nLen = int(wcslen(szNum));
			WCHAR szTemp[std::size(proposed) + 12];
			wcscpy( szTemp, proposed );
			auto nTempLen = int(wcslen(szTemp));
			CNativeW cmem;
			// バッファをはみ出さないように
			LimitStringLengthW( szTemp, nTempLen, int(std::size(proposed)) - nLen - 1, cmem );
			wcscpy_s( proposed, cmem.GetStringPtr() );
			wcscat_s( proposed, szNum );
			bUpdate = false;
		}
		const STypeConfigMini* typeMini = nullptr;
		if( !CDocTypeManager().GetTypeConfigMini( CTypeConfig(i), &typeMini ) ){
			continue;
		}
		if( wcscmp(typeMini->Name(), proposed) == 0 ){
			i = -1;
			bUpdate = true;
		}
	}
	if( !CDocTypeManager().AddTypeConfig(CTypeConfig(nNewTypeIndex)) ){
		return false;
	}
	type.SetName(proposed);
	type.SetIdentity(nNewTypeIndex, (::GetTickCount() & 0x3fffffff) + nNewTypeIndex * 0x10000);
	type.RefreshRegexRevision();
	const bool copied = CDocTypeManager().SetTypeConfig(CTypeConfig(nNewTypeIndex), type);
	SetData(nNewTypeIndex);
	return copied;
}

bool CDlgTypeList::MoveType(int offset)
{
	const int source = SelectedType();
	const int destination = source + offset;
	// The built-in type remains in slot zero even for a synthetic command.
	if( source <= 0 || destination <= 0 || destination >= TypeCount() ) return false;
	auto first = std::make_unique<STypeConfig>();
	auto second = std::make_unique<STypeConfig>();
	CDocTypeManager manager;
	if( !manager.GetTypeConfig(CTypeConfig(source), *first)
			|| !manager.GetTypeConfig(CTypeConfig(destination), *second) ) return false;
	first->SetIndex(destination);
	second->SetIndex(source);
	if( !manager.SetTypeConfig(CTypeConfig(source), *second) ) return false;
	if( !manager.SetTypeConfig(CTypeConfig(destination), *first) ){
		// Restore only our own intermediate value. A different editor may
		// already have changed or removed this slot while the tray replied.
		const STypeConfigMini* current = nullptr;
		if( manager.GetTypeConfigMini(CTypeConfig(source), &current) && current->Id() == second->Id() ){
			first->SetIndex(source);
			manager.SetTypeConfig(CTypeConfig(source), *first);
		}
		SendChangeSetting(m_hwndParent, PM_CHANGESETTING_ALL);
		SetData(source);
		return false;
	}
	SendChangeSetting(m_hwndParent, PM_CHANGESETTING_TYPE2, source);
	SendChangeSetting(m_hwndParent, PM_CHANGESETTING_TYPE2, destination);
	SetData(destination);
	return true;
}

int CDlgTypeList::AppendType()
{
	const int index = TypeCount();
	if( index <= 0 || index >= MAX_TYPES || !CDocTypeManager().AddTypeConfig(CTypeConfig(index)) ) return -1;
	return index;
}

bool CDlgTypeList::DelType()
{
	int iDocType = SelectedType();
	if( iDocType < 0 ) return false;
	if (iDocType == 0) {
		// 基本の場合には何もしない
		return true;
	}
	const STypeConfigMini* typeMini;
	if( !CDocTypeManager().GetTypeConfigMini(CTypeConfig(iDocType), &typeMini) ){
		// 謎のエラー
		return false;
	}
	const STypeConfigMini type = *typeMini; // ダイアログを出している間に変更されるかもしれないのでコピーする
	int nRet = ConfirmMessage( GetHwnd(),
		LS(STR_DLGTYPELIST_DEL), type.Name() );
	if (nRet != IDYES) {
		return false;
	}
	// ダイアログを出している間にタイプ別リストが更新されたかもしれないのでidから再検索
	CTypeConfig config = CDocTypeManager().GetDocumentTypeOfId(type.Id());
	if( !config.IsValidType() ){
		return false;
	}
	iDocType = config.GetIndex();
	if( !CDocTypeManager().DelTypeConfig(config) ) return false;
	SetData(iDocType);
	SendChangeSetting(m_hwndParent, PM_CHANGESETTING_ALL);
	return true;
}

/*! 再帰的レジストリコピー */
int CopyRegistry(HKEY srcRoot, const std::wstring& srcPath, HKEY destRoot, const std::wstring& destPath)
{
	int errorCode;
	CRegKey keySrc;
	if((errorCode = keySrc.Open(srcRoot, srcPath.c_str(), KEY_READ)) != 0){ return errorCode; }

	CRegKey keyDest;
	if((errorCode = keyDest.Open(destRoot, destPath.c_str(), KEY_READ | KEY_WRITE)) != 0)
	{
		if( (errorCode = keyDest.Create(destRoot, destPath.c_str())) != 0 ){ return errorCode; }
	}

	int index = 0;
	for (;;)
	{
		WCHAR szValue[ BUFFER_SIZE ] = {0};
		BYTE data[ BUFFER_SIZE ] = {0};
		DWORD dwDataLen;
		DWORD dwType;

		errorCode = keySrc.EnumValue(index, szValue, int(std::size(szValue)), &dwType, data, int(std::size(data)), &dwDataLen );
		if( errorCode == ERROR_NO_MORE_ITEMS ){
			errorCode = 0;
			break;
		}else if( errorCode ){
			return errorCode;
		}else{
			// 手抜き：データのサイズがBUFFER_SIZE(=1024)を超える場合を考慮していない
			if( (errorCode = keyDest.SetValue(szValue, data, dwDataLen, dwType)) != 0 ){ return errorCode; }
			index++;
		}
	}

	index = 0;
	WCHAR szSubKey[ BUFFER_SIZE ] = {0};
	for (;;)
	{
		errorCode = keySrc.EnumKey(index, szSubKey, int(std::size(szSubKey)));
		if( errorCode == ERROR_NO_MORE_ITEMS ){
			errorCode = 0;
			break;
		}else if( errorCode ){
			return errorCode;
		}else{
			if( (errorCode = CopyRegistry(srcRoot, srcPath + L"\\" + szSubKey, destRoot, destPath + L"\\" + szSubKey)) ){ return errorCode; }
			index++;
		}
	}

	return errorCode;
}

/*! 再帰的レジストリ削除 */
int DeleteRegistry(HKEY root, const std::wstring& path)
{
	int errorCode;
	CRegKey keySrc;
	if((errorCode = keySrc.Open(root, path.c_str(), KEY_READ | KEY_WRITE)) != 0){ return ERROR_SUCCESS; }

	int index = 0;
	index = 0;
	WCHAR szSubKey[ BUFFER_SIZE ] = {0};
	for (;;)
	{
		errorCode = keySrc.EnumKey(index, szSubKey, int(std::size(szSubKey)));
		if( errorCode == ERROR_NO_MORE_ITEMS ){
			errorCode = 0;
			break;
		}else if( errorCode ){
			return errorCode;
		}else{
			if( (errorCode = DeleteRegistry(root, path + L"\\" + szSubKey)) != 0 ){ return errorCode; }
		}
	}
	keySrc.Close();
	if( (errorCode = CRegKey::DeleteKey(root, path.c_str())) != 0 ){ return errorCode; }

	return errorCode;
}

/*!
	@brief 拡張子ごとの関連付けレジストリ設定を行う
	@param sExt	拡張子
	@param bDefProg [in]既定フラグ（ダブルクリックで起動させるか）
	レジストリアクセス方針
	・管理者権限なしで実施したいため、HKLMは読み込みのみとし、書き込みはHKCUに行う。
	処理の流れ
	・[HKCU\Software\Classes\.(拡張子)]の存在チェック
		存在しなければ
		・[HKCU\Software\Classes\.(拡張子)]を作成。値は「SakuraEditor_(拡張子)」
	・[HKCU\Software\Classes\.(拡張子)]の値が「SakuraEditor_(拡張子)」以外の場合、
		[HKCU\Software\Classes\.(拡張子)\SakuraEditorBackup]に値をコピーする
		値に「SakuraEditor_(拡張子)」を設定する
	・ProgID <- [HKCR\Software\Classes\.(拡張子)]の値
	・[HKCU\Software\Classes\(ProgID)]の存在チェック
		存在しなければ
		・[HKLM\Software\Classes\(HKLMのProgID)]の存在チェック
		存在すれば
			・[HKLM\Software\Classes\(ProgID)]の構造を[HKCU\Software\Classes\(ProgID)]にコピーする
	・[HKCU\Software\Classes\(ProgID)\shell\SakuraEditor\command]を作成。値は「"(サクラEXEパス)" "%1"」
	・[HKCU\Software\Classes\(ProgID)\shell\SakuraEditor]の値を「Sakura &Editor」とする
	・既定フラグ判定
		trueなら
			・[HKCU\Software\Classes\(ProgID)\shell]の値が空でなければ[HKCU\Software\Classes\(ProgID)\shell\SakuraEditor\ShellBackup]に退避する
			・[HKCU\Software\Classes\(ProgID)\shell]の値を「SakuraEditor」とする
		falseなら
			・[HKCU\Software\Classes\(ProgID)\shell\SakuraEditor\ShellBackup]の存在チェック
				存在すれば、退避した値を[HKCU\Software\Classes\(ProgID)\shell]に設定
				存在しなければ、[HKCU\Software\Classes\(ProgID)\shell]の値を削除
*/
int RegistExt(LPCWSTR sExt, bool bDefProg)
{
	int errorCode = ERROR_SUCCESS;
	std::wstring sBasePath = std::wstring( L"Software\\Classes\\" );

	//小文字化
	WCHAR szLowerExt[MAX_PATH] = {0};
	wcsncpy_s(szLowerExt, sExt, _TRUNCATE);
	CharLower(szLowerExt);

	std::wstring sDotExt = sBasePath + L"." + szLowerExt;
	std::wstring sGenProgID = std::wstring() + L"SakuraEditor_" + szLowerExt;

	CRegKey keyExt_HKLM;
	WCHAR szProgID_HKLM[ BUFFER_SIZE ] = {0};
	if( ( errorCode = keyExt_HKLM.Open(HKEY_LOCAL_MACHINE, sDotExt.c_str(), KEY_READ) ) == 0 )
	{
		keyExt_HKLM.GetValue(nullptr, szProgID_HKLM, int(std::size(szProgID_HKLM)));
	}

	CRegKey keyExt;
	if((errorCode = keyExt.Open(HKEY_CURRENT_USER, sDotExt.c_str(), KEY_READ | KEY_WRITE)) != 0)
	{
		if( (errorCode = keyExt.Create(HKEY_CURRENT_USER, sDotExt.c_str())) != 0 ){ return errorCode; }
	}

	WCHAR szProgID[ BUFFER_SIZE ] = {0};
	keyExt.GetValue(nullptr, szProgID, int(std::size(szProgID)));

	if(wcscmp( sGenProgID.c_str(), szProgID ) != 0) {
		if( szProgID[0] != L'\0' )
		{
			if( (errorCode = keyExt.SetValue(PROGID_BACKUP_NAME, szProgID)) != 0 ){ return errorCode; }
		} 
		if( (errorCode = keyExt.SetValue(nullptr, sGenProgID.c_str())) != 0 ){ return errorCode; }
	}

	std::wstring sProgIDPath = sBasePath + sGenProgID;
	if( ! CRegKey::ExistsKey(HKEY_CURRENT_USER, sProgIDPath.c_str()) )
	{
		if( szProgID_HKLM[0] != L'\0' )
		{
			if( (errorCode = CopyRegistry(HKEY_LOCAL_MACHINE, sBasePath + szProgID_HKLM, HKEY_CURRENT_USER, sProgIDPath)) != 0 ){ return errorCode; }
		}
	}

	std::wstring sShellPath = sProgIDPath + L"\\shell";
	std::wstring sShellActionPath = sShellPath + L"\\" + ACTION_NAME;
	std::wstring sShellActionCommandPath = sShellActionPath + L"\\command";
	std::wstring sBackupPath = sShellActionPath + ACTION_BACKUP_PATH;

	CRegKey keyShellActionCommand;
	if( (errorCode = keyShellActionCommand.Open(HKEY_CURRENT_USER, sShellActionCommandPath.c_str(), KEY_READ | KEY_WRITE)) != 0 )
	{
		if( (errorCode = keyShellActionCommand.Create(HKEY_CURRENT_USER, sShellActionCommandPath.c_str())) != 0 ){ return errorCode; }
	}

	WCHAR sExePath[_MAX_PATH] = {0};
	::GetModuleFileName( nullptr, sExePath, int(std::size(sExePath)) );
	std::wstring sCommandPathArg = std::wstring() + L"\"" + sExePath + L"\" \"%1\"";
	if( (errorCode = keyShellActionCommand.SetValue(nullptr, sCommandPathArg.c_str())) != 0 ){ return errorCode; }

	CRegKey keyShellAction;
	if( (errorCode = keyShellAction.Open(HKEY_CURRENT_USER, sShellActionPath.c_str(), KEY_READ | KEY_WRITE)) !=0 ){ return errorCode; }
	if( (errorCode = keyShellAction.SetValue(nullptr, L"Sakura &Editor")) != 0 ){ return errorCode; }

	CRegKey keyShell;
	if( (errorCode = keyShell.Open(HKEY_CURRENT_USER, sShellPath.c_str(), KEY_READ | KEY_WRITE)) != 0 ){ return errorCode; }
	WCHAR szShellValue[ BUFFER_SIZE ] = {0};
	keyShell.GetValue(nullptr, szShellValue, int(std::size(szShellValue)));
	if(bDefProg)
	{
		if( wcscmp(szShellValue, ACTION_NAME) != 0 )
		{
			if( szShellValue[0] != '\0')
			{
				CRegKey keyBackup;
				if (keyBackup.Open(HKEY_CURRENT_USER, sBackupPath.c_str(), KEY_READ | KEY_WRITE) != ERROR_SUCCESS)
				{
					if( (errorCode = keyBackup.Create(HKEY_CURRENT_USER, sBackupPath.c_str())) != 0 ){ return errorCode; }
				}
				keyBackup.SetValue(nullptr, szShellValue);
			}
			keyShell.SetValue(nullptr, ACTION_NAME);
		}
	}
	else
	{
		CRegKey keyBackup;
		if (keyBackup.Open(HKEY_CURRENT_USER, sBackupPath.c_str(), KEY_READ | KEY_WRITE) != ERROR_SUCCESS)
		{
			keyShell.DeleteValue(L"");
		}
		else
		{
			WCHAR sBackupValue[ BUFFER_SIZE ] = {0};
			keyBackup.GetValue(nullptr, sBackupValue, int(std::size(sBackupValue)));
			keyShell.SetValue(nullptr, sBackupValue);
		}
	}

	return ERROR_SUCCESS;
}

/*!
	@brief 拡張子ごとの関連付けレジストリ設定を削除する
	@param sExt	[in]拡張子
	処理の流れ
	・[HKCU\Software\Classes\.(拡張子)]の存在チェック
		存在しなければ終了
	・ProgID <- [HKCU\Software\Classes\.(拡張子)]の値
	・[HKCU\Software\Classes\(ProgID)\shell\SakuraEditor]の存在チェック
		存在しなければ終了
	・[HKCU\Software\Classes\(ProgID)\shell\SakuraEditor\ShellBackup]の存在チェック
		存在すれば、退避した値を[HKCU\Software\Classes\(ProgID)\shell]に設定
		存在しなければ、[HKCU\Software\Classes\(ProgID)\shell]の値を削除
	・ProgIDの先頭が"SakuraEditor_"か？
		そうなら[HKCU\Software\Classes\(ProgID)]と[HKCU\Software\Classes\.(拡張子)]を削除
	　　そうでなければ[HKCU\Software\Classes\(ProgID)\shell\SakuraEditor]を削除
*/
int UnregistExt(LPCWSTR sExt)
{
	int errorCode = ERROR_SUCCESS;
	std::wstring sBasePath = std::wstring( L"Software\\Classes\\" );

	//小文字化
	WCHAR szLowerExt[MAX_PATH] = {0};
	wcsncpy_s(szLowerExt, sExt, _TRUNCATE);
	CharLower(szLowerExt);

	std::wstring sDotExt = sBasePath + L"." + szLowerExt;

	CRegKey keyExt;
	if((errorCode = keyExt.Open(HKEY_CURRENT_USER, sDotExt.c_str(), KEY_READ | KEY_WRITE)) != 0)
	{
		return errorCode;
	}

	WCHAR szProgID[ BUFFER_SIZE ] = {0};
	keyExt.GetValue(nullptr, szProgID, int(std::size(szProgID)));

	if( szProgID[0] == L'\0' )
	{
		return ERROR_SUCCESS;
	}

	std::wstring sProgIDPath = sBasePath + szProgID;
	std::wstring sShellPath = sProgIDPath + L"\\shell";
	std::wstring sShellActionPath = sShellPath + L"\\" + ACTION_NAME;
	std::wstring sBackupPath = sShellActionPath + ACTION_BACKUP_PATH;

	CRegKey keyShellAction;
	if( (errorCode = keyShellAction.Open(HKEY_CURRENT_USER, sShellActionPath.c_str(), KEY_READ | KEY_WRITE)) != 0 )
	{
		return ERROR_SUCCESS;
	}

	CRegKey keyShell;
	if( (errorCode = keyShell.Open(HKEY_CURRENT_USER, sShellPath.c_str(), KEY_READ | KEY_WRITE)) != 0 ){ return errorCode; }
	CRegKey keyBackup;
	if (keyBackup.Open(HKEY_CURRENT_USER, sBackupPath.c_str(), KEY_READ | KEY_WRITE) != ERROR_SUCCESS)
	{
		keyShell.DeleteValue(L"");
	}
	else
	{
		WCHAR szBackupValue[ BUFFER_SIZE ] = {0};
		keyBackup.GetValue(nullptr, szBackupValue, int(std::size(szBackupValue)));
		keyShell.SetValue(nullptr, szBackupValue);
	}

	keyBackup.Close();
	keyShellAction.Close();
	if( wcsncmp_literal(szProgID, L"SakuraEditor_") == 0)
	{
		if( (errorCode = DeleteRegistry(HKEY_CURRENT_USER, sProgIDPath)) != 0 ){ return errorCode; }

		WCHAR szBackupValue[ BUFFER_SIZE ] = {0};
		keyExt.GetValue(PROGID_BACKUP_NAME, szBackupValue, int(std::size(szBackupValue)));
		if( szBackupValue[0] != L'\0' ){
			keyExt.SetValue(nullptr, szBackupValue);
		}else{
			if( (errorCode = DeleteRegistry(HKEY_CURRENT_USER, sDotExt)) != 0 ){ return errorCode; }
		}
	}else{
		if( (errorCode = DeleteRegistry(HKEY_CURRENT_USER, sShellActionPath)) != 0 ){ return errorCode; }
	}

	return ERROR_SUCCESS;
}

/*!
	@brief 拡張子ごとの関連付けレジストリ設定を確認する
	@param sExt			[in]拡張子
	@param pbRMenu		[out]関連付け設定
	@param pbDblClick	[out]既定設定
	処理の流れ
	・pbRMenu <- false, pbDblClick <- false
	・[HKCU\Software\Classes\.(拡張子)]の存在チェック
		存在しなければ終了
	・ProgID <- [HKCU\Software\Classes\.(拡張子)]の値
	・[HKCU\Software\Classes\(ProgID)\shell\SakuraEditor]の存在チェック
		存在しなければ終了
	・pbRMenu <- true
	・[HKCU\Software\Classes\(ProgID)\shell]の値をチェック
		「SakuraEditor」なら、pbDblClick <- true
*/
int CheckExt(LPCWSTR sExt, bool *pbRMenu, bool *pbDblClick)
{
	int errorCode = ERROR_SUCCESS;
	std::wstring sBasePath = std::wstring( L"Software\\Classes\\" );

	*pbRMenu = false;
	*pbDblClick = false;

	//小文字化
	WCHAR szLowerExt[MAX_PATH] = {0};
	wcsncpy_s(szLowerExt, sExt, _TRUNCATE);
	CharLower(szLowerExt);

	std::wstring sDotExt = sBasePath + L"." + szLowerExt;

	CRegKey keyExt;
	if((errorCode = keyExt.Open(HKEY_CURRENT_USER, sDotExt.c_str(), KEY_READ)) != 0)
	{
		return ERROR_SUCCESS;
	}

	WCHAR szProgID[ BUFFER_SIZE ] = {0};
	keyExt.GetValue(nullptr, szProgID, int(std::size(szProgID)));

	if(szProgID[0] == L'\0')
	{
		return ERROR_SUCCESS;
	}

	std::wstring sShellPath = std::wstring() + L"Software\\Classes\\" + szProgID + L"\\shell";
	std::wstring sShellActionPath = sShellPath + L"\\" + ACTION_NAME;
	if( ! CRegKey::ExistsKey(HKEY_CURRENT_USER, sShellActionPath.c_str()) )
	{
		return ERROR_SUCCESS;
	}
	*pbRMenu = true;

	CRegKey keyShell;
	if( (errorCode = keyShell.Open(HKEY_CURRENT_USER, sShellPath.c_str(), KEY_READ)) != 0 ){ return errorCode; }
	WCHAR szShellValue[ BUFFER_SIZE ] = {0};
	keyShell.GetValue(nullptr, szShellValue, int(std::size(szShellValue)));
	if( wcscmp( szShellValue, ACTION_NAME ) == 0 )
	{
		*pbDblClick = true;
	}

	return ERROR_SUCCESS;
}

/*!
	@brief レジストリ変更の警告メッセージを表示する
*/
bool CDlgTypeList::AlertFileAssociation()
{
	if( m_bAlertFileAssociation ){
		if( IDYES == ::MYMESSAGEBOX( 
						nullptr, MB_YESNO | MB_ICONEXCLAMATION | MB_APPLMODAL | MB_TOPMOST,
						GSTR_APPNAME,
						LS(STR_DLGTYPELIST_ACC))
					)
		{
			m_bAlertFileAssociation = false;	//「はい」なら最初の一度だけ確認する
			return true;
		}else{
			return false;
		}
	}
	return true;
}
