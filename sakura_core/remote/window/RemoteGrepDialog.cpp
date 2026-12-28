/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "remote/presentation/RemoteGrepDialog.h"

#include "_main/global.h"
#include "apiwrap/StdControl.h"
#include "charset/CCodePage.h"
#include "CSelectLang.h"
#include "dlg/CDialog.h"
#include "grep/CGrepEnumKeys.h"
#include "remote/development/RemoteDevelopment.h"
#include "remote/identity/RemoteIdentity.h"
#include "sakura_rc.h"
#include "util/window.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <utility>

namespace remote::window {
namespace {
using workbench::search::SearchEncoding;
using workbench::search::SearchQuery;

std::optional<SearchEncoding> Encoding(int code) noexcept
{
	switch (code) {
	case CODE_AUTODETECT: return SearchEncoding::Auto;
	case CODE_UTF8:       return SearchEncoding::Utf8;
	case CODE_UTF16LE:    return SearchEncoding::Utf16LE;
	case CODE_UTF16BE:    return SearchEncoding::Utf16BE;
	case CODE_SJIS:       return SearchEncoding::Cp932;
	default:              return std::nullopt;
	}
}

// Accept a relative POSIX directory or the exact displayed root with an
// optional child. Never turn an empty, invalid or foreign folder into root.
std::optional<std::wstring> RelativeFolder(const RemoteConnectionOptions& connection, std::wstring_view input)
{
	if (input.empty()) return std::nullopt;
	const auto& root = connection.workspace;
	if (input == root) input = {};
	else if (input.starts_with(L'/')) {
		if (!input.starts_with(root)) return std::nullopt;
		input.remove_prefix(root.size());
		if (root != L"/") {
			if (!input.starts_with(L'/')) return std::nullopt;
			input.remove_prefix(1);
		}
		if (input.empty()) return std::nullopt;
	}
	if (input.starts_with(L'\\') || (input.size() >= 2 && input[1] == L':')
		|| !RemoteFileUri(connection, input)) return std::nullopt;
	return std::wstring(input);
}

// Split quoted names with the same delimiters as local Grep. Do not run
// Win32 absolute-path classification or path expansion on Linux names.
enum class Field { Include, ExcludeFile, ExcludeFolder };

class Patterns final {
public:
	bool Add(std::wstring_view input, Field field)
	{
		if (input.empty()) return true;
		if (input.find(L'\0') != input.npos || std::ranges::count(input, L'"') % 2 != 0) return false;
		auto patterns = CGrepEnumKeys::SplitPattern(std::wstring(input).c_str());
		if (patterns.empty()) return false;
		for (auto& pattern : patterns) {
			auto destination = field;
			if (field == Field::Include && (pattern.starts_with(L'!') || pattern.starts_with(L'#'))) {
				destination = pattern.front() == L'!' ? Field::ExcludeFile : Field::ExcludeFolder;
				pattern.erase(0, 1);
			}
			if (pattern.empty() || pattern == L"." || pattern == L".." || pattern.find(L':') != pattern.npos)
				return false;
			if (pattern == L"*.*") pattern = L"*";
			switch (destination) {
			case Field::Include:       m_files.push_back(std::move(pattern)); break;
			case Field::ExcludeFile:   m_excludeFiles.push_back(std::move(pattern)); break;
			case Field::ExcludeFolder: m_excludeFolders.push_back(std::move(pattern)); break;
			}
		}
		return true;
	}

	void SetScope(SearchQuery& query, std::wstring folder, bool recursive) &&
	{
		query.SetFileScope(std::move(folder), std::move(m_files), std::move(m_excludeFiles),
			std::move(m_excludeFolders), recursive);
	}

private:
	VGrepEnumKeys m_files;
	VGrepEnumKeys m_excludeFiles;
	VGrepEnumKeys m_excludeFolders;
};

// Reuse the two localized Grep layouts only. Their local handlers install
// shell completion, expand Win32 paths, and update shared settings/history.
class GrepDialog final : public CDialog {
public:
	GrepDialog(RemoteConnectionOptions connection, std::wstring hostLabel, std::wstring initialText, bool replace)
		: m_connection(std::move(connection)), m_hostLabel(std::move(hostLabel)),
		  m_initialText(std::move(initialText)), m_replace(replace) {}

