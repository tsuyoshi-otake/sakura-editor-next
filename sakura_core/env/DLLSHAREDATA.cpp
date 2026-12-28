/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "DLLSHAREDATA.h"
#include "env/CSakuraEnvironment.h"
#include "env/DLLSHAREDATA_Abi.h"
#include "env/SharedDataWin32Adapter.h"
#include "env/CShareData.h"
#include "func/CFuncLookup.h"
#include "mem/CNativeW.h"
#include "basis/CEol.h"
#include "charset/charcode.h"
#include <climits>
#include <bit>
#include <memory>
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "_main/CMutex.h"
#include "dlg/CDlgCancel.h"
#include "uiparts/CWaitCursor.h"
#include "util/file.h"
#include "util/string_ex2.h"
#include "util/os.h"
#include "util/window.h"
#include "apiwrap/StdApi.h"
#include "apiwrap/CommonControl.h"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "config/system_constants.h"

namespace {

DLLSHAREDATA& RequireMapping()
{
	auto* data = GetDllShareDataPtr();
	if (!data) throw std::domain_error("DLLSHAREDATA is not initialized");
	return *data;
}

} // namespace

env::ShareDataClient::ShareDataClient(ShareDataRequirement requirement)
	: m_pShareData(requirement == ShareDataRequirement::Required ? &RequireMapping() : GetDllShareDataPtr())
{}

