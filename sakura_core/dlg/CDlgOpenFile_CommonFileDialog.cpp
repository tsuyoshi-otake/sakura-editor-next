/*!	@file
	@brief ファイルオープンダイアログボックス

	@author Norio Nakatani
	@date	1998/08/10 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2001, jepro, Stonee, genta
	Copyright (C) 2002, MIK, YAZAKI, genta
	Copyright (C) 2003, MIK, KEITA, Moca, ryoji
	Copyright (C) 2004, genta
	Copyright (C) 2005, novice, ryoji
	Copyright (C) 2006, ryoji, Moca
	Copyright (C) 2018-2026, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include <bit>
#include "dlg/CDlgOpenFile.h"
#include "dlg/CDialog.h"
#include "func/Funccode.h"	//Stonee, 2001/05/18
#include "basis/CFileExt.h"
#include "env/CDocTypeManager.h"
#include "env/CShareData.h"
#include "env/CSakuraEnvironment.h"
#include "env/DLLSHAREDATA.h"
#include "CEditApp.h"
#include "basis/CEol.h"
#include "charset/CCodePage.h"
#include "doc/CDocListener.h"
#include "util/window.h"
#include "util/shell.h"
#include "util/file.h"
#include "util/os.h"
#include "util/module.h"
#include "util/design_template.h"
#include "basis/CMyString.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/StdControl.h"
#include "sakura_rc.h"
#include "sakura.hh"

static const DWORD p_helpids[] = {	//13100
//	IDOK,					HIDOK_OPENDLG,		//Winのヘルプで勝手に出てくる
//	IDCANCEL,				HIDCANCEL_OPENDLG,		//Winのヘルプで勝手に出てくる
//	IDC_BUTTON_HELP,		HIDC_OPENDLG_BUTTON_HELP,		//ヘルプボタン
	IDC_COMBO_CODE,			HIDC_OPENDLG_COMBO_CODE,		//文字コードセット
	IDC_COMBO_MRU,			HIDC_OPENDLG_COMBO_MRU,			//最近のファイル
	IDC_COMBO_OPENFOLDER,	HIDC_OPENDLG_COMBO_OPENFOLDER,	//最近のフォルダー
	IDC_COMBO_EOL,			HIDC_OPENDLG_COMBO_EOL,			//改行コード
	IDC_CHECK_BOM,			HIDC_OPENDLG_CHECK_BOM,			//BOM	// 2006.08.06 ryoji
	IDC_CHECK_CP,			HIDC_OPENDLG_CHECK_CP,			//CP
//	IDC_STATIC,				-1,
	0, 0
};


struct CDlgOpenFile_CommonFileDialog final : public IDlgOpenFile, private env::ShareDataClient
{
	using IDlgOpenFile::IDlgOpenFile;

	bool DoModal_GetOpenFileName(std::span<WCHAR> szPath, EFilter eAddFileter) override;
	bool DoModal_GetSaveFileName(std::span<WCHAR> szPath) override;
	bool DoModalOpenDlg( SLoadInfo* pLoadInfo, std::vector<std::wstring>*, bool bOptions ) override;
	bool DoModalSaveDlg( SSaveInfo*	pSaveInfo, bool bSimpleMode ) override;

private:
	void DlgOpenFail(void);

	class CDlgOpenFileData;
	static LRESULT APIENTRY OFNHookProcMain(cxx::WindowMessage::Handle frame, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long value, UINT_PTR subclass, DWORD_PTR context);
	static UINT_PTR CALLBACK OFNHookProc(cxx::WindowMessage::Handle child, UINT message,
		cxx::WindowMessage::Word word, cxx::WindowMessage::Long value);

	//! リトライ機能付き GetOpenFileName
	static bool _GetOpenFileNameRecover( OPENFILENAME* ofn );
	//! リトライ機能付き GetOpenFileName
	static bool GetSaveFileNameRecover( OPENFILENAME* ofn );

};

// One OPENFILENAME and its hooks share an address-stable invocation. The
// native dialog can copy OPENFILENAME, but lCustData always identifies this object.
class CDlgOpenFile_CommonFileDialog::CDlgOpenFileData final {
public:
	explicit CDlgOpenFileData(CDlgOpenFile_CommonFileDialog& owner) : m_owner(owner)
	{
		m_ofn.lStructSize = sizeof(m_ofn);
		m_ofn.lpfnHook = &OFNHookProc;
		m_ofn.lpTemplateName = MAKEINTRESOURCE(IDD_FILEOPEN);
		m_ofn.nFilterIndex = 1;
		m_ofn.lCustData = cxx::WindowMessage::ToLong(this);
		m_ofn.hwndOwner = owner.m_request->parent;
		m_ofn.hInstance = CSelectLang::getLangRsrcInstance();
		m_ofn.lpstrInitialDir = owner.m_request->initialFolder.c_str();
	}
	CDlgOpenFileData(const CDlgOpenFileData&) = delete;
	CDlgOpenFileData& operator=(const CDlgOpenFileData&) = delete;

private:
	friend struct CDlgOpenFile_CommonFileDialog;
	CDlgOpenFile_CommonFileDialog& m_owner;
	std::vector<WCHAR> m_fileNames;

	void InitLayout();
	int AddComboCodePages(int selected);
	void RememberBounds() const
	{
		RECT frame{};
		if (::GetWindowRect(m_hwndOpenDlg, &frame)) {
			m_owner.m_pShareData->EditCommonSettings().m_sOthers.m_rcOpenDialog = frame;
		}
	}

	// Resolve the file name control in either version of the system dialog.
	[[nodiscard]] cxx::WindowMessage::Handle FileNameControl() const noexcept
	{
		const auto combo = ::GetDlgItem(m_hwndOpenDlg, cmb13);
		return ::IsWindow(combo) ? combo : ::GetDlgItem(m_hwndOpenDlg, edt1);
	}

	void ResizeFileNames(DWORD size)
	{
		m_fileNames.resize(size);
		m_ofn.lpstrFile = m_fileNames.data();
		m_ofn.nMaxFile = size;
	}

	int m_nHelpTopicID = 0;
	bool m_bViewMode = false;
	bool m_bIsSaveDialog = false;
	ECodeType m_nCharCode = CODE_AUTODETECT;
	CEol m_cEol;
	bool m_bUseCharCode = false;
	bool m_bUseEol = false;
	bool m_bBom = false;
	bool m_bUseBom = false;
	SFilePath m_szPath{}; // Path after completing the default extension.
	bool m_bInitCodePage = false;

	OPENFILENAME m_ofn{};
	cxx::WindowMessage::Handle m_child = nullptr;
	cxx::WindowMessage::Handle m_hwndOpenDlg = nullptr;
	cxx::WindowMessage::Handle m_hwndComboMRU = nullptr;
	cxx::WindowMessage::Handle m_hwndComboOPENFOLDER = nullptr;
	cxx::WindowMessage::Handle m_hwndComboCODES = nullptr;
	cxx::WindowMessage::Handle m_hwndComboEOL = nullptr;
	cxx::WindowMessage::Handle m_hwndCheckBOM = nullptr;
};

/*
|| 	開くダイアログのサブクラスプロシージャ

	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
*/
LRESULT APIENTRY CDlgOpenFile_CommonFileDialog::OFNHookProcMain(cxx::WindowMessage::Handle frame,
	UINT message, cxx::WindowMessage::Word word, cxx::WindowMessage::Long value, UINT_PTR subclass, DWORD_PTR context)
{
	if (message == WM_DESTROY) {
		::RemoveWindowSubclass(frame, &OFNHookProcMain, subclass);
		return 0;
	}
	auto* const data = std::bit_cast<CDlgOpenFileData*>(context);
	if (data && data->m_hwndOpenDlg == frame) {
		if (message == WM_MOVE) {
			data->RememberBounds();
		} else if (message == WM_COMMAND && HIWORD(word) == BN_CLICKED) {
			switch (LOWORD(word)) {
			case pshHelp:
				MyWinHelp(frame, HELP_CONTEXT, data->m_nHelpTopicID);
				break;
			case chx1:
				data->m_bViewMode = ::IsDlgButtonChecked(frame, chx1) != 0;
				break;
			}
		}
	}
	return ::DefSubclassProc(frame, message, word, value);
}

