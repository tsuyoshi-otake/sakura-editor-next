/*!	@file
	@brief PPA Library Handler

	PPA.DLLを利用するためのインターフェース

	@author YAZAKI
	@date 2002年1月26日
*/
/*
	Copyright (C) 2001, YAZAKI, genta
	Copyright (C) 2002, YAZAKI, Moca
	Copyright (C) 2003, genta, Moca
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
/*
PPA(Poor-Pascal for Application)はDelphi/C++Builder用のPascalインタープリタコンポーネントです。
*/

#ifndef SAKURA_CPPA_FB41BBAE_DFBC_449D_9342_5D9424CFE086_H_
#define SAKURA_CPPA_FB41BBAE_DFBC_449D_9342_5D9424CFE086_H_
#pragma once

#include <ObjIdl.h>  // VARIANT等
#include <stdio.h>

#include "env/CSakuraEnvironment.h"	//env::ShareDataClient
#include "macro/CSMacroMgr.h"
#include "extmodule/CDllHandler.h"
#include "mem/CNativeA.h"

#define PPADLL_VER 123

class CEditView;

/*
PPA(Poor-Pascal for Application)はDelphi/C++Builder用の
Pascalインタープリタコンポーネントです。
アプリケーションにマクロ機能を搭載する事を目的に作成されています。
*/

/*!
	@brief PPA.DLL をサポートするクラス

	DLLの動的ロードを行うため、DllHandlerを継承している。

	@date 2002.2.17 YAZAKI CShareDataのインスタンスは、CProcessにひとつあるのみ。
*/
class CPPA : public CDllImp {
public:
	CPPA();
	~CPPA() override;

	const char* GetVersion(){		//!< DLLのバージョン情報を取得。m_szMsgを壊す
		if ( IsAvailable() ){
			auto_sprintf(m_szMsg, "PPA.DLL Version %d.%d", m_fnGetVersion() / 100, m_fnGetVersion() % 100);
			return m_szMsg;
		}
		return "";
	}

	//! PPAメッセージを取得する
	const char* GetLastMessage(void) const { return m_szMsg; }

	static std::string GetDeclarations(const MacroFuncInfo& cMacroFuncInfo);

	//	Jul. 5, 2001 genta インターフェース変更に伴う引数追加
	LPCWSTR GetDllNameImp(int nIndex) override;

protected:
	bool InitDllImp() override;

private:
	//	DLL Interfaceの受け皿
	typedef void (WINAPI *PPA_Execute)();
	typedef void (WINAPI *PPA_SetSource) (const char* ss);
	typedef void (WINAPI *PPA_SetDeclare)(const char* ss);
	typedef void (WINAPI *PPA_SetDefProc)(const char* ss);
	typedef void (WINAPI *PPA_SetDefine) (const char* ss);
	typedef void (WINAPI *PPA_AddIntVar) (const char*, int, int);
	typedef void (WINAPI *PPA_AddStrVar) (const char*, const char*, int);
	typedef void (WINAPI *PPA_SetIntFunc)(void* p);
	typedef void (WINAPI *PPA_SetStrFunc)(void* p);
	typedef void (WINAPI *PPA_SetProc)   (void* p);
	typedef void (WINAPI *PPA_SetErrProc)(void* p);
	typedef void (WINAPI *PPA_Abort)     ();
	typedef int  (WINAPI *PPA_GetVersion)();
	typedef void (WINAPI *PPA_DeleteVar) (const char*);
	typedef int  (WINAPI *PPA_GetArgInt) (int);
	typedef char*(WINAPI *PPA_GetArgStr) (int);
	typedef char*(WINAPI *PPA_GetArgBStr)(int);
	typedef void (WINAPI *PPA_SetStrObj) (void* proc);
	typedef void (WINAPI *PPA_SetIntObj) (void* proc);
	typedef void (WINAPI *PPA_AddIntObj) (const char*, int, BOOL, int);
	typedef void (WINAPI *PPA_AddStrObj) (const char*, const char*, BOOL, int);
	typedef int  (WINAPI *PPA_GetIntVar) (const char* ss);
	typedef char*(WINAPI *PPA_GetStrVar) (const char* ss);
	typedef char*(WINAPI *PPA_GetBStrVar)(const char* ss);
	typedef BOOL (WINAPI *PPA_SetIntVar) (const char*, int);
	typedef BOOL (WINAPI *PPA_SetStrVar) (const char*, const char*);

