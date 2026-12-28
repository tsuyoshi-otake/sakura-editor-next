/*!	@file
	@brief ファイルツリー設定

	@author Moca
	@date 2014.06.07
*/
/*
	Copyright (C) 2014, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#ifndef SAKURA_CDLGFILETREE_58915B5A_6480_4286_AB4F_28A7A6502AEC_H_
#define SAKURA_CDLGFILETREE_58915B5A_6480_4286_AB4F_28A7A6502AEC_H_
#pragma once

#include <optional>
#include "dlg/CDialog.h"
#include "outline/CDlgFuncList.h"

/*!
	@brief ファイルツリー設定ダイアログ
*/
class CDlgFileTree final : public CDialog
{
public:
	int DoModal(HINSTANCE instance, cxx::WindowMessage::Handle parent, CDlgFuncList& source);

private:
	BOOL	OnInitDialog() override;
	BOOL	OnBnClicked(int wID) override;
	BOOL	OnNotify(NMHDR* pNMHDR) override;
	LPVOID	GetHelpIdTable() override;
	void	SetData() override;
	int		GetData() override;

	void	SetDataInit();
	[[nodiscard]] std::optional<std::size_t> TreeItemIndex(HTREEITEM node) const;
	void SetDataItem(HTREEITEM node);
	[[nodiscard]] HTREEITEM CopySubtree(HTREEITEM node, HTREEITEM parent, HTREEITEM after);
	void MoveSubtree(HTREEITEM node, HTREEITEM parent, HTREEITEM after, bool select);
	void	ChangeEnableItemType();
	void	ChangeEnableAddInsert();
	SFileTreeItem GetDataItem() const;
	bool	GetDataTree(std::vector<SFileTreeItem>& data, HTREEITEM hItem, int nLevel);
	HTREEITEM InsertTreeItem(const SFileTreeItem& item, HTREEITEM htiParent, HTREEITEM htiInsert);

private:
	CFileTreeSetting	m_fileTreeSetting;
	std::vector<std::size_t> m_aItemRemoveList;

	bool m_rebuildingTree = false;
};
#endif /* SAKURA_CDLGFILETREE_58915B5A_6480_4286_AB4F_28A7A6502AEC_H_ */
