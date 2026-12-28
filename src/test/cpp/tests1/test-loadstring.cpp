/*! @file */
/*
	Copyright (C) 2018-2025, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "CSelectLang.h"
#include "util/module.h"
#include "ScopedLanguageSelection.h"
#include "func/CFuncLookup.h"
#include "senp/SenpManagementService.h"
#include "window/CEditWnd.h"
#include "window/CCustomFrameController.h"
#include "workbench/extensions/BuiltInExtensionLocalization.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

TEST(ModuleVersion, ResourceLookupIsScopedToTheSelectedModuleAndId)
{
	DWORD appMS = 0;
	DWORD appLS = 0;
	GetAppVersionInfo(nullptr, VS_VERSION_INFO, &appMS, &appLS);
	const auto system = ::GetModuleHandleW(L"kernel32.dll");
	ASSERT_NE(nullptr, system);
	DWORD ms = 0;
	DWORD ls = 0;
	GetAppVersionInfo(system, VS_VERSION_INFO, &ms, &ls);
	EXPECT_NE(0u, ms);
	for (const auto module : { system, ::GetModuleHandleW(nullptr) }) {
		ms = ls = 1;
		GetAppVersionInfo(module, 0xffff, &ms, &ls);
		EXPECT_EQ(0u, ms);
		EXPECT_EQ(0u, ls);
	}
	GetAppVersionInfo(nullptr, 0xffff, &ms, &ls);
	EXPECT_EQ(0u, ms);
	EXPECT_EQ(0u, ls);
	GetAppVersionInfo(nullptr, VS_VERSION_INFO, &ms, &ls);
	EXPECT_EQ(appMS, ms);
	EXPECT_EQ(appLS, ls);
}

constexpr std::size_t kLanguageDllNtOffset = 0x80;

void WriteLanguageDll16(std::vector<std::byte>& bytes, std::size_t offset, std::uint16_t value)
{
	bytes[offset] = static_cast<std::byte>(value & 0xff);
	bytes[offset + 1] = static_cast<std::byte>(value >> 8);
}

void WriteLanguageDll32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value)
{
	bytes[offset] = static_cast<std::byte>(value & 0xff);
	bytes[offset + 1] = static_cast<std::byte>((value >> 8) & 0xff);
	bytes[offset + 2] = static_cast<std::byte>((value >> 16) & 0xff);
	bytes[offset + 3] = static_cast<std::byte>((value >> 24) & 0xff);
}

class TemporaryLanguageDllFile final {
public:
	explicit TemporaryLanguageDllFile(std::uint16_t machine)
	{
		std::vector<std::byte> bytes(kLanguageDllNtOffset + 24);
		WriteLanguageDll16(bytes, 0, 0x5a4d); // MZ
		WriteLanguageDll32(bytes, 0x3c, kLanguageDllNtOffset);
		WriteLanguageDll32(bytes, kLanguageDllNtOffset, 0x00004550); // PE\0\0
		WriteLanguageDll16(bytes, kLanguageDllNtOffset + 4, machine);

		wchar_t directory[MAX_PATH]{};
		const DWORD directoryLength = ::GetTempPathW(std::size(directory), directory);
		if (directoryLength == 0 || directoryLength >= std::size(directory)) {
			throw std::runtime_error("GetTempPathW failed");
		}
		wchar_t fileName[MAX_PATH]{};
		if (::GetTempFileNameW(directory, L"skl", 0, fileName) == 0) {
			throw std::runtime_error("GetTempFileNameW failed");
		}
		m_path = fileName;

		std::ofstream file(m_path, std::ios::binary | std::ios::trunc);
		if (!file) {
			throw std::runtime_error("Could not create temporary language DLL");
		}
		file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		if (!file) {
			throw std::runtime_error("Could not write temporary language DLL");
		}
	}

	~TemporaryLanguageDllFile()
	{
		std::error_code error;
		std::filesystem::remove(m_path, error);
	}

	const std::filesystem::path& path() const noexcept { return m_path; }

private:
	std::filesystem::path m_path;
};

std::filesystem::path GetCurrentProcessDirectory()
{
	std::array<wchar_t, 32768> path{};
	const auto length = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
	if (length == 0 || length >= path.size()) {
		throw std::runtime_error("GetModuleFileNameW failed");
	}
	return std::filesystem::path(std::wstring_view(path.data(), length)).parent_path();
}

struct FileMenuLocaleExpectation {
	const wchar_t* dllName;
	const WORD languageId;
	const wchar_t* openFolder;
	const wchar_t* openWorkspace;
	const wchar_t* recentWorkspace;
	const wchar_t* closeFolder;
	const wchar_t* closeWorkspace;
};

struct WorkbenchScmLocaleExpectation {
	const wchar_t* const dllName{};
	std::array<const wchar_t*, 5> strings;
};

struct WorkbenchExtensionsLocaleExpectation {
	const wchar_t* const dllName{};
	std::array<const wchar_t*, 46> strings;
};

constexpr std::array<UINT, 5> kWorkbenchScmStringResourceIds = {
	STR_WORKBENCH_GIT_EMPTY_WORKBENCH,
	STR_WORKBENCH_SCM_REPOSITORIES_TITLE,
	STR_WORKBENCH_SCM_CHANGES_TITLE,
	STR_WORKBENCH_SCM_GRAPH_TITLE,
	STR_WORKBENCH_SCM_GRAPH_UNAVAILABLE,
};

constexpr std::array<UINT, 46> kWorkbenchExtensionsStringResourceIds = {
	STR_WORKBENCH_EXTENSIONS_TITLE,
	STR_WORKBENCH_COMMAND_EXTENSIONS,
	STR_WORKBENCH_EXTENSIONS_INSTALL_FROM_SENP,
	STR_WORKBENCH_EXTENSIONS_INSTALL,
	STR_WORKBENCH_EXTENSIONS_UNINSTALL,
	STR_WORKBENCH_EXTENSIONS_STATUS_INVALID,
	STR_WORKBENCH_EXTENSIONS_STATUS_INCOMPATIBLE,
	STR_WORKBENCH_EXTENSIONS_STATUS_UNSUPPORTED,
	STR_WORKBENCH_EXTENSIONS_STATUS_CONFLICT,
	STR_WORKBENCH_EXTENSIONS_STATUS_BUILT_IN,
	STR_WORKBENCH_EXTENSIONS_STATUS_ENABLED,
	STR_WORKBENCH_EXTENSIONS_STATUS_DISABLED,
	STR_WORKBENCH_EXTENSIONS_EMPTY,
	STR_WORKBENCH_EXTENSIONS_INSTALL_FAILED,
	STR_WORKBENCH_EXTENSIONS_UNINSTALL_FAILED,
	STR_WORKBENCH_EXTENSIONS_DEVELOPER_WARNING_TITLE,
	STR_WORKBENCH_EXTENSIONS_DEVELOPER_WARNING,
	STR_WORKBENCH_EXTENSIONS_PACKAGE_REJECTED,
	STR_WORKBENCH_EXTENSIONS_DROP_UNSUPPORTED_TITLE,
	STR_WORKBENCH_EXTENSIONS_DROP_UNSUPPORTED,
	STR_WORKBENCH_EXTENSIONS_DROP_TOO_MANY_TITLE,
	STR_WORKBENCH_EXTENSIONS_DROP_TOO_MANY,
	STR_WORKBENCH_EXTENSIONS_SENP_FILTER,
	STR_WORKBENCH_EXTENSIONS_BUILTIN_INSTALL_FAILED,
	STR_WORKBENCH_EXTENSIONS_BUILTIN_UNINSTALL_FAILED,
	STR_WORKBENCH_EXTENSIONS_DROP_READ_FAILED,
	STR_SENP_CONFIGURATION_LANGUAGE_BASICS_NAME,
	STR_SENP_CONFIGURATION_LANGUAGE_BASICS_DESCRIPTION,
	STR_SENP_CORE_LANGUAGE_BASICS_NAME,
	STR_SENP_CORE_LANGUAGE_BASICS_DESCRIPTION,
	STR_SENP_DATABASE_LANGUAGE_BASICS_NAME,
	STR_SENP_DATABASE_LANGUAGE_BASICS_DESCRIPTION,
	STR_SENP_INDENT_RAINBOW_NAME,
	STR_SENP_INDENT_RAINBOW_DESCRIPTION,
	STR_SENP_INFRASTRUCTURE_LANGUAGE_BASICS_NAME,
	STR_SENP_INFRASTRUCTURE_LANGUAGE_BASICS_DESCRIPTION,
	STR_SENP_LEGACY_LANGUAGE_BASICS_NAME,
	STR_SENP_LEGACY_LANGUAGE_BASICS_DESCRIPTION,
	STR_SENP_SHELL_LANGUAGE_BASICS_NAME,
	STR_SENP_SHELL_LANGUAGE_BASICS_DESCRIPTION,
	STR_SENP_GITHUB_ACTIONS_NAME,
	STR_SENP_GITHUB_ACTIONS_DESCRIPTION,
	STR_SENP_GITHUB_PULL_REQUESTS_NAME,
	STR_SENP_GITHUB_PULL_REQUESTS_DESCRIPTION,
	STR_SENP_PROJECTS_NAME,
	STR_SENP_PROJECTS_DESCRIPTION,
};

//! This is the complete function-code surface of the File menu's v8 default,
//! including its ordinary submenu labels and special recent projections.
constexpr std::array<int, 41> kV8FileMenuFunctionCodes = {
	F_FILE_TOPMENU,
	F_FILENEW,
	F_FILENEW_NEWWINDOW,
	F_FILEOPEN,
	F_OPEN_WORKSPACE_FOLDER,
	F_OPEN_WORKSPACE,
	F_FILE_OPENRECENT_SUBMENU,
	F_RECENT_WORKSPACE_LIST,
	F_ADD_FOLDER_TO_WORKSPACE,
	F_SAVE_WORKSPACE_AS,
	F_DUPLICATE_WORKSPACE,
	F_FILESAVE,
	F_FILESAVEAS_DIALOG,
	F_FILESAVEALL,
	F_CLOSE_ACTIVE_EDITOR,
	F_CLOSE_WORKSPACE,
	F_WINCLOSE,
	F_EXITALL,
	F_FILESAVECLOSE,
	F_FILECLOSE,
	F_FILECLOSE_OPEN,
	F_FILE_REOPEN_SUBMENU,
	F_FILE_REOPEN,
	F_FILE_REOPEN_SJIS,
	F_FILE_REOPEN_JIS,
	F_FILE_REOPEN_EUC,
	F_FILE_REOPEN_LATIN1,
	F_FILE_REOPEN_UNICODE,
	F_FILE_REOPEN_UNICODEBE,
	F_FILE_REOPEN_UTF8,
	F_FILE_REOPEN_CESU8,
	F_FILE_REOPEN_UTF7,
	F_PRINT,
	F_PRINT_PREVIEW,
	F_PRINT_PAGESETUP,
	F_PROPERTY_FILE,
	F_BROWSE,
	F_FILE_RCNTFLDR_SUBMENU,
	F_FOLDER_USED_RECENTLY,
	F_GROUPCLOSE,
	F_EXITALLEDITORS,
};

std::wstring ResolveFileMenuFunctionName(const CFuncLookup& lookup, int functionCode)
{
	std::array<wchar_t, 256> buffer{};
	(void)lookup.Funccode2Name(functionCode, buffer.data(), buffer.size());
	return buffer.data();
}

} // namespace

TEST(CSelectLang, test001)
{
	// 強制的に初期化前状態にする
	CSelectLang::ResetLanguageEnvironment();

	EXPECT_THAT(CSelectLang::getLangRsrcInstance(), NotNull());
	EXPECT_THAT(CSelectLang::getDefaultLangId(), 0x0411);
	EXPECT_THAT(CSelectLang::getDefaultLangString(), StrEq(L"Japanese"));
	EXPECT_THAT(CSelectLang::GetLangInfo(), IsEmpty());
}

TEST(CSelectLang, ReinitializingReleasesTheSelectedLanguage)
{
	tests1::ScopedLanguageSelection restore;
	CSelectLang::InitializeLanguageEnvironment();
	CSelectLang::ChangeLang(L"sakura_lang_en_US.dll");
	ASSERT_EQ(0x0409, CSelectLang::getDefaultLangId());
	EXPECT_EQ(::GetModuleHandleW(nullptr), CSelectLang::InitializeLanguageEnvironment());
	EXPECT_EQ(0u, CSelectLang::SelectedIndex());
	EXPECT_EQ(0x0411, CSelectLang::getDefaultLangId());
	EXPECT_THROW(CSelectLang::GetLangInfo(CSelectLang::GetLangInfo().size()), std::out_of_range);
}

TEST(CSelectLang, test002)
{
	// 初期化する
	CSelectLang::InitializeLanguageEnvironment();

	EXPECT_THAT(CSelectLang::GetLangInfo().size(), Ge(size_t(1)));

	CSelectLang::ChangeLang(L"sakura_lang_en_US.dll");

	EXPECT_THAT(CSelectLang::getLangRsrcInstance(), NotNull());
	EXPECT_THAT(CSelectLang::getDefaultLangId(), 0x0409);
	EXPECT_THAT(CSelectLang::getDefaultLangString(), StrEq(L"English (United States)"));
	EXPECT_THAT(CSelectLang::GetLangInfo(1).GetDllName(), StrEq(L"sakura_lang_en_US.dll"));
	EXPECT_THAT(CSelectLang::GetLangInfo(1).GetLangName(), StrEq(L"English (United States)"));

	CSelectLang::ChangeLang(L"");

	EXPECT_THAT(CSelectLang::getLangRsrcInstance(), NotNull());
	EXPECT_THAT(CSelectLang::getDefaultLangId(), 0x0411);
	EXPECT_THAT(CSelectLang::getDefaultLangString(), StrEq(L"Japanese"));
	EXPECT_THAT(CSelectLang::GetLangInfo(0).GetDllName(), StrEq(L""));
	EXPECT_THAT(CSelectLang::GetLangInfo(0).GetLangName(), StrEq(L"Japanese"));

	// 強制的に初期化前状態にする
	CSelectLang::ResetLanguageEnvironment();
}

TEST(CSelectLang, RejectsI386ResourceDllBeforeLoad)
{
	TemporaryLanguageDllFile file(IMAGE_FILE_MACHINE_I386);
	CSelectLang::SSelLangInfo language(file.path());

	::SetLastError(ERROR_SUCCESS);
	EXPECT_FALSE(language.Load());
	EXPECT_EQ(ERROR_EXE_MACHINE_TYPE_MISMATCH, ::GetLastError());
}

TEST(CSelectLang, MissingResourceDllRetainsLoadFailure)
{
	CSelectLang::SSelLangInfo language(L"sakura_lang_not_present.dll");

	::SetLastError(ERROR_SUCCESS);
	EXPECT_FALSE(language.Load());
	EXPECT_NE(ERROR_EXE_MACHINE_TYPE_MISMATCH, ::GetLastError());
}

TEST(CSelectLang, RejectedLanguageIdReleasesResourceMapping)
{
	TemporaryLanguageDllFile file(IMAGE_FILE_MACHINE_AMD64);
	const auto source = GetExeFileName().replace_filename(L"sakura_lang_en_US.dll");
	ASSERT_TRUE(::CopyFileW(source.c_str(), file.path().c_str(), FALSE));
	CSelectLang::SSelLangInfo language(file.path(), 0); // The copied resource declares 0x0409.
	for (int iteration = 0; iteration < 32; ++iteration) {
		EXPECT_THROW(language.Load(), std::out_of_range);
		EXPECT_STREQ(L"", language.GetLangName());
		EXPECT_EQ(nullptr, language.Module());
	}
	// A data-file resource mapping keeps an exclusive writer from opening it.
	const HANDLE writer = ::CreateFileW(file.path().c_str(), GENERIC_READ | GENERIC_WRITE,
		0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	ASSERT_NE(INVALID_HANDLE_VALUE, writer) << ::GetLastError();
	EXPECT_TRUE(::CloseHandle(writer));
}

TEST(CSelectLang, RepeatedLoadAndUnloadReleaseResourceMapping)
{
	TemporaryLanguageDllFile file(IMAGE_FILE_MACHINE_AMD64);
	const auto source = GetExeFileName().replace_filename(L"sakura_lang_en_US.dll");
	ASSERT_TRUE(::CopyFileW(source.c_str(), file.path().c_str(), FALSE));
	CSelectLang::SSelLangInfo language(file.path(), 0x0409);
	for (int iteration = 0; iteration < 32; ++iteration) {
		ASSERT_TRUE(language.Load());
		ASSERT_NE(nullptr, language.Module());
		ASSERT_TRUE(language.Load()); // Replacing a loaded module releases its old reference.
		language.Unload();
		EXPECT_EQ(nullptr, language.Module());
	}
	const HANDLE writer = ::CreateFileW(file.path().c_str(), GENERIC_READ | GENERIC_WRITE,
		0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	ASSERT_NE(INVALID_HANDLE_VALUE, writer) << ::GetLastError();
	EXPECT_TRUE(::CloseHandle(writer));
}

/*!
 * @brief リソース文字列の読込テスト
 *
 * tests1.exeに埋め込んだsakura_rc.rcの値を読み込めるかチェックするテスト。
 */