	// 以下は PPA.DLL Version 1.20 で追加された関数 --
	#if PPADLL_VER >= 120
	typedef void   (WINAPI *PPA_AddRealVar)(const char*, double, BOOL);
	typedef void   (WINAPI *PPA_SetRealObj)(void* p);
	typedef void   (WINAPI *PPA_AddRealObj)(const char*, double, BOOL, LONG);
	typedef double (WINAPI *PPA_GetRealVar)(const char*);
	typedef BOOL   (WINAPI *PPA_SetRealVar)(const char*, double);
	typedef void   (WINAPI *PPA_SetRealFunc)(void* p);
	typedef DWORD  (WINAPI *PPA_GetArgReal)(int);
	#endif // PPADLL_VER >= 120

	// 以下は PPA.DLL Version 1.23 で追加された関数 --
	#if PPADLL_VER >= 123
	typedef BYTE (WINAPI *PPA_IsRunning)();
	typedef void (WINAPI *PPA_SetFinishProc)(void* p);	//	2003.06.01 Moca
	#endif // PPADLL_VER >= 123

	PPA_Execute    m_fnExecute = nullptr;
	PPA_SetSource  m_fnSetSource = nullptr;
	PPA_SetDeclare m_fnSetDeclare = nullptr;	// DLL の必須エクスポート。宣言の登録には SetDefProc を使う。
	PPA_SetDefProc m_fnSetDefProc = nullptr;
	PPA_SetDefine  m_fnSetDefine = nullptr;
	PPA_AddIntVar  m_fnAddIntVar = nullptr;
	PPA_AddStrVar  m_fnAddStrVar = nullptr;
	PPA_SetIntFunc m_fnSetIntFunc = nullptr;
	PPA_SetStrFunc m_fnSetStrFunc = nullptr;
	PPA_SetProc    m_fnSetProc = nullptr;
	PPA_SetErrProc m_fnSetErrProc = nullptr;
	PPA_Abort      m_fnAbort = nullptr;
	PPA_GetVersion m_fnGetVersion = nullptr;
	PPA_DeleteVar  m_fnDeleteVar = nullptr;
	PPA_GetArgInt  m_fnGetArgInt = nullptr;
	PPA_GetArgStr  m_fnGetArgStr = nullptr;
	PPA_GetArgBStr m_fnGetArgBStr = nullptr;
	PPA_SetStrObj  m_fnSetStrObj = nullptr;
	PPA_SetIntObj  m_fnSetIntObj = nullptr;
	PPA_AddIntObj  m_fnAddIntObj = nullptr;
	PPA_AddStrObj  m_fnAddStrObj = nullptr;
	PPA_GetIntVar  m_fnGetIntVar = nullptr;
	PPA_GetStrVar  m_fnGetStrVar = nullptr;
	PPA_GetBStrVar m_fnGetBStrVar = nullptr;
	PPA_SetIntVar  m_fnSetIntVar = nullptr;
	PPA_SetStrVar  m_fnSetStrVar = nullptr;

#if PPADLL_VER >= 120
	PPA_AddRealVar  m_fnAddRealVar = nullptr;
	PPA_SetRealObj  m_fnSetRealObj = nullptr;
	PPA_AddRealObj  m_fnAddRealObj = nullptr;
	PPA_GetRealVar  m_fnGetRealVar = nullptr;
	PPA_SetRealVar  m_fnSetRealVar = nullptr;
	PPA_SetRealFunc m_fnSetRealFunc = nullptr;
	PPA_GetArgReal  m_fnGetArgReal = nullptr;
#endif

#if PPADLL_VER >= 123
	PPA_IsRunning m_fnIsRunning = nullptr;
	PPA_SetFinishProc m_fnSetFinishProc = nullptr;	//	2003.06.01 Moca
#endif

public:
	bool	Execute(CEditView* pcEditView, int flags) const;

