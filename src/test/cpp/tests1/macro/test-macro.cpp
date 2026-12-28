/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include "macro/CKeyMacroMgr.h"
#include "macro/CMacro.h"
#include "macro/CEditorIfObj.h"
#include "dlg/ModalDialogCloser.hpp"
#include "io/CTextStream.h"
#include "macro/CMacroFactory.h"
#include "macro/CPPAMacroMgr.h"
#include "macro/CPythonMacroManager.h"
#include "macro/CWSHManager.h"
#include "plugin/CWSHPlugin.h"
#include "plugin/CPluginIfObj.h"
#include "cmd/COpeBlk.h"
#include "view/CEditView.h"
#include "plugin/COutlineIfObj.h"

#include "window/EditorTestSuite.hpp"

#include "util/module.h"

#include <fstream>
#include <stdexcept>

std::filesystem::path GetTempFilePathWithExt(std::wstring_view prefix, std::wstring_view extension);

namespace macro {

std::filesystem::path find_python_directory(std::wstring searchPath)
{
	constexpr auto dllname = L"python3.dll";
	std::wistringstream ss{ std::move(searchPath) };
	std::wstring dir;

	while (std::getline(ss, dir, L';')) {
		const auto p = std::filesystem::path{ dir };
		// 他製品の組み込み用DLLだけでは初期化時に encodings を読めず、プロセスが終了する。
		if (!p.is_absolute() || !fexist(p / dllname) || !fexist(p / L"python.exe")
			|| !fexist(p / L"Lib/encodings/__init__.py")) {
			continue;
		}
		std::wcout << L"dll found: '" << (p / dllname) << L"'" << std::endl;

		using DllHolder = cxx::ResourceHolder<&::FreeLibrary>;
		if (DllHolder dllHolder{ LoadLibraryExedir((p / dllname).c_str()) }; !dllHolder) {
			//エラーコード取得
			const auto err = ::GetLastError();

			LPWSTR msg = nullptr;
			::FormatMessageW(
				FORMAT_MESSAGE_ALLOCATE_BUFFER |
				FORMAT_MESSAGE_FROM_SYSTEM |
				FORMAT_MESSAGE_IGNORE_INSERTS,
				nullptr,
				err,
				0,
				reinterpret_cast<LPWSTR>(&msg),
				0,
				nullptr
			);

			std::wcout << L"fail to load: '" << (p / dllname) << L"' caused by '" << msg << L"'" << std::endl;

			::LocalFree(msg);

			continue;
		}

		return p;
	}

	return "";
}

struct MacroMgrTest : public ::testing::Test, public window::EditorTestSuite, public window::UiaTestSuite {
	/*!
	 * テストスイートの開始前に1回だけ呼ばれる関数
	 */
	static void SetUpTestSuite()
	{
		SetUpUia();

		SetUpEditor();
	}