// Child hook. Install the borrowed context before InitLayout sends WM_SIZE.
// Ignore messages before attachment and after the child is destroyed.
UINT_PTR CALLBACK CDlgOpenFile_CommonFileDialog::OFNHookProc(
	cxx::WindowMessage::Handle hdlg, UINT uiMsg, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	CDlgOpenFileData* pData;
	if (uiMsg == WM_INITDIALOG) {
		const auto* ofn = std::bit_cast<const OPENFILENAME*>(lParam);
		if (!ofn || !ofn->lCustData) return FALSE;
		pData = std::bit_cast<CDlgOpenFileData*>(ofn->lCustData);
	} else {
		pData = std::bit_cast<CDlgOpenFileData*>(::GetWindowLongPtrW(hdlg, DWLP_USER));
		if (!pData || pData->m_child != hdlg) return FALSE;
		if (uiMsg == WM_NCDESTROY) {
			::SetWindowLongPtrW(hdlg, DWLP_USER, 0);
			pData->m_child = nullptr;
			return FALSE;
		}
	}
	POINT					po;
	RECT					rc;
	OFNOTIFY*				pofn;
	WORD					wNotifyCode;
	WORD					wID;
	int						nIdx;

	//	From Here	Feb. 9, 2001 genta
	static const int		nEolValueArr[] = {
		static_cast<int>(EEolType::none),
		static_cast<int>(EEolType::cr_and_lf),
		static_cast<int>(EEolType::line_feed),
		static_cast<int>(EEolType::carriage_return),
	};
	//	文字列はResource内に入れる
	static const WCHAR*	const	pEolNameArr[] = {
		L"変換なし", // ダミー
		L"CR+LF",
		L"LF (UNIX)",
		L"CR (Mac)",
	};
	int nEolNameArrNum = int(std::size(pEolNameArr));

//	To Here	Feb. 9, 2001 genta

	switch( uiMsg ){
	case WM_MOVE:
//		MYTRACE( L"WM_MOVE 2\n" );
		break;
	case WM_SIZE:
		{
			constexpr int nRightMargin = 24;
			const int nWidth = LOWORD(lParam);	// width of client area

			/* 「開く」ダイアログのサイズと位置 */
			pData->RememberBounds();

			// 2005.10.29 ryoji 最近のファイル／フォルダー コンボの右端を子ダイアログの右端に合わせる
			if (!::GetWindowRect(pData->m_hwndComboMRU, &rc)) return 0;
			po.x = rc.left;
			po.y = rc.top;
			::ScreenToClient( hdlg, &po );
			::SetWindowPos( pData->m_hwndComboMRU, nullptr, 0, 0, nWidth - po.x - nRightMargin, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOOWNERZORDER | SWP_NOZORDER );
			::SetWindowPos( pData->m_hwndComboOPENFOLDER, nullptr, 0, 0, nWidth - po.x - nRightMargin, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOOWNERZORDER | SWP_NOZORDER );
			return 0;
		}
	case WM_INITDIALOG:
		{
			UpdateDialogFont( hdlg );

			pData->m_child = hdlg;
			/* Explorerスタイルの「開く」ダイアログのハンドル */
			pData->m_hwndOpenDlg = ::GetParent( hdlg );
			/* コントロールのハンドル */
			pData->m_hwndComboCODES = ::GetDlgItem( hdlg, IDC_COMBO_CODE );
			pData->m_hwndComboMRU = ::GetDlgItem( hdlg, IDC_COMBO_MRU );
			pData->m_hwndComboOPENFOLDER = ::GetDlgItem( hdlg, IDC_COMBO_OPENFOLDER );
			pData->m_hwndComboEOL = ::GetDlgItem( hdlg, IDC_COMBO_EOL );
			pData->m_hwndCheckBOM = ::GetDlgItem( hdlg, IDC_CHECK_BOM );//	Jul. 26, 2003 ryoji BOMチェックボックス
			pData->m_bInitCodePage = false;

			// 2005.11.02 ryoji 初期レイアウト設定
			::SetLastError(ERROR_SUCCESS);
			if (!::SetWindowLongPtrW(hdlg, DWLP_USER, cxx::WindowMessage::ToLong(pData))
				&& ::GetLastError() != ERROR_SUCCESS) {
				pData->m_child = nullptr;
				::PostMessageAny(pData->m_hwndOpenDlg, WM_COMMAND, IDCANCEL, 0);
				return FALSE;
			}
			pData->InitLayout();

			/* コンボボックスのユーザー インターフェースを拡張インターフェースにする */
			ApiWrap::Combo_SetExtendedUI( pData->m_hwndComboCODES, TRUE );
			ApiWrap::Combo_SetExtendedUI( pData->m_hwndComboMRU, TRUE );
			ApiWrap::Combo_SetExtendedUI( pData->m_hwndComboOPENFOLDER, TRUE );
			ApiWrap::Combo_SetExtendedUI( pData->m_hwndComboEOL, TRUE );

			//	From Here Feb. 9, 2001 genta
			//	改行コードの選択コンボボックス初期化
			//	必要なときのみ利用する
			if( pData->m_bUseEol ){
				//	値の設定
				// 2013.05.27 初期値をSaveInfoから設定する
				int nIdxSel = 0;
				for( int i = 0; i < nEolNameArrNum; ++i ){
					if( i == 0 ){
						nIdx = ApiWrap::Combo_AddString( pData->m_hwndComboEOL, LS(STR_DLGOPNFL1) );
					}else{
						nIdx = ApiWrap::Combo_AddString( pData->m_hwndComboEOL, pEolNameArr[i] );
					}
					ApiWrap::Combo_SetItemData( pData->m_hwndComboEOL, nIdx, nEolValueArr[i] );
					if( nEolValueArr[i] == static_cast<int>(pData->m_cEol.GetType()) ){
						nIdxSel = nIdx;
					}
				}
				ApiWrap::Combo_SetCurSel( pData->m_hwndComboEOL, nIdxSel );
			}
			else {
				//	使わないときは隠す
				::ShowWindow( ::GetDlgItem( hdlg, IDC_STATIC_EOL ), SW_HIDE );
				::ShowWindow( pData->m_hwndComboEOL, SW_HIDE );
			}
			//	To Here Feb. 9, 2001 genta

			//	From Here Jul. 26, 2003 ryoji BOMチェックボックスの初期化
			if( pData->m_bUseBom ){
				CCodePage::UpdateBomCheck(pData->m_hwndCheckBOM, pData->m_nCharCode,
					pData->m_nCharCode, pData->m_bBom);
			}
			else {
				//	使わないときは隠す
				::ShowWindow( pData->m_hwndCheckBOM, SW_HIDE );
			}
			//	To Here Jul. 26, 2003 ryoji BOMチェックボックスの初期化

			/* Explorerスタイルの「開く」ダイアログをフック */
			if (!::SetWindowSubclass(pData->m_hwndOpenDlg, &OFNHookProcMain, 0, std::bit_cast<DWORD_PTR>(pData))) {
				::PostMessageAny(pData->m_hwndOpenDlg, WM_COMMAND, IDCANCEL, 0);
				return FALSE;
			}

			if (!CCodePage::InitializeEncodingCombo(pData->m_hwndComboCODES, pData->m_nCharCode,
					!pData->m_bIsSaveDialog)) {
				CheckDlgButtonBool( hdlg, IDC_CHECK_CP, true );
				if( -1 == pData->AddComboCodePages(pData->m_nCharCode) ){
					ApiWrap::Combo_SetCurSel( pData->m_hwndComboCODES, 0 );
				}
			}
			if( !pData->m_bUseCharCode ){
				::ShowWindow( GetDlgItem( hdlg, IDC_STATIC_CHARCODE ), SW_HIDE );
				::ShowWindow( pData->m_hwndComboCODES, SW_HIDE );
			}


			/* ビューモードの初期値セット */
			::CheckDlgButton( pData->m_hwndOpenDlg, chx1, pData->m_bViewMode );
		}
		break;
	case WM_NOTIFY:
		pofn = std::bit_cast<OFNOTIFY*>(lParam);
		if (!pofn) return FALSE;
		switch( pofn->hdr.code ){
		case CDN_FILEOK:
			// 拡張子の補完を自前で行う	// 2006.11.10 ryoji
			{
				if( pData->m_bIsSaveDialog ){
					if (!pofn->lpOFN) return FALSE;
					const auto& ofn = *pofn->lpOFN;
					if (!ofn.lpstrFile) return FALSE;
					WCHAR spec[_MAX_PATH]{};
					CommDlg_OpenSave_GetSpec(pData->m_hwndOpenDlg, spec, std::size(spec));
					const std::wstring_view typed(spec);
					const auto first = typed.find_first_not_of(L' ');
					pData->m_szPath.assign(ofn.lpstrFile);
					// 二重引用符と末尾の "." は拡張子補完を抑止する。
					if (first == typed.npos || typed[first] != L'"') {
						WCHAR extension[_MAX_EXT]{};
						_wsplitpath_s(ofn.lpstrFile, nullptr, 0, nullptr, 0, nullptr, 0, extension, std::size(extension));
						if (extension[0] != L'.') {
							if (ofn.nFilterIndex == 1) {
								const std::wstring_view mask = pData->m_owner.m_request->wildcard;
								const auto dot = mask.find(L'.');
								if (dot != mask.npos) {
									const auto suffix = mask.substr(dot, mask.find(L';', dot) - dot);
									if (suffix.size() >= 2 && suffix[1] != L'*') pData->m_szPath.append(suffix);
								}
							} else if (ofn.nFilterIndex == 2) {
								pData->m_szPath.append(L".txt");
							}
						}
					}

					// ファイルの上書き確認を自前で行う	// 2006.11.10 ryoji
					if( IsFileExists(pData->m_szPath, true) ){
						WCHAR szText[_MAX_PATH + 100];
						::wcsncpy_s(szText, pData->m_szPath, _TRUNCATE);
						::wcscat(szText, LS(STR_DLGOPNFL2));
						if( IDYES != ::MessageBox( pData->m_hwndOpenDlg, szText, LS(STR_DLGOPNFL3), MB_YESNO | MB_ICONEXCLAMATION) ){
							::SetWindowLongPtr( hdlg, DWLP_MSGRESULT, TRUE );
							return TRUE;
						}
					}
				}

				const auto encoding = CCodePage::SelectedEncoding(pData->m_hwndComboCODES);
				if (pData->m_bUseCharCode && encoding == CODE_NONE) {
					::SetWindowLongPtrW(hdlg, DWLP_MSGRESULT, TRUE);
					return TRUE;
				}
				if (encoding != CODE_NONE) pData->m_nCharCode = encoding;
				//	Feb. 9, 2001 genta
				if( pData->m_bUseEol ){
					nIdx = ApiWrap::Combo_GetCurSel( pData->m_hwndComboEOL );
					const auto eol = ApiWrap::Combo_GetItemData(pData->m_hwndComboEOL, nIdx);
					pData->m_cEol = static_cast<EEolType>(eol);
				}
				//	From Here Jul. 26, 2003 ryoji
				//	BOMチェックボックスの状態を取得
				if( pData->m_bUseBom ){
					pData->m_bBom = ApiWrap::BtnCtl_GetCheck(pData->m_hwndCheckBOM) == BST_CHECKED;
				}
				//	To Here Jul. 26, 2003 ryoji

//				MYTRACE( L"文字コード  lRes=%d\n", lRes );
//				MYTRACE( L"pofn->hdr.code=CDN_FILEOK        \n" );break;
			}
			break;	/* CDN_FILEOK */

		case CDN_SELCHANGE :
			{
				if( pData->m_ofn.Flags & OFN_ALLOWMULTISELECT ){
					DWORD nLength = CommDlg_OpenSave_GetSpec( pData->m_hwndOpenDlg, nullptr, 0 );
					nLength += _MAX_PATH + 2;
					if( pData->m_ofn.nMaxFile < nLength ){
						pData->ResizeFileNames(nLength);
					}
				}
			}
			// MYTRACE( L"pofn->hdr.code=CDN_SELCHANGE     \n" );
			break;
		default:
			break;
		}

//		MYTRACE( L"=======================\n" );
		break;
	case WM_COMMAND:
		wNotifyCode = HIWORD(wParam);	// notification code
		wID = LOWORD(wParam);			// item, control, or accelerator identifier
		switch( wNotifyCode ){
		case CBN_SELCHANGE:
		{
			const auto hwndCtl = cxx::WindowMessage::Sender(lParam);
			if (!hwndCtl || hwndCtl != ::GetDlgItem(hdlg, wID)) return FALSE;
			switch( wID ){
			//	From Here Jul. 26, 2003 ryoji
			//	文字コードの変更をBOMチェックボックスに反映
			case IDC_COMBO_CODE:
				CCodePage::UpdateBomCheck(pData->m_hwndCheckBOM,
					CCodePage::SelectedEncoding(hwndCtl), pData->m_nCharCode, pData->m_bBom);
				break;
			//	To Here Jul. 26, 2003 ryoji
			case IDC_COMBO_MRU:
			case IDC_COMBO_OPENFOLDER:
				{
					WCHAR	szWork[_MAX_PATH + 1];
					nIdx = ApiWrap::Combo_GetCurSel( hwndCtl );

					if (ApiWrap::Combo_GetLBText(hwndCtl, nIdx, szWork) >= 0) {
						// 2005.11.02 ryoji ファイル名指定のコントロールを確認する
						const auto hwndFilebox = pData->FileNameControl();
						if( ::IsWindow( hwndFilebox ) ){
							::SetWindowText( hwndFilebox, szWork );
							if( IDC_COMBO_OPENFOLDER == wID )
								::PostMessageAny( hwndFilebox, WM_KEYDOWN, VK_RETURN, 0 );
						}
					}
				}
				break;
			default:
				break;
			}
			break;	/* CBN_SELCHANGE */
		}
		case CBN_DROPDOWN: {
			const auto source = cxx::WindowMessage::Sender(lParam);
			if (wID != IDC_COMBO_MRU && wID != IDC_COMBO_OPENFOLDER) break;
			const bool files = wID == IDC_COMBO_MRU;
			if (!source || source != (files ? pData->m_hwndComboMRU : pData->m_hwndComboOPENFOLDER)) return FALSE;
			if (!ApiWrap::Combo_GetCount(source)) {
				const auto& history = files ? pData->m_owner.m_request->recentFiles : pData->m_owner.m_request->recentFolders;
				for (const auto& path : history) ApiWrap::Combo_AddString(source, path.c_str());
			}
			CDialog::OnCbnDropDown(source, true);
			break;
		}
		case BN_CLICKED:
			switch( wID ){
			case IDC_CHECK_CP:
				{
					if( IsDlgButtonCheckedBool( hdlg, IDC_CHECK_CP ) ){
						pData->AddComboCodePages(-1);
					}
				}
				break;
			default:
				break;
			}
			break;	// BN_CLICKED
		default:
			break;
		}
		break;	/* WM_COMMAND */

	//@@@ 2002.01.08 add start
	case WM_HELP:
		{
			const auto* help = std::bit_cast<const HELPINFO*>(lParam);
			if (!help) return FALSE;
			MyWinHelp(static_cast<cxx::WindowMessage::Handle>(help->hItemHandle), HELP_WM_HELP, cxx::WindowMessage::ToWord(p_helpids));	// 2006.10.10 ryoji MyWinHelpに変更に変更
		}
		return TRUE;

	//Context Menu
	case WM_CONTEXTMENU:
		MyWinHelp(hdlg, HELP_CONTEXTMENU, cxx::WindowMessage::ToWord(p_helpids));	// 2006.10.10 ryoji MyWinHelpに変更に変更
		return TRUE;
	//@@@ 2002.01.08 add end

	default:
		return FALSE;
	}
	return TRUE;
}