namespace legacy::shareddata {

namespace {

using NativeWindowHandle = cxx::WindowMessage::Handle;

[[nodiscard]] std::uintptr_t EncodeWindowHandle(NativeWindowHandle window) noexcept
{
	return std::bit_cast<std::uintptr_t>(window);
}

[[nodiscard]] NativeWindowHandle DecodeWindowHandle(std::uintptr_t window) noexcept
{
	return std::bit_cast<NativeWindowHandle>(window);
}

} // namespace

SharedDataHeaderSnapshot SharedDataHeaderReader::Snapshot() const noexcept
{
	return { m_data->StructureVersion(), m_data->MappingSize() };
}

SharedDataMacroSnapshot SharedDataMacroReader::Snapshot() const noexcept
{
	return {
		m_data->MacroState().IsEditWindowChanging(),
		m_data->MacroState().IsRecording(),
		EncodeWindowHandle(m_data->MacroState().RecordingWindow()),
	};
}

void SharedDataMacroWriter::SetEditWindowChanging(bool changing) noexcept
{
	m_data->MacroState().SetEditWindowChanging(changing);
}

void SharedDataMacroWriter::StartRecording(std::uintptr_t ownerWindow) noexcept
{
	m_data->MacroState().StartRecording(DecodeWindowHandle(ownerWindow));
}

void SharedDataMacroWriter::StopRecording() noexcept
{
	m_data->MacroState().StopRecording();
}

SharedDataWindowEndpointSnapshot SharedDataWindowEndpointReader::Snapshot() const noexcept
{
	return {
		EncodeWindowHandle(m_data->Endpoints().TrayWindow()),
		EncodeWindowHandle(m_data->Endpoints().DebugWindow()),
	};
}

void SharedDataWindowEndpointWriter::SetTrayWindow(std::uintptr_t window) noexcept
{
	m_data->m_sHandles.m_hwndTray = DecodeWindowHandle(window);
}

void SharedDataWindowEndpointWriter::SetDebugWindow(std::uintptr_t window) noexcept
{
	m_data->m_sHandles.m_hwndDebug = DecodeWindowHandle(window);
}

bool SharedDataWindowEndpointWriter::ReleaseDebugWindow(std::uintptr_t owner) noexcept
{
	auto& published = m_data->m_sHandles;
	if (published.DebugWindow() != DecodeWindowHandle(owner)) return false;
	published.m_hwndDebug = nullptr;
	return true;
}

SharedDataSettingsSnapshot SharedDataSettingsReader::Snapshot() const noexcept
{
	return { m_data->TypeCount(), m_data->SettingsLockCount() };
}

std::wstring SharedDataSettingsReader::PrintSettingName(int index) const
{
	const auto& settings = m_data->PrintSettings();
	if (index < 0 || static_cast<std::size_t>(index) >= std::size(settings)) return {};
	const auto& name = settings[index].Name();
	return { name, wcsnlen_s(name, std::size(name)) };
}

bool SharedDataSettingsReader::UseCommonItemDialog() const noexcept
{
	return m_data->CommonSettings().m_sEdit.m_bVistaStyleFileDialog;
}

bool SharedDataSettingsReader::OpenInNewWindow() const noexcept
{
	return m_data->CommonSettings().m_sTabBar.m_bNewWindow != FALSE;
}

bool SharedDataSettingsReader::GroupsTabsInOneWindow() const noexcept
{
	const auto& tab = m_data->CommonSettings().m_sTabBar;
	return tab.m_bDispTabWnd && !tab.m_bDispTabWndMultiWin;
}

bool SharedDataSettingsReader::CloseOnlyCurrentTab() const noexcept
{
	return m_data->CommonSettings().m_sTabBar.m_bTab_CloseOneWin != FALSE;
}

bool SharedDataSettingsReader::MenuKeyParentheses() const noexcept
{
	return m_data->CommonSettings().m_sMainMenu.m_bMainMenuKeyParentheses;
}

bool SharedDataSettingsReader::ConfirmExit() const noexcept
{
	return m_data->CommonSettings().m_sGeneral.m_bExitConfirm != FALSE;
}

bool SharedDataSettingsReader::ConfirmCloseAll() const noexcept
{
	return m_data->CommonSettings().m_sGeneral.m_bCloseAllConfirm != FALSE;
}

std::wstring SharedDataSettingsReader::MigemoDllPath() const
{
	const auto& path = m_data->CommonSettings().m_sHelper.m_szMigemoDll;
	return { path, wcsnlen_s(path, std::size(path)) };
}

std::wstring SharedDataSettingsReader::MigemoDictionaryPath() const
{
	const auto& path = m_data->CommonSettings().m_sHelper.m_szMigemoDict;
	return { path, wcsnlen_s(path, std::size(path)) };
}

bool SharedDataSettingsReader::SkipBlankBookmarkLines() const noexcept
{
	return m_data->CommonSettings().m_sOutline.SkipBlankBookmarks() != FALSE;
}

std::wstring SharedDataSettingsReader::PlainTextHeadingMarkers() const
{
	const auto& markers = m_data->CommonSettings().m_sFormat.m_szMidashiKigou;
	return { markers, wcsnlen_s(markers, std::size(markers)) };
}

SharedDataFileWatchSnapshot SharedDataSettingsReader::FileWatch() const noexcept
{
	const auto& file = m_data->CommonSettings().m_sFile;
	return { file.m_bCheckFileTimeStamp && file.m_nFileShareMode == SHAREMODE_NOT_EXCLUSIVE, file.m_nAutoloadDelay };
}

bool SharedDataSettingsReader::WarnIfMissing() const noexcept
{
	return m_data->CommonSettings().m_sFile.GetAlertIfFileNotExist();
}

std::optional<int> SharedDataSettingsReader::LargeFileWarningMiB() const noexcept
{
	const auto& file = m_data->CommonSettings().m_sFile;
	if (!file.m_bAlertIfLargeFile) return std::nullopt;
	return file.m_nAlertFileSize;
}

bool SharedDataSettingsReader::AutoMimeDecode() const noexcept
{
	return m_data->CommonSettings().m_sFile.GetAutoMIMEdecode();
}

bool SharedDataSettingsReader::IncludeAllFilesOnSave(bool existingPath) const noexcept
{
	const auto& file = m_data->CommonSettings().m_sFile;
	return existingPath ? file.m_bNoFilterSaveFile : file.m_bNoFilterSaveNew;
}

bool SharedDataSettingsReader::AllowUnmodifiedOverwrite() const noexcept
{
	return m_data->CommonSettings().m_sFile.m_bEnableUnmodifiedOverwrite;
}

bool SharedDataSettingsReader::RequireWritableForEditing() const noexcept
{
	return m_data->CommonSettings().m_sFile.m_bUneditableIfUnwritable;
}

CommonSetting_Backup SharedDataSettingsReader::BackupSettings() const noexcept
{
	return m_data->CommonSettings().m_sBackup;
}

int SharedDataSettingsReader::RulerBottomSpace() const noexcept
{
	return m_data->CommonSettings().m_sWindow.m_nRulerBottomSpace;
}

int SharedDataSettingsReader::LineNumberRightSpace() const noexcept
{
	return m_data->CommonSettings().m_sWindow.m_nLineNumRightSpace;
}

int SharedDataSettingsReader::MiniMapFontSize() const noexcept
{
	return m_data->CommonSettings().m_sWindow.m_nMiniMapFontSize;
}

int SharedDataSettingsReader::MiniMapFontQuality() const noexcept
{
	return m_data->CommonSettings().m_sWindow.m_nMiniMapQuality;
}

const STypeConfig& SharedDataSettingsReader::DefaultType() const noexcept
{
	return m_data->BaseType();
}

const wchar_t* SharedDataMacroReader::PythonDirectory() const noexcept
{
	return m_data->CommonSettings().m_sMacro.m_szPythonDirectory.c_str();
}

bool SharedDataSettingsReader::StartInInsertMode() const noexcept
{
	return m_data->CommonSettings().m_sGeneral.m_bIsINSMode;
}

int SharedDataMacroReader::OnOpened() const noexcept
{
	return m_data->CommonSettings().m_sMacro.m_nMacroOnOpened;
}

int SharedDataMacroReader::OnSave() const noexcept
{
	return m_data->CommonSettings().m_sMacro.m_nMacroOnSave;
}

std::wstring SharedDataMacroReader::KeyMacroFileName() const
{
	const auto& name = m_data->CommonSettings().m_sMacro.m_szKeyMacroFileName;
	return { name, wcsnlen_s(name, std::size(name)) };
}

int SharedDataMacroReader::OnTypeChanged() const noexcept
{
	return m_data->CommonSettings().m_sMacro.m_nMacroOnTypeChanged;
}

std::wstring SharedDataSearchSettingsReader::RegexpLibraryPath() const
{
	const auto& path = m_data->CommonSettings().m_sSearch.m_szRegexpLib;
	return { path, wcsnlen_s(path, std::size(path)) };
}

bool SharedDataSearchSettingsReader::ConfirmGrepExit() const noexcept
{
	return m_data->CommonSettings().m_sSearch.m_bGrepExitConfirm != FALSE;
}

SharedDataSearchSettingsSnapshot SharedDataSearchSettingsReader::Snapshot() const noexcept
{
	return {
		m_data->CommonSettings().m_sSearch.m_bUseCaretKeyWord != FALSE,
		m_data->CommonSettings().m_sSearch.m_bGTJW_LDBLCLK != FALSE,
		m_data->CommonSettings().m_sSearch.m_bGTJW_RETURN != FALSE,
		m_data->CommonSettings().m_sEdit.m_bEnableExtEol != FALSE,
	};
}

void SharedDataSearchSettingsWriter::SetUseCaretKeyword(bool enabled) noexcept
{
	m_data->EditCommonSettings().m_sSearch.m_bUseCaretKeyWord = enabled ? TRUE : FALSE;
}

SharedDataWindowNodesSnapshot SharedDataWindowNodesReader::Snapshot() const noexcept
{
	return SharedDataWindowNodesSnapshot(m_data->WindowNodes().Count());
}

void SharedDataSettingsWriter::SetTypeCount(int count) noexcept
{
	m_data->m_nTypesCount = count;
}

int SharedDataSettingsWriter::IncrementLockCount() noexcept
{
	return ++m_data->m_nLockCount;
}

int SharedDataSettingsWriter::DecrementLockCount() noexcept
{
	return --m_data->m_nLockCount;
}

void SharedDataCapabilities::BindCharacterWidths(CCharWidthCache& cache) const noexcept
{
	cache.SelectCache(&m_data->m_sCharWidth);
}

SharedDataCapabilities OpenSharedDataCapabilities(DLLSHAREDATA& data) noexcept
{
	return SharedDataCapabilities(&data);
}

std::optional<SharedDataCapabilities> TryOpenSharedDataCapabilities() noexcept
{
	auto* const data = GetDllShareDataPtr();
	if (!data) return std::nullopt;
	return SharedDataCapabilities(data);
}

SharedDataCapabilities RequireSharedDataCapabilities()
{
	return OpenSharedDataCapabilities(RequireMapping());
}

} // namespace legacy::shareddata

