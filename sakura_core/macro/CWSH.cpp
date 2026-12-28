/*!	@file
	@brief WSH Handler

	@author 鬼
	@date 2002年4月28日
*/
/*
	Copyright (C) 2002, 鬼, genta
	Copyright (C) 2003, FILE
	Copyright (C) 2004, genta
	Copyright (C) 2005, FILE, zenryaku
	Copyright (C) 2009, syat
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "platform/foundation/NativeWorkerThread.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include <algorithm>
#include <cstdint>
#include <ObjBase.h>
#include <InitGuid.h>
#include <ShlDisp.h>
#include "macro/CWSH.h"

#include "cxx/com_pointer.hpp"
#include "macro/CIfObj.h"
#include "window/CEditWnd.h"
#include "view/CEditView.h"
#include "env/DLLSHAREDATA.h"
#include "util/os.h"
#include "util/module.h"
#include "util/window.h"	// BlockingHook
#include "dlg/CDlgCancel.h"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "config/app_constants.h"

#ifdef USE_JSCRIPT9
const GUID CLSID_JSScript9 =
{
	0x16d51579, 0xa30b, 0x4c8b, { 0xa2, 0x76, 0x0f, 0xf4, 0xdc, 0x41, 0xe7, 0x55 } 
};
#endif

/* 2009.10.29 syat インターフェースオブジェクト部分をCWSHIfObj.hに分離
 */

//IActiveScriptSite, IActiveScriptSiteWindow
/*!
	@date Sep. 15, 2005 FILE IActiveScriptSiteWindow実装．
		マクロでMsgBoxを使用可能にする．
*/
class CWSHSite : public cxx::TComImpl<IActiveScriptSite, IActiveScriptSiteWindow>
{
private:
	using Base = cxx::TComImpl<IActiveScriptSite, IActiveScriptSiteWindow>;
	using Me = CWSHSite;

	CWSHClient& m_client;

public:
	// 生成関数
	template<typename... Args>
	static com_pointer_type make_instance(Args&&... args)
		requires std::constructible_from<CWSHSite, Args...>
	{
		return Base::template make_instance<CWSHSite>(std::forward<Args>(args)...);
	}

	explicit CWSHSite(CWSHClient& client)
		: m_client(client)
	{
	}

	HRESULT STDMETHODCALLTYPE GetLCID(
	    /* [out] */ [[maybe_unused]] LCID *plcid) override
	{ 
#ifdef TEST
		cout << "GetLCID" << endl;
#endif
		return E_NOTIMPL; //システムデフォルトを使用
	}

