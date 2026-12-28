/*! @file */
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_DLLSHAREDATA_13672D62_A18D_4E76_B3E7_A8192BCDC6A1_H_
#define SAKURA_DLLSHAREDATA_13672D62_A18D_4E76_B3E7_A8192BCDC6A1_H_
#pragma once
#include "cxx/WindowMessage.hpp"
#include <algorithm>
#include <iterator>
#include <limits>
#include <memory>

#include "debug/Debug2.h"
#include "config/maxdata.h"

#include "env/CAppNodeManager.h"	//SShare_Nodes
//2007.09.28 kobake Common構造体をCShareData.hから分離
#include "env/CommonSetting.h"
#include "env/CSearchKeywordManager.h"	//SShare_SearchKeywords
#include "env/CTagJumpManager.h"		//SShare_TagJump
#include "env/CFileNameManager.h"		//SShare_FileNameManagement

#include "basis/EditInfo.h"
#include "types/CType.h" // STypeConfig
#include "print/CPrint.h" //PRINTSETTING
#include "recent/SShare_History.h"	//SShare_History
#include "charset/charcode.h"

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                    共有メモリ構成要素                       //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

// 2010.04.19 Moca CShareDataからDLLSHAREDATAメンバのincludeをDLLSHAREDATA.hに移動

//! 共有フラグ
class SShare_Flags {
public:
	[[nodiscard]] bool IsEditWindowChanging() const noexcept { return m_bEditWndChanging != FALSE; }
	void SetEditWindowChanging(bool changing) noexcept { m_bEditWndChanging = changing ? TRUE : FALSE; }
	[[nodiscard]] bool IsRecording() const noexcept { return m_bRecordingKeyMacro != FALSE; }
	[[nodiscard]] cxx::WindowMessage::Handle RecordingWindow() const noexcept { return m_hwndRecordingKeyMacro; }
	[[nodiscard]] bool IsRecordingOwnedBy(cxx::WindowMessage::Handle window) const noexcept
	{
		return IsRecording() && RecordingWindow() == window;
	}
	void StartRecording(cxx::WindowMessage::Handle owner) noexcept
	{
		m_hwndRecordingKeyMacro = owner;
		m_bRecordingKeyMacro = TRUE;
	}
	void StopRecording() noexcept
	{
		m_bRecordingKeyMacro = FALSE;
		m_hwndRecordingKeyMacro = nullptr;
	}

private:
	BOOL				m_bEditWndChanging = FALSE;				// 編集ウィンドウ切替中	// 2007.04.03 ryoji
	/*	@@@ 2002.1.24 YAZAKI
		キーボードマクロは、記録終了した時点でファイル「m_szKeyMacroFileName」に書き出すことにする。
		m_bRecordingKeyMacroがTRUEのときは、キーボードマクロの記録中なので、m_szKeyMacroFileNameにアクセスしてはならない。
	*/
	BOOL				m_bRecordingKeyMacro = FALSE;		/* キーボードマクロの記録中 */
	cxx::WindowMessage::Handle m_hwndRecordingKeyMacro = nullptr;	/* キーボードマクロを記録中のウィンドウ */
};
static_assert(sizeof(SShare_Flags) == sizeof(BOOL) * 2 + sizeof(void*));

//! 共有ワークバッファ
struct SShare_WorkBuffer{
	//2007.09.16 kobake char型だと、常に文字列であるという誤解を招くので、BYTE型に変更。変数名も変更。
	//           UNICODE版では、余分に領域を使うことが予想されるため、ANSI版の2倍確保。
private:
	using SWorkBuffer = StaticString<32000>;
	SWorkBuffer			m_WorkBuffer{};

public:
	template <class T>
	T* GetWorkBuffer() noexcept { return std::bit_cast<T*>(static_cast<LPWSTR>(m_WorkBuffer)); }

	template <class T>
	size_t GetWorkBufferCount() const noexcept { return std::size(m_WorkBuffer) * sizeof(WCHAR) / sizeof(T); }

	template <class T>
	std::span<T> GetBuffer() noexcept { return std::span<T>(GetWorkBuffer<T>(), GetWorkBufferCount<T>()); }

