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
#include <shobjidl.h>
#include "charset/CCodePage.h"
#include "dlg/CDlgOpenFile.h"

#include "CSelectLang.h"
#include "charset/charset.h"
#include "env/CDocTypeManager.h"
#include "doc/CDocListener.h"
#include "util/shell.h"
#include "util/file.h"
#include "util/os.h"
#include "util/module.h"
#include "cxx/TComImpl.hpp"
#include <sakura/shareddata/SharedDataCapabilities.h>

struct CDlgOpenFile_CommonItemDialog final
	:
	public IDlgOpenFile,
	private cxx::TComImpl<IFileDialogEvents, IFileDialogControlEvents>
{
	using IDlgOpenFile::IDlgOpenFile;

	bool DoModal_GetOpenFileName(std::span<WCHAR> szPath, EFilter eAddFileter) override;
	bool DoModal_GetSaveFileName(std::span<WCHAR> szPath) override;
	bool DoModalOpenDlg( SLoadInfo* pLoadInfo,
						 std::vector<std::wstring>* pFileNames,
						 bool bOptions ) override;
	bool DoModalSaveDlg( SSaveInfo*	pSaveInfo,
						 bool bSimpleMode ) override;

private:
	bool DoModalOpenDlgImpl0( bool bAllowMultiSelect,
							  std::vector<std::wstring>* pFileNames,
							  LPCWSTR fileName,
							  const std::vector<COMDLG_FILTERSPEC>& specs );
	HRESULT DoModalOpenDlgImpl1( IFileOpenDialog* pFileOpenDialog,
								 bool bAllowMultiSelect,
								 std::vector<std::wstring>* pFileNames,
								 LPCWSTR fileName,
								 const std::vector<COMDLG_FILTERSPEC>& specs );
	bool DoModalSaveDlgImpl0( std::span<WCHAR> pszPath );
	HRESULT DoModalSaveDlgImpl1( IFileSaveDialog* pFileSaveDialog,
								 std::span<WCHAR> pszPath );


	enum class Mode { Plain, OpenReadOnlyOption, Open, Save };
	Mode m_mode = Mode::Plain;
	bool m_bViewMode = false;
	ECodeType m_nCharCode = CODE_NONE;
	CEol			m_cEol;
	bool			m_bBom = false;		//!< BOMを付けるかどうか	//	Jul. 26, 2003 ryoji BOM

	static HRESULT AddComboCodePages(IFileDialogCustomize& controls, int selected);
	HRESULT Customize(IFileDialogCustomize& controls);
	HRESULT ShowWithEvents(IFileDialog& dialog);

	// IFileDialogEvents

	HRESULT STDMETHODCALLTYPE OnFileOk(
		/* [in] */ [[maybe_unused]] __RPC__in_opt IFileDialog *pfd) override {
		return E_NOTIMPL;
	}
		
	HRESULT STDMETHODCALLTYPE OnFolderChanging(
		/* [in] */ [[maybe_unused]] __RPC__in_opt IFileDialog *pfd,
		/* [in] */ [[maybe_unused]] __RPC__in_opt IShellItem *psiFolder) override {
		return E_NOTIMPL;
	}
		
	HRESULT STDMETHODCALLTYPE OnFolderChange(
		/* [in] */ [[maybe_unused]] __RPC__in_opt IFileDialog *pfd) override {
		return E_NOTIMPL;
	}
		
	HRESULT STDMETHODCALLTYPE OnSelectionChange(
		/* [in] */ [[maybe_unused]] __RPC__in_opt IFileDialog *pfd) override {
		return E_NOTIMPL;
	}
		
	HRESULT STDMETHODCALLTYPE OnShareViolation(
		/* [in] */ [[maybe_unused]] __RPC__in_opt IFileDialog *pfd,
		/* [in] */ [[maybe_unused]] __RPC__in_opt IShellItem *psi,
		/* [out] */ [[maybe_unused]] __RPC__out FDE_SHAREVIOLATION_RESPONSE *pResponse) override {
		return E_NOTIMPL;
	}
		
	HRESULT STDMETHODCALLTYPE OnTypeChange(
		/* [in] */ [[maybe_unused]] __RPC__in_opt IFileDialog *pfd) override {
		return E_NOTIMPL;
	}
		
	HRESULT STDMETHODCALLTYPE OnOverwrite(
		/* [in] */ [[maybe_unused]] __RPC__in_opt IFileDialog *pfd,
		/* [in] */ [[maybe_unused]] __RPC__in_opt IShellItem *psi,
		/* [out] */ [[maybe_unused]] __RPC__out FDE_OVERWRITE_RESPONSE *pResponse) override {
		return E_NOTIMPL;
	}

	// IFileDialogControlEvents

	HRESULT STDMETHODCALLTYPE OnItemSelected(
		/* [in] */ __RPC__in_opt IFileDialogCustomize *pfdc,
		/* [in] */ DWORD dwIDCtl,
		/* [in] */ DWORD dwIDItem) override;
		
	HRESULT STDMETHODCALLTYPE OnButtonClicked(
		/* [in] */ [[maybe_unused]] __RPC__in_opt IFileDialogCustomize *pfdc,
		/* [in] */ [[maybe_unused]] DWORD dwIDCtl) override {
		return E_NOTIMPL;
	}
	
	HRESULT STDMETHODCALLTYPE OnCheckButtonToggled(
		/* [in] */ __RPC__in_opt IFileDialogCustomize *pfdc,
		/* [in] */ DWORD dwIDCtl,
		/* [in] */ BOOL bChecked) override;
	
	HRESULT STDMETHODCALLTYPE OnControlActivating(
		/* [in] */ [[maybe_unused]] __RPC__in_opt IFileDialogCustomize *pfdc,
		/* [in] */ [[maybe_unused]] DWORD dwIDCtl) override {
		return E_NOTIMPL;
	}
};