	/*!
	 * テストスイートの終了後に1回だけ呼ばれる関数
	 */
	static void TearDownTestSuite()
	{
		TearDownEditor();

		TearDownUia();
	}
};

/*!
 * キーマクロマネージャーのテスト
 */
TEST(MacroParameterTest, SavesValuesInOrderAfterSourceChanges)
{
	const auto path = GetTempFilePathWithExt(L"mac", L"mac");
	std::wstring line;
	{
		CMacro command(F_CHGMOD_INS);
		std::wstring text(L"a\0b", 3);
		command.AddStringParam(text.data(), static_cast<int>(text.size()));
		text.assign(L"changed");
		command.AddIntParam(-17);
		command.AddStringParam(L"");
		command.AddStringParam(L"42");
		for (int i = 0; i < 8; ++i) {
			command.AddIntParam(i);
		}
		CTextOutputStream out(path.c_str());
		command.Save(nullptr, out);
		out.Close();
	}
	{
		CTextInputStream in(path.c_str());
		line = in.ReadLineW();
	}
	std::error_code ec;
	std::filesystem::remove(path, ec);
	EXPECT_THAT(line, ::testing::HasSubstr(L"ChgmodINS('a\\u0000b', -17, '', '42', 0, 1, 2, 3, 4, 5, 6, 7);"));
}

TEST_F(MacroMgrTest, InvalidSlotPreservesTheTemporaryMacro)
{
	auto original = pcSMacroMgr->SetTempMacro(std::make_unique<CKeyMacroMgr>());
	const auto rejected = pcSMacroMgr->Load(MAX_CUSTMACRO, nullptr, L"", L"mac");
	auto displaced = pcSMacroMgr->SetTempMacro(std::move(original));
	EXPECT_FALSE(rejected);
	EXPECT_NE(nullptr, displaced);
}

TEST_F(MacroMgrTest, ReenteringTheSameMacroRestoresEachOperationAndDrawSwitch)
{
	class ReentrantMacro final : public CMacroManagerBase {
	public:
		using Callback = std::function<bool(CEditView&, int)>;
		void SetCallback(Callback callback) { m_callback = std::move(callback); }
		bool ExecKeyMacro(CEditView* view, int flags) const override { return m_callback(*view, flags); }
		BOOL LoadKeyMacro(HINSTANCE, const WCHAR*) override { return FALSE; }
		BOOL LoadKeyMacroStr(HINSTANCE, const WCHAR*) override { return FALSE; }
	private:
		Callback m_callback;
	};

	auto& view = pcEditWnd->GetActiveView();
	auto& editor = view.GetDocument()->m_cDocEditor;
	const bool original = view.GetDrawSwitch();
	ASSERT_EQ(nullptr, editor.CurrentOperation());
	ReentrantMacro runner;
	runner.SetCallback([&](CEditView& recipient, int level) {
		EXPECT_EQ(&view, &recipient);
		if (level == 1) {
			EXPECT_EQ(!original, recipient.GetDrawSwitch());
			recipient.SetDrawSwitch(original);
			editor.EnsureOperation().SetRefCount(7);
			return false;
		}
		recipient.SetDrawSwitch(!original);
		editor.EnsureOperation().SetRefCount(2);
		runner.ExecKeyMacro2(&recipient, 1);
		EXPECT_EQ(!original, recipient.GetDrawSwitch());
		EXPECT_NE(nullptr, editor.CurrentOperation());
		if (editor.CurrentOperation()) EXPECT_EQ(2, editor.CurrentOperation()->GetRefCount());
		return true;
	});

	runner.ExecKeyMacro2(&view, 0);
	EXPECT_EQ(original, view.GetDrawSwitch());
	EXPECT_EQ(nullptr, editor.CurrentOperation());
}

TEST_F(MacroMgrTest, ThrowingMacroRestoresAReleasedCallerOperationBeforeRethrowing)
{
	auto& view = pcEditWnd->GetActiveView();
	auto& editor = view.GetDocument()->m_cDocEditor;
	const bool original = view.GetDrawSwitch();
	ASSERT_EQ(nullptr, editor.CurrentOperation());
	editor.EnsureOperation().SetRefCount(1);
	EXPECT_THROW(CMacroManagerBase::InvokeInView(view, [&]() -> bool {
		view.SetDrawSwitch(!original);
		EXPECT_EQ(0, editor.FinishOperation());
		throw std::runtime_error("macro failed");
	}), std::runtime_error);
	EXPECT_EQ(original, view.GetDrawSwitch());
	ASSERT_NE(nullptr, editor.CurrentOperation());
	EXPECT_EQ(1, editor.CurrentOperation()->GetRefCount());
	EXPECT_EQ(0, editor.FinishOperation());
	EXPECT_EQ(nullptr, editor.CurrentOperation());
}

TEST_F(MacroMgrTest, OutlineCommandsKeepTheirOwnDialogSettingsAndValidateArgumentCount)
{
	CFuncInfoArr entries;
	COutlineIfObj outline(entries);
	const auto command = [&outline](std::wstring_view name) {
		const auto* entry = outline.GetMacroCommandInfo();
		while (entry->m_pszFuncName && entry->m_pszFuncName != name) ++entry;
		return static_cast<EFunctionCode>(entry->m_nFuncID);
	};
	auto* view = &pcEditWnd->GetActiveView();
	LPCWSTR title[] = { L"custom" };
	LPCWSTR kind[] = { L"3" };
	ASSERT_TRUE(outline.HandleCommand(view, command(L"SetTitle"), title, nullptr, 1));
	ASSERT_TRUE(outline.HandleCommand(view, command(L"SetListType"), kind, nullptr, 1));
	EXPECT_FALSE(outline.HandleCommand(view, command(L"SetTitle"), nullptr, nullptr, 0));
	EXPECT_FALSE(outline.HandleCommand(view, command(L"SetListType"), kind, nullptr, 0));
	int listType = 0;
	std::wstring caption;
	outline.ApplyPresentation(listType, caption);
	EXPECT_EQ(3, listType);
	EXPECT_EQ(L"custom", caption);
	LPCWSTR member[] = { L"1", L"1", L"heading", L"65538", L"source.cpp" };
	const auto add = command(L"AddFuncInfo4");
	EXPECT_FALSE(outline.HandleCommand(view, add, member, nullptr, 4));
	EXPECT_EQ(0, entries.GetNum());
	ASSERT_TRUE(outline.HandleCommand(view, add, member, nullptr, 5));
	ASSERT_NE(nullptr, entries.GetAt(0));
	EXPECT_EQ(2, entries.GetAt(0)->m_nDepth);
	EXPECT_FALSE(entries.GetAt(0)->IsAddClipText());
	EXPECT_STREQ(L"source.cpp", entries.GetAt(0)->m_cmemFileName.GetStringPtr());
	COutlineIfObj another(entries);
	another.ApplyPresentation(listType, caption);
	EXPECT_EQ(OUTLINE_PLUGIN, listType);
	EXPECT_TRUE(caption.empty());
}

TEST_F(MacroMgrTest, PluginCommandWithoutAnInitiatingViewDoesNotMutateThePlugin)
{
	CWSHPlugin plugin(L"");
	CPluginIfObj object(plugin, 1);
	const auto* command = object.GetMacroCommandInfo();
	while (command->m_pszFuncName && std::wstring_view(command->m_pszFuncName) != L"AddCommand") ++command;
	ASSERT_NE(nullptr, command->m_pszFuncName);
	LPCWSTR args[] = { L"handler", L"label", nullptr };
	EXPECT_FALSE(object.HandleCommand(nullptr, static_cast<EFunctionCode>(command->m_nFuncID), args, nullptr, 3));
	EXPECT_EQ(0, plugin.GetCommandCount());
}

TEST_F(MacroMgrTest, CompletedScriptRetiresItsMonitorBeforeAnotherInvocation)
{
	auto& view = pcEditWnd->GetActiveView();
	for (int run = 0; run < 2; ++run) {
		CWSHClient client(L"JScript", nullptr, view);
		ASSERT_TRUE(client.IsValid());
		EXPECT_TRUE(client.Execute(L"var value = 1 + 1;"));
	}
}

TEST_F(MacroMgrTest, FailedScriptHostCannotRunOrStartACancelMonitor)
{
	CWSHClient invalid(L"", nullptr, pcEditWnd->GetActiveView());
	EXPECT_FALSE(invalid.IsValid());
	EXPECT_FALSE(invalid.Execute(L"1 + 1"));
}

TEST_F(MacroMgrTest, PluginInterfaceRejectsReentryAndCannotReconnectAfterItsClientCloses)
{
	auto& view = pcEditWnd->GetActiveView();
	CWSHPlugin plugin(L"");
	auto retained = CWSHIfObj::to_com_pointer(std::make_unique<CPluginIfObj>(plugin, 41));
	auto& object = *static_cast<CPluginIfObj*>(retained.GetInterfacePtr());
	DISPID id = DISPID_UNKNOWN;
	DISPPARAMS noArgs{};
	VARIANT result{};
	const auto dispatch = [&] {
		return object.Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &noArgs, &result, nullptr, nullptr);
	};
	{
		CWSHClient outer(L"JScript", nullptr, view);
		ASSERT_TRUE(outer.IsValid());
		ASSERT_TRUE(outer.AddInterfaceObject(&object));
		object.ReadyMethods(0);
		OLECHAR method[] = L"GetCommandNo";
		OLECHAR* names[] = { method };
		ASSERT_EQ(S_OK, object.GetIDsOfNames(IID_NULL, names, 1, LOCALE_USER_DEFAULT, &id));
		auto* const firstOwner = object.Owner();
		ASSERT_NE(nullptr, firstOwner);
		EXPECT_EQ(&view, &firstOwner->View());
		{
			CWSHClient nested(L"JScript", nullptr, view);
			ASSERT_TRUE(nested.IsValid());
			EXPECT_FALSE(nested.AddInterfaceObject(&object));
		}
		EXPECT_EQ(firstOwner, object.Owner());
		ASSERT_EQ(S_OK, dispatch());
		EXPECT_EQ(VT_I4, result.vt);
		EXPECT_EQ(41, result.lVal);
		::VariantClear(&result);
	}
	EXPECT_EQ(nullptr, object.Owner());
	EXPECT_EQ(CO_E_OBJNOTCONNECTED, dispatch());
	CWSHClient later(L"JScript", nullptr, view);
	ASSERT_TRUE(later.IsValid());
	EXPECT_FALSE(later.AddInterfaceObject(&object));
	EXPECT_EQ(CO_E_OBJNOTCONNECTED, dispatch());
}