TEST(LoadStringW, LoadStringResource001)
{
	// リソースから言語識別子のIDを読み取る
	// ここのリソース文字列値は、言語選択のキーなので変更してはならない。
	EXPECT_THAT(LS(STR_SELLANG_LANGID), StrEq(L"0x0411"));

	// リソースから選択中言語のラベル文字列を読み取る
	// これは共通設定の選択中言語のとこに表示するラベル文字列。
	// 古いWindows APIが言語表示名を提供してなかったことに起因するリソース。
	EXPECT_THAT(LS(STR_SELLANG_NAME), StrEq(L"Japanese"));
}

TEST(LoadStringW, LoadStringResource002)
{
	// ロケールを設定
	::SetThreadUILanguage(MAKELANGID(LANG_JAPANESE, SUBLANG_JAPANESE_JAPAN));

	EXPECT_THAT(cxx::load_string_as_acp(STR_SELLANG_LANGID), StrEq("0x0411"));
	EXPECT_THAT(cxx::load_string_as_acp(STR_SELLANG_NAME), StrEq("Japanese"));
	EXPECT_THAT(cxx::load_string_as_acp(F_FILENEW), StrEq("新規作成"));
}

TEST(LoadStringW, LoadStringResource100)
{
	// ID範囲を越える値を指定した場合は例外が発生する
	EXPECT_ANY_THROW(cxx::load_string(std::numeric_limits<WORD>::max() + 1));
}

