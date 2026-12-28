/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "StdControl.h"
#include "StdApi.h"

#include <windowsx.h>
#include <climits>
#include <type_traits>

namespace ApiWrap{

namespace {

// The native count excludes the terminator. Publish only what the control
// actually copied, including when the initial estimate was too large.
template<class Text, class Read>
bool ReadString(Text& text, int length, Read read)
{
	if constexpr (std::is_same_v<Text, CNativeW>) text.Clear();
	else text.clear();
	if (length < 0 || length == INT_MAX) return false;
	const int count = length + 1;
	WCHAR* data;
	if constexpr (std::is_same_v<Text, CNativeW>) {
		text.AllocStringBuffer(count);
		data = text.GetStringPtr();
	} else {
		text.resize(count);
		data = text.data();
	}

	const auto copied = read(data, count);
	const bool valid = copied >= 0 && copied < count;
	const auto size = valid ? static_cast<size_t>(copied) : 0;
	data[size] = L'\0';
	if constexpr (std::is_same_v<Text, CNativeW>) text._SetStringLength(size);
	else text.resize(size);
	return valid;
}

template<class Text>
bool ReadWindow(cxx::WindowMessage::Handle window, Text& text)
{
	// A zero result means either an empty title or failure. Ignore stale
	// thread errors left by unrelated calls before either native operation.
	::SetLastError(ERROR_SUCCESS);
	const auto length = ::GetWindowTextLengthW(window);
	const bool failed = !window || (!length && ::GetLastError() != ERROR_SUCCESS);
	return ReadString(text, failed ? -1 : length, [window](WCHAR* data, int count) {
		::SetLastError(ERROR_SUCCESS);
		const auto copied = ::GetWindowTextW(window, data, count);
		return !copied && ::GetLastError() != ERROR_SUCCESS ? -1 : copied;
	});
}

// Neither LB_GETTEXT nor CB_GETLBTEXT accepts a buffer size. Query the
// matching control synchronously and reject an invalid or short destination.
template<UINT Length, UINT Copy>
class ItemText final {
public:
	ItemText(cxx::WindowMessage::Handle control, size_t index) : m_control(control), m_index(index) {}
	template<class Text>
	bool Read(Text& text) const
	{
		return ReadString(text, Required(), [this](WCHAR* data, int) { return CopyTo(data); });
	}

	int Read(std::span<WCHAR> text) const noexcept
	{
		static_assert(LB_ERR == CB_ERR && LB_ERRSPACE == CB_ERRSPACE);
		const auto length = Required();
		if (length < 0) return LB_ERR;
		if (static_cast<size_t>(length) >= text.size()) return LB_ERRSPACE;
		const auto copied = CopyTo(text.data());
		if (copied < 0 || copied > length) return LB_ERR;
		text[copied] = L'\0';
		return copied;
	}

private:
	[[nodiscard]] int Required() const
	{
		if (!m_control || m_index > INT_MAX) return -1;
		const auto length = cxx::WindowMessage::Send(m_control, Length, m_index);
		return length < 0 || length >= INT_MAX ? -1 : static_cast<int>(length);
	}
	[[nodiscard]] int CopyTo(WCHAR* destination) const
	{
		return cxx::WindowMessage::Send<int>(m_control, Copy, m_index, destination);
	}
	const cxx::WindowMessage::Handle m_control;
	const size_t m_index;
};

class TreeRedrawPause final {
public:
	explicit TreeRedrawPause(cxx::WindowMessage::Handle tree) : m_tree(tree)
	{
		cxx::WindowMessage::Send<void>(m_tree, WM_SETREDRAW, FALSE);
	}
	~TreeRedrawPause() { cxx::WindowMessage::Send<void>(m_tree, WM_SETREDRAW, TRUE); }
	TreeRedrawPause(const TreeRedrawPause&) = delete;
	TreeRedrawPause& operator=(const TreeRedrawPause&) = delete;
private:
	const cxx::WindowMessage::Handle m_tree;
};

} // namespace

	bool Wnd_GetText(cxx::WindowMessage::Handle window, std::wstring& text)
	{
		return ReadWindow(window, text);
	}

	bool Wnd_GetText(cxx::WindowMessage::Handle window, CNativeW& text)
	{
		return ReadWindow(window, text);
	}

	bool List_GetText(cxx::WindowMessage::Handle list, int index, std::wstring& text)
	{
		return ItemText<LB_GETTEXTLEN, LB_GETTEXT>(list, index).Read(text);
	}

	int List_GetText(cxx::WindowMessage::Handle list, size_t index, std::span<WCHAR> text) noexcept
	{
		return ItemText<LB_GETTEXTLEN, LB_GETTEXT>(list, index).Read(text);
	}