TEST_F(MacroMgrTest, CachedPluginDiscardsPartiallyRegisteredArgumentsAfterFailure)
{
	auto& view = pcEditWnd->GetActiveView();
	CWSHPlugin plugin(L"");
	CWSHMacroManager manager(L"JScript");
	ASSERT_TRUE(manager.LoadKeyMacroStr(nullptr, L"Plugin.GetCommandNo();"));
	auto first = CWSHIfObj::to_com_pointer(std::make_unique<CPluginIfObj>(plugin, 1));
	auto& duplicate = *static_cast<CPluginIfObj*>(first.GetInterfacePtr());
	EXPECT_FALSE(manager.ExecPlugin(view, 0, duplicate, { &duplicate }));
	EXPECT_EQ(nullptr, duplicate.Owner());

	auto second = CWSHIfObj::to_com_pointer(std::make_unique<CPluginIfObj>(plugin, 2));
	auto& fresh = *static_cast<CPluginIfObj*>(second.GetInterfacePtr());
	EXPECT_TRUE(manager.ExecPlugin(view, 0, fresh, {}));
	EXPECT_EQ(nullptr, fresh.Owner());
	EXPECT_EQ(nullptr, duplicate.Owner());
}

TEST_F(MacroMgrTest, CKeyMacroMgr001)
{
	EXPECT_THAT(CKeyMacroMgr::Creator(L"ppa"), IsNull());

	CKeyMacroMgr::declare();

	auto mgr = CMacroFactory::getInstance()->Create(L"mac");
	auto* const keyManager = dynamic_cast<CKeyMacroMgr*>(mgr.get());
	ASSERT_NE(nullptr, keyManager);

	const HINSTANCE unusedArg1 = nullptr;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L""), IsTrue());

	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	const auto path = GetTempFilePathWithExt(L"tes", L"mac");
	EXPECT_THAT(mgr->LoadKeyMacro(unusedArg1, path.c_str()), IsFalse());

	std::wofstream fs(path);
	fs << L" \t" << std::endl;
	fs << L"// comment." << std::endl;
	fs << L"S_ChgmodINS()" << std::endl;
	fs << L"S_ChgmodINS( 8 )" << std::endl;
	fs << L"S_ChgmodINS( 'dummy' )" << std::endl;
	fs.close();

	EXPECT_THAT(mgr->LoadKeyMacro(unusedArg1, path.c_str()), IsTrue());

	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	std::error_code ec;

	std::filesystem::remove(path, ec);

	// 保存するだけ
	EXPECT_THAT(keyManager->SaveKeyMacro(unusedArg1, path.c_str()), IsTrue());

	std::filesystem::remove(path, ec);

	// 引数が足りない
	fs = std::wofstream(path);
	fs << L"S_Char()" << std::endl;
	fs.close();

	EXPECT_THAT(mgr->LoadKeyMacro(unusedArg1, path.c_str()), IsTrue());

	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	std::filesystem::remove(path, ec);

	// 構文エラー
	fs = std::wofstream(path);
	fs << L"S_ChgmodINS( , )" << std::endl;
	fs.close();

	EXPECT_THAT(mgr->LoadKeyMacro(unusedArg1, path.c_str()), IsFalse());

	std::filesystem::remove(path, ec);

	// 未定義のマクロコマンド
	fs = std::wofstream(path);
	fs << L"UnDefinedCommand()" << std::endl;
	fs.close();

	EXPECT_THAT(mgr->LoadKeyMacro(unusedArg1, path.c_str()), IsFalse());

	std::filesystem::remove(path, ec);

	// 引数が足りなくてHandleCommandがfalseを返すケースの確認
	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_Char()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_CharIme()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_CtrlCode()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_ChgmodEOL()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_SetMsgQuoteStr()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_InsText()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_AddTail()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0 ), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_InsBoxText()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_Jump()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_BookmarkPattern()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_Diff()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_ExecCommand()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_TraceOut()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_PutFile()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_InsFile()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_Replace()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_ReplaceAll()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_GrepReplace()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_Grep()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_FileOpen()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_FileSaveAs()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_MoveCursorLayout()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_MoveCursor()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_StatusMsg()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_SetViewTop()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"S_SetViewLeft()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	mgr = nullptr;

	CMacroFactory::getInstance()->Unregister(CKeyMacroMgr::Creator);

	std::array<cxx::WindowMessage::Long, 4> lparams = {};
	pcSMacroMgr->Append(STAND_KEYMACRO, F_CHGMOD_INS, std::data(lparams), &pcEditWnd->GetActiveView());
}

