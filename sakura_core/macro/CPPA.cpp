/*!	@file
	@brief PPA Library Handler

	PPA.DLLを利用するためのインターフェース

	@author YAZAKI
	@date 2002年1月26日
*/
/*
	Copyright (C) 2001, YAZAKI
	Copyright (C) 2002, YAZAKI, aroka, genta, Moca
	Copyright (C) 2003, Moca, genta
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "CPPA.h"
#include <bit>
#include <cstring>
#include "view/CEditView.h"
#include "func/Funccode.h"
#include "CMacro.h"
#include "macro/CSMacroMgr.h"// 2002/2/10 aroka
#include "env/CShareData.h"
#include "env/DLLSHAREDATA.h"
#include "_os/OleTypes.h"
#include "util/tchar_convert.h"

// 2003.06.01 Moca
#define omGet (0)
#define omSet (1)

//	2007.07.26 genta
CPPA::PpaExecInfo* CPPA::m_CurInstance = nullptr;
bool			CPPA::m_bIsRunning = false;

CPPA::CPPA()
{
}

CPPA::~CPPA()
{
}

/*!
 * @brief PPA.DLLを実行する
 *
 * @date 2007/07/22 genta flags追加
 */
bool CPPA::Execute(CEditView* pcEditView, int flags) const
{
	if (!pcEditView || !m_fnExecute) return false;
	//PPAの多重起動禁止 2008.10.22 syat
	if ( CPPA::m_bIsRunning ) {
		MYMESSAGEBOX( pcEditView->GetHwnd(), MB_OK, LS(STR_ERR_DLGPPA7), LS(STR_ERR_DLGPPA1) );
		m_fnAbort();
		CPPA::m_bIsRunning = false;
		return false;
	}
	PpaExecInfo info(*pcEditView, flags | FA_FROMMACRO);
	const ActiveExecution execution(info);
	m_fnExecute();
	return !info.HasError();
}

LPCWSTR CPPA::GetDllNameImp([[maybe_unused]] int nIndex)
{
	return L"PPA.DLL";
}