	std::optional<SearchQuery> Show(cxx::WindowMessage::Handle owner)
	{
		if (!RemoteFileUri(m_connection) || m_initialText.find(L'\0') != m_initialText.npos)
			return std::nullopt;
		if (DoModal(G_AppInstance(), owner, m_replace ? IDD_GREP_REPLACE : IDD_GREP) != IDOK)
			return std::nullopt;
		return std::move(m_result);
	}

private:
	const RemoteConnectionOptions m_connection;
	const std::wstring m_hostLabel;
	const std::wstring m_initialText;
	const bool m_replace;
	std::optional<SearchQuery> m_result;

	bool Initialize()
	{
		const auto dialog = GetHwnd();
		wchar_t caption[128]{};
		if (!::GetWindowTextW(dialog, caption, static_cast<int>(std::size(caption)))
			|| !::SetWindowTextW(dialog, (std::wstring(caption) + L" — " + m_hostLabel).c_str()))
			return false;
		for (const int id : { IDC_BUTTON_FOLDER, IDC_BUTTON_FOLDER_UP, IDC_BUTTON_CURRENTFOLDER,
				IDC_CHK_FROMTHISTEXT, IDC_CHK_DEFAULTFOLDER, IDC_RADIO_OUTPUTLINE, IDC_RADIO_OUTPUTMARKED,
				IDC_RADIO_NOHIT, IDC_RADIO_OUTPUTSTYLE1, IDC_RADIO_OUTPUTSTYLE2, IDC_RADIO_OUTPUTSTYLE3,
				IDC_CHECK_FILE_ONLY, IDC_CHECK_SEP_FOLDER, IDC_CHECK_BASE_PATH, IDC_CHECK_CP,
				IDC_CHK_PASTE, IDC_CHK_BACKUP, IDC_BUTTON_HELP }) {
			if (const auto control = GetItemHwnd(id)) ::EnableWindow(control, FALSE);
		}
		apiwrap::CheckDlgButton(dialog, IDC_CHK_SUBFOLDER);
		apiwrap::CheckDlgButton(dialog, IDC_RADIO_OUTPUTLINE);
		apiwrap::CheckDlgButton(dialog, IDC_RADIO_OUTPUTSTYLE2);
		const auto combo = GetItemHwnd(IDC_COMBO_CHARSET);
		if (!CCodePage::InitializeEncodingCombo(combo, CODE_AUTODETECT, true)) return false;
		for (int index = ApiWrap::Combo_GetCount(combo) - 1; index >= 0; --index) {
			const auto code = ApiWrap::Combo_GetItemData(combo, index);
			if (!Encoding(static_cast<int>(code)) && ApiWrap::Combo_DeleteString(combo, index) == CB_ERR)
				return false;
		}
		if (m_replace && !apiwrap::SetDlgItemTextW(dialog, IDOK,
				CSelectLang::LoadStringW(STR_WORKBENCH_REMOTE_GREP_PREVIEW_BUTTON))) return false;
		return CCodePage::SelectedEncoding(combo) == CODE_AUTODETECT
			&& apiwrap::SetDlgItemTextW(dialog, IDC_STATIC_JRE32VER, CSelectLang::LoadStringW(
				m_replace ? STR_WORKBENCH_REMOTE_GREP_PREVIEW : STR_WORKBENCH_REMOTE_GREP_RESULTS))
			&& apiwrap::SetDlgItemTextW(dialog, IDC_COMBO_FOLDER, m_connection.workspace)
			&& apiwrap::SetDlgItemTextW(dialog, IDC_COMBO_FILE, L"*.*")
			&& apiwrap::SetDlgItemTextW(dialog, IDC_COMBO_TEXT, m_initialText);
	}

	void SetData() override
	{
		if (!platform::foundation::CallbackBoundary::Invoke([&] { return Initialize(); },
				[]() noexcept { return false; })) CloseDialog(IDCANCEL);
	}