int CDlgOpenFile_CommonFileDialog::CDlgOpenFileData::AddComboCodePages(int selected)
{
	if (m_bInitCodePage) return -1;
	m_bInitCodePage = true;
	::EnableWindow(::GetDlgItem(m_child, IDC_CHECK_CP), FALSE);
	return CCodePage::AddComboCodePages(m_hwndComboCODES, selected);
}

/*!
	@date 2002/08/21 カレントディレクトリを変更するかどうかのオプションを追加
	@date 2003.05.12 MIK 拡張子フィルタでタイプ別設定の拡張子を使うように。
		拡張子フィルタの管理をCFileExtクラスで行う。
	@date 2005.02.20 novice 拡張子を省略したら補完する
*/
bool CDlgOpenFile_CommonFileDialog::DoModal_GetOpenFileName(
	std::span<WCHAR> szPath,
	EFilter eAddFilter
)
{
	const auto cchPath = std::size(szPath);

	assert(_MAX_PATH <= cchPath);
	assert(cchPath <= UINT_MAX);

	auto pszPath = std::data(szPath);

	//カレントディレクトリを保存。関数から抜けるときに自動でカレントディレクトリは復元される。
	CCurrentDirectoryBackupPoint cCurDirBackup;

	//	2003.05.12 MIK
	CFileExt	cFileExt;
	cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_EXTNAME1), m_request->wildcard.c_str() );

	switch( eAddFilter ){
	case EFITER_TEXT:
		cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_EXTNAME2), L"*.txt" );
		break;
	case EFITER_MACRO:
		cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_MACROS), L"*.js;*.vbs;*.ppa;*.py;*.mac" );
		cFileExt.AppendExtRaw( L"JScript", L"*.js" );
		cFileExt.AppendExtRaw( L"VBScript", L"*.vbs" );
		cFileExt.AppendExtRaw( L"Pascal", L"*.ppa" );
		cFileExt.AppendExtRaw( L"Python", L"*.py" );
		cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_KEY_MACRO), L"*.mac" );
		break;
	case EFITER_NONE:
	default:
		break;
	}

	if (m_request->wildcard != L"*.*") {
		cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_EXTNAME3), L"*.*" );
	}

	/* 構造体の初期化 */
	auto pData = std::make_unique<CDlgOpenFileData>(*this);

	pData->m_ofn.lpstrFilter = cFileExt.GetExtFilter();
	// From Here Jun. 23, 2002 genta
	// 「開く」での初期フォルダーチェック強化