/*!
	DLLの初期化

	関数のアドレスを取得してメンバに保管する．

	@retval true 成功
	@retval false アドレス取得に失敗
*/
bool CPPA::InitDllImp()
{
	/* PPA.DLLが持っている関数を準備 */

	//	Apr. 15, 2002 genta constを付けた
	//	アドレスの入れ場所はオブジェクトに依存するので
	//	static配列にはできない。
	const ImportTable table[] = 
	{
		{ &m_fnExecute,		"Execute" },
		{ &m_fnSetDeclare,	"SetDeclare" },
		{ &m_fnSetSource,	"SetSource" },
		{ &m_fnSetDefProc,	"SetDefProc" },
		{ &m_fnSetDefine,	"SetDefine" },
		{ &m_fnSetIntFunc,	"SetIntFunc" },
		{ &m_fnSetStrFunc,	"SetStrFunc" },
		{ &m_fnSetProc,		"SetProc" },
		{ &m_fnSetErrProc,	"SetErrProc" },
		{ &m_fnAbort,		"ppaAbort" },
		{ &m_fnGetVersion,	"GetVersion" },
		{ &m_fnDeleteVar,	"DeleteVar" },
		{ &m_fnGetArgInt,	"GetArgInt" },
		{ &m_fnGetArgStr,	"GetArgStr" },
		{ &m_fnGetArgBStr,	"GetArgBStr" },
		{ &m_fnGetIntVar,	"GetIntVar" },
		{ &m_fnGetStrVar,	"GetStrVar" },
		{ &m_fnGetBStrVar,	"GetBStrVar" },
		{ &m_fnSetIntVar,	"SetIntVar" },
		{ &m_fnSetStrVar,	"SetStrVar" },
		{ &m_fnAddIntObj,	"AddIntObj" },
		{ &m_fnAddStrObj,	"AddStrObj" },
		{ &m_fnAddIntVar,	"AddIntVar" },
		{ &m_fnAddStrVar,	"AddStrVar" },
		{ &m_fnSetIntObj,	"SetIntObj" },
		{ &m_fnSetStrObj,	"SetStrObj" },

#if PPADLL_VER >= 120
		{ &m_fnAddRealVar,	"AddRealVar" },
		{ &m_fnSetRealObj,	"SetRealObj" },
		{ &m_fnAddRealObj,	"AddRealObj" },
		{ &m_fnGetRealVar,	"GetRealVar" },
		{ &m_fnSetRealVar,	"SetRealVar" },
		{ &m_fnSetRealFunc,	"SetRealFunc" },
		{ &m_fnGetArgReal,	"GetArgReal" },
#endif

#if PPADLL_VER >= 123
		{ &m_fnIsRunning, "IsRunning" },
		{ &m_fnSetFinishProc, "SetFinishProc"}, // 2003.06.23 Moca
#endif

		{ nullptr, nullptr }
	};

	//	Apr. 15, 2002 genta
	//	CDllImpの共通関数化した
	if( ! RegisterEntries(table) )
		return false;

	// PPA.DLL の登録関数はコールバックのアドレスを void* で受け取る。
	m_fnSetIntFunc(std::bit_cast<void*>(&stdIntFunc));
	m_fnSetStrFunc(std::bit_cast<void*>(&stdStrFunc));
	m_fnSetProc(std::bit_cast<void*>(&stdProc));

	// 2003.06.01 Moca エラーメッセージを追加
	m_fnSetErrProc(std::bit_cast<void*>(&stdError));
	m_fnSetStrObj(std::bit_cast<void*>(&stdStrObj));	// UserErrorMes用
#if PPADLL_VER >= 123
	m_fnSetFinishProc(std::bit_cast<void*>(&stdFinishProc));
#endif

	SetDefine( "sakura-editor" );	// 2003.06.01 Moca SAKURAエディタ用独自関数を準備
	AddStrObj( "UserErrorMes", "", FALSE, 2 ); // 2003.06.01 デバッグ用文字列変数を用意

	// コマンドに置き換えられない関数 ＝ PPA無しでは使えない。。。
	for (const auto& funcInfo : CSMacroMgr::GetFuncInfo()) {
		//	関数登録用文字列を作成する
		const auto buf = GetDeclarations(funcInfo);
		SetDefProc( buf.c_str() );
	}

	// コマンドに置き換えられる関数 ＝ PPA無しでも使える。
	for (const auto& funcInfo : CSMacroMgr::GetCommandInfo()) {
		//	関数登録用文字列を作成する
		const auto buf = GetDeclarations(funcInfo);
		SetDefProc( buf.c_str() );
	}
	return true; 
}

/*! PPAに関数を登録するための文字列を作成する

	@param cMacroFuncInfo [in]	マクロデータ
	@param szBuffer [out]		生成した文字列を入れるバッファへのポインタ

	@note バッファサイズは 9 + 3 + メソッド名の長さ + 13 * 4 + 9 + 5 は最低必要

	@date 2003.06.01 Moca
				スタティックメンバに変更
				cMacroFuncInfo.m_pszDataを書き換えないように変更

	@date 2003.06.16 genta 無駄なnew/deleteを避けるためバッファを外から与えるように
*/
std::string CPPA::GetDeclarations(const MacroFuncInfo& cMacroFuncInfo)
{
	//	procedure/function用バッファ
	std::string declType = "function";

	//	戻り値型用バッファ
	std::string retType;

	switch (cMacroFuncInfo.m_varResult) {
	case VT_EMPTY: declType = "procedure"; break;
	case VT_BSTR:  retType = ": string"; break;
	case VT_I4:    retType = ": Integer"; break;
	default: break;
	}

	//	引数用バッファ
	std::vector<std::string> args{};
	args.reserve(8);

	for (int i = 0; i < 8; ++i) {
		const VARTYPE vt = cMacroFuncInfo.DeclaredArgumentType(i);
		if ( vt == VT_EMPTY ){
			break;
		}

		std::string_view type_name = "";
		char type_char = 0;
		switch (vt) {
		case VT_BSTR:	type_char = 's'; type_name = "string";  break;
		case VT_I4:		type_char = 'i'; type_name = "Integer"; break;
		default:		type_char = 'u'; type_name = "Unknown"; break;
		}
		args.emplace_back(std::format("{:c}{:d}: {:s}", type_char, i, type_name));
	}

	if (!args.empty()) {
		auto szArgument(args.front());
		if (1 < args.size()) {
			szArgument = std::accumulate(args.cbegin() + 1, args.cend(), szArgument, [](const std::string& a, std::string_view b) { return std::format("{}; {}", a, b); });
		}

		return std::format("{} S_{}({}){}; index {};",
			declType,
			cxx::to_string(cMacroFuncInfo.m_pszFuncName),
			szArgument,
			retType,
			cMacroFuncInfo.m_nFuncID
		);
	} else {
		return std::format("{} S_{}{}; index {};",
			declType,
			cxx::to_string(cMacroFuncInfo.m_pszFuncName),
			retType,
			cMacroFuncInfo.m_nFuncID
		);
	}
}