TEST(LoadStringW, LoadStringResource101)
{
	// 対応する文字列リソースが存在しない機能IDを指定
	EXPECT_THAT(LS(F_EXPANDPARAMETER), StrEq(L""));
}

TEST(CSelectLang, MissingStringReturnsEmpty)
{
	EXPECT_TRUE(CSelectLang::LoadStringW(F_EXPANDPARAMETER).empty());
}

TEST(FileMenuLocalization, AllV8FileFunctionNamesResolveFromEachSelectedRuntimeResource)
{
	tests1::ScopedLanguageSelection restoreLanguage;
	const auto resourceDirectory = GetCurrentProcessDirectory();
	ASSERT_TRUE(std::filesystem::is_regular_file(resourceDirectory / L"sakura_lang_en_US.dll"))
		<< "build-sln must stage sakura_lang_en_US.dll beside tests1.exe";
	ASSERT_TRUE(std::filesystem::is_regular_file(resourceDirectory / L"sakura_lang_zh_CN.dll"))
		<< "build-sln must stage sakura_lang_zh_CN.dll beside tests1.exe";

	CSelectLang::InitializeLanguageEnvironment();
	const std::array locales = {
		FileMenuLocaleExpectation{ L"", MAKELANGID(LANG_JAPANESE, SUBLANG_JAPANESE_JAPAN),
			L"フォルダーを開く...", L"ファイルからワークスペースを開く...", L"最近使用したフォルダーまたはワークスペース", L"フォルダーを閉じる", L"ワークスペースを閉じる" },
		FileMenuLocaleExpectation{ L"sakura_lang_en_US.dll", MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
			L"Open Folder...", L"Open Workspace from File...", L"Recently Opened Folder or Workspace", L"Close Folder", L"Close Workspace" },
		FileMenuLocaleExpectation{ L"sakura_lang_zh_CN.dll", MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED),
			L"打开文件夹...", L"从文件打开工作区...", L"最近打开的文件夹或工作区", L"关闭文件夹", L"关闭工作区" },
	};
	CFuncLookup lookup;
	for (const auto& locale : locales) {
		SCOPED_TRACE(locale.dllName);
		CSelectLang::ChangeLang(locale.dllName);
		ASSERT_EQ(locale.languageId, CSelectLang::getDefaultLangId());

		for (const int functionCode : kV8FileMenuFunctionCodes) {
			SCOPED_TRACE(functionCode);
			std::wstring directResource;
			try {
				directResource = CSelectLang::LoadStringW(static_cast<UINT>(functionCode));
			}
			catch (const std::out_of_range&) {
				ADD_FAILURE() << "selected language resource is missing File-menu function code " << functionCode;
				continue;
			}
			EXPECT_FALSE(directResource.empty());
			const auto menuName = ResolveFileMenuFunctionName(lookup, functionCode);
			EXPECT_EQ(directResource, menuName);
			EXPECT_NE(L"-- undefined name --", menuName);
		}

		EXPECT_EQ(locale.openFolder, ResolveFileMenuFunctionName(lookup, F_OPEN_WORKSPACE_FOLDER));
		EXPECT_EQ(locale.openWorkspace, ResolveFileMenuFunctionName(lookup, F_OPEN_WORKSPACE));
		EXPECT_EQ(locale.recentWorkspace, ResolveFileMenuFunctionName(lookup, F_RECENT_WORKSPACE_LIST));
		EXPECT_EQ(locale.closeFolder, CSelectLang::LoadStringW(STR_CLOSE_FOLDER));
		EXPECT_EQ(locale.closeWorkspace, CSelectLang::LoadStringW(
			CEditWnd::CloseWorkspaceMenuLabelResource(config::EWorkspaceKind::Workspace)));
		EXPECT_EQ(STR_CLOSE_FOLDER, CEditWnd::CloseWorkspaceMenuLabelResource(config::EWorkspaceKind::Folder));
		EXPECT_EQ(0U, CEditWnd::CloseWorkspaceMenuLabelResource(config::EWorkspaceKind::Empty));
	}
}