enum CtrlId {
	CHECK_READONLY = 2000,
	LABEL_CODE,
	COMBO_CODE,
	CHECK_BOM,
	CHECK_CP,
	LABEL_EOL,
	COMBO_EOL,
	LABEL_MRU,
	COMBO_MRU,
	LABEL_OPENFOLDER,
	COMBO_OPENFOLDER,
};

bool CDlgOpenFile_CommonItemDialog::DoModal_GetOpenFileName(
	std::span<WCHAR> szPath,
	EFilter eAddFilter
)
{
	const auto cchPath = std::size(szPath);

	assert(_MAX_PATH <= cchPath);

	auto pszPath = std::data(szPath);

	//	2003.05.12 MIK
	std::vector<COMDLG_FILTERSPEC> specs;
	specs.reserve(7);
	std::vector<std::wstring> strs;
	strs.reserve(8);

	strs.push_back(LS(STR_DLGOPNFL_EXTNAME1));
	specs.push_back(COMDLG_FILTERSPEC{strs.back().c_str(), m_request->wildcard.c_str()});

	switch( eAddFilter ){
	case EFITER_TEXT:
		strs.push_back(LS(STR_DLGOPNFL_EXTNAME2));
		specs.push_back(COMDLG_FILTERSPEC{strs.back().c_str(), L"*.txt"});
		break;
	case EFITER_MACRO:
		strs.push_back(LS(STR_DLGOPNFL_MACROS));
		specs.push_back(COMDLG_FILTERSPEC{strs.back().c_str(), L"*.js;*.vbs;*.ppa;*.py;*.mac"});
		specs.push_back(COMDLG_FILTERSPEC{L"JScript", L"*.js"});
		specs.push_back(COMDLG_FILTERSPEC{L"VBScript", L"*.vbs"});
		specs.push_back(COMDLG_FILTERSPEC{L"Pascal", L"*.ppa"});
		specs.push_back(COMDLG_FILTERSPEC{L"Python", L"*.py"});
		strs.push_back(LS(STR_DLGOPNFL_KEY_MACRO));
		specs.push_back(COMDLG_FILTERSPEC{strs.back().c_str(), L"*.mac"});
		break;
	case EFITER_NONE:
	default:
		break;
	}

	if (m_request->wildcard != L"*.*") {
		strs.push_back(LS(STR_DLGOPNFL_EXTNAME3));
		specs.push_back(COMDLG_FILTERSPEC{strs.back().c_str(), L"*.*"});
	}

	std::vector<std::wstring> fileNames;
	bool ret = DoModalOpenDlgImpl0(false, &fileNames, L"", specs);
	if (ret) {
		::wcscpy_s(pszPath, cchPath, fileNames[0].c_str());
	}
	return ret;
}

