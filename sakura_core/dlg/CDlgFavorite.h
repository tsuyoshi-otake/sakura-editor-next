/*!	@file
	@brief 履歴の管理ダイアログボックス

	@author MIK
	@date 2003.4.8
*/
/*
	Copyright (C) 2003, MIK
	Copyright (C) 2010, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CDLGFAVORITE_D3C5AE69_3DBD_4C29_9918_BCC0D3BE61FE_H_
#define SAKURA_CDLGFAVORITE_D3C5AE69_3DBD_4C29_9918_BCC0D3BE61FE_H_
#pragma once

#include "dlg/CDialog.h"
#include <vector>
#include "recent/CRecentFile.h"
#include "recent/CRecentFolder.h"
#include "recent/CRecentExceptMru.h"
#include "recent/CRecentSearch.h"
#include "recent/CRecentReplace.h"
#include "recent/CRecentGrepFile.h"
#include "recent/CRecentGrepFolder.h"
#include "recent/CRecentCmd.h"
#include "recent/CRecentCurDir.h"

//!「履歴とお気に入りの管理」ダイアログ
//アクセス方法：[設定] - [履歴の管理]
class CDlgFavorite final : public CDialog
{
public:
	/*
	||  Constructors
	*/
	CDlgFavorite();
	~CDlgFavorite() override;

	/*
	||  Attributes & Operations
	*/
	int DoModal(HINSTANCE hInstance, cxx::WindowMessage::Handle hwndParent);	/* モーダルダイアログの表示 */

protected:
	/*
	||  実装ヘルパ関数
	*/
	BOOL	OnInitDialog() override;
	BOOL	OnDestroy( void ) override;
	BOOL	OnBnClicked(int wID) override;
	BOOL	OnNotify(NMHDR* pNMHDR) override;
	BOOL	OnActivate(bool active) override;
	LPVOID	GetHelpIdTable( void ) override;
	BOOL	OnSize(bool maximized) override;
	BOOL	OnMinMaxInfo(MINMAXINFO& limits) override;

	void	SetData( void ) override;	/* ダイアログデータの設定 */
	int		GetData( void ) override;	/* ダイアログデータの取得 */

	void	TabSelectChange(bool bSetFocus);
	bool	RefreshList( void );
	void	SetDataOne( int nIndex, int nLvItemIndex );	/* ダイアログデータの設定 */
	bool	RefreshListOne( int nIndex );
	//void	ChangeSlider( int nIndex );
	void	UpdateUIState();
	
	void    GetFavorite( int nIndex );
	int     DeleteSelected();
	void	AddItem();
	void	EditItem();
	void	RightMenu(POINT &menuPos);

private:
	CRecentFile			m_cRecentFile;
	CRecentFolder		m_cRecentFolder;
	CRecentExceptMRU	m_cRecentExceptMRU;
	CRecentSearch		m_cRecentSearch;
	CRecentReplace		m_cRecentReplace;
	CRecentGrepFile		m_cRecentGrepFile;
	CRecentGrepFolder	m_cRecentGrepFolder;
	CRecentCmd			m_cRecentCmd;
	CRecentCurDir		m_cRecentCurDir;

	// 履歴は上のメンバーが所有し、各タブは構築時に対応する一つの履歴に結び付く。
	static constexpr int FAVORITE_INFO_MAX = 9;
	enum class HistoryKind { RecentPath, Path, EditableText };

	struct FavoriteInfo {
		CRecent& m_recent;
		const std::wstring m_strCaption;
		const int m_nId;
		const HistoryKind m_kind;

		FavoriteInfo(CRecent& recent, const wchar_t* caption, int id, HistoryKind kind)
			: m_recent(recent), m_strCaption(caption), m_nId(id), m_kind(kind), m_nViewCount(0)
		{}

		bool HasFavorites() const noexcept { return m_kind == HistoryKind::RecentPath; }
		bool IsFilePath() const noexcept { return m_kind != HistoryKind::EditableText; }
		bool IsEditable() const noexcept { return m_kind == HistoryKind::EditableText; }

		void Capture();
		[[nodiscard]] bool Changed() const;
		[[nodiscard]] int RecordIndex(cxx::WindowMessage::Handle list, int row) const;
		[[nodiscard]] bool MatchesEditTarget(cxx::WindowMessage::Handle list, int row,
			int record, const std::wstring& original) const;
		[[nodiscard]] int Size() const noexcept { return static_cast<int>(m_rows.size()); }
		[[nodiscard]] int ViewCount() const noexcept { return m_nViewCount; }
		[[nodiscard]] const std::wstring& Text(int index) const { return m_rows.at(index); }
		void Sort(cxx::WindowMessage::Handle list, int column);
		void RestoreOrder(cxx::WindowMessage::Handle list);

	private:
		[[nodiscard]] bool Matches(int index) const;
		static int CALLBACK Compare(cxx::WindowMessage::Long first, cxx::WindowMessage::Long second,
			cxx::WindowMessage::Long context);
		int m_nViewCount;
		std::vector<std::wstring> m_rows;
		int m_column = -1;
		bool m_ascending = false;
	};

	FavoriteInfo        m_aFavoriteInfo[FAVORITE_INFO_MAX];
	POINT				m_ptDefaultSize;
	RECT				m_rcListDefault;
	RECT				m_rcItems[10];

	int		m_nCurrentTab;
	WCHAR	m_szMsg[1024];

};
#endif /* SAKURA_CDLGFAVORITE_D3C5AE69_3DBD_4C29_9918_BCC0D3BE61FE_H_ */