namespace legacy::shareddata::win32 {

void ResetImportDirectory()
{
	auto& history = RequireMapping().History();
	WCHAR folder[_MAX_PATH]{};
	GetInidir(folder);
	AddLastChar(folder, _countof(folder), L'\\');
	history.SetImportFolder(folder);
}

void BindDocumentFunctions(CFuncLookup& lookup)
{
	lookup.Bind(RequireMapping().CommonSettings());
}

EditInfo ReadWindowEditInfo(cxx::WindowMessage::Handle target)
{
	const auto& work = RequireMapping().Exchange();
	::SendMessageAny(target, MYWM_GETFILEINFO, 0, 0);
	return work.FileInfo();
}

bool ReadWindowLine(cxx::WindowMessage::Handle target, int line, CNativeW& output, CEol& eol)
{
	output.SetStringHoldBuffer(L"", 0);
	eol.SetType(EEolType::none);
	const auto work = RequireMapping().Exchange().GetBuffer<const wchar_t>();
	const int capacity = static_cast<int>(work.size());
	int offset = 0;
	int expected = 0;
	for (;;) {
		// Each response is the length remaining at offset. Only the first capacity
		// characters of that suffix are present in the shared work area.
		LockGuard<CMutex> guard(CShareData::GetMutexShareWork());
		const auto remaining = ::SendMessageAny(target, MYWM_GETLINEDATA, line, offset);
		// The native buffer stores its byte length in an int. A changed suffix
		// length means the source was edited between replies.
		if (remaining <= 0 || remaining > INT_MAX / static_cast<int>(sizeof(wchar_t))
			|| (offset && remaining != expected - offset)) {
			output.SetStringHoldBuffer(L"", 0);
			return false;
		}
		if (!offset) {
			expected = static_cast<int>(remaining);
			if (expected > capacity) output.AllocStringBuffer(expected);
		}
		const int count = t_min(static_cast<int>(remaining), capacity);
		output.AppendString(work.data(), count);
		offset += count;
		if (output.GetStringLength() != offset) {
			output.SetStringHoldBuffer(L"", 0);
			return false;
		}
		if (offset == expected) break;
	}
	// CR and LF may have been received in separate messages.
	if (offset > 1 && output[offset - 2] == WCODE::CR && output[offset - 1] == WCODE::LF) {
		eol.SetType(EEolType::cr_and_lf);
	} else {
		eol.SetTypeByString(output.GetStringPtr() + offset - 1, 1);
	}
	return true;
}

EShareMode RequiredFileShareMode()
{
	return RequireMapping().CommonSettings().m_sFile.m_nFileShareMode;
}

void OpenTrayHtmlHelp(std::uintptr_t owner, const wchar_t* path, const wchar_t* keyword)
{
	auto& shared = RequireMapping();
	auto work = shared.Exchange().GetBuffer<wchar_t>();
	if (!path || !keyword) return;
	const size_t pathLength = wcslen(path);
	if (pathLength >= work.size() || wcslen(keyword) >= work.size() - pathLength - 1) return;
	if (auto_strcpy_s(work, path) != 0 ||
		auto_strcpy_s(work.subspan(pathLength + 1), keyword) != 0) return;
	const auto result = ::SendMessageAny(shared.Endpoints().TrayWindow(), MYWM_HTMLHELP, owner, 0);
	if (result) ::BringWindowToTop(DecodeWindowHandle(static_cast<std::uintptr_t>(result)));
}

void ActivateRequiredTrayWindow()
{
	const auto endpoints = RequireSharedDataCapabilities().WindowEndpoints().Snapshot();
	::SetForegroundWindow(DecodeWindowHandle(endpoints.TrayWindow()));
}

void NotifyRequiredTraySettingsChanged()
{
	const auto endpoints = RequireSharedDataCapabilities().WindowEndpoints().Snapshot();
	::SendMessageAny(DecodeWindowHandle(endpoints.TrayWindow()), MYWM_CHANGESETTING, 0, PM_CHANGESETTING_ALL);
}

bool IsMacroRecordingOwnedBy(std::uintptr_t window)
{
	const auto macro = RequireSharedDataCapabilities().Macro().Snapshot();
	return macro.IsRecording() && macro.RecordingWindow() == window;
}

} // namespace legacy::shareddata::win32