/*! 保存ダイアログ モーダルダイアログの表示
	@param pszPath [i/o] 初期ファイル名．選択されたファイル名の格納場所
*/
bool CDlgOpenFile_CommonItemDialog::DoModal_GetSaveFileName(
	std::span<WCHAR> szPath
)
{
	if( szPath.size() < _MAX_PATH ) return false;

	auto pszPath = std::data(szPath);

	// 2010.08.28 カレントディレクトリを移動するのでパス解決する
	if( pszPath[0] ){
		WCHAR szFullPath[_MAX_PATH];
		const WCHAR* pOrg = pszPath;
		if( ::GetLongFileName( pOrg, szFullPath ) ){
			// 成功。書き戻す
			if( auto_strcpy_s(szPath, szFullPath) != 0 ) return false;
		}
	}

	return DoModalSaveDlgImpl0(szPath);
}

HRESULT CDlgOpenFile_CommonItemDialog::Customize(IFileDialogCustomize& controls)
{
	HRESULT hr;
#define RETURN_IF_FAILED if (FAILED(hr)) { /* __debugbreak(); */ return hr; }
	if (m_mode == Mode::Open || m_mode == Mode::OpenReadOnlyOption) {
		hr = controls.AddCheckButton(CtrlId::CHECK_READONLY, LS(STR_FILEDIALOG_READONLY), m_bViewMode ? TRUE : FALSE); RETURN_IF_FAILED
	}

	if (m_mode == Mode::Open || m_mode == Mode::Save) {
		hr = controls.StartVisualGroup(CtrlId::LABEL_CODE, LS(STR_FILEDIALOG_CODE)); RETURN_IF_FAILED
		hr = controls.AddComboBox(CtrlId::COMBO_CODE); RETURN_IF_FAILED
		bool bCodeSel = false;
		ECodeType eCodeSel = CODE_NONE;
		for( int i = (m_mode == Mode::Save ? 1 : 0) /* 保存の場合は自動選択飛ばし */; i < CCodeTypesForCombobox::GetCount(); ++i ){
			auto code = CCodeTypesForCombobox::GetCode(i);
			hr = controls.AddControlItem(CtrlId::COMBO_CODE, (DWORD)code, CCodeTypesForCombobox::GetName(i)); RETURN_IF_FAILED
			if( code == m_nCharCode ){
				bCodeSel = true;
				eCodeSel = code;
			}
		}
		if (bCodeSel) {
			hr = controls.SetSelectedControlItem(CtrlId::COMBO_CODE, (DWORD)eCodeSel); RETURN_IF_FAILED
			hr = controls.AddCheckButton(CtrlId::CHECK_CP, L"C&P", FALSE); RETURN_IF_FAILED
		}
		else {
			hr = AddComboCodePages(controls, m_nCharCode); RETURN_IF_FAILED
			if (hr == S_FALSE) {
				hr = controls.SetSelectedControlItem(CtrlId::COMBO_CODE, CODE_SJIS); RETURN_IF_FAILED
			}
			hr = controls.AddCheckButton(CtrlId::CHECK_CP, L"C&P", TRUE); RETURN_IF_FAILED
			hr = controls.SetControlState(CtrlId::CHECK_CP, CDCS_VISIBLE); RETURN_IF_FAILED
		}
		if (m_mode == Mode::Save) {
			hr = controls.AddCheckButton(CtrlId::CHECK_BOM, L"&BOM", FALSE); RETURN_IF_FAILED
			if (CCodeTypeName(m_nCharCode).UseBom()) {
				hr = controls.SetCheckButtonState(CtrlId::CHECK_BOM, m_bBom ? TRUE : FALSE); RETURN_IF_FAILED
			}
			else {
				hr = controls.SetControlState(CtrlId::CHECK_BOM, CDCS_VISIBLE); RETURN_IF_FAILED
			}
		}
		hr = controls.EndVisualGroup(); RETURN_IF_FAILED
	}

	if (m_mode == Mode::Save) {
		hr = controls.StartVisualGroup(CtrlId::LABEL_EOL, LS(STR_FILEDIALOG_EOL)); RETURN_IF_FAILED
		hr = controls.AddComboBox(CtrlId::COMBO_EOL); RETURN_IF_FAILED
		hr = controls.AddControlItem(CtrlId::COMBO_EOL, static_cast<DWORD>(EEolType::none), LS(STR_DLGOPNFL1)); RETURN_IF_FAILED
		hr = controls.AddControlItem(CtrlId::COMBO_EOL, static_cast<DWORD>(EEolType::cr_and_lf), L"CR+LF"); RETURN_IF_FAILED
		hr = controls.AddControlItem(CtrlId::COMBO_EOL, static_cast<DWORD>(EEolType::line_feed), L"LF (UNIX)"); RETURN_IF_FAILED
		hr = controls.AddControlItem(CtrlId::COMBO_EOL, static_cast<DWORD>(EEolType::carriage_return), L"CR (Mac)"); RETURN_IF_FAILED
		hr = controls.SetSelectedControlItem(CtrlId::COMBO_EOL, 0); RETURN_IF_FAILED
		hr = controls.EndVisualGroup(); RETURN_IF_FAILED
	}

	hr = controls.StartVisualGroup(CtrlId::LABEL_MRU, LS(STR_FILEDIALOG_MRU)); RETURN_IF_FAILED
	hr = controls.AddComboBox(CtrlId::COMBO_MRU); RETURN_IF_FAILED
	for (size_t i = 0; i < m_request->recentFiles.size(); ++i) {
		hr = controls.AddControlItem(CtrlId::COMBO_MRU, DWORD(i + 1), m_request->recentFiles[i].c_str()); RETURN_IF_FAILED
	}
	hr = controls.EndVisualGroup(); RETURN_IF_FAILED
	hr = controls.StartVisualGroup(CtrlId::LABEL_OPENFOLDER, LS(STR_FILEDIALOG_OPENFOLDER)); RETURN_IF_FAILED
	hr = controls.AddComboBox(CtrlId::COMBO_OPENFOLDER); RETURN_IF_FAILED
	for (size_t i = 0; i < m_request->recentFolders.size(); ++i) {
		hr = controls.AddControlItem(CtrlId::COMBO_OPENFOLDER, DWORD(i + 1), m_request->recentFolders[i].c_str()); RETURN_IF_FAILED
	}
	hr = controls.EndVisualGroup(); RETURN_IF_FAILED
#undef RETURN_IF_FAILED
	return hr;
}