/*!
 * CPPAマクロマネージャーのテスト
 */
TEST_F(MacroMgrTest, CPPAMacroMgr001)
{
	EXPECT_THAT(CPPAMacroMgr::Creator(L"mac"), IsNull());

	// スタブDLLを読み込む
	CPPAMacroMgr::m_cPPA.InitDll(L"ppa_stub.dll");

	CPPAMacroMgr::declare();

	auto mgr = CMacroFactory::getInstance()->Create(L"ppa");

	const HINSTANCE unusedArg1 = nullptr;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"macro str;"), IsTrue());

	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	const auto path = GetTempFilePathWithExt(L"tes", L"ppa");
	EXPECT_THAT(mgr->LoadKeyMacro(unusedArg1, path.c_str()), IsFalse());

	std::wofstream fs(path);
	fs << L"macro str1;" << std::endl;
	fs << L"macro str2;" << std::endl;
	fs << L"macro str3;" << std::endl;
	fs.close();

	EXPECT_THAT(mgr->LoadKeyMacro(unusedArg1, path.c_str()), IsTrue());

	std::error_code ec;

	std::filesystem::remove(path, ec);

	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	mgr = nullptr;

	CMacroFactory::getInstance()->Unregister(CPPAMacroMgr::Creator);
}

/*!
 * Pythonマクロマネージャーのテスト
 */