// 2005/02/20 novice デフォルトのファイル名は何も設定しない
	{
		WCHAR szDrive[_MAX_DRIVE];
		WCHAR szDir[_MAX_DIR];
		WCHAR szName[_MAX_FNAME];
		WCHAR szExt  [_MAX_EXT];

		//	Jun. 23, 2002 Thanks to sui
		my_splitpath_w( pszPath, szDrive, szDir, szName, szExt );

		//	指定されたファイルが存在しないとき szName == NULL
		//	ファイルの場所にディレクトリを指定するとエラーになるので
		//	ファイルが無い場合は全く指定しないことにする．
		if( szName[0] == L'\0' ){
			pszPath[0] = L'\0';
		}
		else {
			WCHAR szRelPath[_MAX_PATH];
			auto_sprintf( szRelPath, L"%s%s%s%s", szDrive, szDir, szName, szExt );
			const WCHAR* p = szRelPath;
			if( ! ::GetLongFileName( p, pszPath ) ){
				if( auto_strcpy_s(szPath, p) != 0 ) return false;
			}
		}
	}
	pData->m_ofn.lpstrFile = pszPath;
	// To Here Jun. 23, 2002 genta

	pData->m_ofn.nMaxFile = DWORD(cchPath);

	pData->m_ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
	pData->m_ofn.lpstrDefExt = L""; // 2005/02/20 novice 拡張子を省略したら補完する

	// 2010.08.28 Moca DLLが読み込まれるので移動
	ChangeCurrentDirectoryToExeDir();

	if( _GetOpenFileNameRecover( &pData->m_ofn ) ){
		return true;
	}
	else{
		//	May 29, 2004 genta 関数にまとめた
		DlgOpenFail();
		return false;
	}
}

