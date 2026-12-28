/*!	@file
	@brief プロセス生成クラス

	@author aroka
	@date 2002/01/03 Create
*/
/*
	Copyright (C) 1998-2001, Norio Nakatani
	Copyright (C) 2000-2001, genta
	Copyright (C) 2001, masami shoji
	Copyright (C) 2002, aroka WinMainより分離
	Copyright (C) 2006, ryoji
	Copyright (C) 2018-2026, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.
*/

#include "StdAfx.h"
#include "platform/process/ChildProcessLaunch.h"
#include "CProcessFactory.h"
#include "CControlProcess.h"
#include "CNormalProcess.h"
#include "CCommandLine.h"
#include "CControlTray.h"
#include "dlg/CDlgProfileMgr.h"
#include "debug/CRunningTimer.h"
#include "debug/StartupTrace.h"
#include "util/os.h"
#include <tchar.h>
#include "CSelectLang.h"
#include "config/system_constants.h"
#include "platform/VirtualStoreMigration.h"

class CProcess;

/*!
	@brief プロセスクラスを生成する
	
	コマンドライン、コントロールプロセスの有無を判定し、
	適当なプロセスクラスを生成する。
	
	@param[in] hInstance インスタンスハンドル
	@param[in] lpCmdLine コマンドライン文字列
	
	@author aroka
	@date 2002/01/08
	@date 2006/04/10 ryoji
*/
std::unique_ptr<CProcess> CProcessFactory::Create( HINSTANCE hInstance, LPCWSTR lpCmdLine )
{
	CStartupTrace::Mark(CStartupTrace::Event::FactoryBegin);
	// 言語環境を初期化する
	CSelectLang::InitializeLanguageEnvironment();

	if( !ProfileSelect( hInstance, lpCmdLine ) ){
		CStartupTrace::Mark(CStartupTrace::Event::FactoryEnd);
		return nullptr;
	}
	// ProfileSelect either resolves the requested/default profile or returns false
	// after the profile dialog is cancelled.  Run the best-effort migration only
	// once that final profile is available, before a process can initialize settings.
	MigrateVirtualStoreIniForSelectedProfile();

	std::unique_ptr<CProcess> process;

	// プロセスクラスを生成する
	//
	// Note: 以下の処理において使用される IsExistControlProcess() は、コントロールプロセスが
	// 存在しない場合だけでなく、コントロールプロセスが起動して ::CreateMutex() を実行するまで
	// の間も false（コントロールプロセス無し）を返す。
	// 従って、複数のノーマルプロセスが同時に起動した場合などは複数のコントロールプロセスが
	// 起動されることもある。
	// しかし、そのような場合でもミューテックスを最初に確保したコントロールプロセスが唯一生き残る。
	//
	if( IsStartingControlProcess() ){
		CStartupTrace::SetRole(CStartupTrace::Role::Control);
			process = std::make_unique<CControlProcess>( hInstance, lpCmdLine );
	}
	else{
		CStartupTrace::SetRole(CStartupTrace::Role::Editor);
			process = std::make_unique<CNormalProcess>( hInstance, lpCmdLine );
	}
	CStartupTrace::Mark(CStartupTrace::Event::FactoryEnd, process ? 1 : 0);
	return process;
}

bool CProcessFactory::ProfileSelect(HINSTANCE hInstance, LPCWSTR lpCmdLine)
{
	//	May 30, 2000 genta
	//	実行ファイル名をもとに漢字コードを固定する．
	if (!CCommandLine::getInstance()->IsParsed()) {
		WCHAR szExeFileName[MAX_PATH];
		const int cchExeFileName = ::GetModuleFileName(nullptr, szExeFileName, int(std::size(szExeFileName)));
		CCommandLine::getInstance()->ParseKanjiCodeFromFileName(szExeFileName, cchExeFileName);
		CCommandLine::getInstance()->ParseCommandLine(lpCmdLine);
	}

	const auto* const command = CCommandLine::getInstance();
	if (command->IsProjectWindow() && !command->CanReceiveProject()) return false;

	// コマンドラインオプションから起動プロファイルを判定する
	bool profileSelected = CDlgProfileMgr::TrySelectProfile( CCommandLine::getInstance() );
	if( !profileSelected ){
		if (command->IsProjectWindow()) return false;
		CDlgProfileMgr dlgProf;
		if( dlgProf.DoModal(hInstance, nullptr) ){
			CCommandLine::getInstance()->SetProfileName( dlgProf.SelectedName() );
		}else{
			return false; // プロファイルマネージャで「閉じる」を選んだ。プロセス終了
		}
	}
	return true;
}