TEST_F(MacroMgrTest, CPythonMacroManager001)
{
	EXPECT_THAT(CPythonMacroManager::Creator(L"mac"), IsNull());

	CPythonMacroManager::declare();

	auto mgr = CMacroFactory::getInstance()->Create(L"py");

	// DLLパスをバックアップする
	const auto pathOld = pcEditWnd->GetShareData()->CommonSettings().m_sMacro.m_szPythonDirectory;

	std::wcout << L"dll path is '" << pathOld.c_str() << L"'" << std::endl;

	// 不正なDLLのパスを作る
	const auto badDllDir = GetTempFilePathWithExt(L"tes", L"dir");
	ASSERT_TRUE(std::filesystem::create_directory(badDllDir));
	const auto badDllPath = badDllDir / L"python3.dll";

	// 実行ファイルと同じ場所にある既存の DLL を上書きしない。
	std::wofstream fs(badDllPath);
	fs << L"dummy dll file" << std::endl;
	fs.close();
	EXPECT_TRUE(find_python_directory(badDllDir.wstring()).empty());

	// DLLパスに不正なDLLのパスを入れる
	pcEditWnd->GetShareData()->EditCommonSettings().m_sMacro.m_szPythonDirectory = badDllPath.parent_path();

	const HINSTANCE unusedArg1 = nullptr;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L""), IsTrue());

	{
		dialog::ModalDialogCloser closeInvalidDll;
		EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());
	}

	std::error_code ec;

	EXPECT_TRUE(std::filesystem::remove(badDllPath, ec));
	EXPECT_TRUE(std::filesystem::remove(badDllDir, ec));
	pcEditWnd->GetShareData()->EditCommonSettings().m_sMacro.m_szPythonDirectory = pathOld;

	// x86_64環境であれば、実際に python3.dll を読み込むテストを行う