	HRESULT STDMETHODCALLTYPE GetItemInfo(
	    /* [in] */ LPCOLESTR pstrName,
	    /* [in] */ DWORD dwReturnMask,
	    /* [out] */ IUnknown **ppiunkItem,
	    /* [out] */ ITypeInfo **ppti) override
	{
#ifdef TEST
		wcout << L"GetItemInfo:" << pstrName << endl;
#endif
		//指定された名前のインターフェースオブジェクトを検索
		const CWSHClient::List& objects = m_client.GetInterfaceObjects();
		//	Nov. 10, 2003 FILE Win9Xでは、[lstrcmpiW]が無効のため、[_wcsicmp]に修正
		const auto found = std::ranges::find_if(objects, [pstrName](const CIfObj* candidate) {
			return _wcsicmp(pstrName, candidate->Name()) == 0;
		});
		if (found == objects.end()) return TYPE_E_ELEMENTNOTFOUND;

		auto* const object = *found;
		if (dwReturnMask & SCRIPTINFO_IUNKNOWN) {
			*ppiunkItem = object;
			(*ppiunkItem)->AddRef();
		}
		if (dwReturnMask & SCRIPTINFO_ITYPEINFO) {
			object->GetTypeInfo(0, 0, ppti);
		}
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE GetDocVersionString(
	    /* [out] */ [[maybe_unused]] BSTR *pbstrVersion) override
	{ 
#ifdef TEST
		cout << "GetDocVersionString" << endl;
#endif
		return E_NOTIMPL; 
	}

	HRESULT STDMETHODCALLTYPE OnScriptTerminate(
	    /* [in] */ [[maybe_unused]] const VARIANT *pvarResult,
	    /* [in] */ [[maybe_unused]] const EXCEPINFO *pexcepinfo) override
	{ 
#ifdef TEST
		cout << "OnScriptTerminate" << endl;
#endif
		return S_OK; 
	}

	HRESULT STDMETHODCALLTYPE OnStateChange(
	    /* [in] */ [[maybe_unused]] SCRIPTSTATE ssScriptState) override
	{ 
#ifdef TEST
		cout << "OnStateChange" << endl;
#endif
		return S_OK; 
	}

	//	Nov. 3, 2002 鬼
	//	エラー行番号表示対応
	HRESULT STDMETHODCALLTYPE OnScriptError(
	  /* [in] */ IActiveScriptError *pscripterror) override
	{ 
		EXCEPINFO Info;
		if(pscripterror->GetExceptionInfo(&Info) == S_OK)
		{
			DWORD Context;
			ULONG Line;
			LONG Pos;
			if(Info.bstrDescription == nullptr) {
				Info.bstrDescription = SysAllocString(LS(STR_ERR_CWSH09));
			}
			if(pscripterror->GetSourcePosition(&Context, &Line, &Pos) == S_OK)
			{
				auto message = L"[Line " + std::to_wstring(Line + 1) + L"] ";
				if (Info.bstrDescription) message += Info.bstrDescription;
				SysReAllocString(&Info.bstrDescription, message.c_str());
			}
			m_client.Error(Info.bstrDescription, Info.bstrSource);
			SysFreeString(Info.bstrSource);
			SysFreeString(Info.bstrDescription);
			SysFreeString(Info.bstrHelpFile);
		}
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE OnEnterScript() override {
#ifdef TEST
		cout << "OnEnterScript" << endl;
#endif
		return S_OK; 
	}

	HRESULT STDMETHODCALLTYPE OnLeaveScript() override {
#ifdef TEST
		cout << "OnLeaveScript" << endl;
#endif
		return S_OK; 
	}

	//	Sep. 15, 2005 FILE IActiveScriptSiteWindow実装
	HRESULT STDMETHODCALLTYPE GetWindow(cxx::WindowMessage::Handle* owner) override
	{
		if (!owner) return E_POINTER;
		// The script's initiating frame supplies its optional dialog owner.
		// A detached splitter cannot parent UI on behalf of another view.
		const auto splitter = m_client.View().Frame().m_cSplitterWnd.GetHwnd();
		*owner = ::IsWindow(splitter) ? splitter : nullptr;
		return S_OK;
	}

	//	Sep. 15, 2005 FILE IActiveScriptSiteWindow実装
	HRESULT STDMETHODCALLTYPE EnableModeless(
	    /* [in] */ [[maybe_unused]] BOOL fEnable) override
	{
		return S_OK;
	}
};

//implementation

CWSHClient::CWSHClient(
	LPCWSTR AEngine,
	ScriptErrorHandler AErrorHandler,
	CEditView& view
)
	: m_OnError(AErrorHandler)
	, m_view(view)
{
	// 2010.08.28 DLL インジェクション対策としてEXEのフォルダーに移動する
	CCurrentDirectoryBackupPoint dirBack;
	ChangeCurrentDirectoryToExeDir();
	
	CLSID ClassID;
	if(CLSIDFromProgID(AEngine, &ClassID) != S_OK)
		Error(LS(STR_ERR_CWSH01));
	else
	{
#ifdef USE_JSCRIPT9
		if( 0 == wcscmp( AEngine, L"JScript" ) ){
			ClassID = CLSID_JSScript9;
		}
#endif
		if (FAILED(m_Engine.CreateInstance(ClassID, nullptr, CLSCTX_INPROC_SERVER)))
			Error(LS(STR_ERR_CWSH02));
		else
		{
			auto Site = CWSHSite::make_instance(*this);
			if(m_Engine->SetScriptSite(Site) != S_OK)
			{
				Error(LS(STR_ERR_CWSH03));
			}
			else
			{
				m_Valid = true;
			}
		}
	}
}

CWSHClient::~CWSHClient()
{
	m_Valid = false;
	// Drop every borrowing link first. Release can run client code, including
	// calls through another interface that was retained from this script.
	for (auto* object : m_IfObjArr) {
		if (object->m_Owner == this) object->m_Owner = nullptr;
	}
	// Close even if interface preparation failed before Execute was entered.
	if (m_Engine) {
		m_Engine->Close();
		m_Engine = nullptr;
	}
	for (auto* object : m_IfObjArr) {
		object->Release();
	}
}

namespace {

// One monitor per invocation. Only InterruptScriptThread may be called through
// the borrowed engine on this thread. The UI thread captures the document name
// and joins the monitor before releasing the script or its initiating view.
class MacroCancelMonitor final {
public:
	MacroCancelMonitor(IActiveScript& engine, CEditView& view)
		: m_engine(engine)
	{
		const int seconds = view.Frame().GetShareData()->CommonSettings().m_sMacro.m_nMacroCancelTimer;
		if (seconds <= 0) return;
		m_delay = static_cast<DWORD>((std::min<std::uint64_t>)(
			static_cast<std::uint64_t>(seconds) * 1000, INFINITE - 1));
		m_done.reset(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
		if (!m_done) {
			DEBUG_TRACE(L"Macro cancel event unavailable\n");
			return;
		}
		// A disabled or unavailable monitor must not prevent the macro itself
		// from running. No partially started worker can outlive this invocation.
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (const auto* document = view.GetDocument()) {
				if (const auto* path = document->m_cDocFile.GetFilePath()) m_fileName = path;
			}
			m_worker = platform::foundation::CNativeWorkerThread::Start<
				MacroCancelMonitor, &MacroCancelMonitor::Run>(this);
		})) {
			DEBUG_TRACE(L"Macro cancel monitor unavailable\n");
		}
	}

	~MacroCancelMonitor()
	{
		if (!m_worker.Started()) return;
		::SetEvent(m_done.get());
		(void)m_worker.Join();
	}

private:
	void Run()
	{
		const auto done = m_done.get();
		if (::WaitForSingleObject(done, m_delay) != WAIT_TIMEOUT) return;

		// エディタビジーでも表示できるよう、親を指定しない
		CDlgCancel dialog;
		const auto window = dialog.DoModeless(G_AppInstance(), nullptr, IDD_MACRORUNNING);
		if (!window) return;
		::SetWindowTextW(window, GSTR_APPNAME);
		::SetDlgItemTextW(window, IDC_STATIC_CMD, m_fileName.c_str());

		while (dialog.GetHwnd() && !dialog.IsCanceled()) {
			const auto state = ::MsgWaitForMultipleObjectsEx(
				1, &done, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
			if (state != WAIT_OBJECT_0 + 1) break;
			MSG message{};
			if (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
				if (message.message == WM_QUIT) break;
				if (!::IsDialogMessageW(window, &message)) {
					::TranslateMessage(&message);
					::DispatchMessageW(&message);
				}
			}
		}
		if (dialog.GetHwnd()) dialog.CloseDialog(0);
		m_engine.InterruptScriptThread(SCRIPTTHREADID_BASE, nullptr, 0);
	}

	IActiveScript& m_engine;
	DWORD m_delay = 0;
	std::wstring m_fileName;
	cxx::ResourceHolder<&::CloseHandle> m_done;
	platform::foundation::CNativeWorkerThread m_worker;
};

} // namespace

bool CWSHClient::Execute(const std::wstring& WScript)
{
	if (!m_Valid) return false;
	bool bRet = false;
	cxx::com_pointer<IActiveScriptParse> Parser = nullptr;
	if (FAILED(m_Engine->QueryInterface(&Parser)))
		Error(LS(STR_ERR_CWSH04));
	else 
	{
		if(Parser->InitNew() != S_OK)
			Error(LS(STR_ERR_CWSH05));
		else
		{
			bool bAddNamedItemError = false;

			for( ListIter it = m_IfObjArr.cbegin(); it != m_IfObjArr.cend(); ++it )
			{
				DWORD dwFlag = SCRIPTITEM_ISVISIBLE;

				if( (*it)->IsGlobal() ){ dwFlag |= SCRIPTITEM_GLOBALMEMBERS; }

				if(m_Engine->AddNamedItem( (*it)->Name(), dwFlag ) != S_OK)
				{
					bAddNamedItemError = true;
					Error(LS(STR_ERR_CWSH06));
					break;
				}
			}
			if( !bAddNamedItemError )
			{
				MacroCancelMonitor monitor(*m_Engine.GetInterfacePtr(), m_view);

				//マクロ実行
				if(m_Engine->SetScriptState(SCRIPTSTATE_STARTED) != S_OK)
					Error(LS(STR_ERR_CWSH07));
				else
				{
					HRESULT hr = Parser->ParseScriptText(WScript.c_str(), nullptr, nullptr, nullptr, 0, 0, SCRIPTTEXT_ISVISIBLE, nullptr, nullptr);
					if (hr == SCRIPT_E_REPORTED) {
					/*
						IActiveScriptSite->OnScriptErrorに通知済み。
						中断メッセージが既に表示されてるはず。
					*/
					} else if(hr != S_OK) {
						Error(LS(STR_ERR_CWSH08));
					} else {
						bRet = true;
					}
				}

			}
		}
	}
	return bRet;
}

void CWSHClient::Error(BSTR Description, BSTR Source)
{
	if(m_OnError != nullptr)
		m_OnError(Description, Source, m_view);
}

void CWSHClient::Error(const wchar_t* Description)
{
	BSTR S = SysAllocString(L"WSH");
	BSTR D = SysAllocString(Description);
	Error(D, S);
	SysFreeString(S);
	SysFreeString(D);
}

//インターフェースオブジェクトの追加
bool CWSHClient::AddInterfaceObject(CIfObj* obj)
{
	if (!m_Valid || !obj || obj->m_wasConnected) return false;
	m_IfObjArr.push_back(obj);
	obj->m_wasConnected = true;
	obj->m_Owner = this;
	obj->AddRef();
	return true;
}

/////////////////////////////////////////////
/*!
	MacroCommand→CWSHIfObj.cppへ移動
	CWSHMacroManager →　CWSHManager.cppへ移動

*/