/*! 保存ダイアログ モーダルダイアログの表示
	@param pszPath [i/o] 初期ファイル名．選択されたファイル名の格納場所

	@date 2002/08/21 カレントディレクトリを変更するかどうかのオプションを追加
	@date 2003.05.12 MIK 拡張子フィルタでタイプ別設定の拡張子を使うように。
		拡張子フィルタの管理をCFileExtクラスで行う。
	@date 2005.02.20 novice 拡張子を省略したら補完する
*/
bool CDlgOpenFile_CommonFileDialog::DoModal_GetSaveFileName(
	std::span<WCHAR> szPath
)
{
	const auto cchPath = std::size(szPath);

	assert(_MAX_PATH <= cchPath);
	assert(cchPath <= UINT_MAX);

	auto pszPath = std::data(szPath);

	//カレントディレクトリを保存。関数から抜けるときに自動でカレントディレクトリは復元される。
	CCurrentDirectoryBackupPoint cCurDirBackup;

	//	2003.05.12 MIK
	CFileExt	cFileExt;
	cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_EXTNAME1), m_request->wildcard.c_str() );
	cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_EXTNAME2), L"*.txt" );
	cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_EXTNAME3), L"*.*" );
	
	// 2010.08.28 カレントディレクトリを移動するのでパス解決する
	if( pszPath[0] ){
		WCHAR szFullPath[_MAX_PATH];
		const WCHAR* pOrg = pszPath;
		if( ::GetLongFileName( pOrg, szFullPath ) ){
			// 成功。書き戻す
			if( auto_strcpy_s(szPath, szFullPath) != 0 ) return false;
		}
	}

	/* 構造体の初期化 */
	auto pData = std::make_unique<CDlgOpenFileData>(*this);
	pData->m_ofn.lpstrFilter = cFileExt.GetExtFilter();
	pData->m_ofn.lpstrFile = pszPath; // 2005/02/20 novice デフォルトのファイル名は何も設定しない

	pData->m_ofn.nMaxFile = DWORD(cchPath);

	pData->m_ofn.Flags = OFN_CREATEPROMPT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_OVERWRITEPROMPT;

	pData->m_ofn.lpstrDefExt = L"";	// 2005/02/20 novice 拡張子を省略したら補完する

	// 2010.08.28 Moca DLLが読み込まれるので移動
	ChangeCurrentDirectoryToExeDir();

	if( GetSaveFileNameRecover( &pData->m_ofn ) ){
		return true;
	}
	else{
		//	May 29, 2004 genta 関数にまとめた
		DlgOpenFail();
		return false;
	}
}

