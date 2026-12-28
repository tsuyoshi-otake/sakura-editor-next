/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include <cstring>
#include <limits>
#include <utility>
#include "os.h"
#include "util/module.h"
#include "basis/CMyString.h"
#include "_os/CClipboard.h"


bool PublishUnicodeClipboardText(cxx::WindowMessage::Handle owner, std::wstring_view text) noexcept
{
	if (!owner || text.size() >= (std::numeric_limits<size_t>::max)() / sizeof(wchar_t)) return false;
	cxx::GlobalWString memory(text.size());
	if (!memory) return false;
	auto* target = static_cast<wchar_t*>(::GlobalLock(memory.Get()));
	if (!target) return false;
	if (!text.empty()) std::memcpy(target, text.data(), text.size() * sizeof(wchar_t));
	target[text.size()] = L'\0';
	::GlobalUnlock(memory.Get());

	if (!::OpenClipboard(owner)) return false;
	const bool copied = ::EmptyClipboard() && ::SetClipboardData(CF_UNICODETEXT, memory.Get());
	if (copied) (void)memory.release(); // Ownership transfers only on success.
	::CloseClipboard();
	return copied;
}

/*!	Comctl32.dll のバージョン番号を取得

	@return Comctl32.dll のバージョン番号（失敗時は 0）

	@author ryoji
	@date 2006.06.17 ryoji 新規
*/
static DWORD s_dwComctl32Version = PACKVERSION(0, 0);
DWORD GetComctl32Version()
{
	if( PACKVERSION(0, 0) == s_dwComctl32Version )
		s_dwComctl32Version = GetDllVersion(L"Comctl32.dll");
	return s_dwComctl32Version;
}

/*!	自分が現在ビジュアルスタイル表示状態かどうかを示す
	Win32 API の IsAppThemed() はこれとは一致しない（IsAppThemed() と IsThemeActive() との差異は不明）

	@return ビジュアルスタイル表示状態(TRUE)／クラッシック表示状態(FALSE)

	@author ryoji
	@date 2006.06.17 ryoji 新規
*/
BOOL IsVisualStyle()
{
	// ロードした Comctl32.dll が Ver 6 以上で画面設定がビジュアルスタイル指定になっている場合だけ
	// ビジュアルスタイル表示になる（マニフェストで指定しないと Comctl32.dll は 6 未満になる）
	return ( (GetComctl32Version() >= PACKVERSION(6, 0)) && ::IsThemeActive() );
}

/*!	指定ウィンドウでビジュアルスタイルを使わないようにする

	@param[in] hWnd ウィンドウ

	@author ryoji
	@date 2006.06.23 ryoji 新規
*/
void PreventVisualStyle( cxx::WindowMessage::Handle hWnd )
{
	::SetWindowTheme( hWnd, L"", L"" );
	return;
}

/*!	コモンコントロールを初期化する

	@author ryoji
	@date 2006.06.21 ryoji 新規
*/
void MyInitCommonControls()
{
	// 利用するコモンコントロールの種類をビットフラグで指定する
	INITCOMMONCONTROLSEX icex;
	icex.dwSize = sizeof(icex);
	icex.dwICC = ICC_WIN95_CLASSES
		| ICC_COOL_CLASSES
		;

	// コモンコントロールライブラリを初期化する
	auto bSuccess = ::InitCommonControlsEx(&icex);

	// 初期化に失敗した場合のことは考えない（既存踏襲）
	(void)bSuccess;
}

/*!
	指定したウィンドウ／長方形領域／点／モニタに対応するモニタ作業領域を取得する

	モニタ作業領域：画面全体からシステムのタスクバーやアプリケーションのツールバーが占有する領域を除いた領域

	@param hWnd/prc/pt/hMon [in] 目的のウィンドウ／長方形領域／点／モニタ
	@param prcWork [out] モニタ作業領域
	@param prcMonitor [out] モニタ画面全体

	@retval true 対応するモニタはプライマリモニタ
	@retval false 対応するモニタは非プライマリモニタ

	@note 出力パラメータの prcWork や prcMonior に NULL を指定した場合、
	該当する領域情報は出力しない。呼び出し元は欲しいものだけを指定すればよい。
*/
//	From Here May 01, 2004 genta MutiMonitor
bool GetMonitorWorkRect(cxx::WindowMessage::Handle hWnd, LPRECT prcWork, LPRECT prcMonitor)
{
	return GetMonitorWorkRect(::MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST), prcWork, prcMonitor);
}
//	To Here May 01, 2004 genta