// ユーザー定義文字列型オブジェクト。デバッグ用文字列は実行単位で保持する。
void __stdcall CPPA::stdStrObj(const char*, int index, BYTE mode, int* error, char** value)
{
	if (!error) return;
	if (!m_CurInstance) {
		*error = -1;
		return;
	}
	if (mode != omGet && mode != omSet) {
		*error = index == 2 ? 0 : -1;
		return;
	}
	*error = CallStrObj(*m_CurInstance, index, mode == omSet, value);
}

int CPPA::CallStrObj(PpaExecInfo& info, int index, bool isSetMode, LPSTR* value)
{
	if (index != 2 || !value) return -1;
	if (isSetMode) info.m_cMemDebug.SetString(*value);
	else *value = info.m_cMemDebug.GetStringPtr();
	return 0;
}

void __stdcall CPPA::stdError(int error, const char* message)
{
	if (m_CurInstance) CallErrorProc(*m_CurInstance, error, message);
}

/*! ユーザー定義関数のエラーメッセージの作成

	stdProc, stdIntFunc, stdStrFunc がエラーコードを返した場合、PPAから呼び出される。
	異常終了/不正引数時のエラーメッセージを独自に指定する。
	@author Moca
	@param Err_CD IN  0以外各コールバック関数が設定した値
			 1以上 FuncID + 1
			 0     PPAのエラー
			-1以下 その他ユーザー定義エラー
	@param Err_Mes IN エラーメッセージ

	@date 2003.06.01 Moca
*/
void CPPA::CallErrorProc(PpaExecInfo& info, int Err_CD, _In_opt_z_ LPCSTR Err_Mes)
{
	if( false != info.m_bError ){
		return;
	}
	info.m_bError = true; // 関数内で関数を呼ぶ場合等、2回表示されるのを防ぐ

	WCHAR szMes[2048]; // 2048あれば足りるかと
	const WCHAR* pszErr = szMes;
	if( 0 < Err_CD ){
		int FuncID = Err_CD - 1;
		std::string funcDesc;
		funcDesc.reserve(1024);
		if (const auto pFuncInfo = CSMacroMgr::GetFuncInfoByID(FuncID)) {
			funcDesc = GetDeclarations(*pFuncInfo);
		}
		if (!funcDesc.empty()) {
			auto_sprintf( szMes, LS(STR_ERR_DLGPPA2), funcDesc.c_str() );
		}else{
			auto_sprintf( szMes, LS(STR_ERR_DLGPPA3), FuncID );
		}
	}else{
		if( !Err_Mes ){
			// "エラー情報が不正"
			pszErr = LS(STR_ERR_DLGPPA6);
		}else{
			switch( Err_CD ){
			case 0:
				if( '\0' == Err_Mes[0] ){
					pszErr = LS(STR_ERR_DLGPPA4);
				}else{
					pszErr = to_wchar(Err_Mes);
				}
				break;
			default:
				auto_sprintf( szMes, LS(STR_ERR_DLGPPA5), Err_CD, to_wchar(Err_Mes) );
			}
		}
	}
	if( 0 == info.m_cMemDebug.GetStringLength() ){
		MYMESSAGEBOX( info.m_view.GetHwnd(), MB_OK, LS(STR_ERR_DLGPPA7), L"%s", pszErr );
	}
	else{
		MYMESSAGEBOX( info.m_view.GetHwnd(), MB_OK, LS(STR_ERR_DLGPPA7), L"%s\n%hs", pszErr, info.m_cMemDebug.GetStringPtr() );
	}
}

// プロシージャ実行。2007.07.20 genta Index と一緒にフラグを渡す。
void __stdcall CPPA::stdProc(const char*, int index, const char** args, int count, int* error)
{
	DispatchCallback(index, args, count, error, CallProc);
}

