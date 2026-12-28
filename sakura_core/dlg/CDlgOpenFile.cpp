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
#include "dlg/CDlgOpenFile.h"

#include "util/file.h"
#include <sakura/shareddata/SharedDataCapabilities.h>
#include <utility>

std::unique_ptr<IDlgOpenFile> New_CDlgOpenFile_CommonFileDialog(std::shared_ptr<const FileDialogRequest> request);
std::unique_ptr<IDlgOpenFile> New_CDlgOpenFile_CommonItemDialog(std::shared_ptr<const FileDialogRequest> request);

namespace {
std::wstring InitialFolder(LPCWSTR path)
{
	WCHAR drive[_MAX_DRIVE]{};
	WCHAR directory[_MAX_DIR]{};
	if (!path || !*path) {
		WCHAR executable[_MAX_PATH + 1]{};
		::GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable)));
		_wsplitpath_s(executable, drive, std::size(drive), directory, std::size(directory),
			nullptr, 0, nullptr, 0);
		return std::wstring(drive) + directory;
	}

	my_splitpath_w(path, drive, directory, nullptr, nullptr);
	const auto folder = std::wstring(drive) + directory;
	WCHAR absolute[_MAX_PATH]{};
	return ::GetLongFileName(folder.c_str(), absolute) ? std::wstring(absolute) : folder;
}
}

FileDialogRequest::FileDialogRequest(cxx::WindowMessage::Handle owner, LPCWSTR filter, LPCWSTR path,
	const std::vector<LPCWSTR>& files, const std::vector<LPCWSTR>& folders)
	: parent(owner)
	, useCommonItem(legacy::shareddata::RequireSharedDataCapabilities().Settings().UseCommonItemDialog())
	, wildcard(filter ? filter : L"*.*")
	, initialFolder(InitialFolder(path))
	, recentFiles(files.begin(), files.end())
	, recentFolders(folders.begin(), folders.end())
{}

CDlgOpenFile::CDlgOpenFile() = default;

void CDlgOpenFile::Create(cxx::WindowMessage::Handle parent, LPCWSTR filter, LPCWSTR path,
	const std::vector<LPCWSTR>& files, const std::vector<LPCWSTR>& folders)
{
	m_request = std::make_shared<const FileDialogRequest>(parent, filter, path, files, folders);
}

// A modal callback may display another picker, or call Create with new input.
// Each invocation pins its own snapshot and owns its hooks and COM subscription.
std::unique_ptr<IDlgOpenFile> CDlgOpenFile::NewDialog() const
{
	const auto request = m_request;
	if (!request || (request->parent && !::IsWindow(request->parent))) return nullptr;
	return request->useCommonItem ? New_CDlgOpenFile_CommonItemDialog(request)
		: New_CDlgOpenFile_CommonFileDialog(request);
}

bool CDlgOpenFile::DoModal_GetOpenFileName(
	std::span<WCHAR> szPath,
	EFilter eAddFileter)
{
	if (szPath.size() < _MAX_PATH || szPath.size() > UINT_MAX
		|| !std::wmemchr(szPath.data(), L'\0', szPath.size())) return false;
	const auto dialog = NewDialog();
	return dialog && dialog->DoModal_GetOpenFileName(szPath, eAddFileter);
}

bool CDlgOpenFile::DoModal_GetSaveFileName( std::span<WCHAR> szPath )
{
	if (szPath.size() < _MAX_PATH || szPath.size() > UINT_MAX
		|| !std::wmemchr(szPath.data(), L'\0', szPath.size())) return false;
	const auto dialog = NewDialog();
	return dialog && dialog->DoModal_GetSaveFileName(szPath);
}

bool CDlgOpenFile::DoModalOpenDlg(
	SLoadInfo* pLoadInfo,
	std::vector<std::wstring>* pFilenames,
	bool bOptions)
{
	const auto dialog = NewDialog();
	return dialog && pLoadInfo && dialog->DoModalOpenDlg(pLoadInfo, pFilenames, bOptions);
}

bool CDlgOpenFile::DoModalSaveDlg(
	SSaveInfo* pSaveInfo,
	bool bSimpleMode)
{
	const auto dialog = NewDialog();
	return dialog && pSaveInfo && dialog->DoModalSaveDlg(pSaveInfo, bSimpleMode);
}

/* static */
/*! ファイル選択
	@note 実行ファイルのパスor設定ファイルのパスが含まれる場合は相対パスに変換
*/
BOOL CDlgOpenFile::SelectFile(
	cxx::WindowMessage::Handle parent,
	cxx::WindowMessage::Handle hwndCtl,
	const WCHAR* filter,
	bool resolvePath,
	EFilter eAddFilter)
{
	if (!parent || !hwndCtl || !::IsChild(parent, hwndCtl)) return FALSE;
	const auto controlId = ::GetDlgCtrlID(hwndCtl);
	CDlgOpenFile cDlgOpenFile;
	WCHAR szFilePath[_MAX_PATH + 1]{};
	WCHAR			szPath[_MAX_PATH + 1];
	::GetWindowText( hwndCtl, szFilePath, int(std::size(szFilePath)) );
	// 2003.06.23 Moca 相対パスは実行ファイルからのパスとして開く
	// 2007.05.19 ryoji 相対パスは設定ファイルからのパスを優先
	if( resolvePath && _IS_REL_PATH( szFilePath ) ){
		GetInidirOrExedir(szPath, szFilePath);
	}else{
		wcscpy(szPath, szFilePath);
	}
	/* ファイルオープンダイアログの初期化 */
	cDlgOpenFile.Create(
		parent,
		filter,
		szPath
	);
	if( cDlgOpenFile.DoModal_GetOpenFileName(szPath, eAddFilter) ){
		const WCHAR* fileName;
		if( resolvePath ){
			fileName = GetRelPath( szPath );
		}else{
			fileName = szPath;
		}
		if (!::IsChild(parent, hwndCtl) || ::GetDlgCtrlID(hwndCtl) != controlId) return FALSE;
		return ::SetWindowTextW(hwndCtl, fileName);
	}
	return FALSE;
}
