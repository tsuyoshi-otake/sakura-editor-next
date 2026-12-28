/*!	@file
	@brief ファイルオープンダイアログボックス

	@author Norio Nakatani
	@date	1998/08/10 作成
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2001, genta
	Copyright (C) 2002, YAZAKI, Moca
	Copyright (C) 2003, ryoji
	Copyright (C) 2004, genta, MIK
	Copyright (C) 2005, ryoji
	Copyright (C) 2006, Moca, ryoji
	Copyright (C) 2018-2026, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#ifndef SAKURA_CDLGOPENFILE_8084B9DB_6463_4168_BA59_132EB2596AE7_H_
#define SAKURA_CDLGOPENFILE_8084B9DB_6463_4168_BA59_132EB2596AE7_H_
#pragma once

#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include "cxx/WindowMessage.hpp"
#include "util/design_template.h"

struct SLoadInfo;	// doc/CDocListener.h
struct SSaveInfo;	// doc/CDocListener.h

/*! フィルタ設定 */
enum EFilter {
	EFITER_NONE,		//!< なし
	EFITER_TEXT,		//!< テキスト
	EFITER_MACRO,		//!< マクロ
	EFITER_MAX,
};

//! Display options are a snapshot. The parent is borrowed, all strings are owned.
struct FileDialogRequest final {
	FileDialogRequest(cxx::WindowMessage::Handle owner, LPCWSTR filter, LPCWSTR path,
		const std::vector<LPCWSTR>& files, const std::vector<LPCWSTR>& folders);
	const cxx::WindowMessage::Handle parent;
	const bool useCommonItem;
	const std::wstring wildcard;
	const std::wstring initialFolder;
	const std::vector<std::wstring> recentFiles;
	const std::vector<std::wstring> recentFolders;
};

namespace dialog {

// Advise 成功後の cookie を引き取る。例外終了でも解除し、通常時は
// 操作失敗を優先し、成功した場合だけ解除結果を返す。
template<class Dialog>
class FileDialogSubscription final {
public:
	FileDialogSubscription(Dialog& dialog, DWORD cookie) noexcept : m_dialog(dialog), m_cookie(cookie) {}
	FileDialogSubscription(const FileDialogSubscription&) = delete;
	FileDialogSubscription& operator=(const FileDialogSubscription&) = delete;
	~FileDialogSubscription() noexcept
	{
		if (m_active) m_dialog.Unadvise(m_cookie);
	}

	[[nodiscard]] HRESULT Complete(HRESULT result) noexcept
	{
		if (!std::exchange(m_active, false)) return E_UNEXPECTED;
		const auto released = m_dialog.Unadvise(m_cookie);
		return FAILED(result) ? result : released;
	}

private:
	Dialog& m_dialog;
	const DWORD m_cookie;
	bool m_active = true;
};

} // namespace dialog

//! Each implementation belongs to a single native modal loop.
class IDlgOpenFile
{
public:
	explicit IDlgOpenFile(std::shared_ptr<const FileDialogRequest> request)
		: m_request(std::move(request)) {}
	virtual ~IDlgOpenFile() = default;

	// 操作

	/*! 開くダイアログ モーダルダイアログの表示
		@param[in,out] szPath 初期ファイル名．選択されたファイル名の格納場所
		@param[in] eAddFiler フィルタ設定
		@retval true ユーザーがファイル名を選択してOKした
		@retval false ダイアログをユーザーがキャンセル等で閉じたかもしくは開くのに失敗したか
	*/
	virtual bool DoModal_GetOpenFileName(
		std::span<WCHAR> szPath,
		EFilter eAddFilter
	) = 0;

	/*! 保存ダイアログ モーダルダイアログの表示
		@param szPath [i/o] 初期ファイル名．選択されたファイル名の格納場所
	*/
	virtual bool DoModal_GetSaveFileName(
		std::span<WCHAR> szPath
	) = 0;

	/* 開くダイアログ モーダルダイアログの表示 */
	virtual bool DoModalOpenDlg(
		SLoadInfo* pLoadInfo,
		std::vector<std::wstring>* pFilenames,
		bool bOptions
	) = 0;

	/* 保存ダイアログ モーダルダイアログの表示 */
	virtual bool DoModalSaveDlg(
		SSaveInfo*	pSaveInfo,
		bool bSimpleMode
	) = 0;

protected:
	const std::shared_ptr<const FileDialogRequest> m_request;
};


/*!	ファイルオープンダイアログボックス
*/
class CDlgOpenFile final
{
public:
	//コンストラクタ・デストラクタ
	CDlgOpenFile();
	~CDlgOpenFile() = default;

	void Create(cxx::WindowMessage::Handle parent, LPCWSTR filter, LPCWSTR path,
		const std::vector<LPCWSTR>& files = {}, const std::vector<LPCWSTR>& folders = {});

	//操作
	bool DoModal_GetOpenFileName(std::span<WCHAR> szPath, EFilter eAddFileter = EFITER_TEXT);
	bool DoModal_GetSaveFileName(std::span<WCHAR> szPath);
	bool DoModalOpenDlg(SLoadInfo* pLoadInfo,
		std::vector<std::wstring>* pFilenames,
		bool bOptions = true);
	bool DoModalSaveDlg(SSaveInfo*	pSaveInfo, bool bSimpleMode);

	// 設定フォルダー相対ファイル選択(共有データ,ini位置依存)
	static BOOL SelectFile(cxx::WindowMessage::Handle parent, cxx::WindowMessage::Handle hwndCtl, const WCHAR* filter,
						   bool resolvePath, EFilter eAddFilter = EFITER_TEXT);

	DISALLOW_COPY_AND_ASSIGN(CDlgOpenFile);

private:
	[[nodiscard]] std::unique_ptr<IDlgOpenFile> NewDialog() const;
	std::shared_ptr<const FileDialogRequest> m_request;
};

#endif /* SAKURA_CDLGOPENFILE_8084B9DB_6463_4168_BA59_132EB2596AE7_H_ */