/*! 「開く」ダイアログ モーダルダイアログの表示
	@date 2003.05.12 MIK 拡張子フィルタでタイプ別設定の拡張子を使うように。
		拡張子フィルタの管理をCFileExtクラスで行う。
	@date 2005.02.20 novice 拡張子を省略したら補完する
*/
bool CDlgOpenFile_CommonFileDialog::DoModalOpenDlg(
	SLoadInfo* pLoadInfo,
	std::vector<std::wstring>* pFileNames,
	bool bOptions
)
{
	auto pData = std::make_unique<CDlgOpenFileData>(*this);
	pData->m_bIsSaveDialog = FALSE;	/* 保存のダイアログか */

	bool bMultiSelect = pFileNames != nullptr;

	// ファイルの種類	2003.05.12 MIK
	CFileExt	cFileExt;
	cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_EXTNAME3), L"*.*" );
	cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_EXTNAME2), L"*.txt" );
	const auto typeCount = m_pShareData->TypeCount();
	if (typeCount < 0 || typeCount > MAX_TYPES) return false;
	CDocTypeManager types;
	for (int i = 0; i < typeCount; ++i) {
		const STypeConfigMini* type = nullptr;
		if (!types.GetTypeConfigMini(CTypeConfig(i), &type) || !type) return false;
		cFileExt.AppendExt( type->Name(), type->Extensions() );
	}

	//メンバの初期化
	pData->m_bViewMode = pLoadInfo->bViewMode;
	pData->m_nCharCode = pLoadInfo->eCharCode;	/* 文字コード自動判別 */
	pData->m_nHelpTopicID = ::FuncID_To_HelpContextID(F_FILEOPEN);	//Stonee, 2001/05/18 機能番号からヘルプトピック番号を調べるようにした
	pData->m_bUseCharCode = true;
	pData->m_bUseEol = false;	//	Feb. 9, 2001 genta
	pData->m_bUseBom = false;	//	Jul. 26, 2003 ryoji

	//OPENFILENAME構造体の初期化
	pData->m_ofn.lpstrFilter = cFileExt.GetExtFilter();
	pData->ResizeFileNames(2000);
	wcscpy_s(pData->m_ofn.lpstrFile, pData->m_ofn.nMaxFile, pLoadInfo->cFilePath);
	pData->m_ofn.Flags = OFN_EXPLORER | OFN_CREATEPROMPT | OFN_FILEMUSTEXIST | OFN_ENABLETEMPLATE | OFN_ENABLEHOOK | OFN_SHOWHELP | OFN_ENABLESIZING;
	if( pData->m_bViewMode ) pData->m_ofn.Flags |= OFN_READONLY;
	if( bMultiSelect ){
		pData->m_ofn.Flags |= OFN_ALLOWMULTISELECT;
	}
	pData->m_ofn.lpstrDefExt = L"";	// 2005/02/20 novice 拡張子を省略したら補完する
	if( bOptions == false ){
		pData->m_ofn.Flags |= OFN_HIDEREADONLY;
		pData->m_bUseCharCode = false;
	}

	//カレントディレクトリを保存。関数を抜けるときに自動でカレントディレクトリは復元されます。
	CCurrentDirectoryBackupPoint cCurDirBackup;

	// 2010.08.28 Moca DLLが読み込まれるので移動
	ChangeCurrentDirectoryToExeDir();

	//ダイアログ表示
	bool bDlgResult = _GetOpenFileNameRecover( &pData->m_ofn );
	if( bDlgResult ){
		if( bMultiSelect ){
			pLoadInfo->cFilePath = L"";
			if( pData->m_ofn.nFileOffset < wcslen( pData->m_ofn.lpstrFile ) ){
				pFileNames->push_back( pData->m_ofn.lpstrFile );
			}else{
				const WCHAR* pos = pData->m_ofn.lpstrFile;
				pos += wcslen(pos) + 1;
				while( *pos != L'\0' ){
					std::wstring path = pData->m_ofn.lpstrFile;
					path.append( L"\\" );
					path.append( pos );
					pFileNames->push_back(std::move(path));
					pos += wcslen(pos) + 1;
				}
			}
		}else{
			pLoadInfo->cFilePath = pData->m_ofn.lpstrFile;
		}
		pLoadInfo->eCharCode = pData->m_nCharCode;
		pLoadInfo->bViewMode = pData->m_bViewMode;
	}
	else{
		DlgOpenFail();
	}
	return bDlgResult;
}