void CProcessFactory::MigrateVirtualStoreIniForSelectedProfile()
{
	WCHAR executablePath[MAX_PATH]{};
	const int executablePathLength = ::GetModuleFileName(
		nullptr, executablePath, int(std::size(executablePath)));
	if (executablePathLength <= 0 || executablePathLength >= int(std::size(executablePath))) {
		return;
	}

	(void)platform::MigrateVirtualStoreIniForCurrentUser(
		std::wstring(executablePath, executablePathLength),
		CCommandLine::getInstance()->GetProfileName());
}

/*!
	@brief コマンドラインに -NOWIN があるかを判定する。
	
	@author aroka
	@date 2002/01/03 作成 2002/01/18 変更
*/
bool CProcessFactory::IsStartingControlProcess()
{
	return CCommandLine::getInstance()->IsNoWindow();
}

/*!
	コントロールプロセスの有無を調べる。
	
	@author aroka
	@date 2002/01/03
	@date 2006/04/10 ryoji
*/
/* static */ bool CProcessFactory::IsExistControlProcess()
{
	const auto pszProfileName = GetProfileName();
	std::wstring strMutexSakuraCp = GSTR_MUTEX_SAKURA_CP;
	strMutexSakuraCp += pszProfileName;
 	HANDLE hMutexCP;
	hMutexCP = ::OpenMutex( MUTEX_ALL_ACCESS, FALSE, strMutexSakuraCp.c_str() );	// 2006.04.10 ryoji ::CreateMutex() を ::OpenMutex()に変更
	if( nullptr != hMutexCP ){
		::CloseHandle( hMutexCP );
		return true;	// コントロールプロセスが見つかった
	}

	return false;	// コントロールプロセスは存在していないか、まだ CreateMutex() してない
}

/* static */ EControlProcessStartupWaitOutcome CProcessFactory::ClassifyStartupWaitResult(
	DWORD waitResult) noexcept
{
	if (waitResult == WAIT_OBJECT_0) return EControlProcessStartupWaitOutcome::Ready;
	if (waitResult == WAIT_OBJECT_0 + 1) return EControlProcessStartupWaitOutcome::ChildExited;
	if (waitResult == WAIT_TIMEOUT) return EControlProcessStartupWaitOutcome::TimedOut;
	return EControlProcessStartupWaitOutcome::WaitFailed;
}

/* static */ std::optional<DWORD> CProcessFactory::ControlStartRetryDelayMs(
	DWORD exitCode, unsigned int completedAttempts, unsigned int jitter) noexcept
{
	if (exitCode != static_cast<DWORD>(EControlProcessStartupExitCode::ControlSharedDataStillInUse)) {
		return std::nullopt;
	}
	if (completedAttempts == 0 || completedAttempts >= kMaximumControlStartAttempts) {
		return std::nullopt;
	}
	constexpr DWORD kFirstDelayMs = 250;
	const DWORD base = kFirstDelayMs << (completedAttempts - 1);
	return base + jitter % (base / 2 + 1);
}