// The dialog owns the subscription during customization and Show. Its COM
// interfaces do not survive this invocation, including failures in setup.
HRESULT CDlgOpenFile_CommonItemDialog::ShowWithEvents(IFileDialog& dialog)
{
	cxx::com_pointer<IFileDialogCustomize> controls;
	if (m_mode != Mode::Plain) {
		const auto queried = dialog.QueryInterface(IID_PPV_ARGS(&controls));
		if (FAILED(queried)) return queried;
	}
	DWORD cookie = 0;
	const auto advised = dialog.Advise(this, &cookie);
	if (FAILED(advised)) return advised;
	dialog::FileDialogSubscription subscription(dialog, cookie);
	if (controls) {
		const auto configured = Customize(*controls);
		if (FAILED(configured)) return subscription.Complete(configured);
	}
	return subscription.Complete(dialog.Show(m_request->parent));
}

HRESULT CDlgOpenFile_CommonItemDialog::DoModalOpenDlgImpl1(
	IFileOpenDialog* pFileOpenDialog,
	bool bAllowMultiSelect,
	std::vector<std::wstring>* pFileNames,
	LPCWSTR fileName,
	const std::vector<COMDLG_FILTERSPEC>& specs)
{
	//カレントディレクトリを保存。関数から抜けるときに自動でカレントディレクトリは復元される。
	CCurrentDirectoryBackupPoint cCurDirBackup;

	// 2010.08.28 Moca DLLが読み込まれるので移動
	ChangeCurrentDirectoryToExeDir();

	HRESULT hr;
#define RETURN_IF_FAILED if (FAILED(hr)) { /* __debugbreak(); */ return hr; }
	FILEOPENDIALOGOPTIONS options;
	hr = pFileOpenDialog->GetOptions(&options); RETURN_IF_FAILED
	options |= FOS_NOCHANGEDIR | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST;
	if (bAllowMultiSelect) {
		options |= FOS_ALLOWMULTISELECT;
	}

	hr = pFileOpenDialog->SetOptions(options); RETURN_IF_FAILED
	hr = pFileOpenDialog->SetFileTypes(UINT(specs.size()), &specs[0]); RETURN_IF_FAILED
	hr = pFileOpenDialog->SetFileName(fileName); RETURN_IF_FAILED

	cxx::com_pointer<IShellItem> psiFolder;
	SHCreateItemFromParsingName(m_request->initialFolder.c_str(), nullptr, IID_PPV_ARGS(&psiFolder));
	hr = pFileOpenDialog->SetFolder(psiFolder); RETURN_IF_FAILED

	hr = ShowWithEvents(*pFileOpenDialog); RETURN_IF_FAILED

	cxx::com_pointer<IShellItemArray> pShellItems;
	hr = pFileOpenDialog->GetResults(&pShellItems); RETURN_IF_FAILED
	DWORD numItems;
	hr = pShellItems->GetCount(&numItems); RETURN_IF_FAILED
	pFileNames->resize(numItems);
	for (DWORD i = 0; i < numItems; ++i) {
		cxx::com_pointer<IShellItem> pShellItem;
		hr = pShellItems->GetItemAt(i, &pShellItem); RETURN_IF_FAILED
		PWSTR pszFilePath;
		hr = pShellItem->GetDisplayName(SIGDN_FILESYSPATH, &pszFilePath); RETURN_IF_FAILED
		(*pFileNames)[i] = pszFilePath;
		CoTaskMemFree(pszFilePath);
	}
#undef RETURN_IF_FAILED
	return S_OK;
}