/*! 保存ダイアログ モーダルダイアログの表示

	@date 2001.02.09 genta	引数追加
	@date 2003.05.12 MIK 拡張子フィルタでタイプ別設定の拡張子を使うように。
		拡張子フィルタの管理をCFileExtクラスで行う。
	@date 2003.07.26 ryoji BOMパラメータ追加
	@date 2005.02.20 novice 拡張子を省略したら補完する
	@date 2006.11.10 ryoji フックを使う場合は拡張子の補完を自前で行う
		Windowsで関連付けが無いような拡張子を指定して保存すると、明示的に
		拡張子入力してあるのにデフォルト拡張子が補完されてしまうことがある。
			例）hoge.abc -> hoge.abc.txt
		自前で補完することでこれを回避する。（実際の処理はフックプロシージャの中）
*/
bool CDlgOpenFile_CommonFileDialog::DoModalSaveDlg(
	SSaveInfo* pSaveInfo,
	bool bSimpleMode
)
{
	auto pData = std::make_unique<CDlgOpenFileData>(*this);
	pData->m_bIsSaveDialog = TRUE;	/* 保存のダイアログか */

	//	2003.05.12 MIK
	CFileExt	cFileExt;
	cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_EXTNAME1), m_request->wildcard.c_str() );
	cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_EXTNAME2), L"*.txt" );
	cFileExt.AppendExtRaw( LS(STR_DLGOPNFL_EXTNAME3), L"*.*" );

	// ファイル名の初期設定	// 2006.11.10 ryoji
	auto path = pSaveInfo->Path();
	if (!path.IsValidPath()) path.Assign(LS(STR_NO_TITLE2));

	//OPENFILENAME構造体の初期化
	pData->m_ofn.lpstrFilter = cFileExt.GetExtFilter();
	pData->m_ofn.lpstrFile = path;	// 2005/02/20 novice デフォルトのファイル名は何も設定しない
	pData->m_ofn.nMaxFile = _MAX_PATH;
	pData->m_ofn.Flags = OFN_CREATEPROMPT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_OVERWRITEPROMPT | OFN_SHOWHELP | OFN_ENABLESIZING;
	if( !bSimpleMode ){
		pData->m_ofn.Flags = pData->m_ofn.Flags | OFN_ENABLETEMPLATE | OFN_ENABLEHOOK;
		pData->m_ofn.Flags &= ~OFN_OVERWRITEPROMPT;	// 2006.11.10 ryoji 上書き確認もフックの中で自前で処理する
	}

// 2005/02/20 novice 拡張子を省略したら補完する
//	pData->m_ofn.lpstrDefExt = L"";
	pData->m_ofn.lpstrDefExt = (pData->m_ofn.Flags & OFN_ENABLEHOOK)? nullptr: L"";	// 2006.11.10 ryoji フックを使うときは自前で拡張子を補完する

	//カレントディレクトリを保存。関数から抜けるときに自動でカレントディレクトリは復元される。
	CCurrentDirectoryBackupPoint cCurDirBackup;

	// 2010.08.28 Moca DLLが読み込まれるので移動
	ChangeCurrentDirectoryToExeDir();

	pData->m_nCharCode = pSaveInfo->Encoding();

	//	From Here Feb. 9, 2001 genta
	if(!bSimpleMode){
		pData->m_cEol = pSaveInfo->LineEnding();	//	初期値は「改行コードを保存」に固定 // 2013.05.27 初期値を指定
		pData->m_bUseEol = true;
	}
	else{
		pData->m_bUseEol = false;
	}

	//	To Here Feb. 9, 2001 genta
	//	Jul. 26, 2003 ryoji BOM設定
	if(!bSimpleMode){
		pData->m_bBom = pSaveInfo->WriteBom();
		pData->m_bUseBom = true;
		pData->m_bUseCharCode = true;
	}
	else{
		pData->m_bUseBom = false;
		pData->m_bUseCharCode = false;
	}

	pData->m_nHelpTopicID = ::FuncID_To_HelpContextID(F_FILESAVEAS_DIALOG);	//Stonee, 2001/05/18 機能番号からヘルプトピック番号を調べるようにした
	if (GetSaveFileNameRecover(&pData->m_ofn)) {
		if (pData->m_ofn.Flags & OFN_ENABLEHOOK) {
			// 自前で拡張子の補完を行ったときのファイルパス	// 2006.11.10 ryoji
			path.Assign(pData->m_szPath);
		} else if (pData->m_ofn.lpstrFile != path.c_str()) {
			path = pData->m_ofn.lpstrFile;
		}
		pSaveInfo->SelectPath(path);
		pSaveInfo->SelectFormat(pData->m_nCharCode,
			pData->m_bUseBom ? pData->m_bBom : pSaveInfo->WriteBom(),
			pData->m_bUseEol ? pData->m_cEol : pSaveInfo->LineEnding());
		return true;
	}
	else{
		pSaveInfo->SelectPath(path);
		//	May 29, 2004 genta 関数にまとめた
		DlgOpenFail();
		return false;
	}
}

/*! @brief コモンダイアログボックス失敗処理

	コモンダイアログボックスからFALSEが返された場合に
	エラー原因を調べてエラーならメッセージを出す．
	
	@author genta
	@date 2004.05.29 genta 元々あった部分をまとめた
*/
void CDlgOpenFile_CommonFileDialog::DlgOpenFail(void)
{
	const WCHAR*	pszError;
	DWORD dwError = ::CommDlgExtendedError();
	if( dwError == 0 ){
		//	ユーザーキャンセルによる
		return;
	}
	
	switch( dwError ){
	case CDERR_DIALOGFAILURE  : pszError = L"CDERR_DIALOGFAILURE  "; break;
	case CDERR_FINDRESFAILURE : pszError = L"CDERR_FINDRESFAILURE "; break;
	case CDERR_NOHINSTANCE    : pszError = L"CDERR_NOHINSTANCE    "; break;
	case CDERR_INITIALIZATION : pszError = L"CDERR_INITIALIZATION "; break;
	case CDERR_NOHOOK         : pszError = L"CDERR_NOHOOK         "; break;
	case CDERR_LOCKRESFAILURE : pszError = L"CDERR_LOCKRESFAILURE "; break;
	case CDERR_NOTEMPLATE     : pszError = L"CDERR_NOTEMPLATE     "; break;
	case CDERR_LOADRESFAILURE : pszError = L"CDERR_LOADRESFAILURE "; break;
	case CDERR_STRUCTSIZE     : pszError = L"CDERR_STRUCTSIZE     "; break;
	case CDERR_LOADSTRFAILURE : pszError = L"CDERR_LOADSTRFAILURE "; break;
	case FNERR_BUFFERTOOSMALL : pszError = L"FNERR_BUFFERTOOSMALL "; break;
	case CDERR_MEMALLOCFAILURE: pszError = L"CDERR_MEMALLOCFAILURE"; break;
	case FNERR_INVALIDFILENAME: pszError = L"FNERR_INVALIDFILENAME"; break;
	case CDERR_MEMLOCKFAILURE : pszError = L"CDERR_MEMLOCKFAILURE "; break;
	case FNERR_SUBCLASSFAILURE: pszError = L"FNERR_SUBCLASSFAILURE"; break;
	default: pszError = L"UNKNOWN_ERRORCODE"; break;
	}

	ErrorBeep();
	TopErrorMessage( m_request->parent,
		LS(STR_DLGOPNFL_ERR1),
		pszError
	);
}

