/*!	@file
	@brief Entry Point

	@author Norio Nakatani
	@date	1998/03/13 作成
	@date	2001/06/26 genta ワード単位のGrepのためのコマンドライン処理追加
	@date	2002/01/08 aroka 処理の流れを整理、未使用コードを削除
	@date	2002/01/18 aroka 虫取り＆リリース
	@date	2009/01/07 ryoji WinMainにOleInitialize/OleUninitializeを追加
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2001, genta
	Copyright (C) 2002, aroka
	Copyright (C) 2007, kobake
	Copyright (C) 2009, ryoji
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include <Ole2.h>
#include <locale.h>
#include "_main/CCommandLine.h"
#include "CProcessFactory.h"
#include "CProcess.h"
#include "util/os.h"
#include "util/module.h"
#include "debug/CRunningTimer.h"
#include "debug/StartupTrace.h"
#include "util/CpuDispatch.h"
#include "version.h"
#include "util/std_macro.h"
#include "env/DLLSHAREDATA.h"
#include "apiwrap/DarkMode.h"
#include "platform/Windows11Platform.h"

/*!
	Windows Entry point

	コマンドラインオプションで -NOWIN を指定するかどうかでプロセスのタイプが変わる。
		+----------+---------------------------+---------------------------+
		|-NOWIN指定|どうなる？                 |作成するProcessインスタンス|
		+----------+---------------------------+---------------------------+
		|有        |コントロールプロセスとなる |CControlProcessクラス      |
		+----------+---------------------------+---------------------------+
		|無        |エディタプロセスとなる     |CNormalProcessクラス       |
		+----------+---------------------------+---------------------------+
*/
int WINAPI wWinMain(
	HINSTANCE	hInstance,		//!< handle to current instance
	[[maybe_unused]] HINSTANCE	hPrevInstance,	//!< handle to previous instance
	LPWSTR		lpCmdLine,		//!< pointer to command line
	[[maybe_unused]] int			nCmdShow		//!< show state of window
)
{
	CStartupTrace::Initialize();
	CStartupTrace::Mark(CStartupTrace::Event::ProcessEntry);
	const auto& cpuDispatch = CpuDispatch::Initialize();
	CStartupTrace::Mark(
		CStartupTrace::Event::IsaDispatch,
		static_cast<std::int64_t>(cpuDispatch.isa),
		cpuDispatch.initializationTicks);
	if (cpuDispatch.nativeCandidateLinked
		&& cpuDispatch.nativeInitializationStatus != SakuraStatus::Ok) {
		::MessageBoxW(nullptr,
			L"The native Rust library rejected the C++ CPU capability/policy snapshot.",
			L"Sakura Editor NEXT - Native initialization failure",
			MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
		return ERROR_BAD_ENVIRONMENT;
	}
#ifdef USE_LEAK_CHECK_WITH_CRTDBG
	// 2009.9.10 syat メモリリークチェックを追加
	::_CrtSetDbgFlag(_CRTDBG_LEAK_CHECK_DF | _CRTDBG_ALLOC_MEM_DF);
#endif
	const auto windowsBuild = platform::QueryWindowsBuild();
	if (!platform::SupportsWindows11Features(windowsBuild)) {
		const auto diagnostic = platform::FormatStartupPlatformDiagnostic(windowsBuild);
		::MessageBoxW(nullptr, diagnostic.text.data(), L"Sakura Editor NEXT - Unsupported Windows", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
		return ERROR_OLD_WIN_VERSION;
	}

	MY_RUNNINGTIMER(cRunningTimer, L"WinMain" );
	{
		// 2014.04.24 DLLの検索パスからカレントディレクトリを削除する
		::SetDllDirectory( L"" );
		::SetSearchPathMode( BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT );

		setlocale( LC_ALL, "Japanese" ); //2007.08.16 kobake 追加
	}
	// Both S_OK and S_FALSE take an OLE reference. Keep it until the
	// process, its windows and command-line state have been destroyed.
	struct OleSession final {
		const HRESULT result = ::OleInitialize(nullptr);
		~OleSession() { if (SUCCEEDED(result)) ::OleUninitialize(); }
	} ole;
	
	//開発情報
	DEBUG_TRACE(L"-- -- WinMain -- --\n");
	DEBUG_TRACE(L"sizeof(DLLSHAREDATA) = %d\n",sizeof(DLLSHAREDATA));

	DarkMode::initDarkMode();
	DarkMode::setDarkModeConfig();
	DarkMode::setDefaultColors(true);

	//コマンドラインクラスのインスタンスを確保する
	CCommandLine cCommandLine;

	//プロセスの生成とメッセージループ
	DWORD processExitCode = ERROR_SUCCESS;
	auto process = platform::foundation::CallbackBoundary::Invoke([&] {
		auto created = CProcessFactory::Create(hInstance, lpCmdLine);
		MY_TRACETIME(cRunningTimer, L"ProcessObject Created");
		return created;
	}, []() noexcept {
		// Preserve the existing launcher exit-code contract. A cancelled
		// profile dialog also returns no process, without this diagnostic.
		::OutputDebugStringW(L"Process creation raised an unexpected exception.\n");
		return std::unique_ptr<CProcess>{};
	});
	if (process) processExitCode = process->Run();
	return static_cast<int>(processExitCode);
}