	// Separate synchronous messages use independent payloads. The caller
	// must consume the reply before issuing another request of that kind.
	[[nodiscard]] const EditInfo& FileInfo() const noexcept { return m_EditInfo_MYWM_GETFILEINFO; }
	[[nodiscard]] EditInfo& FileInfo() noexcept { return m_EditInfo_MYWM_GETFILEINFO; }
	[[nodiscard]] CLogicPoint& Caret() noexcept { return m_LogicPoint; }
	[[nodiscard]] const CLogicPoint& Caret() const noexcept { return m_LogicPoint; }
	[[nodiscard]] STypeConfig& DocumentType() noexcept { return m_TypeConfig; }

private:
	EditInfo			m_EditInfo_MYWM_GETFILEINFO{};	//MYWM_GETFILEINFOデータ受け渡し用	####美しくない
	CLogicPoint			m_LogicPoint{};					//!< カーソル位置
	STypeConfig			m_TypeConfig{};
};

namespace legacy::shareddata { class SharedDataWindowEndpointWriter; }

//! Shared endpoints are borrowed, never native window owners. Only the
//! endpoint capability publishes replacements or releases a debug owner.
struct SShare_Handles {
	[[nodiscard]] cxx::WindowMessage::Handle TrayWindow() const noexcept { return m_hwndTray; }
	[[nodiscard]] cxx::WindowMessage::Handle DebugWindow() const noexcept { return m_hwndDebug; }

private:
	friend class legacy::shareddata::SharedDataWindowEndpointWriter;
	cxx::WindowMessage::Handle m_hwndTray{};
	cxx::WindowMessage::Handle m_hwndDebug{};
};
static_assert(sizeof(SShare_Handles) == 2 * sizeof(cxx::WindowMessage::Handle));

//! The control process publishes the product version as a pair. INI backup
//! selection and both export paths use the same component order.
struct SShare_Version {
	SShare_Version() = default;
	SShare_Version(DWORD ms, DWORD ls) noexcept : m_dwProductVersionMS(ms), m_dwProductVersionLS(ls) {}

	[[nodiscard]] DWORD MostSignificant() const noexcept { return m_dwProductVersionMS; }
	[[nodiscard]] DWORD LeastSignificant() const noexcept { return m_dwProductVersionLS; }
	[[nodiscard]] bool IsNewerThan(DWORD ms, DWORD ls) const noexcept
	{
		return MostSignificant() > ms || (MostSignificant() == ms && LeastSignificant() > ls);
	}

	template<std::size_t N>
	void Format(WCHAR (&output)[N]) const
	{
		::swprintf_s(output, N, L"%d.%d.%d.%d", HIWORD(MostSignificant()), LOWORD(MostSignificant()),
			HIWORD(LeastSignificant()), LOWORD(LeastSignificant()));
	}

private:
	DWORD m_dwProductVersionMS{};
	DWORD m_dwProductVersionLS{};
};
static_assert(sizeof(SShare_Version) == 2 * sizeof(DWORD));

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                   共有メモリ構造体本体                      //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

namespace legacy::shareddata {
class SharedDataCapabilities;
class SharedDataSettingsWriter;
namespace abi { consteval bool IsFrozenDllShareDataLayout() noexcept; }
}

//! Fixed cross-process layout. CShareData owns mapping creation and initial
//! publication. CShareData_IO is the legacy INI codec. Other clients borrow
//! only their own section for the lifetime of the attached mapping.
struct DLLSHAREDATA{
private:
	friend class CShareData;
	friend class CShareData_IO;
	friend class legacy::shareddata::SharedDataCapabilities;
	friend class legacy::shareddata::SharedDataSettingsWriter;
	friend class legacy::shareddata::SharedDataWindowEndpointWriter;
	friend consteval bool legacy::shareddata::abi::IsFrozenDllShareDataLayout() noexcept;

	// -- -- バージョン -- -- //
	/*!
		データ構造 Version	//	Oct. 27, 2000 genta
		データ構造の異なるバージョンの同時起動を防ぐため
		必ず先頭になくてはならない．
	*/
	unsigned int				m_vStructureVersion{};
	unsigned int				m_nSize{};

	// -- -- 非保存対象 -- -- //
	SShare_Version				m_sVersion{};	//※読込は行わないが、書込は行う
	SShare_WorkBuffer			m_sWorkBuffer;
	SShare_Flags				m_sFlags{};
	SShare_Nodes				m_sNodes{};
	SShare_Handles				m_sHandles{};