bool CDlgOpenFile_CommonItemDialog::DoModalOpenDlgImpl0(
	bool bAllowMultiSelect,
	std::vector<std::wstring>* pFileNames,
	LPCWSTR fileName,
	const std::vector<COMDLG_FILTERSPEC>& specs)
{
	cxx::com_pointer<IFileOpenDialog> pFileDialog;
	HRESULT hr;
#define RETURN_IF_FAILED if (FAILED(hr)) { /* __debugbreak(); */ return false; }
	hr = pFileDialog.CreateInstance(
		CLSID_FileOpenDialog,
		nullptr,
		CLSCTX_ALL
	); RETURN_IF_FAILED
	hr = DoModalOpenDlgImpl1(pFileDialog, bAllowMultiSelect, pFileNames, fileName, specs);
	RETURN_IF_FAILED
#undef RETURN_IF_FAILED
	return true;
}

/*! 「開く」ダイアログ モーダルダイアログの表示
*/
bool CDlgOpenFile_CommonItemDialog::DoModalOpenDlg(
	SLoadInfo* pLoadInfo,
	std::vector<std::wstring>* pFileNames,
	bool bOptions )
{
	// ファイルの種類	2003.05.12 MIK
	const int nTypesCount = legacy::shareddata::RequireSharedDataCapabilities().Settings().Snapshot().TypeCount();
	if (nTypesCount < 0 || nTypesCount > MAX_TYPES) return false;

	// COM borrows the labels and extensions. Keep both independent of the
	// mutable shared type table through the entire modal message loop.
	const std::wstring allFiles = LS(STR_DLGOPNFL_EXTNAME3);
	const std::wstring textFiles = LS(STR_DLGOPNFL_EXTNAME2);
	std::vector<COMDLG_FILTERSPEC> specs{ {allFiles.c_str(), L"*.*"}, {textFiles.c_str(), L"*.txt"} };
	specs.reserve(2 + nTypesCount);
	std::vector<std::wstring> names;
	std::vector<std::wstring> extensions;
	names.reserve(nTypesCount);
	extensions.reserve(nTypesCount);
	CDocTypeManager docTypeMgr;
	for (int i = 0; i < nTypesCount; ++i) {
		const STypeConfigMini* type = nullptr;
		if (!docTypeMgr.GetTypeConfigMini(CTypeConfig(i), &type) || !type) return false;
		names.emplace_back(type->Name(), wcsnlen_s(type->Name(), std::size(type->Name())));
		extensions.push_back(CDocTypeManager::ConvertTypesExtToDlgExt(type->Extensions(), nullptr));
		specs.push_back({names.back().c_str(), extensions.back().c_str()});
	}
	m_bViewMode = pLoadInfo->bViewMode;
	m_nCharCode = pLoadInfo->eCharCode;	/* 文字コード自動判別 */
	m_mode = bOptions ? Mode::Open : Mode::OpenReadOnlyOption;
	bool ret = DoModalOpenDlgImpl0(true, pFileNames, pLoadInfo->cFilePath, specs);
	if (ret) {
		pLoadInfo->eCharCode = m_nCharCode;
		pLoadInfo->bViewMode = m_bViewMode;
	}
	return ret;
}