TEST(WorkbenchScmLocalization, AllSelectedRuntimeResourcesContainLocalizedScmViewStrings)
{
	tests1::ScopedLanguageSelection restoreLanguage;
	const auto resourceDirectory = GetCurrentProcessDirectory();
	ASSERT_TRUE(std::filesystem::is_regular_file(resourceDirectory / L"sakura_lang_en_US.dll"));
	ASSERT_TRUE(std::filesystem::is_regular_file(resourceDirectory / L"sakura_lang_zh_CN.dll"));

	CSelectLang::InitializeLanguageEnvironment();
	const std::array locales = {
		WorkbenchScmLocaleExpectation{ L"", {
			L"Git の機能を使用するには、Git リポジトリを含むフォルダーを開くか、URL から複製してください。", L"リポジトリ", L"変更", L"グラフ", L"グラフ ビューはまだ利用できません。" } },
		WorkbenchScmLocaleExpectation{ L"sakura_lang_en_US.dll", {
			L"In order to use Git features, you can open a folder containing a Git repository or clone from a URL.", L"Repositories", L"Changes", L"Graph", L"The Graph view is not available yet." } },
		WorkbenchScmLocaleExpectation{ L"sakura_lang_zh_CN.dll", {
			L"若要使用 Git 功能，可以打开包含 Git 存储库的文件夹或从 URL 克隆。", L"存储库", L"更改", L"图形", L"图形视图尚不可用。" } },
	};

	for (const auto& locale : locales) {
		SCOPED_TRACE(locale.dllName);
		CSelectLang::ChangeLang(locale.dllName);
		for (size_t index = 0; index < kWorkbenchScmStringResourceIds.size(); ++index) {
			const UINT resourceId = kWorkbenchScmStringResourceIds[index];
			SCOPED_TRACE(resourceId);
			try {
				const auto resource = cxx::load_string(
					resourceId, std::optional<HMODULE>{ CSelectLang::getLangRsrcInstance() });
				EXPECT_EQ(locale.strings[index], resource);
			}
			catch (const std::out_of_range&) {
				ADD_FAILURE() << "selected language resource is missing Workbench SCM string " << resourceId;
			}
		}
	}
}