#if defined(_M_AMD64) && !defined(__MINGW32__)

	// DLLを解放する
	CPythonMacroManager::s_hModule = nullptr;

	// PATH環境変数からDLLを探す
	std::wstring envPath(std::numeric_limits<short>::max() + 1, L'\0');
	const auto length = ::GetEnvironmentVariableW(L"PATH", envPath.data(), static_cast<DWORD>(envPath.size()));
	ASSERT_GT(length, 0U);
	ASSERT_LT(length, envPath.size());
	envPath.resize(length);
	const auto python3Path = find_python_directory(std::move(envPath));
	ASSERT_FALSE(python3Path.empty()) << "A full x64 CPython installation is required on PATH";
	pcEditWnd->GetShareData()->EditCommonSettings().m_sMacro.m_szPythonDirectory = python3Path;

	::SetDllDirectoryW(python3Path.c_str());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L""), IsTrue());

	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	const auto path = GetTempFilePathWithExt(L"tes", L"py");
	EXPECT_THAT(mgr->LoadKeyMacro(unusedArg1, path.c_str()), IsFalse());

	fs = std::wofstream(path);
	fs << L"import SakuraEditor" << std::endl;
	fs << L"# comment." << std::endl;
	fs << L"SakuraEditor.ExpandParameter('$i')" << std::endl;
	// Keep the first Unicode result across further conversions, including a
	// failed integer argument after allocation of the first BSTR.
	fs << L"expected = 'wide-\\u685c-\\U0001f338'" << std::endl;
	fs << L"retained = SakuraEditor.ExpandParameter(expected)" << std::endl;
	fs << L"try:\n    SakuraEditor.GetStrLayoutLength('owned', 'invalid')\nexcept TypeError:\n    pass\nelse:\n    raise AssertionError()" << std::endl;
	fs << L"if SakuraEditor.ExpandParameter('') != '': raise AssertionError()" << std::endl;
	fs << L"if not isinstance(SakuraEditor.GetDefaultCharLength(), int): raise AssertionError()" << std::endl;
	fs << L"if retained != expected: raise AssertionError()" << std::endl;
	fs << L"SakuraEditor.ChgmodINS()" << std::endl;
	fs << L"try:\n    SakuraEditor.Grep('', '', '', 0, 0, 0, 0, 0, 0)\nexcept TypeError:\n    pass\nelse:\n    raise AssertionError()" << std::endl;
	fs.close();

	EXPECT_THAT(mgr->LoadKeyMacro(unusedArg1, path.c_str()), IsTrue());

	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	std::filesystem::remove(path, ec);

	::SetDllDirectoryW(L"");

#endif // defined(_M_AMD64) && !defined(__MINGW32__)

	// DLLパスを元に戻す
	pcEditWnd->GetShareData()->EditCommonSettings().m_sMacro.m_szPythonDirectory = pathOld;

	mgr = nullptr;

	CMacroFactory::getInstance()->Unregister(CPythonMacroManager::Creator);
}

/*!
 * WSHマクロマネージャーのテスト
 */
TEST_F(MacroMgrTest, CWSHMacroManager001)
{
	EXPECT_THAT(CWSHMacroManager::Creator(L"mac"), IsNull());

	CWSHMacroManager::declare();

	// .js の関連付けが空でも、別のエンジン (JScript.Encode) で空スクリプトを実行しない。
	auto mgr = CMacroFactory::getInstance()->Create(L"js");
	if (!mgr) {
		EXPECT_THAT(CWSHMacroManager::CreateForExtension(L"js"), IsNull());
		EXPECT_THAT(CMacroFactory::getInstance()->Create(L"jse"), NotNull());
		mgr = std::make_unique<CWSHMacroManager>(L"JScript");
	}

	const HINSTANCE unusedArg1 = nullptr;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L""), IsTrue());

	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	const auto path = GetTempFilePathWithExt(L"tes", L"js");
	EXPECT_THAT(mgr->LoadKeyMacro(unusedArg1, path.c_str()), IsFalse());

	std::wofstream fs(path);
	fs << L"" << std::endl;
	fs << L"// comment." << std::endl;
	fs << L"ChgmodINS(8);" << std::endl;
	fs.close();

	EXPECT_THAT(mgr->LoadKeyMacro(unusedArg1, path.c_str()), IsTrue());

	std::error_code ec;

	std::filesystem::remove(path, ec);

	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsTrue());

	mgr = nullptr;

	CMacroFactory::getInstance()->Unregister(CWSHMacroManager::Creator);
}