	SFilePath					m_szIniFile;							//!< EXE基準のiniファイルパス
	SFilePath					m_szPrivateIniFile;						//!< マルチユーザー用のiniファイルパス

	SCharWidthCache				m_sCharWidth{};							//!< 文字半角全角キャッシュ
	DWORD						m_dwCustColors[16]{};						//!< フォントDialogカスタムパレット

	// プラグイン
	short						m_PlugCmdIcon[MAX_PLUGIN*MAX_PLUG_CMD]{};	//!< プラグイン コマンド ICON 番号	// 2010/7/3 Uchi
	int							m_maxTBNum{};								//!< ツールバーボタン 最大値		// 2010/7/5 Uchi

	// -- -- 保存対象 -- -- //
	//設定
	CommonSetting				m_Common{};								// 共通設定
	int							m_nTypesCount{};	// タイプ別設定数
	STypeConfig					m_TypeBasis;							// タイプ別設定: 共通
	STypeConfigMini				m_TypeMini[MAX_TYPES]{};					// タイプ別設定(mini)
	PRINTSETTING				m_PrintSettingArr[MAX_PRINTSETTINGARR]{};	// 印刷ページ設定
	int							m_nLockCount{};	//!< ロックカウント
	
	//その他
	SShare_SearchKeywords		m_sSearchKeywords;
	SShare_TagJump				m_sTagJump{};
	SShare_History				m_sHistory{};

	//外部コマンド実行ダイアログのオプション
	int							m_nExecFlgOpt{};				/* 外部コマンド実行オプション */	//	2006.12.03 maru オプションの拡張のため
	//DIFF差分表示ダイアログのオプション
	int							m_nDiffFlgOpt{};				/* DIFF差分表示 */	//@@@ 2002.05.27 MIK
	//タグファイルの作成ダイアログのオプション
	WCHAR						m_szTagsCmdLine[_MAX_PATH]{};	/* TAGSコマンドラインオプション */	//@@@ 2003.05.12 MIK
	int							m_nTagsOpt{};					/* TAGSオプション(チェック) */	//@@@ 2003.05.12 MIK

	// -- -- テンポラリ -- -- //
	//指定行へジャンプダイアログのオプション
	bool						m_bLineNumIsCRLF_ForJump{};			/* 指定行へジャンプの「改行単位の行番号」か「折り返し単位の行番号」か */
public:
	[[nodiscard]] unsigned int StructureVersion() const noexcept { return m_vStructureVersion; }
	[[nodiscard]] unsigned int MappingSize() const noexcept { return m_nSize; }
	[[nodiscard]] bool HasLayout(unsigned int version) const noexcept
	{
		return StructureVersion() == version && MappingSize() == sizeof(*this);
	}
	[[nodiscard]] const SShare_Version& ProductVersion() const noexcept { return m_sVersion; }
	[[nodiscard]] const SFilePath& IniFile() const noexcept { return m_szIniFile; }
	[[nodiscard]] const SFilePath& PrivateIniFile() const noexcept { return m_szPrivateIniFile; }
	[[nodiscard]] const SCharWidthCache& CharacterWidths() const noexcept { return m_sCharWidth; }

	// Endpoints are published exclusively through SharedDataWindowEndpointWriter.
	[[nodiscard]] const SShare_Handles& Endpoints() const noexcept { return m_sHandles; }
	[[nodiscard]] const SShare_Flags& MacroState() const noexcept { return m_sFlags; }
	[[nodiscard]] SShare_Flags& MacroState() noexcept { return m_sFlags; }
	[[nodiscard]] const SShare_Nodes& WindowNodes() const noexcept { return m_sNodes; }
	[[nodiscard]] SShare_Nodes& WindowNodes() noexcept { return m_sNodes; }
	[[nodiscard]] const SShare_WorkBuffer& Exchange() const noexcept { return m_sWorkBuffer; }
	[[nodiscard]] SShare_WorkBuffer& Exchange() noexcept { return m_sWorkBuffer; }

