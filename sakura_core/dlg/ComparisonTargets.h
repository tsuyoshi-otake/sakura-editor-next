/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <vector>
#include "apiwrap/StdControl.h"
#include "basis/EditInfo.h"
#include "env/CAppNodeManager.h"
#include "env/CFileNameManager.h"
#include "env/SharedDataWin32Adapter.h"
#include "util/file.h"
#include "util/window.h"

namespace dialog {

//! A displayed editor is a borrowed endpoint. A row number or handle alone
//! cannot identify it after a modal call closes another editor.
class ListedEditor final {
public:
	explicit ListedEditor(cxx::WindowMessage::Handle window) noexcept
		: m_window(window), m_thread(::GetWindowThreadProcessId(window, &m_process)) {}

	// Capture queries the owner once. Resolve checks it again after synchronous messages.
	[[nodiscard]] bool Captured() const noexcept { return m_thread != 0; }

	[[nodiscard]] cxx::WindowMessage::Handle Resolve() const noexcept
	{
		DWORD process = 0;
		if (!m_thread || ::GetWindowThreadProcessId(m_window, &process) != m_thread
			|| process != m_process) return nullptr;
		return m_window;
	}

	[[nodiscard]] DWORD Process() const noexcept { return m_process; }

private:
	cxx::WindowMessage::Handle m_window;
	DWORD m_process = 0;
	DWORD m_thread;
};

//! Both dialogs number rows in the same order as the window list. Item data
//! is an index into this invocation's snapshot, never a caller-supplied handle.
class ComparisonTargets final {
public:
	enum class Match { FileName, FileNameAndEncoding };

	[[nodiscard]] int Populate(cxx::WindowMessage::Handle list, cxx::WindowMessage::Handle caption,
		cxx::WindowMessage::Handle owner, const wchar_t* sourcePath, Match rule)
	{
		m_entries.clear();
		if (!list) return LB_ERR;
		ApiWrap::List_ResetContent(list);
		const auto source = ::GetAncestor(owner, GA_ROOT);
		if (!source) return LB_ERR;
		const bool preferEncoding = rule == Match::FileNameAndEncoding;
		const auto sourceInfo = legacy::shareddata::win32::ReadWindowEditInfo(source);
		const auto nodes = CAppNodeManager::getInstance()->GetOpenedWindowArr(true);
		m_entries.reserve(nodes.size());
		WCHAR file[_MAX_PATH]{};
		SplitPath_FolderAndFile(sourcePath, nullptr, file);
		CTextWidthCalc width(list);
		int selected = LB_ERR;
		int best = 0;
		int bestCode = CODE_NONE;
		for (int index = 0; index < static_cast<int>(nodes.size()); ++index) {
			const auto& node = nodes[index];
			const auto window = node.GetHwnd();
			const ListedEditor editor(window);
			if (!editor.Captured()) continue;
			const bool own = window == source;
			const auto info = own ? sourceInfo : legacy::shareddata::win32::ReadWindowEditInfo(window);
			if (!editor.Resolve()) continue;
			WCHAR label[512]{};
			CFileNameManager::getInstance()->GetMenuFullLabel_WinListNoEscape(
				label, int(std::size(label)), &info, node.GetId(), own ? -1 : index, width.GetDC());
			if (own) {
				ApiWrap::Wnd_SetText(caption, label);
				continue;
			}
			const int row = ApiWrap::List_AddString(list, label);
			if (row < 0) continue;
			if (ApiWrap::List_SetItemData(list, row, static_cast<int>(m_entries.size() + 1)) == LB_ERR) {
				ApiWrap::List_DeleteString(list, row);
				continue;
			}
			m_entries.push_back(editor);
			width.SetTextWidthIfMax(label);

			WCHAR candidate[_MAX_PATH]{};
			SplitPath_FolderAndFile(info.Path(), nullptr, candidate);
			const auto score = FileMatchScoreSepExt(file, candidate);
			if (selected == LB_ERR) selected = row;
			if (score > best || (preferEncoding && score == best &&
				bestCode != sourceInfo.Encoding() && info.Encoding() == sourceInfo.Encoding())) {
				best = score;
				bestCode = info.Encoding();
				selected = row;
			}
		}
		ApiWrap::List_SetHorizontalExtent(list, width.GetCx() + (preferEncoding ? 8 : 0));
		if (selected != LB_ERR) ApiWrap::List_SetCurSel(list, selected);
		return selected;
	}

	[[nodiscard]] cxx::WindowMessage::Handle Selected(cxx::WindowMessage::Handle list) const
	{
		if (!list) return nullptr;
		const auto row = ApiWrap::List_GetCurSel(list);
		if (row == LB_ERR) return nullptr;
		const auto index = static_cast<size_t>(ApiWrap::List_GetItemData(list, row));
		return index > 0 && index <= m_entries.size() ? m_entries[index - 1].Resolve() : nullptr;
	}

private:
	std::vector<ListedEditor> m_entries;
};

} // namespace dialog