HRESULT CDlgOpenFile_CommonItemDialog::DoModalSaveDlgImpl1(
	IFileSaveDialog* pFileSaveDialog,
	std::span<WCHAR> pszPath)
{
	//カレントディレクトリを保存。関数から抜けるときに自動でカレントディレクトリは復元される。
	CCurrentDirectoryBackupPoint cCurDirBackup;

	// 2010.08.28 Moca DLLが読み込まれるので移動
	ChangeCurrentDirectoryToExeDir();

	HRESULT hr;
	std::array<COMDLG_FILTERSPEC, 3> specs;
	std::array<std::wstring, 3> strs;
	strs[0] = LS(STR_DLGOPNFL_EXTNAME1);
	strs[1] = LS(STR_DLGOPNFL_EXTNAME2);
	strs[2] = LS(STR_DLGOPNFL_EXTNAME3);
	specs[0].pszName = strs[0].c_str();
	specs[0].pszSpec = m_request->wildcard.c_str();
	specs[1].pszName = strs[1].c_str();
	specs[1].pszSpec = L"*.txt";
	specs[2].pszName = strs[2].c_str();
	specs[2].pszSpec = L"*.*";
#define RETURN_IF_FAILED if (FAILED(hr)) { /* __debugbreak(); */ return hr; }
	hr = pFileSaveDialog->SetDefaultExtension(L"txt"); RETURN_IF_FAILED
	hr = pFileSaveDialog->SetFileTypes(UINT(specs.size()), &specs[0]); RETURN_IF_FAILED
	cxx::com_pointer<IShellItem> psiFolder;
	SHCreateItemFromParsingName(m_request->initialFolder.c_str(), nullptr, IID_PPV_ARGS(&psiFolder));
	hr = pFileSaveDialog->SetFolder(psiFolder); RETURN_IF_FAILED
	WCHAR szFileName[_MAX_PATH];
	SplitPath_FolderAndFile(pszPath.data(), nullptr, szFileName);
	hr = pFileSaveDialog->SetFileName(szFileName); RETURN_IF_FAILED

	hr = m_mode == Mode::Save ? ShowWithEvents(*pFileSaveDialog) : pFileSaveDialog->Show(m_request->parent);
	RETURN_IF_FAILED

	if (SUCCEEDED(hr)) {
		cxx::com_pointer<IShellItem> pShellItem;
		hr = pFileSaveDialog->GetResult(&pShellItem); RETURN_IF_FAILED
		PWSTR pszFilePath;
		hr = pShellItem->GetDisplayName(SIGDN_FILESYSPATH, &pszFilePath); RETURN_IF_FAILED
		const auto copied = auto_strcpy_s(pszPath, pszFilePath);
		CoTaskMemFree(pszFilePath);
		if( copied != 0 ) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
	}

#undef RETURN_IF_FAILED

	return S_OK;
}