TEST(WorkbenchExtensionsLocalization, AllSelectedRuntimeResourcesContainLocalizedExtensionStrings)
{
	tests1::ScopedLanguageSelection restoreLanguage;
	const auto resourceDirectory = GetCurrentProcessDirectory();
	ASSERT_TRUE(std::filesystem::is_regular_file(resourceDirectory / L"sakura_lang_en_US.dll"));
	ASSERT_TRUE(std::filesystem::is_regular_file(resourceDirectory / L"sakura_lang_zh_CN.dll"));

	CSelectLang::InitializeLanguageEnvironment();
	const std::array locales = {
		WorkbenchExtensionsLocaleExpectation{ L"", {
			L"拡張機能", L"拡張機能の表示", L"SENP パッケージからインストール...", L"インストール", L"アンインストール",
			L"エラー", L"互換性のないランタイム", L"このウィンドウではサポートされていません", L"競合",
			L"組み込み", L"有効", L"無効", L"拡張機能はありません。", L"拡張機能のインストールに失敗しました",
			L"拡張機能のアンインストールに失敗しました", L"開発用 SENP パッケージのインストール",
			L"開発用 .senp パッケージは発行元による信頼確認がありません。\n\n[はい]: インストールして有効化します。\n[いいえ]: 無効な状態でインストールします。\n[キャンセル]: 何もしません。",
			L"SENP パッケージが拒否されました。", L"サポートされていないドロップ",
			L"拡張機能ビューには通常の .senp ファイルだけをドロップできます。パッケージはインストールされていません。", L"パッケージが多すぎます",
			L"一度にドロップしてインストールできる .senp パッケージは 16 個までです。パッケージはインストールされていません。",
			L"Sakura 拡張機能パッケージ (*.senp)", L"組み込み SENP 拡張機能をインストールできませんでした。",
			L"組み込み SENP 拡張機能をアンインストールできませんでした。",
			L"ドロップされたファイルを読み取れませんでした。パッケージはインストールされていません。",
			L"設定およびビルド言語の基本",
			L"INI/プロパティ、環境変数ファイル、Makefile、CMake、TOML、および一般的なアプリケーション設定ファイルの構文を強調表示します。",
			L"コア言語の基本", L"広く使われているプログラミング、Web、データ、およびスクリプト言語向けの組み込み TextMate 構文強調表示です。",
			L"データベース言語の基本", L"SQL、Oracle PL/SQL と SQL*Plus、およびデータベース設定の構文を強調表示します。",
			L"インデント レインボー", L"アクティブなエディターのインデント レベルを色分けします。",
			L"インフラストラクチャ言語の基本",
			L"Docker、Terraform/HCL、Bicep、CloudFormation、AWS CDK、Kubernetes、Helm、および CI 設定の構文を強調表示します。",
			L"レガシー言語の基本", L"Perl、COBOL、および固定形式/自由形式の Fortran の構文を強調表示します。",
			L"シェル言語の基本", L"sh、Bash、zsh、ksh、csh、tcsh、および PowerShell の構文を強調表示します。",
			L"GitHub Actions", L"リポジトリのワークフローと、ワークフロー実行の各試行を参照します。",
			L"GitHub の Issue とプル リクエスト", L"リポジトリの Issue とプル リクエストを参照します。",
			L"プロジェクト",
			L"保存したフォルダーとワークスペースのプロジェクトを一覧表示し、Git 作業ツリーへ移動できます。" } },
		WorkbenchExtensionsLocaleExpectation{ L"sakura_lang_en_US.dll", {
			L"Extensions", L"Show Extensions", L"Install from .senp...", L"Install", L"Uninstall", L"Error",
			L"Incompatible runtime", L"Unsupported in this window", L"Conflict", L"Built-in", L"Enabled",
			L"Disabled", L"No extensions.", L"Extension install failed", L"Extension uninstall failed",
			L"Install Developer SENP Package", L"Developer .senp packages are not publisher-trusted.\n\nYes: install and enable it.\nNo: install it disabled.\nCancel: do nothing.",
			L"The SENP package was rejected.", L"Unsupported drop", L"Only regular .senp files can be dropped on the Extensions view. No packages were installed.",
			L"Too many packages", L"At most 16 .senp packages can be installed in one drop. No packages were installed.",
			L"Sakura extension package (*.senp)", L"The built-in SENP extension could not be installed.",
			L"The built-in SENP extension could not be uninstalled.",
			L"The dropped files could not be read. No packages were installed.",
			L"Configuration and Build Language Basics",
			L"Syntax highlighting for INI/properties, environment files, Makefiles, CMake, TOML, and common application configuration files.",
			L"Core Language Basics", L"Built-in TextMate syntax highlighting for widely used programming, web, data, and scripting languages.",
			L"Database Language Basics", L"SQL, Oracle PL/SQL and SQL*Plus, and database configuration syntax highlighting.",
			L"Indent Rainbow", L"Colors indentation levels in the active editor.", L"Infrastructure Language Basics",
			L"Docker, Terraform/HCL, Bicep, CloudFormation, AWS CDK, Kubernetes, Helm, and CI configuration syntax highlighting.",
			L"Legacy Language Basics", L"Syntax highlighting for Perl, COBOL, and fixed/free-form Fortran.",
			L"Shell Language Basics", L"Syntax highlighting for sh, Bash, zsh, ksh, csh, tcsh, and PowerShell.",
			L"GitHub Actions", L"Browse repository workflows and run attempts.",
			L"GitHub Issues and Pull Requests", L"Browse repository issues and pull requests.",
			L"Projects", L"Lists saved Folder and Workspace projects with bounded Git worktree navigation." } },
		WorkbenchExtensionsLocaleExpectation{ L"sakura_lang_zh_CN.dll", {
			L"扩展", L"显示扩展", L"从 .senp 安装...", L"安装", L"卸载", L"错误",
			L"不兼容的运行时", L"此窗口不支持", L"冲突", L"内置", L"已启用", L"已禁用", L"没有扩展。",
			L"扩展安装失败", L"扩展卸载失败", L"安装开发者 SENP 包",
			L"开发者 .senp 包未经发布者信任验证。\n\n是: 安装并启用。\n否: 安装但保持禁用。\n取消: 不执行任何操作。",
			L"SENP 包被拒绝。", L"不支持的拖放", L"只能将普通 .senp 文件拖放到扩展视图。未安装任何包。", L"包过多",
			L"一次拖放最多可以安装 16 个 .senp 包。未安装任何包。",
			L"Sakura 扩展包 (*.senp)", L"无法安装内置 SENP 扩展。", L"无法卸载内置 SENP 扩展。",
			L"无法读取拖放的文件。未安装任何包。", L"配置和构建语言基础",
			L"为 INI/属性、环境文件、Makefile、CMake、TOML 和常见应用程序配置文件提供语法高亮。",
			L"核心语言基础", L"为常用编程、Web、数据和脚本语言提供内置 TextMate 语法高亮。",
			L"数据库语言基础", L"为 SQL、Oracle PL/SQL 和 SQL*Plus 以及数据库配置提供语法高亮。",
			L"缩进彩虹", L"为活动编辑器中的缩进级别着色。", L"基础设施语言基础",
			L"为 Docker、Terraform/HCL、Bicep、CloudFormation、AWS CDK、Kubernetes、Helm 和 CI 配置提供语法高亮。",
			L"传统语言基础", L"为 Perl、COBOL 以及固定/自由格式 Fortran 提供语法高亮。",
			L"Shell 语言基础", L"为 sh、Bash、zsh、ksh、csh、tcsh 和 PowerShell 提供语法高亮。",
			L"GitHub Actions", L"浏览存储库的工作流以及工作流运行的各次尝试。",
			L"GitHub 问题和拉取请求", L"浏览存储库的问题和拉取请求。",
			L"项目", L"列出已保存的文件夹和工作区项目，并可导航到 Git 工作树。" } },
	};

	for (const auto& locale : locales) {
		SCOPED_TRACE(locale.dllName);
		CSelectLang::ChangeLang(locale.dllName);
		for (size_t index = 0; index < kWorkbenchExtensionsStringResourceIds.size(); ++index) {
			const UINT resourceId = kWorkbenchExtensionsStringResourceIds[index];
			SCOPED_TRACE(resourceId);
			try {
				const auto resource = cxx::load_string(
					resourceId, std::optional<HMODULE>{ CSelectLang::getLangRsrcInstance() });
				EXPECT_EQ(locale.strings[index], resource);
			}
			catch (const std::out_of_range&) {
				ADD_FAILURE() << "selected language resource is missing Workbench Extensions string " << resourceId;
			}
		}
	}
}