	void SetSource(const char* ss) const { m_fnSetSource(ss); }
	void SetDefProc(const char* ss) const { m_fnSetDefProc(ss); }
	void SetDefine(const char* ss) const { m_fnSetDefine(ss); }

#if 0
	void AddIntVar(const char* lpszDef, int nVal, int nCnst)
		{ m_fnAddIntVar(lpszDef, nVal, nCnst); }
	void AddStrVar(const char* lpszDef, const char* lpszVal, int nCnst)
		{ m_fnAddStrVar(lpszDef, lpszVal, nCnst); }
#endif


#if 0
	void Abort()
		{ m_fnAbort(); }
//	int  GetVersion()
//		{ return m_fnGetVersion(); }
	void DeleteVar(const char* ss)
		{ m_fnDeleteVar(ss); }
	int  GetArgInt(int index)
		{ return m_fnGetArgInt(index); }
	char* GetArgStr(int index)
		{ return m_fnGetArgStr(index); }
	char* GetArgBStr(int index)
		{ return m_fnGetArgBStr(index); }
#endif


#if 0
	void SetIntObj(void* proc)
		{ m_fnSetIntObj(proc); }
	void AddIntObj(const char* ss, int def, BOOL read, int index)
		{ m_fnAddIntObj(ss, def, read, index); }
#endif

	void AddStrObj(const char* ss, const char* def, BOOL read, int index) const { m_fnAddStrObj(ss, def, read, index); }

#if 0
	int  GetIntVar(const char* ss)
		{ return m_fnGetIntVar(ss); }
	char* GetStrVar(const char* ss)
		{ return m_fnGetStrVar(ss); }
	char* GetBStrVar(const char* ss)
		{ return m_fnGetBStrVar(ss); }
	BOOL SetIntVar(const char* ss, int val)
		{ return m_fnSetIntVar(ss, val); }
	BOOL SetStrVar(const char* ss, const char* val)
		{ return m_fnSetStrVar(ss, val); }

#if PPADLL_VER >= 120
	void AddRealVar(const char* ss, double val, BOOL cnst)
		{ m_fnAddRealVar(ss, val, cnst); }
	void SetRealObj(void* proc)
		{ m_fnSetRealObj(proc); }
	void AddRealObj(const char* ss, double val, BOOL read, LONG index)
		{ m_fnAddRealObj(ss, val, read, index); }
	double GetRealVar(const char* ss)
		{ return m_fnGetRealVar(ss); }
	BOOL SetRealVar(const char* ss, double val)
		{ return m_fnSetRealVar(ss, val); }
	void SetRealFunc(void* proc)
		{ m_fnSetRealFunc(proc); }
	DWORD GetArgReal(int index)
		{ return m_fnGetArgReal(index); }
#endif
#endif

#if PPADLL_VER >= 123
#if 0
	BOOL IsRunning()
		{ return (BOOL)m_fnIsRunning(); }
#endif

#endif

private:
	// コールバックプロシージャ群
	static void __stdcall stdStrObj(const char* ObjName, int Index, BYTE GS_Mode, int* Err_CD, char** Value);	//	2003.06.01 Moca

	static void __stdcall stdProc( const char* FuncName, const int Index, const char** Arguments, const int ArgSize, int* Err_CD);
	static void __stdcall stdIntFunc( const char* FuncName, const int Index,
		const char* Argument[], const int ArgSize, int* Err_CD, int* ResultValue); // 2002.02.24 Moca
	static void __stdcall stdStrFunc( const char* FuncName, const int Index, const char* Argument[], const int ArgSize, int* Err_CD, char** ResultValue);