/*!
	@brief コントロールプロセスを起動する
	
	自分自身に -NOWIN オプションを付けて起動する．
	共有メモリをチェックしてはいけないので，残念ながらCControlTray::OpenNewEditorは使えない．
	
	@author genta
	@date Aug. 28, 2001
	@date 2008.05.05 novice GetModuleHandle(NULL)→NULLに変更
*/
/* static */ bool CProcessFactory::StartControlProcess()
{
	MY_RUNNINGTIMER(cRunningTimer,L"StartControlProcess" );

	using HandleHolder = cxx::ResourceHolder<&::CloseHandle>;

	const auto pszProfileName = GetProfileName();

	// 初期化完了イベントの名前を組み立てる
	SFilePath initEventName{ GSTR_EVENT_SAKURA_CP_INITIALIZED };
	initEventName.append(pszProfileName);

	// 初期化完了イベントを作成する
	HandleHolder hEvent{ ::CreateEventW(nullptr, TRUE, FALSE, initEventName) };
	if (!hEvent || ERROR_ALREADY_EXISTS == ::GetLastError()) {
		// L"エディタまたはシステムがビジー状態です。\nしばらく待って開きなおしてください。
		TopErrorMessage(nullptr, LS(STR_ERR_DLGPROCFACT5));
		return false;
	}

	//	プロセスの起動
	STARTUPINFOW s{};

	s.cb          = sizeof( s );
	s.lpReserved  = nullptr;
	s.lpDesktop   = nullptr;
	s.lpTitle     = const_cast<WCHAR*>(L"sakura control process"); //2007.09.21 kobake デバッグしやすいように、名前を付ける
	s.dwFlags     = STARTF_USESHOWWINDOW;
	s.wShowWindow = SW_SHOWDEFAULT;
	s.cbReserved2 = 0;
	s.lpReserved2 = nullptr;

	WCHAR szCmdLineBuf[1024];	//	コマンドライン
	WCHAR szEXE[MAX_PATH + 1];	//	アプリケーションパス名

	::GetModuleFileName( nullptr, szEXE, int(std::size(szEXE)));
	if( CCommandLine::getInstance()->IsSetProfile() ){
		::auto_sprintf_s( szCmdLineBuf, std::size(szCmdLineBuf), L"\"%s\" -NOWIN -PROF=\"%ls\"",
			szEXE, GetProfileName() );
	}else{
		::auto_sprintf_s( szCmdLineBuf, std::size(szCmdLineBuf), L"\"%s\" -NOWIN", szEXE ); // ""付加
	}

	// A control process that finds the previous session's shared memory still
	// mapped exits with ControlSharedDataStillInUse; that holder is going away,
	// so start again after a short, growing, jittered wait (#423).
	const auto jitterSeed = static_cast<unsigned int>(::GetTickCount64() ^ ::GetCurrentProcessId());
	for (unsigned int attempt = 1;; ++attempt) {
		//常駐プロセス起動
		HandleHolder hProcess{ nullptr };
		DWORD pid{};
		// CreateProcessW may modify its command buffer, including on a retry.
		WCHAR command[std::size(szCmdLineBuf)];
		wcscpy_s(command, szCmdLineBuf);
		CStartupTrace::Mark(CStartupTrace::Event::ControlSpawnBegin);
		const auto error = platform::process::ChildProcessLaunch::Control(hProcess, pid, szEXE, command, s);
		CStartupTrace::Mark(CStartupTrace::Event::ControlSpawnEnd, pid);
		if (error != ERROR_SUCCESS) {
			WCHAR message[1024]{};
			if (!::FormatMessageW(FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_FROM_SYSTEM,
				nullptr, error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), message,
				static_cast<DWORD>(std::size(message)), nullptr)) {
				swprintf_s(message, L"Win32 error %lu", error);
			}
			ErrorMessage( nullptr, L"\'%s\'\nプロセスの起動に失敗しました。\n%s", szEXE, message );
			return false;
		}

		// 初期化完了を待つ
		std::array handles{ hEvent.get(), hProcess.get()};
		CStartupTrace::Mark(CStartupTrace::Event::ControlWaitBegin);
		const auto waitResult = ::WaitForMultipleObjects(DWORD(std::size(handles)), std::data(handles), FALSE, 15000);
		CStartupTrace::Mark(CStartupTrace::Event::ControlWaitEnd);
		CStartupTrace::Mark(CStartupTrace::Event::ControlWaitResult, waitResult);
		switch (ClassifyStartupWaitResult(waitResult)) {
		case EControlProcessStartupWaitOutcome::Ready:
			return true;
		case EControlProcessStartupWaitOutcome::ChildExited:
		{
			DWORD exitCode = ERROR_PROCESS_ABORTED;
			if (!::GetExitCodeProcess(hProcess.get(), &exitCode) || exitCode == STILL_ACTIVE) {
				exitCode = ERROR_PROCESS_ABORTED;
			}
			if (const auto delay = ControlStartRetryDelayMs(exitCode, attempt, jitterSeed * attempt)) {
				::Sleep(*delay);
				continue;
			}
			TopErrorMessage(nullptr, L"%ls", CControlProcess::StartupFailureMessage(exitCode).data());
			return false;
		}
		case EControlProcessStartupWaitOutcome::TimedOut:
			// L"エディタまたはシステムがビジー状態です。\nしばらく待って開きなおしてください。
			TopErrorMessage(nullptr, LS(STR_ERR_DLGPROCFACT5));
			return false;
		case EControlProcessStartupWaitOutcome::WaitFailed:
		default:
			TopErrorMessage(nullptr,
				L"コントロールプロセスの初期化結果を待機できませんでした。\n"
				L"Sakura Editor NEXT をすべて終了してから、もう一度起動してください。");
			return false;
		}
	}
}