//	From Here 2006.04.21 ryoji MutiMonitor
bool GetMonitorWorkRect(LPCRECT prc, LPRECT prcWork, LPRECT prcMonitor/* = NULL*/)
{
	HMONITOR hMon = ::MonitorFromRect( prc, MONITOR_DEFAULTTONEAREST );
	return GetMonitorWorkRect( hMon, prcWork, prcMonitor );
}

bool GetMonitorWorkRect(POINT pt, LPRECT prcWork, LPRECT prcMonitor/* = NULL*/)
{
	HMONITOR hMon = ::MonitorFromPoint( pt, MONITOR_DEFAULTTONEAREST );
	return GetMonitorWorkRect( hMon, prcWork, prcMonitor );
}

bool GetMonitorWorkRect(HMONITOR hMon, LPRECT prcWork, LPRECT prcMonitor/* = NULL*/)
{
	MONITORINFO mi{};
	mi.cbSize = sizeof(mi);
	// The return value denotes primary status. A failed lookup also clears both
	// optional outputs, rather than exposing a partially filled MONITORINFO.
	if (!hMon || !::GetMonitorInfo(hMon, &mi)) mi = {};
	if (prcWork) *prcWork = mi.rcWork;
	if (prcMonitor) *prcMonitor = mi.rcMonitor;
	return (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
}
//	To Here 2006.04.21 ryoji MutiMonitor

/*!
	@brief レジストリから文字列を読み出す．
	
	@param Hive        [in]  HIVE
	@param Path        [in]  レジストリキーへのパス
	@param Item        [in]  レジストリアイテム名．NULLで標準のアイテム．
	@param Buffer      [out] 取得文字列を格納する場所
	@param BufferCount [in]  Bufferの指す領域のサイズ。文字単位。
	
	@retval true 値の取得に成功
	@retval false 値の取得に失敗
	
	@author 鬼
	@date 2002.09.10 genta CWSH.cppから移動
*/
bool ReadRegistry(HKEY Hive, const WCHAR* Path, const WCHAR* Item, WCHAR* Buffer, unsigned BufferCount)
{
	bool Result = false;
	
	HKEY Key;
	if(RegOpenKeyEx(Hive, Path, 0, KEY_READ, &Key) == ERROR_SUCCESS)
	{
		wmemset(Buffer, 0, BufferCount);

		DWORD dwType = REG_SZ;
		DWORD dwDataLen = (BufferCount - 1) * sizeof(WCHAR); //※バイト単位！
		
		Result = (RegQueryValueEx(Key, Item, nullptr, &dwType, reinterpret_cast<LPBYTE>(Buffer), &dwDataLen) == ERROR_SUCCESS);
		
		RegCloseKey(Key);
	}
	return Result;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                      クリップボード                         //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

/*! クリープボードにText形式でコピーする
	@param hwnd    [in] クリップボードのオーナー
	@param pszText [in] 設定するテキスト
	@param nLength [in] 有効なテキストの長さ。文字単位。
	
	@retval true コピー成功
	@retval false コピー失敗。場合によってはクリップボードに元の内容が残る
	@date 2004.02.17 Moca 各所のソースを統合
*/
bool SetClipboardText(cxx::WindowMessage::Handle hwnd, const WCHAR* pszText, int nLength)
{
	if (nLength < 0 || !CClipboard::CanStoreText(pszText, static_cast<size_t>(nLength))) return false;
	CClipboard clipboard(hwnd);
	return clipboard.Empty() && clipboard.SetText(pszText, static_cast<size_t>(nLength), false, false);
}

/*
	@date 2006.01.16 Moca 他のTYMEDが利用可能でも、取得できるように変更。
	@note IDataObject::GetData() で tymed = TYMED_HGLOBAL を指定すること。
*/
BOOL IsDataAvailable( LPDATAOBJECT pDataObject, CLIPFORMAT cfFormat )
{
	FORMATETC	fe;

	// 2006.01.16 Moca 他のTYMEDが利用可能でも、IDataObject::GetData()で
	//  tymed = TYMED_HGLOBALを指定すれば問題ない
	fe.cfFormat = cfFormat;
	fe.ptd = nullptr;
	fe.dwAspect = DVASPECT_CONTENT;
	fe.lindex = -1;
	fe.tymed = TYMED_HGLOBAL;
	// 2006.03.16 Moca S_FALSEでも受け入れてしまうバグを修正(ファイルのドロップ等)
	return S_OK == pDataObject->QueryGetData( &fe );
}

HGLOBAL GetGlobalData( LPDATAOBJECT pDataObject, CLIPFORMAT cfFormat )
{
	FORMATETC fe;
	fe.cfFormat = cfFormat;
	fe.ptd = nullptr;
	fe.dwAspect = DVASPECT_CONTENT;
	fe.lindex = -1;
	// 2006.01.16 Moca fe.tymed = -1からTYMED_HGLOBALに変更。
	fe.tymed = TYMED_HGLOBAL;

	HGLOBAL hDest = nullptr;
	STGMEDIUM stgMedium;
	// 2006.03.16 Moca SUCCEEDEDマクロではS_FALSEのとき困るので、S_OKに変更
	if( S_OK == pDataObject->GetData( &fe, &stgMedium ) ){
		if( stgMedium.pUnkForRelease == nullptr ){
			if( stgMedium.tymed == TYMED_HGLOBAL )
				hDest = stgMedium.hGlobal;
			else
				::ReleaseStgMedium( &stgMedium );
		}else{
			if( stgMedium.tymed == TYMED_HGLOBAL && stgMedium.hGlobal != nullptr ){
				const auto nSize = ::GlobalSize( stgMedium.hGlobal );
				if( nSize != 0 ) hDest = ::GlobalAlloc( GMEM_SHARE|GMEM_MOVEABLE, nSize );
				if( hDest != nullptr ){
					// copy the bits
					LPVOID lpSource = ::GlobalLock( stgMedium.hGlobal );
					LPVOID lpDest = ::GlobalLock( hDest );
					if( lpSource != nullptr && lpDest != nullptr ){
						memcpy_raw( lpDest, lpSource, nSize );
					}
					if( lpDest != nullptr ) ::GlobalUnlock( hDest );
					if( lpSource != nullptr ) ::GlobalUnlock( stgMedium.hGlobal );
					if( lpSource == nullptr || lpDest == nullptr ){
						::GlobalFree( hDest );
						hDest = nullptr;
					}
				}
			}
			::ReleaseStgMedium( &stgMedium );
		}
	}
	return hDest;
}

/*
	https://docs.microsoft.com/en-us/windows/desktop/api/wow64apiset/nf-wow64apiset-iswow64process
*/
BOOL IsWow64()
{
	BOOL bIsWow64 = FALSE;
	if (!IsWow64Process(GetCurrentProcess(),&bIsWow64))
	{
		// 失敗したら WOW64 はオフとみなす
		bIsWow64 = FALSE;
	}
	return bIsWow64;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        便利クラス                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

//コンストラクタでカレントディレクトリを保存し、デストラクタでカレントディレクトリを復元するモノ。

CCurrentDirectoryBackupPoint::CCurrentDirectoryBackupPoint()
{
	int n = ::GetCurrentDirectory(int(std::size(m_szCurDir)),m_szCurDir);
	if(n>0 && n<int(std::size(m_szCurDir))){
		//ok
	}
	else{
		//ng
		m_szCurDir[0] = L'\0';
	}
}

CCurrentDirectoryBackupPoint::~CCurrentDirectoryBackupPoint()
{
	if(m_szCurDir[0]){
		::SetCurrentDirectory(m_szCurDir);
	}
}

CDisableWow64FsRedirect::CDisableWow64FsRedirect(BOOL isOn)
{
	if (isOn && IsWow64()) {
		m_isSuccess = Wow64DisableWow64FsRedirection(&m_OldValue);
	}
	else {
		m_isSuccess = FALSE;
	}
}

CDisableWow64FsRedirect::~CDisableWow64FsRedirect()
{
	if (m_isSuccess) {
		Wow64RevertWow64FsRedirection(m_OldValue);
	}
}

BOOL IsPowerShellAvailable(void)
{
#ifndef _WIN64
	/*
		64bit OS で 32bit アプリから起動する場合に意図したパスを見つけられるようにするために
		Wow64 の FileSystem Redirection を一時的にオフにする。
	*/
	CDisableWow64FsRedirect wow64Redirect(TRUE);
#endif

	WCHAR szFileBuff[MAX_PATH];
	LPWSTR lpFilePart = nullptr;

	DWORD ret = ::SearchPath(
		nullptr,					// 検索パス
		L"powershell.exe",	// ファイル名
		nullptr,					// ファイルの拡張子
		MAX_PATH,				// バッファのサイズ
		szFileBuff,				// 見つかったファイル名を格納するバッファ
		&lpFilePart				// ファイルコンポーネント
	);
	if( ret != 0 && lpFilePart != nullptr)
	{
		return TRUE;
	}
	else
	{
		return FALSE;
	}
}

/*!
	@brief IMEのオープン状態を設定する
	@param hWnd 設定対象のウィンドウハンドル
	@param bOpen 設定するオープン状態
	@param pBackup `nullptr` でなければ設定前のオープン状態を取得
	@return	手続きが成功したら true 失敗したら false
*/
BOOL ImeSetOpen(cxx::WindowMessage::Handle hWnd, BOOL bOpen, BOOL* pBackup)
{
	cxx::InputMethodContext input(hWnd);
	if (!input.Get()) return FALSE;
	if (pBackup) *pBackup = input.IsOpen();
	const BOOL changed = ::ImmSetOpenStatus(input.Get(), bOpen);
	return input.Release() && changed;
}

namespace cxx {

InputMethodContext::InputMethodContext(WindowMessage::Handle window) noexcept
	: m_window(window), m_context(::ImmGetContext(window)) {}

bool InputMethodContext::IsOpen() const noexcept
{
	return m_context && ::ImmGetOpenStatus(m_context);
}

bool InputMethodContext::Release() noexcept
{
	const auto context = std::exchange(m_context, nullptr);
	return !context || ::ImmReleaseContext(m_window, context);
}

GlobalDropFiles MakeDropFiles(std::span<const std::filesystem::path> files)
{
	assert(!files.empty());

	// CF_HDROP is a sequence of NUL-terminated paths and a final NUL.
	constexpr size_t maxUnits = ((std::numeric_limits<size_t>::max)() - sizeof(DROPFILES)) / sizeof(WCHAR);
	size_t units = 1;
	for (const auto& file : files) {
		const size_t length = file.native().size();
		if (length >= maxUnits - units) throw std::length_error("file list is too long.");
		units += length + 1;
	}

	GlobalDropFiles drop(sizeof(DROPFILES) + units * sizeof(WCHAR));
	drop.Lock([files](DROPFILES* p) {
		p->pFiles = DWORD(sizeof(DROPFILES));
		p->fWide = TRUE;
		auto* out = reinterpret_cast<WCHAR*>(p + 1);
		for (const auto& file : files) {
			const size_t length = file.native().size() + 1;
			std::memcpy(out, file.c_str(), length * sizeof(WCHAR));
			out += length;
		}
		*out = L'\0';
	});
	return drop;
}

//文字列を指定して構築（指定した文字列を確保したメモリにコピーする）
GlobalWString::GlobalWString(std::wstring_view text)
	: GlobalWString(text.size())
{
	SetText(text);
}

//文字列を指定して更新する
void GlobalWString::SetText(std::wstring_view text) const
{
	Lock([text](LPWSTR pStr, size_t cbSize) {
		if (cbSize / sizeof(WCHAR) <= std::size(text)) throw std::length_error("text length is too long.");
		std::ranges::copy(text, pStr);
		return true;
	});
}

//格納されている文字列データのコピーを取得する
std::wstring GlobalWString::wstring() const & {
	return Lock([](LPCWSTR pStr, size_t cbSize) {
		return std::wstring(pStr, ::wcsnlen(pStr, cbSize / sizeof(WCHAR)));
	});
}

//文字列を指定して構築（指定した文字列を確保したメモリにコピーする）
GlobalString::GlobalString(std::string_view text)
	: GlobalString(text.size())
{
	SetText(text);
}

//文字列を指定して更新する
void GlobalString::SetText(std::string_view text) const
{
	Lock([text](LPSTR pStr, size_t cbSize) {
		if (cbSize <= std::size(text)) throw std::length_error("text length is too long.");
		std::ranges::copy(text, pStr);
		return true;
	});
}

//格納されている文字列データのコピーを取得する
std::string GlobalString::string() const & {
	return Lock([](LPCSTR pStr, size_t cbSize) {
		return std::string(pStr, ::strnlen(pStr, cbSize));
	});
}

//格納されているデータのコピーを取得する
std::vector<std::filesystem::path> GlobalDropFiles::data() const & {
	const auto hDrop = static_cast<HDROP>(get());
	return Lock([hDrop](const DROPFILES* p [[maybe_unused]], size_t cbSize [[maybe_unused]]) {
		std::vector<std::filesystem::path> files;
		std::wstring buffer(_MAX_PATH, L'\0');
		const auto uFiles = ::DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
		for (UINT i = 0; i < uFiles; ++i) {
			// 必要サイズを取得する
			const auto required = ::DragQueryFileW(hDrop, i, nullptr, 0);

			// バッファを確保して取得する
			buffer.resize(required);
			::DragQueryFileW(hDrop, i, std::data(buffer), UINT(std::size(buffer) + 1));

			// パスリストに追加する
			files.emplace_back(buffer);
		}

		return files;
	});
}

//文字列を指定して必要サイズを計算する
/* static */ size_t GlobalSakura::CalcSize(std::wstring_view text) noexcept
{
	return sizeof(size_type) + (std::size(text) + 1) * sizeof(WCHAR);
}

//文字列を指定して構築（指定した文字列を確保したメモリにコピーする）
GlobalSakura::GlobalSakura(std::wstring_view text)
	: GlobalMemory(CalcSize(text))
{
	SetText(text);
}

// 文字列を指定して更新する
void GlobalSakura::SetText(std::wstring_view text) const
{
	Lock([text](LPWSTR pStr, size_t cbSize) {
		if (cbSize < sizeof(size_type) || text.size() >= (cbSize - sizeof(size_type)) / sizeof(WCHAR))
			throw std::length_error("text length is too long.");
		const size_type length = text.size();
		std::memcpy(pStr, &length, sizeof(length));
		auto* payload = pStr + sizeof(length) / sizeof(WCHAR);
		*std::ranges::copy(text, payload).out = L'\0';
		return true;
	});
}

//格納されている文字列データのコピーを取得する
std::wstring GlobalSakura::wstring() const & {
	return Lock([](LPCWSTR pStr, size_t cbSize) -> std::wstring {
		if (cbSize < sizeof(size_type) + sizeof(WCHAR)) return L"";
		size_type length{};
		std::memcpy(&length, pStr, sizeof(length));
		if (length >= (cbSize - sizeof(length)) / sizeof(WCHAR)) return L"";
		return std::wstring(pStr + sizeof(length) / sizeof(WCHAR), length);
	});
}

} // namespace cxx