	// The legacy settings UI stages a separate copy and publishes it at
	// Apply. Keep editing explicit at the remaining immediate-write sites.
	[[nodiscard]] const CommonSetting& CommonSettings() const noexcept { return m_Common; }
	[[nodiscard]] CommonSetting& EditCommonSettings() noexcept { return m_Common; }
	[[nodiscard]] int SettingsLockCount() const noexcept { return m_nLockCount; }
	[[nodiscard]] int TypeCount() const noexcept { return m_nTypesCount; }
	[[nodiscard]] const STypeConfig& BaseType() const noexcept { return m_TypeBasis; }
	[[nodiscard]] STypeConfig& BaseType() noexcept { return m_TypeBasis; }
	[[nodiscard]] const auto& TypeSummaries() const noexcept { return m_TypeMini; }
	[[nodiscard]] auto& TypeSummaries() noexcept { return m_TypeMini; }
	[[nodiscard]] const auto& PrintSettings() const noexcept { return m_PrintSettingArr; }
	[[nodiscard]] auto& PrintSettings() noexcept { return m_PrintSettingArr; }
	[[nodiscard]] const auto& CustomColors() const noexcept { return m_dwCustColors; }
	void SaveCustomColors(const DWORD (&colors)[16]) noexcept
	{
		std::copy_n(colors, std::size(m_dwCustColors), m_dwCustColors);
	}

	[[nodiscard]] const auto& PluginIcons() const noexcept { return m_PlugCmdIcon; }
	[[nodiscard]] int ToolbarSize() const noexcept { return m_maxTBNum; }
	void IncludeToolbar(int count) noexcept
	{
		if (count > m_maxTBNum) m_maxTBNum = count;
	}
	[[nodiscard]] bool AssignPluginIcon(int command, std::size_t slot) noexcept
	{
		if (command < 0 || static_cast<std::size_t>(command) >= std::size(m_PlugCmdIcon)
			|| slot > static_cast<std::size_t>((std::numeric_limits<short>::max)())) return false;
		m_PlugCmdIcon[command] = static_cast<short>(slot);
		return true;
	}

	[[nodiscard]] const SShare_SearchKeywords& SearchHistory() const noexcept { return m_sSearchKeywords; }
	[[nodiscard]] SShare_SearchKeywords& SearchHistory() noexcept { return m_sSearchKeywords; }
	[[nodiscard]] const SShare_TagJump& TagJumps() const noexcept { return m_sTagJump; }
	[[nodiscard]] SShare_TagJump& TagJumps() noexcept { return m_sTagJump; }
	[[nodiscard]] const SShare_History& History() const noexcept { return m_sHistory; }
	[[nodiscard]] SShare_History& History() noexcept { return m_sHistory; }
	[[nodiscard]] int ExecutionOptions() const noexcept { return m_nExecFlgOpt; }
	void SetExecutionOptions(int options) noexcept { m_nExecFlgOpt = options; }
	[[nodiscard]] int DiffOptions() const noexcept { return m_nDiffFlgOpt; }
	void SetDiffOptions(int options) noexcept { m_nDiffFlgOpt = options; }
	[[nodiscard]] bool JumpUsesLogicalLines() const noexcept { return m_bLineNumIsCRLF_ForJump; }
	void SetJumpUsesLogicalLines(bool logical) noexcept { m_bLineNumIsCRLF_ForJump = logical; }
	[[nodiscard]] int TagOptions() const noexcept { return m_nTagsOpt; }
	[[nodiscard]] const auto& TagCommandLine() const noexcept { return m_szTagsCmdLine; }
	[[nodiscard]] bool SetTagOptions(int options, const WCHAR (&command)[_MAX_PATH]) noexcept
	{
		const auto end = std::find(std::begin(command), std::end(command), L'\0');
		if (end == std::end(command)) return false;
		std::copy(std::begin(command), end + 1, m_szTagsCmdLine);
		m_nTagsOpt = options;
		return true;
	}
};

class CShareDataLockCounter{
	using Me = CShareDataLockCounter;

public:
	CShareDataLockCounter();
	CShareDataLockCounter(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CShareDataLockCounter(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;
	~CShareDataLockCounter();

	static int GetLockCounter();
	// メッセージ処理の中断・待機失敗なら空を返す。呼び出し側は設定を更新しない。
	[[nodiscard]] static std::unique_ptr<CShareDataLockCounter> Acquire(cxx::WindowMessage::Handle parent);
	[[nodiscard]] static bool WaitUntilUnlocked(cxx::WindowMessage::Handle parent);
};

DLLSHAREDATA* GetDllShareDataPtr() noexcept;

#endif /* SAKURA_DLLSHAREDATA_13672D62_A18D_4E76_B3E7_A8192BCDC6A1_H_ */