	static void __stdcall stdError( int Err_CD, const char* Err_Mes );	//	2003.06.01 Moca
	static void __stdcall stdFinishProc();	//	2003.06.01 Moca

	//	メンバ変数
	char		m_szMsg[80]{};		//!< CPPAからのメッセージを保持する

public:
	//	2007.07.26 genta : PPAのネストを許容するために，別データ構造とする．
	
	struct PpaExecInfo final : public env::ShareDataClient {
		explicit PpaExecInfo(CEditView& view, int flags = 0) : m_view(view), m_commandflags(flags) {}
		bool HasError() const noexcept { return m_bError; }

	private:
		friend class CPPA;
		CEditView& m_view;
		CNativeA		m_cMemRet{ "" };			//!< コールバックからDLLに渡す文字列を保持
		bool			m_bError = false;		//!< エラーが2回表示されるのを防ぐ	2003.06.01 Moca
		CNativeA		m_cMemDebug{ "" };		//!< デバッグ用変数UserErrorMes 2003.06.01 Moca
		/** オプションフラグ
		
			CEditView::HandleCommand()にコマンドと一緒に渡すことで
			コマンドの素性を教える．
		*/
		const int m_commandflags;
	};

private:
	//	2007.07.26 genta : 現在実行中のインスタンス
	static PpaExecInfo* m_CurInstance;
	static bool CallHandleFunction(PpaExecInfo& info, EFunctionCode command,
		std::span<LPCSTR> arguments, VARIANT& result);

	// DLL のコールバック境界で実行元と引数の長さを検査する。
	template<class Callback, class... Outputs>
	static void DispatchCallback(int index, LPCSTR* args, int count, int* error, Callback callback, Outputs... outputs)
	{
		if (!error) return;
		if (!m_CurInstance || count < 0 || (count > 0 && !args)) {
			*error = index + 1;
			return;
		}
		*error = callback(*m_CurInstance, static_cast<EFunctionCode>(index),
			std::span<LPCSTR>(args, static_cast<size_t>(count)), outputs...);
	}

	class ActiveExecution final {
	public:
		explicit ActiveExecution(PpaExecInfo& info)
			: previous(m_CurInstance), wasRunning(m_bIsRunning)
		{
			m_CurInstance = &info;
			m_bIsRunning = true;
		}
		ActiveExecution(const ActiveExecution&) = delete;
		ActiveExecution& operator=(const ActiveExecution&) = delete;
		~ActiveExecution() {
			m_CurInstance = previous;
			m_bIsRunning = wasRunning;
		}
	private:
		PpaExecInfo* const previous;
		const bool wasRunning;
	};
	//PPAの多重起動禁止 2008.10.22 syat
	static bool				m_bIsRunning;	//!< PPAが同時実行されるのを防ぐ

/*	関数名はCMacroが持つ。
	static struct MacroFuncInfo	S_Table[];
	static int					m_nFuncNum;	//	SAKURAエディタ用関数の数
*/

public:
	static void CallErrorProc(PpaExecInfo& info, int Err_CD, _In_opt_z_ LPCSTR Err_Mes);
	static int	CallIntFunc(PpaExecInfo& info, EFunctionCode eFuncCd, std::span<LPCSTR> arguments, int* ResultValue);
	static int	CallProc(PpaExecInfo& info, EFunctionCode eFuncCd, std::span<LPCSTR> arguments);
	static int	CallStrFunc(PpaExecInfo& info, EFunctionCode eFuncCd, std::span<LPCSTR> arguments, LPSTR* ResultValue);
	static int	CallStrObj(PpaExecInfo& info, int index, bool isSetMode, LPSTR* ResultValue);
};

#endif /* SAKURA_CPPA_FB41BBAE_DFBC_449D_9342_5D9424CFE086_H_ */