bool CDlgOpenFile_CommonItemDialog::DoModalSaveDlgImpl0( std::span<WCHAR> pszPath )
{
	cxx::com_pointer<IFileSaveDialog> pFileDialog;
	HRESULT hr;
#define RETURN_IF_FAILED if (FAILED(hr)) { /* __debugbreak(); */ return false; }
	hr = pFileDialog.CreateInstance(
		CLSID_FileSaveDialog,
		nullptr,
		CLSCTX_ALL
	); RETURN_IF_FAILED
	hr = DoModalSaveDlgImpl1(pFileDialog, pszPath);
	RETURN_IF_FAILED
#undef RETURN_IF_FAILED
	return true;
}

/*! 保存ダイアログ モーダルダイアログの表示
*/
bool CDlgOpenFile_CommonItemDialog::DoModalSaveDlg( SSaveInfo* pSaveInfo, bool bSimpleMode )
{
	if (!bSimpleMode) {
		m_mode = Mode::Save;
		m_nCharCode = pSaveInfo->Encoding();
		m_bBom = pSaveInfo->WriteBom();
		m_cEol = pSaveInfo->LineEnding();
	}

	auto path = pSaveInfo->Path();
	const bool accepted = DoModalSaveDlgImpl0(path);
	pSaveInfo->SelectPath(path);
	if (!accepted) return false;
	if (m_mode == Mode::Save) {
		pSaveInfo->SelectFormat(m_nCharCode, m_bBom, m_cEol);
	}
	return true;
}