	bool Combo_GetLBText(cxx::WindowMessage::Handle combo, int index, std::wstring& text)
	{
		return ItemText<CB_GETLBTEXTLEN, CB_GETLBTEXT>(combo, index).Read(text);
	}

	bool Combo_GetLBText(cxx::WindowMessage::Handle combo, int index, CNativeW& text)
	{
		return ItemText<CB_GETLBTEXTLEN, CB_GETLBTEXT>(combo, index).Read(text);
	}

	int Combo_GetLBText(cxx::WindowMessage::Handle combo, int index, std::span<WCHAR> text) noexcept
	{
		return ItemText<CB_GETLBTEXTLEN, CB_GETLBTEXT>(combo, index).Read(text);
	}

	bool DlgItem_GetText( cxx::WindowMessage::Handle hDlg, int nIDDlgItem, std::wstring& strText )
	{
		// バッファをクリアしておく
		strText.clear();

		// アイテムのハンドルを取得する
		const auto hWnd = ::GetDlgItem( hDlg, nIDDlgItem );
		if( hWnd == nullptr ){
			return false;
		}

		return Wnd_GetText( hWnd, strText );
	}

	UINT DlgItem_GetText(cxx::WindowMessage::Handle hwndDlg, int nIDDlgItem, WCHAR* pszText, size_t nMaxCount) noexcept
	{
		if (!pszText || !nMaxCount || nMaxCount > INT_MAX) return 0;
		return ::GetDlgItemTextW(hwndDlg, nIDDlgItem, pszText, static_cast<int>(nMaxCount));
	}

	bool TreeView_GetItemTextVector(cxx::WindowMessage::Handle hwndTree, TVITEM& item, std::vector<WCHAR>& vecStr)
	{
		// A successful TVM_GETITEM can still truncate its text. Grow only
		// for a full buffer, bounded by the existing 64K-character limit.
		for (int size = 128; size <= 0x10000; size *= 2) {
			vecStr.resize(size);
			item.pszText = vecStr.data();
			item.cchTextMax = size;
			if (!cxx::WindowMessage::Send<bool>(hwndTree, TVM_GETITEMW, 0, &item)) break;
			if (!item.pszText || item.pszText == LPSTR_TEXTCALLBACKW) break;
			const size_t length = wcsnlen(item.pszText, size);
			if (length + 1 >= vecStr.size()) continue;
			if (item.pszText != vecStr.data()) {
				wmemmove(vecStr.data(), item.pszText, length + 1);
				item.pszText = vecStr.data();
			}
			return true;
		}
		item.pszText = nullptr;
		item.cchTextMax = 0;
		vecStr.clear();
		return false;
	}

	// TreeView 全開･全閉
	void TreeView_ExpandAll(cxx::WindowMessage::Handle hwndTree, bool bExpand, int nMaxDepth)
	{
		HTREEITEM	htiCur;
		HTREEITEM	htiItem;
		HTREEITEM	htiNext;

		if (!hwndTree || nMaxDepth <= 0) return;
		const TreeRedrawPause pause(hwndTree);

		htiCur = htiItem = TreeView_GetSelection( hwndTree );
		if (!bExpand && htiCur != nullptr) {
			// 閉じる時はトップに変更
			for (htiNext = htiCur; htiNext !=  nullptr; ) {
				htiItem = htiNext;
				htiNext = TreeView_GetParent( hwndTree, htiItem );
			}
			if (htiCur != htiItem) {
				htiCur = htiItem;
				TreeView_SelectItem( hwndTree, htiCur );
			}
		}

		std::vector<HTREEITEM> tree;
		HTREEITEM item = TreeView_GetRoot(hwndTree);
		while (!tree.empty() || item != nullptr) {
			while(item != nullptr && (int)tree.size() < nMaxDepth ){
				// 先に展開してからGetChildしないと、ファイルツリーのサブアイテムが展開されない
				TreeView_Expand(hwndTree, item, bExpand ? TVE_EXPAND : TVE_COLLAPSE);
				tree.push_back(item);
				item = TreeView_GetChild(hwndTree, item);
			}
			item = tree.back();
			tree.pop_back();
			item = TreeView_GetNextSibling(hwndTree, item);
		}

		// 選択位置を戻す
		if (htiCur == nullptr) {
			if (bExpand ) {
				htiItem = TreeView_GetRoot( hwndTree );
				TreeView_SelectSetFirstVisible( hwndTree, htiItem );
			}
			TreeView_SelectItem( hwndTree, nullptr );
		}
		else {
			TreeView_SelectSetFirstVisible( hwndTree, htiCur );
		}

	}
}