//! A built-in added to the embedded catalog without a localization row shows its
//! English manifest text in every language (#336), so the two tables are tied here.
TEST(WorkbenchExtensionsLocalization, EveryEmbeddedBuiltInIsLocalizedInEachSelectedRuntimeResource)
{
	tests1::ScopedLanguageSelection restoreLanguage;
	const auto resourceDirectory = GetCurrentProcessDirectory();
	ASSERT_TRUE(std::filesystem::is_regular_file(resourceDirectory / L"sakura_lang_en_US.dll"));
	ASSERT_TRUE(std::filesystem::is_regular_file(resourceDirectory / L"sakura_lang_zh_CN.dll"));

	const auto extensionIds = senp::EmbeddedBuiltInExtensionIds();
	ASSERT_FALSE(extensionIds.empty());

	// Non-empty text would also accept English copied into another language, so each
	// row's strings must be pinned verbatim per language in the test above as well.
	for (const auto extensionId : extensionIds) {
		SCOPED_TRACE(std::wstring(extensionId));
		const auto localization = workbench::extensions::FindBuiltInLocalization(extensionId);
		if (!localization) {
			continue;
		}
		for (const UINT resourceId : { localization->displayName, localization->description }) {
			EXPECT_TRUE(std::ranges::find(kWorkbenchExtensionsStringResourceIds, resourceId)
				!= kWorkbenchExtensionsStringResourceIds.end())
				<< "built-in string " << resourceId << " has no pinned text per language";
		}
	}

	CSelectLang::InitializeLanguageEnvironment();
	for (const auto* dllName : { L"", L"sakura_lang_en_US.dll", L"sakura_lang_zh_CN.dll" }) {
		SCOPED_TRACE(dllName);
		CSelectLang::ChangeLang(dllName);
		// ChangeLang ignores a DLL that failed to load, which would leave Japanese
		// selected and test it again under this language's name.
		ASSERT_EQ(std::wstring(dllName),
			std::wstring(CSelectLang::GetLangInfo(CSelectLang::SelectedIndex()).GetDllName()));
		for (const auto extensionId : extensionIds) {
			const std::wstring id(extensionId);
			SCOPED_TRACE(id);
			const auto localization = workbench::extensions::FindBuiltInLocalization(extensionId);
			if (!localization) {
				ADD_FAILURE() << "embedded built-in has no localization row";
				continue;
			}
			for (const UINT resourceId : { localization->displayName, localization->description }) {
				SCOPED_TRACE(resourceId);
				try {
					const auto resource = cxx::load_string(
						resourceId, std::optional<HMODULE>{ CSelectLang::getLangRsrcInstance() });
					EXPECT_FALSE(resource.empty());
				}
				catch (const std::out_of_range&) {
					ADD_FAILURE() << "selected language resource is missing the built-in string";
				}
			}
		}
	}
}

TEST(FileMenuLocalization, LegacyMissingFunctionUsesTheSelectedLocaleUndefinedResource)
{
	tests1::ScopedLanguageSelection restoreLanguage;
	const auto resourceDirectory = GetCurrentProcessDirectory();
	ASSERT_TRUE(std::filesystem::is_regular_file(resourceDirectory / L"sakura_lang_en_US.dll"));
	ASSERT_TRUE(std::filesystem::is_regular_file(resourceDirectory / L"sakura_lang_zh_CN.dll"));
	CSelectLang::InitializeLanguageEnvironment();
	CFuncLookup lookup;
	for (const auto* dllName : { L"", L"sakura_lang_en_US.dll", L"sakura_lang_zh_CN.dll" }) {
		SCOPED_TRACE(dllName);
		CSelectLang::ChangeLang(dllName);
		const auto expectedUndefinedName = CSelectLang::LoadStringW(static_cast<UINT>(F_DISABLE));
		std::array<wchar_t, 256> name{};
		EXPECT_FALSE(lookup.Funccode2Name(F_EXPANDPARAMETER, name.data(), name.size()));
		EXPECT_EQ(expectedUndefinedName, name.data());
		EXPECT_STRNE(L"-- undefined name --", name.data());
	}
}