/*!
 * 引数が足りないのテスト
 */
TEST_F(MacroMgrTest, MissingArgs001)
{
	// 引数の検証はファイルの関連付けから独立させる。
	auto mgr = std::make_unique<CWSHMacroManager>(L"JScript");

	const HINSTANCE unusedArg1 = nullptr;

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"ExpandParameter()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"GetLineStr()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"GetLineCount()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"ChangeTabWidth()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"ChangeWrapColm()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"IsCurTypeExt()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"IsSameTypeExt()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"InputBox()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"MessageBox()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"ErrorMsg()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"WarnMsg()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"InfoMsg()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"OkCancelBox()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"YesNoBox()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"CompareVersion()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"Sleep()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"LayoutToLogicLineNum()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"LineColumnToIndex()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"LogicToLayoutLineNum()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"LineIndexToColumn()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"GetCookie()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"GetCookieDefault()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"SetCookie()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"DeleteCookie()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"GetCookieNames()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"SetDrawSwitch()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"GetStrWidth()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"GetStrLayoutLength()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"IsIncludeClipboardFormat()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"GetClipboardByFormat()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"SetClipboardByFormat()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"GetLineAttribute()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"CreateMenu()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	EXPECT_THAT(mgr->LoadKeyMacroStr(unusedArg1, L"ChangeInsertSpace()"), IsTrue());
	EXPECT_THAT(mgr->ExecKeyMacro(&pcEditWnd->GetActiveView(), 0), IsFalse());

	mgr = nullptr;

}

TEST(CSMacroMgr, GetFuncInfoByID001)
{
	EXPECT_THAT(CSMacroMgr::GetFuncInfoByID(F_FILENEW), NotNull());
}

TEST(CSMacroMgr, GetFuncInfoByID101)
{
	EXPECT_THAT(CSMacroMgr::GetFuncInfoByID(F_INVALID), IsNull());
}

TEST(CSMacroMgr, GetFuncInfoByID102)
{
	EXPECT_THAT(CSMacroMgr::GetFuncInfoByID(F_0), IsNull());
}

TEST(CSMacroMgr, GetFuncInfoByName001)
{
	EXPECT_THAT(CSMacroMgr::GetFuncInfoByName(nullptr, L"S_FileNew", nullptr), F_FILENEW);
}

TEST(CSMacroMgr, GetFuncInfoByName002)
{
	EXPECT_THAT(CSMacroMgr::GetFuncInfoByName(nullptr, L"ChangeInsertSpace", nullptr), F_CHGINSSPACE);
}

TEST(CSMacroMgr, GetFuncInfoByName101)
{
	EXPECT_THAT(CSMacroMgr::GetFuncInfoByName(nullptr, nullptr, nullptr), F_INVALID);
}

} // namespace macro