static CMutex g_cKeywordMutex( FALSE, GSTR_MUTEX_SAKURA_KEYWORD );

CShareDataLockCounter::CShareDataLockCounter(){
	LockGuard<CMutex> guard( g_cKeywordMutex );
	auto capabilities = legacy::shareddata::TryOpenSharedDataCapabilities();
	if (!capabilities) throw std::domain_error("DLLSHAREDATA is not initialized");
	assert_warning( 0 <= capabilities->Settings().Snapshot().LockCount() );
	[[maybe_unused]] const int lockCount = capabilities->SettingsWriter().IncrementLockCount();
	assert_warning(0 < lockCount);
}

CShareDataLockCounter::~CShareDataLockCounter(){
	LockGuard<CMutex> guard( g_cKeywordMutex );
	auto capabilities = legacy::shareddata::TryOpenSharedDataCapabilities();
	if (!capabilities) return;
	[[maybe_unused]] const int lockCount = capabilities->SettingsWriter().DecrementLockCount();
	assert_warning( 0 <= lockCount );
}

int CShareDataLockCounter::GetLockCounter(){
	LockGuard<CMutex> guard( g_cKeywordMutex );
	auto capabilities = legacy::shareddata::TryOpenSharedDataCapabilities();
	if (!capabilities) throw std::domain_error("DLLSHAREDATA is not initialized");
	const int lockCount = capabilities->Settings().Snapshot().LockCount();
	assert_warning( 0 <= lockCount );
	return lockCount;
}