TEST(NativeHostLocalization, SelectedResourceModulesContainEveryHostLabel)
{
	tests1::ScopedLanguageSelection restoreLanguage;
	CSelectLang::InitializeLanguageEnvironment();
	const std::array resourceIds = {
		STR_EXPLORER_DELETE_CONFIRM_TRASH_FILE,
		STR_EXPLORER_DELETE_CONFIRM_TRASH_FOLDER,
		STR_EXPLORER_DELETE_CONFIRM_PERMANENT_FILE,
		STR_EXPLORER_DELETE_CONFIRM_PERMANENT_FOLDER,
		STR_EXPLORER_DELETE_CONFIRM_TRASH_DETAIL,
		STR_EXPLORER_DELETE_CONFIRM_PERMANENT_DETAIL,
		STR_EXPLORER_DELETE_CONFIRM_TRASH_BUTTON,
		STR_EXPLORER_DELETE_CONFIRM_DELETE_BUTTON,
		STR_EXPLORER_DELETE_CONFIRM_TRASH_FAILED,
		STR_WORKBENCH_TREE_LOADING,
		STR_WORKBENCH_TREE_LOAD_MORE,
		STR_WORKBENCH_TREE_RETRY,
		STR_WORKBENCH_TREE_NO_ITEMS,
		STR_WORKBENCH_TREE_NOT_LOADED,
		STR_WORKBENCH_TREE_PROVIDER_UNAVAILABLE,
		STR_WORKBENCH_TREE_FAIL_PROVIDER_BUSY,
		STR_WORKBENCH_TREE_FAIL_PROVIDER_UNAVAILABLE,
		STR_WORKBENCH_TREE_FAIL_INVALID_REQUEST_IDENTITY,
		STR_WORKBENCH_TREE_FAIL_REQUEST_TIMED_OUT,
		STR_WORKBENCH_TREE_FAIL_INVALID_PAGE,
		STR_WORKBENCH_TREE_FAIL_PROVIDER_TIMED_OUT,
		STR_WORKBENCH_TREE_FAIL_CANCELLED,
		STR_WORKBENCH_TREE_FAIL_LOAD_FAILED,
		STR_WORKBENCH_TREE_FAIL_STALE_LISTING,
		STR_WORKBENCH_TREE_FAIL_REPEATED_CURSOR,
		STR_WORKBENCH_TREE_FAIL_DUPLICATE_IDENTITY,
		STR_WORKBENCH_TREE_FAIL_MOVED_IDENTITY,
		STR_WORKBENCH_TREE_FAIL_LIMIT_REACHED,
		STR_WORKBENCH_TREE_TOKEN_ACCESS_DENIED,
		STR_WORKBENCH_TREE_TOKEN_NOT_FOUND,
		STR_WORKBENCH_TREE_TOKEN_TOO_LARGE,
		STR_WORKBENCH_TREE_TOKEN_UNREADABLE,
		STR_WORKBENCH_TREE_TOKEN_RATE_LIMITED,
		STR_WORKBENCH_TREE_TOKEN_INVALID_REQUEST,
		STR_WORKBENCH_TREE_TOKEN_TOOL_UNAVAILABLE,
		STR_WORKBENCH_TREE_TOKEN_UNSUPPORTED_VERSION,
		STR_WORKBENCH_ACTIVITY_ADDITIONAL_VIEWS,
		STR_WORKBENCH_VIEW_GITHUB_CLI_MISSING,
		STR_WORKBENCH_VIEW_GITHUB_CLI_UNTRUSTED,
		STR_WORKBENCH_VIEW_GITHUB_CLI_PROBE_FAILED,
		STR_WORKBENCH_VIEW_GITHUB_CLI_SIGN_IN,
		STR_WORKBENCH_VIEW_GITHUB_CLI_REAUTH,
		STR_WORKBENCH_VIEW_GITHUB_CLI_CHECKING,
		STR_WORKBENCH_TREE_TOKEN_TIMED_OUT,
		STR_WORKBENCH_TREE_TOKEN_CANCELLED,
		STR_WORKBENCH_TREE_TOKEN_FAILED,
		STR_WORKBENCH_TREE_TOKEN_PAGE_UNAVAILABLE,
		STR_WORKBENCH_TREE_TOKEN_RESOURCE_UNAVAILABLE,
		STR_WORKBENCH_TREE_TOKEN_CONTROL_UNAVAILABLE,
		STR_WORKBENCH_TREE_TOKEN_READ_REFUSED,
		STR_WORKBENCH_TREE_TOKEN_CONTROL_BUSY,
		STR_WORKBENCH_VIEW_NOT_ACTIVE,
		STR_WORKBENCH_VIEW_WAITING_ACTIVATION,
		STR_WORKBENCH_VIEW_ACTIVATING,
		STR_WORKBENCH_VIEW_NO_PROVIDER,
		STR_WORKBENCH_VIEW_ACTIVATION_FAILED,
		STR_WORKBENCH_VIEW_ACTIVATION_BUSY,
		STR_WORKBENCH_VIEW_UNSUPPORTED,
		STR_WORKBENCH_VIEW_DISABLED,
		STR_WORKBENCH_VIEW_STOPPED,
		STR_WORKBENCH_VIEW_UNAVAILABLE,
		STR_WORKBENCH_DOCUMENT_NO_CONTENT,
		STR_WORKBENCH_DOCUMENT_LOADING,
		STR_WORKBENCH_DOCUMENT_LOAD_FAILED,
		STR_WORKBENCH_DOCUMENT_EXPIRED,
		STR_WORKBENCH_DOCUMENT_CLOSED,
		STR_WORKBENCH_DOCUMENT_UNAVAILABLE,
		STR_WORKBENCH_DOCUMENT_FIND_PLACEHOLDER,
		STR_WORKBENCH_DOCUMENT_FIND_MATCH,
		STR_WORKBENCH_DOCUMENT_FIND_WRAPPED,
		STR_WORKBENCH_DOCUMENT_FIND_NO_RESULTS,
		STR_WORKBENCH_DOCUMENT_FIND_INVALID,
		STR_WORKBENCH_DOCUMENT_FIND_UNAVAILABLE,
		STR_WORKBENCH_DOCUMENT_SELECTION_COPIED,
		STR_WORKBENCH_DOCUMENT_SELECTION_COPY_FAILED,
		STR_WORKBENCH_DOCUMENT_RENDER_FAILED,
		STR_WORKBENCH_LOG_LOADING,
		STR_WORKBENCH_LOG_READ_ONLY,
		STR_WORKBENCH_LOG_EMPTY,
		STR_WORKBENCH_LOG_PARTIAL_LIMIT,
		STR_WORKBENCH_LOG_PARTIAL_CANCELLED,
		STR_WORKBENCH_LOG_PARTIAL_FAILED,
		STR_WORKBENCH_LOG_LOAD_FAILED,
		STR_WORKBENCH_LOG_EXPIRED,
		STR_WORKBENCH_LOG_CLOSED,
		STR_WORKBENCH_LOG_FIND_PLACEHOLDER,
		STR_WORKBENCH_LOG_FIND_NO_RESULTS,
		STR_WORKBENCH_LOG_FIND_WRAPPED,
		STR_WORKBENCH_LOG_FIND_MATCH,
		STR_WORKBENCH_LOG_DECODE_FAILED,
		STR_WORKBENCH_TITLEBAR_LAYOUT,
		STR_WORKBENCH_PANEL_MORE_ACTIONS,
		STR_WORKBENCH_ACCESSIBILITY_APPLICATION_MENU,
		STR_WORKBENCH_ACCESSIBILITY_MINIMIZE,
		STR_WORKBENCH_ACCESSIBILITY_MAXIMIZE,
		STR_WORKBENCH_ACCESSIBILITY_RESTORE,
		STR_WORKBENCH_ACCESSIBILITY_CLOSE,
		STR_WORKBENCH_ACCESSIBILITY_MENUBAR_MORE,
		STR_WORKBENCH_STATUS_REPOSITORY,
		STR_WORKBENCH_STATUS_REPOSITORY_PUBLIC,
		STR_WORKBENCH_STATUS_REPOSITORY_PRIVATE,
		STR_WORKBENCH_STATUS_REPOSITORY_INTERNAL,
		STR_DLGOPNFL_MACROS,
		STR_DLGOPNFL_KEY_MACRO,
		STR_WORKBENCH_GIT_CLONE_TOOLBAR,
		STR_WORKBENCH_GIT_CHECKOUT_TOOLBAR,
		STR_WORKBENCH_GIT_FETCH_TOOLBAR,
		STR_WORKBENCH_GIT_COMMIT_TOOLBAR,
		STR_WORKBENCH_GIT_REFRESH_TOOLBAR,
		STR_WORKBENCH_GIT_PULL_TOOLBAR,
		STR_WORKBENCH_GIT_PUSH_TOOLBAR,
		STR_WORKBENCH_GIT_SHOW_OUTPUT,
		STR_WORKBENCH_GIT_COPY_COMMIT_HASH,
		STR_WORKBENCH_GIT_COPY_COMMIT_MESSAGE,
		STR_WORKBENCH_DOCUMENT_DISPLAY_FAILED,
		STR_WORKBENCH_DOCUMENT_TEXT_UNAVAILABLE,
		STR_WORKBENCH_DOCUMENT_TEXT_OUTPUT,
		STR_WORKBENCH_DOCUMENT_DETAILS,
		STR_WORKBENCH_DOCUMENT_SECTION,
		STR_WORKBENCH_DOCUMENT_FIELD,
		STR_WORKBENCH_DOCUMENT_VALUE,
		STR_MAXWINDOW,
		STR_DLGGREP_THISDOC_ERROR,
		STR_PROPCOMMACR_SEL_PYTHONDIR,
		STR_GREP_ERR_FILEOPEN,
		STR_ERR_DLGKEYMACMGR7,
	};
	std::vector<std::wstring> japanese;
	for (const auto* dllName : { L"", L"sakura_lang_en_US.dll", L"sakura_lang_zh_CN.dll" }) {
		SCOPED_TRACE(dllName);
		CSelectLang::ChangeLang(dllName);
		const LANGID expectedLanguage = *dllName == L'\0' ? 0x0411
			: std::wstring_view(dllName) == L"sakura_lang_en_US.dll" ? 0x0409 : 0x0804;
		ASSERT_EQ(expectedLanguage, CSelectLang::getDefaultLangId());
		for (size_t index = 0; index < resourceIds.size(); ++index) {
			SCOPED_TRACE(resourceIds[index]);
			// Direct module reads reject a fallback to the embedded Japanese table.
			const auto text = cxx::load_string(resourceIds[index],
				std::optional<HMODULE>{ CSelectLang::getLangRsrcInstance() });
			ASSERT_FALSE(text.empty());
			if (*dllName == L'\0') japanese.emplace_back(text);
			else if (expectedLanguage == 0x0409) EXPECT_NE(japanese[index], text);
		}
		const auto load = [](UINT id) { return CSelectLang::LoadStringW(id); };
		const auto updateLabel = CustomFrameControlName(CustomFrameControl::Update);
		EXPECT_EQ(load(STR_WORKBENCH_COMMAND_UPDATE_INDICATOR), updateLabel);
		const HDC dc = ::CreateCompatibleDC(nullptr);
		ASSERT_NE(nullptr, dc);
		SIZE extent{};
		EXPECT_TRUE(::GetTextExtentPoint32W(dc, updateLabel.c_str(),
			static_cast<int>(updateLabel.size()), &extent));
		for (UINT dpi : { 96u, 144u, 192u }) {
			const int width = MeasureCustomFrameUpdateButtonWidth(dc, dpi);
			const auto layout = CalculateCustomFrameLayout(1600, dpi, 0, width);
			const auto pill = CustomFrameUpdateIndicatorPillRect(layout.updateButton, dpi);
			EXPECT_GE(pill.right - pill.left, extent.cx + ScaleCustomFrameDip(8, dpi) * 2);
			const auto node = CustomFrameControlAccessibilityNode(CustomFrameControl::Update, layout, false);
			EXPECT_EQ(updateLabel, node.name);
			EXPECT_EQ(L"Sakura.TitleBar.Update", node.automationId);
			EXPECT_EQ(CustomFrameControl::Update, HitTestCustomFrameControl(layout,
				{ (layout.updateButton.left + layout.updateButton.right) / 2,
				(layout.updateButton.top + layout.updateButton.bottom) / 2 }));
		}
		EXPECT_TRUE(::DeleteDC(dc));
		EXPECT_NE(std::wstring_view::npos, load(STR_MAXWINDOW).find(L"%d"));
		EXPECT_NE(std::wstring_view::npos, load(STR_GREP_ERR_FILEOPEN).find(L"%s"));
		const auto syntax = load(STR_ERR_DLGKEYMACMGR7);
		const auto firstArgument = syntax.find(L"%d");
		ASSERT_NE(std::wstring_view::npos, firstArgument);
		EXPECT_NE(std::wstring_view::npos, syntax.find(L"%d", firstArgument + 2));
		EXPECT_NE(std::wstring_view::npos,
			load(STR_EXPLORER_DELETE_CONFIRM_TRASH_FOLDER).find(L"{0}"));
		if (*dllName == L'\0') {
			EXPECT_EQ(L"マクロ", load(STR_DLGOPNFL_MACROS));
			EXPECT_EQ(L"キーマクロ", load(STR_DLGOPNFL_KEY_MACRO));
			EXPECT_EQ(L"ファイルを開けませんでした [%s]\r\n", load(STR_GREP_ERR_FILEOPEN));
			EXPECT_EQ(L"%d 行 %d 列: 構文エラー\n", syntax);
		}
	}
}