int CPPA::CallProc(PpaExecInfo& info, EFunctionCode command, std::span<LPCSTR> arguments)
{
	// 変換済み文字列のアドレスは全引数の登録が済むまで移動させない。
	// HandleCommand は未指定の固定引数を nullptr として参照する。
	std::vector<std::wstring> strings;
	strings.reserve(arguments.size());
	const auto capacity = std::max<size_t>(CMacro::MaxArguments, arguments.size());
	std::vector<LPCWSTR> values(capacity);
	std::vector<int> lengths(capacity);
	for (size_t i = 0; i < arguments.size(); ++i) {
		if (!arguments[i]) continue;
		const auto& converted = strings.emplace_back(cxx::to_wstring(arguments[i], CP_SJIS));
		values[i] = converted.c_str();
		lengths[i] = static_cast<int>(converted.size());
	}
	const auto id = static_cast<EFunctionCode>(command | info.m_commandflags);
	return CMacro::HandleCommand(&info.m_view, id, values.data(), lengths.data(),
		static_cast<int>(arguments.size())) ? 0 : int(command) + 1;
}

// 整数値を返す関数を処理する。2003.02.24 Moca
void __stdcall CPPA::stdIntFunc(const char*, int index, const char** args, int count,
	int* error, int* result)
{
	DispatchCallback(index, args, count, error, CallIntFunc, result);
}

int CPPA::CallIntFunc(PpaExecInfo& info, EFunctionCode command, std::span<LPCSTR> arguments, int* result)
{
	if (!result) return int(command) + 1;
	*result = 0;
	Variant value;
	if (!CallHandleFunction(info, command, arguments, value.Data)) return int(command) + 1;
	switch (value.Data.vt) {
	case VT_I4: *result = value.Data.lVal; break;
	case VT_INT: *result = value.Data.intVal; break;
	case VT_UINT: *result = value.Data.uintVal; break;
	default: return -2; // 2003.06.01 Moca 値変更
	}
	return 0;
}

// 文字列を返す関数を処理する。2003.02.24 Moca
void __stdcall CPPA::stdStrFunc(const char*, int index, const char** args, int count,
	int* error, char** result)
{
	DispatchCallback(index, args, count, error, CallStrFunc, result);
}

int CPPA::CallStrFunc(PpaExecInfo& info, EFunctionCode command, std::span<LPCSTR> arguments, LPSTR* result)
{
	if (!result) return int(command) + 1;
	Variant value;
	if (!CallHandleFunction(info, command, arguments, value.Data) || value.Data.vt != VT_BSTR) {
		info.m_cMemRet.SetString("");
		*result = info.m_cMemRet.GetStringPtr();
		return int(command) + 1;
	}
	const auto bytes = Wrap(&value.Data.bstrVal)->ToAnsi();
	info.m_cMemRet.SetString(bytes.data(), bytes.size());
	*result = info.m_cMemRet.GetStringPtr();
	return 0;
}

// 文字列で与えられた引数を VARIANT/BSTR に変換して CMacro::HandleFunction を呼び出す。
bool CPPA::CallHandleFunction(PpaExecInfo& info, EFunctionCode command,
	std::span<LPCSTR> arguments, VARIANT& result)
{
	if (command < F_FUNCTION_FIRST) return false;
	const auto* signature = CSMacroMgr::GetFuncInfoByID(command);
	if (!signature) return false;

	CMacro::FunctionArguments storage;
	const auto values = storage.Values();
	size_t count = 0;
	for (; count < values.size() && count < arguments.size(); ++count) {
		const auto type = signature->DeclaredArgumentType(count);
		if (type == VT_EMPTY) break;
		const auto* argument = arguments[count];
		if (!argument) return false;
		auto& value = values[count];
		if (type == VT_I4) {
			value.vt = VT_I4;
			value.lVal = atoi(argument);
		} else if (type == VT_BSTR) {
			SysString text(argument, std::strlen(argument));
			Wrap(&value)->Receive(text);
		} else {
			return false;
		}
	}
	return CMacro::HandleFunction(&info.m_view, command, values.data(), static_cast<int>(count), result);
}

#if PPADLL_VER >= 123

/*!
	PPAマクロの実行終了時に呼ばれる
	
	@date 2003.06.01 Moca
*/
void __stdcall CPPA::stdFinishProc()
{
	// 2007.07.26 genta : 終了処理は不要
}

#endif