// Use the same frame and file-name control as the history notification.
void CDlgOpenFile_CommonFileDialog::CDlgOpenFileData::InitLayout()
{
	const auto hwndOpenDlg = m_hwndOpenDlg;
	const auto hwndDlg = m_child;
	const auto hwndBaseCtrl = m_hwndComboCODES;
	const auto hwndFilelabel = ::GetDlgItem(hwndOpenDlg, stc3);
	const auto hwndFilebox = FileNameControl();
	if (!::IsWindow(hwndFilelabel) || !::IsWindow(hwndFilebox) || !hwndBaseCtrl) return;
	RECT rcBase{};
	RECT rc{};
	POINT po{};
	int nLeft;
	int nShift;
	int nWidth;

	// コントロールの基準位置、移動量を決定する
	::GetWindowRect( hwndFilelabel, &rc );
	nLeft = rc.left;						// 左端に揃えるコントロールの位置
	::GetWindowRect( hwndFilebox, &rc );
	::GetWindowRect( hwndBaseCtrl, &rcBase );
	nShift = rc.left - rcBase.left;			// 左端以外のコントロールの右方向への相対移動量

	// 追加コントロールをすべて移動する
	// ・基準コントロールよりも左にあるものはファイル名ラベルに合わせて左端に移動
	// ・その他は移動基準コントロール（ファイル名ボックスと左端を合わせるコントロール）と同じだけ右方向へ相対移動
	auto hwndCtrl = ::GetWindow( hwndDlg, GW_CHILD );
	while( hwndCtrl ){
		if( ::GetDlgCtrlID(hwndCtrl) != stc32 ){
			::GetWindowRect( hwndCtrl, &rc );
			po.x = ( rc.right < rcBase.left )? nLeft: rc.left + nShift;
			po.y = rc.top;
			::ScreenToClient( hwndDlg, &po );
			::SetWindowPos( hwndCtrl, nullptr, po.x, po.y, 0, 0, SWP_NOSIZE | SWP_NOOWNERZORDER | SWP_NOZORDER );
		}
		hwndCtrl = ::GetWindow( hwndCtrl, GW_HWNDNEXT );
	}

	// 標準コントロールのプレースフォルダー（stc32）と子ダイアログの幅をオープンダイアログの幅にあわせる
	//     WM_INITDIALOG を抜けるとさらにオープンダイアログ側で現在の位置関係からレイアウト調整が行われる
	//     ここで以下の処理をやっておかないとコントロールが意図しない場所に動いてしまうことがある
	//     （例えば、BOM のチェックボックスが画面外に飛んでしまうなど）

	// オープンダイアログのクライアント領域の幅を取得する
	::GetClientRect( hwndOpenDlg, &rc );
	nWidth = rc.right - rc.left;

	// 標準コントロールプレースフォルダーの幅を変更する
	hwndCtrl = ::GetDlgItem( hwndDlg, stc32 );
	::GetWindowRect( hwndCtrl, &rc );
	::SetWindowPos( hwndCtrl, nullptr, 0, 0, nWidth, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOOWNERZORDER | SWP_NOZORDER );

	// 子ダイアログの幅を変更する
	// ※この SetWindowPos() の中で WM_SIZE が発生する
	::GetWindowRect( hwndDlg, &rc );
	::SetWindowPos( hwndDlg, nullptr, 0, 0, nWidth, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOOWNERZORDER | SWP_NOZORDER );
}

/*! リトライ機能付き GetOpenFileName
	@author Moca
	@date 2006.09.03 新規作成
*/
bool CDlgOpenFile_CommonFileDialog::_GetOpenFileNameRecover( OPENFILENAME* ofn )
{
	BOOL bRet = ::GetOpenFileName( ofn );
	if( !bRet  ){
		if( FNERR_INVALIDFILENAME == ::CommDlgExtendedError() ){
			ofn->lpstrFile[0] = L'\0';
			ofn->lpstrInitialDir = L"";
			bRet = ::GetOpenFileName( ofn );
		}
	}
	return bRet!=FALSE;
}

/*! リトライ機能付き GetSaveFileName
	@author Moca
	@date 2006.09.03 新規作成
*/
bool CDlgOpenFile_CommonFileDialog::GetSaveFileNameRecover( OPENFILENAME* ofn )
{
	BOOL bRet = ::GetSaveFileName( ofn );
	if( !bRet  ){
		if( FNERR_INVALIDFILENAME == ::CommDlgExtendedError() ){
			ofn->lpstrFile[0] = L'\0';
			ofn->lpstrInitialDir = L"";
			bRet = ::GetSaveFileName( ofn );
		}
	}
	return bRet!=FALSE;
}

std::unique_ptr<IDlgOpenFile> New_CDlgOpenFile_CommonFileDialog(
	std::shared_ptr<const FileDialogRequest> request)
{
	return std::make_unique<CDlgOpenFile_CommonFileDialog>(std::move(request));
}