TEST(CSMacroMgr, ExtendedArgumentsAreBoundedByBothCountAndStorage)
{
	const VARTYPE extra[] = { VT_I4, VT_BSTR };
	const auto signature = [](const MacroFuncInfoEx* extension = nullptr) {
		return MacroFuncInfo{ 1, L"sample", { VT_I4, VT_BSTR, VT_I4, VT_BSTR }, VT_EMPTY, extension };
	};
	EXPECT_EQ(VT_BSTR, signature().ArgumentType(3));
	EXPECT_EQ(VT_EMPTY, signature().ArgumentType(4));
	const MacroFuncInfoEx bounds{5, 6, extra};
	const auto info = signature(&bounds);
	EXPECT_EQ(VT_I4, info.ArgumentType(4));
	EXPECT_EQ(VT_BSTR, info.ArgumentType(5));
	EXPECT_EQ(VT_I4, info.DeclaredArgumentType(4));
	EXPECT_EQ(VT_EMPTY, info.DeclaredArgumentType(5));
	EXPECT_EQ(VT_EMPTY, info.ArgumentType(6));
	EXPECT_EQ(VT_EMPTY, info.ArgumentType(8));
	const MacroFuncInfoEx truncated{7, 7, extra};
	EXPECT_EQ(VT_EMPTY, signature(&truncated).ArgumentType(6));
	EXPECT_EQ(VT_EMPTY, signature(&truncated).DeclaredArgumentType(6));
	const MacroFuncInfoEx shorter{5, 5, extra};
	EXPECT_EQ(VT_EMPTY, signature(&shorter).ArgumentType(5));
}

TEST(CSMacroMgr, TypeInfoRetainsMethodNamesAndArgumentsAfterDispatchReleased)
{
	cxx::com_pointer<ITypeInfo> retained = nullptr;
	DISPID open = DISPID_UNKNOWN;
	{
		auto editor = CWSHIfObj::to_com_pointer(std::make_unique<CEditorIfObj>());
		static_cast<CEditorIfObj*>(editor.GetInterfacePtr())->ReadyMethods(0);
		OLECHAR name[] = L"FileOpen";
		OLECHAR* names[] = { name };
		ASSERT_EQ(S_OK, editor->GetIDsOfNames(IID_NULL, names, 1, LOCALE_USER_DEFAULT, &open));
		ITypeInfo* typeInfo = nullptr;
		ASSERT_EQ(S_OK, editor->GetTypeInfo(0, LOCALE_USER_DEFAULT, &typeInfo));
		retained.Attach(typeInfo, false);
	}

	ASSERT_NE(nullptr, retained.GetInterfacePtr());
	BSTR name = nullptr;
	UINT count = 0;
	ASSERT_EQ(S_OK, retained->GetNames(open, &name, 1, &count));
	EXPECT_EQ(1u, count);
	EXPECT_STREQ(L"FileOpen", name);
	::SysFreeString(name);
	FUNCDESC* descriptor = nullptr;
	ASSERT_EQ(S_OK, retained->GetFuncDesc(static_cast<UINT>(open), &descriptor));
	ASSERT_NE(nullptr, descriptor);
	ASSERT_EQ(5, descriptor->cParams);
	ASSERT_NE(nullptr, descriptor->lprgelemdescParam);
	const auto* arguments = descriptor->lprgelemdescParam;
	EXPECT_EQ(VT_BSTR, arguments[0].tdesc.vt);
	EXPECT_EQ(VT_I4, arguments[1].tdesc.vt);
	EXPECT_EQ(VT_I4, arguments[2].tdesc.vt);
	EXPECT_EQ(VT_BSTR, arguments[3].tdesc.vt);
	EXPECT_EQ(PARAMFLAG_FRETVAL, arguments[4].paramdesc.wParamFlags);
	retained->ReleaseFuncDesc(descriptor);
	EXPECT_EQ(TYPE_E_ELEMENTNOTFOUND, retained->GetFuncDesc(UINT_MAX, &descriptor));
	EXPECT_EQ(nullptr, descriptor);
	EXPECT_EQ(TYPE_E_ELEMENTNOTFOUND, retained->GetNames(DISPID_UNKNOWN, &name, 1, &count));
	EXPECT_EQ(0u, count);
}

TEST(CSMacroMgr, LastScriptReferenceDestroysInterfaceObject)
{
	struct TrackedEditor final : CEditorIfObj {
		explicit TrackedEditor(bool& destroyed) : destroyed_(destroyed) {}
		~TrackedEditor() override { destroyed_ = true; }
	private:
		bool& destroyed_;
	};
	bool destroyed = false;
	auto owner = CWSHIfObj::to_com_pointer(std::make_unique<TrackedEditor>(destroyed));
	auto* retained = owner.GetInterfacePtr();
	retained->AddRef();
	owner = nullptr;
	EXPECT_FALSE(destroyed);
	EXPECT_EQ(0u, retained->Release());
	EXPECT_TRUE(destroyed);
}