	std::optional<SearchQuery> ReadFields() const
	{
		const auto dialog = GetHwnd();
		const auto text = apiwrap::GetDlgItemTextW(dialog, IDC_COMBO_TEXT);
		const auto replacement = m_replace ? apiwrap::GetDlgItemTextW(dialog, IDC_COMBO_TEXT2)
			: apiwrap::SGetTextResult{ std::wstring{} };
		const auto folder = apiwrap::GetDlgItemTextW(dialog, IDC_COMBO_FOLDER);
		const auto files = apiwrap::GetDlgItemTextW(dialog, IDC_COMBO_FILE);
		const auto excludeFiles = apiwrap::GetDlgItemTextW(dialog, IDC_COMBO_EXCLUDE_FILE);
		const auto excludeFolders = apiwrap::GetDlgItemTextW(dialog, IDC_COMBO_EXCLUDE_FOLDER);
		if (!text || !replacement || !folder || !files || !excludeFiles || !excludeFolders)
			return std::nullopt;
		return RemoteGrepInput{
			.text = text.Text(), .replacement = replacement.Text(), .folder = folder.Text(),
			.files = files.Text(), .excludeFiles = excludeFiles.Text(), .excludeFolders = excludeFolders.Text(),
			.encoding = CCodePage::SelectedEncoding(GetItemHwnd(IDC_COMBO_CHARSET)),
			.recursive = apiwrap::IsDlgButtonChecked(dialog, IDC_CHK_SUBFOLDER),
			.matchCase = apiwrap::IsDlgButtonChecked(dialog, IDC_CHK_LOHICASE),
			.wholeWord = apiwrap::IsDlgButtonChecked(dialog, IDC_CHK_WORD),
			.regex = apiwrap::IsDlgButtonChecked(dialog, IDC_CHK_REGULAREXP),
		}.Query(m_connection);
	}

	BOOL OnBnClicked(int id) override
	{
		if (id == IDC_CHK_REGULAREXP) {
			const bool regex = apiwrap::IsDlgButtonChecked(GetHwnd(), id);
			if (regex) apiwrap::CheckDlgButton(GetHwnd(), IDC_CHK_WORD, false);
			apiwrap::EnableDlgItem(GetHwnd(), IDC_CHK_WORD, !regex);
			return TRUE;
		}
		if (id != IDOK) return CDialog::OnBnClicked(id);
		if (!platform::foundation::CallbackBoundary::Try([&] {
			m_result = ReadFields();
			if (m_result) {
				CloseDialog(IDOK);
				return;
			}
			const std::wstring warning(CSelectLang::LoadStringW(STR_WORKBENCH_REMOTE_GREP_INVALID));
			::MessageBoxW(GetHwnd(), warning.c_str(), m_hostLabel.c_str(), MB_OK | MB_ICONWARNING);
		})) CloseDialog(IDCANCEL);
		return TRUE;
	}
};
} // namespace

std::optional<workbench::search::SearchQuery> RemoteGrepInput::Query(
	const RemoteConnectionOptions& connection) const
{
	const auto code = Encoding(encoding);
	auto relative = RelativeFolder(connection, folder);
	Patterns patterns;
	if (!code || !relative || !patterns.Add(files, Field::Include)
		|| !patterns.Add(excludeFiles, Field::ExcludeFile)
		|| !patterns.Add(excludeFolders, Field::ExcludeFolder)) return std::nullopt;

	SearchQuery query;
	query.SetText(std::wstring(text));
	query.SetReplaceText(std::wstring(replacement));
	query.SetMatchCase(matchCase);
	query.SetUseRegex(regex);
	query.SetWholeWord(wholeWord && !regex);
	query.SetEncoding(*code);
	std::move(patterns).SetScope(query, std::move(*relative), recursive);
	if (!IsValidRemoteSearchQuery(query)) return std::nullopt;
	return query;
}

std::optional<workbench::search::SearchQuery> PromptRemoteGrep(cxx::WindowMessage::Handle owner,
	RemoteConnectionOptions connection, std::wstring hostLabel, std::wstring initialText, bool replace)
{
	return GrepDialog(std::move(connection), std::move(hostLabel), std::move(initialText), replace).Show(owner);
}

} // namespace remote::window