class CLockCancel final: public CDlgCancel{
public:
	BOOL OnInitDialog() override {
		BOOL ret = CDlgCancel::OnInitDialog();
		const auto hwndCancel = GetHwnd();
		const auto hwndMsg = ::GetDlgItem(hwndCancel, IDC_STATIC_MSG);
		const auto hwndCancelButton = ::GetDlgItem(hwndCancel, IDCANCEL);
		const auto hwndKensuu = ::GetDlgItem(hwndCancel, IDC_STATIC_KENSUU);
		LPCWSTR msg = LS(STR_PRINT_WAITING);
		CTextWidthCalc calc(hwndMsg);
		calc.SetTextWidthIfMax(msg);
		RECT rc;
		GetItemClientRect(IDC_STATIC_MSG, rc);
		rc.right = rc.left + calc.GetCx() + 2;
		::MoveWindow(hwndMsg, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, FALSE);
		::SetWindowText(hwndMsg, msg);
		::ShowWindow(hwndCancelButton, SW_HIDE);
		::ShowWindow(hwndKensuu, SW_HIDE);
		if( GetComctl32Version() >= PACKVERSION(6, 0) ){
			// マーキーにする(CommCtrl 6.0以上)
			const auto hwndProgress = GetItemHwnd(IDC_PROGRESS);
			// スタイル変更+メッセージでないと機能しない
			LONG_PTR style = ::GetWindowLongPtr(hwndProgress, GWL_STYLE);
			::SetWindowLongPtr(hwndProgress, GWL_STYLE, style | PBS_MARQUEE);
			ApiWrap::Progress_SetMarquee(hwndProgress, TRUE, 100);
		}else{
			const auto hwndProgress = ::GetDlgItem(hwndCancel, IDC_PROGRESS);
			::ShowWindow(hwndProgress, SW_HIDE);
		}
		return ret;
	}
};

namespace {

// カウンター確認と取得を同じミューテックス区間に保つ。待機だけの場合は増やさない。
bool WaitForPrintLock(cxx::WindowMessage::Handle parent, std::unique_ptr<CShareDataLockCounter>* acquired)
{
	const auto tryAcquire = [acquired] {
		LockGuard<CMutex> guard(g_cKeywordMutex);
		if (CShareDataLockCounter::GetLockCounter() > 0) return false;
		if (acquired) *acquired = std::make_unique<CShareDataLockCounter>();
		return true;
	};
	if (tryAcquire()) return true;

	const auto start = ::GetTickCount();
	CWaitCursor cursor(parent);
	std::unique_ptr<CLockCancel> dialog;
	cxx::WindowMessage::Handle cancel = nullptr;
	const bool wasEnabled = ::EnableWindow(parent, FALSE) == FALSE;
	struct EnableOnExit {
		const cxx::WindowMessage::Handle window;
		~EnableOnExit() { if (window) ::EnableWindow(window, TRUE); }
	} restore{wasEnabled ? parent : nullptr};
	bool ready = false;
	while (!(ready = tryAcquire())) {
		if (MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLEVENTS) == WAIT_FAILED
			|| !BlockingHook(cancel)) break;
		if (!dialog && ::GetTickCount() - start > 2000) {
			dialog = std::make_unique<CLockCancel>();
			cancel = dialog->DoModeless(::GetModuleHandle(nullptr), parent, IDD_OPERATIONRUNNING);
		}
	}
	if (dialog) dialog->CloseDialog(0);
	return ready;
}

} // namespace

std::unique_ptr<CShareDataLockCounter> CShareDataLockCounter::Acquire(cxx::WindowMessage::Handle parent)
{
	std::unique_ptr<CShareDataLockCounter> lock;
	WaitForPrintLock(parent, &lock);
	return lock;
}

bool CShareDataLockCounter::WaitUntilUnlocked(cxx::WindowMessage::Handle parent)
{
	return WaitForPrintLock(parent, nullptr);
}