HRESULT CDlgOpenFile_CommonItemDialog::OnItemSelected(
	/* [in] */ __RPC__in_opt IFileDialogCustomize *pfdc,
	/* [in] */ DWORD dwIDCtl,
	/* [in] */ DWORD dwIDItem)
{
	if (!pfdc) return E_POINTER;
	switch (dwIDCtl) {
	case CtrlId::COMBO_CODE:
		{
			if (m_mode != Mode::Save) {
				if (m_mode == Mode::Open) m_nCharCode = static_cast<ECodeType>(dwIDItem);
				break;
			}
			CCodeTypeName cCodeTypeName(static_cast<ECodeType>(dwIDItem));
			CDCONTROLSTATEF state;
			bool bChecked;
			if (cCodeTypeName.UseBom()) {
				state = CDCS_ENABLEDVISIBLE;
				bChecked = (static_cast<ECodeType>(dwIDItem) == m_nCharCode) ? m_bBom : cCodeTypeName.IsBomDefOn();
			}
			else {
				state = CDCS_VISIBLE;
				bChecked = false;
			}
			pfdc->SetControlState(CtrlId::CHECK_BOM, state);
			pfdc->SetCheckButtonState(CtrlId::CHECK_BOM, bChecked ? TRUE : FALSE);
			m_nCharCode = static_cast<ECodeType>(dwIDItem);
		}
		break;
	case CtrlId::COMBO_EOL:
		if (m_mode == Mode::Save) m_cEol = static_cast<EEolType>(dwIDItem);
		break;
	case CtrlId::COMBO_MRU:
	case CtrlId::COMBO_OPENFOLDER: {
		if (!dwIDItem) break;
		const auto& history = dwIDCtl == CtrlId::COMBO_MRU ? m_request->recentFiles : m_request->recentFolders;
		if (dwIDItem > history.size()) return E_INVALIDARG;
		const auto* path = history[dwIDItem - 1].c_str();
		cxx::com_pointer<IFileDialog> dialog;
		const auto queried = pfdc->QueryInterface(IID_PPV_ARGS(&dialog));
		if (FAILED(queried)) return queried;
		if (dwIDCtl == CtrlId::COMBO_MRU) return dialog->SetFileName(path);
		cxx::com_pointer<IShellItem> folder;
		const auto created = SHCreateItemFromParsingName(path, nullptr, IID_PPV_ARGS(&folder));
		if (FAILED(created)) return created;
		return dialog->SetFolder(folder);
	}
	default:
		break;
	}
	return S_OK;
}

HRESULT CDlgOpenFile_CommonItemDialog::OnCheckButtonToggled(
	/* [in] */ __RPC__in_opt IFileDialogCustomize *pfdc,
	/* [in] */ DWORD dwIDCtl,
	/* [in] */ BOOL bChecked)
{
	if (!pfdc) return E_POINTER;
	switch (dwIDCtl) {
	case CtrlId::CHECK_READONLY:
		if (m_mode == Mode::Open || m_mode == Mode::OpenReadOnlyOption) m_bViewMode = bChecked != FALSE;
		break;
	case CtrlId::CHECK_CP: {
		const auto state = pfdc->SetControlState(CtrlId::CHECK_CP, CDCS_VISIBLE);
		if (FAILED(state)) return state;
		const auto added = AddComboCodePages(*pfdc, m_nCharCode);
		return FAILED(added) ? added : S_OK;
	}
	case CtrlId::CHECK_BOM:
		if (m_mode == Mode::Save) m_bBom = bChecked != FALSE;
		break;
	default:
		break;
	}
	return S_OK;
}

// S_FALSE は候補の追加に成功したが選択中のコードページが無い場合。
HRESULT CDlgOpenFile_CommonItemDialog::AddComboCodePages(IFileDialogCustomize& controls, int selected)
{
	bool matched = false;
	const auto add = [&](int code, const wchar_t* name) {
		const auto id = static_cast<DWORD>(code);
		const auto result = controls.AddControlItem(CtrlId::COMBO_CODE, id, name);
		if (FAILED(result) || code != selected) return result;
		matched = true;
		return controls.SetSelectedControlItem(CtrlId::COMBO_CODE, id);
	};
	if (const auto result = add(CODE_CPACP, L"CP_ACP"); FAILED(result)) return result;
	if (const auto result = add(CODE_CPOEM, L"CP_OEM"); FAILED(result)) return result;
	for (const auto& [code, name] : CCodePage::GetCodePageList()) {
		if (const auto result = add(code, name.c_str()); FAILED(result)) return result;
	}
	return matched ? S_OK : S_FALSE;
}

std::unique_ptr<IDlgOpenFile> New_CDlgOpenFile_CommonItemDialog(
	std::shared_ptr<const FileDialogRequest> request)
{
	return std::make_unique<CDlgOpenFile_CommonItemDialog>(std::move(request));
}
