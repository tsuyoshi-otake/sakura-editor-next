/*! @file */
/*
	Copyright (C) 2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include <numeric>
#include <cwchar>
#include <algorithm>
#include <array>
#include <optional>

#include "TExtModule.hpp"

#include "extmodule/CBregexpDll2.h"
#include "extmodule/CMigemo.h"
#include "extmodule/CUchardet.h"
//#include "extmodule/CUxTheme.h"		//TSingletonなのでテストできない
#include "macro/CPPA.h"
//#include "plugin/CDllPlugin.h"		//継承不可なのでテストできない

#include "env/ShareDataTestSuite.hpp"
#include <sakura/shareddata/SharedDataCapabilities.h>

#include "mem/CNativeW.h"
#include "view/colors/EColorIndexType.h"

#include "tests1_rc.h"

void extract_zip_resource(WORD id, const std::optional<std::filesystem::path>& optOutDir);

namespace cxx {

//! CスタイルのNUL区切り配列を作成する
void make_cstyle_array(
	std::span<WCHAR> buffer,
	std::span<LPCWSTR> items
)
{
	// 各要素をNUL区切りで連結した文字列を作成する
	auto strItems = std::accumulate(items.begin(), items.end(), std::wstring(),
		[](const std::wstring& a, std::wstring_view b) { return a + L'\0' + std::data(b); }
	);

	// 末尾にもう一つNULを付ける
	strItems += L'\0';

	// バッファにコピーする
	// Include the string's own terminator as the final empty item.
	ASSERT_EQ(0, ::wmemcpy_s(std::data(buffer), std::size(buffer), std::data(strItems) + 1, std::size(strItems)));
}

} // namespace cxx

/*!
	外部DLLの読み込みテスト
 */
template <typename T>
class LoadTest : public ::testing::Test {
};

//! パラメータテストであるとマークする
TYPED_TEST_CASE_P(LoadTest);

/*!
	読み込み失敗のテスト

	DLLが見つからなくて失敗するケース
 */
TYPED_TEST_P(LoadTest, FailedToLoadLibrary)
{
	// テスト対象のCDllImpl派生クラスをテストするための型を定義する
	using ExtModule = TUnresolvedExtModule<TypeParam>;

	// テストクラスをインスタンス化する
	ExtModule extModule;

	// DLLが見つからなくてIsAvailableはfalseになる
	EXPECT_FALSE(extModule.IsAvailable());
}

/*!
	読み込み失敗のテスト

	エクスポート関数が取得できなくて失敗するケース
 */
TYPED_TEST_P(LoadTest, FailedToGetProcAddress)
{
	// テスト対象のCDllImpl派生クラスをテストするための型を定義する
	using ExtModule = TUnsufficientExtModule<TypeParam>;

	// テストクラスをインスタンス化する
	ExtModule extModule;

	// エクスポート関数の一部が見つからなくてIsAvailableはfalseになる
	EXPECT_FALSE(extModule.IsAvailable());
}

// test suiteを登録する
REGISTER_TYPED_TEST_SUITE_P(
	LoadTest,
	FailedToLoadLibrary, FailedToGetProcAddress);

/*!
	テスト対象（外部DLLを読み込むクラス）

	CDllImp派生クラスである必要がある。
 */
using ExtModuleImplementations = ::testing::Types<
	CBregexpDll2,
	CMigemo,
	CUchardet,
	CPPA>;

//! パラメータテストをインスタンス化する
INSTANTIATE_TYPED_TEST_SUITE_P(
	ExtModule,
	LoadTest,
	ExtModuleImplementations);

namespace extmodule {

class ScopedModulePath final {
public:
	ScopedModulePath(WCHAR (&path)[_MAX_PATH], const WCHAR* replacement)
		: m_path(path), m_original(std::to_array(path))
	{
		::wcsncpy_s(m_path, replacement, _TRUNCATE);
	}
	~ScopedModulePath() { std::copy(m_original.begin(), m_original.end(), m_path); }
	ScopedModulePath(const ScopedModulePath&) = delete;
	ScopedModulePath& operator=(const ScopedModulePath&) = delete;

private:
	WCHAR (&m_path)[_MAX_PATH];
	const std::array<WCHAR, _MAX_PATH> m_original;
};

struct ExtModuleTest : public ::testing::Test, public env::ShareDataTestSuite {
	/*!
	 * テストスイートの開始前に1回だけ呼ばれる関数
	 */
	static void SetUpTestSuite()
	{
		SetUpShareData();
	}

	/*!
	 * テストスイートの終了後に1回だけ呼ばれる関数
	 */
	static void TearDownTestSuite()
	{
		TearDownShareData();
	}
};

class CBregexpTest : public ExtModuleTest {
protected:
	CBregexp regexp;
};

TEST_F(CBregexpTest, test001)
{
	// 初期状態では利用不可
	EXPECT_THAT(regexp.IsAvailable(), IsFalse());

	// ロード前はバージョン情報も取得できない
	EXPECT_THAT(regexp.GetVersionW(), StrEq(L""));

	// ロード前は正規表現コンパイルできない
	EXPECT_THAT(regexp.Compile(L"[0-9]+", L"$1d"), IsFalse());

	// 正規表現設定に値を入れる
	ScopedModulePath emptyLibraryPath(pcShareData->GetDllShareDataPtr()->EditCommonSettings().m_sSearch.m_szRegexpLib, L"");

	// 名前を指定せずにロードする
	regexp.InitDll();

	// ロードされたら利用可能になる
	EXPECT_THAT(regexp.IsAvailable(), IsTrue());

	// ロードされたらバージョン情報が取れる
	EXPECT_THAT(regexp.GetVersionW(), StrNe(L""));

	// 不具合1： コンパイル前に呼び出すとAV例外になるメソッドがある
#if 0
	EXPECT_THAT(regexp.GetIndex(), 0);
	EXPECT_THAT(regexp.GetLastIndex(), 0);
	EXPECT_THAT(regexp.GetMatchLen(), 0);
	EXPECT_THAT(regexp.GetStringLen(), 0);
	EXPECT_THAT(regexp.GetString(), StrEq(L""));
#endif

	EXPECT_THAT(regexp.GetLastMessage(), StrEq(L""));

	// 正規表現コンパイルが成功する
	EXPECT_THAT(regexp.Compile(L".+"), IsTrue());
	EXPECT_THAT(regexp.Compile(L"^$"), IsTrue());

	// オプションビットをすべて立てても失敗はしない
	EXPECT_THAT(regexp.Compile(L"[0-9]+", int(-1)), IsTrue());

	// 構文エラーでコンパイルエラーを発生させる
	EXPECT_THAT(regexp.Compile(L"[0-9"), IsFalse());
	EXPECT_THAT(regexp.GetLastMessage(), StrNe(L""));

	// 正規表現コンパイルを成功させる
	EXPECT_THAT(regexp.Compile(L"[0-9]+"), IsTrue());
	EXPECT_THAT(regexp.GetLastMessage(), StrEq(L""));

	// 正規表現コンパイルが成功する
	EXPECT_THAT(regexp.Compile(L"[0-9]+"), IsTrue());

	// 正規表現マッチが成功する
	EXPECT_THAT(regexp.Match(L"test123あいう", _countof(L"test123あいう") - 1, 0), IsTrue());
	EXPECT_THAT(regexp.GetLastMessage(), StrEq(L""));

	EXPECT_THAT(regexp.GetIndex(), 4);
	EXPECT_THAT(regexp.GetLastIndex(), 7);
	EXPECT_THAT(regexp.GetMatchLen(), 3);

	// マッチしないパターンの確認
	EXPECT_THAT(regexp.Match(L"a", _countof(L"a") - 1, 1), IsFalse());


	// 正規表現コンパイルが成功する
	EXPECT_THAT(regexp.Compile(L"([0-9]+)", L"{$1d}"), IsTrue());

	// 正規表現置換が成功する
	EXPECT_THAT(regexp.Replace(L"test123あいう", _countof(L"test123あいう") - 1, 0), IsTrue());
	EXPECT_THAT(regexp.GetLastMessage(), StrEq(L""));

	// 置換結果を確認する
	constexpr auto& expected = L"test{123d}あいう";
	EXPECT_THAT(regexp.GetString(), StrEq(expected));
	EXPECT_THAT(regexp.GetStringLen(), std::size(expected) - 1);

	// マッチしないパターンの確認
	EXPECT_THAT(regexp.Replace(L"a", _countof(L"a") - 1, 1), IsFalse());
}

TEST_F(CBregexpTest, ModuleLookupOwnsTheConfiguredPathDuringInitialization)
{
	auto& mapping = *pcShareData->GetDllShareDataPtr();
	const auto settings = legacy::shareddata::OpenSharedDataCapabilities(mapping).SearchSettings();
	auto& path = mapping.EditCommonSettings().m_sSearch.m_szRegexpLib;
	ScopedModulePath configured(path, L"bregonig.dll");
	const auto candidate = settings.RegexpLibraryPath();
	{
		ScopedModulePath empty(path, L"");
		EXPECT_TRUE(settings.RegexpLibraryPath().empty());
		EXPECT_EQ(L"bregonig.dll", candidate);
	}
	ASSERT_EQ(candidate, settings.RegexpLibraryPath());
	ASSERT_TRUE(InitRegexp(nullptr, regexp, false));
	EXPECT_TRUE(regexp.Compile(L"^key$"));
	EXPECT_TRUE(InitRegexp(nullptr, regexp, false));
}

TEST_F(CBregexpTest, CheckRegexpSyntax001)
{
	constexpr auto hWndMessageParent = nullptr;
	constexpr auto showMessage = false;
	EXPECT_THAT(::CheckRegexpSyntax(L"([0-9]+)", hWndMessageParent, showMessage), IsTrue());
}

TEST_F(CBregexpTest, CheckRegexpSyntax002)
{
	constexpr auto hWndMessageParent = nullptr;
	constexpr auto showMessage = false;
	constexpr auto nOption = -1;
	constexpr auto bKakomi = true;
	EXPECT_THAT(::CheckRegexpSyntax(L"m|([0-9]+)|", hWndMessageParent, showMessage, nOption, bKakomi), IsTrue());
}

TEST_F(CBregexpTest, CheckRegexpSyntax101)
{
	constexpr auto hWndMessageParent = nullptr;
	constexpr auto showMessage = false;
	constexpr auto nOption = -1;
	constexpr auto bKakomi = true;
	EXPECT_THAT(::CheckRegexpSyntax(L"([0-9]+)", hWndMessageParent, showMessage, nOption, bKakomi), IsFalse());
}

class CMigemoTest : public ExtModuleTest {
protected:
	// emplace destroys the previous singleton before registering its replacement.
	void RecreateMigemo() { m_migemo.emplace(); }
	CMigemo& Migemo() { return *m_migemo; }
	const std::filesystem::path& DictionaryPath() const noexcept { return m_dictionary; }

	void SetUp() override
	{
		// INI の隣にある既存の dict は利用者のものなので変更しない。
		m_ownsDictionary = std::filesystem::create_directory(m_dictionary);
		ASSERT_TRUE(m_ownsDictionary);
		RecreateMigemo();
	}

	void TearDown() override
	{
		// Release loaded files before removing only the directory this test owns.
		m_migemo.reset();
		if (m_ownsDictionary) {
			std::error_code ec;
			std::filesystem::remove_all(m_dictionary, ec);
			EXPECT_FALSE(ec) << ec.message();
		}
	}

private:
	const std::filesystem::path m_dictionary = GetIniFileName().parent_path() /
		(L"migemo-test-" + std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(::GetTickCount64()));
	std::optional<CMigemo> m_migemo;
	bool m_ownsDictionary = false;
};

TEST_F(CMigemoTest, test001)
{
	// 共有メモリを破棄して初期状態にする
	pcShareData = nullptr;

	// 初期状態では利用不可
	EXPECT_THAT(Migemo().IsAvailable(), IsFalse());

	// 初期状態では利用不可
	EXPECT_THAT(Migemo().migemo_is_enable(), IsFalse());

	// ロード前は辞書ロードも利用不可
	EXPECT_THAT(Migemo().migemo_load_all(), IsFalse());

	// 名前を指定しないロードは、共有メモリ初期化前にはできない
	EXPECT_ANY_THROW(Migemo().InitDll());

	// 名前を指定してロードする
	Migemo().InitDll(L"migemo.dll");

	// ロードされたら利用可能になる。設定の準備前は辞書をロードできない。
	ASSERT_THAT(Migemo().IsAvailable(), IsTrue());
	EXPECT_THAT(Migemo().migemo_load_all(), IsFalse());

	RecreateMigemo();

	// 共有メモリを初期化する
	pcShareData = std::make_unique<CShareData>();
	ASSERT_THAT(pcShareData->InitShareData(), IsTrue());

	// C/Migemo設定に値を入れる
	auto& helper = pcShareData->GetDllShareDataPtr()->EditCommonSettings().m_sHelper;
	ScopedModulePath module(helper.m_szMigemoDll, L"");
	ScopedModulePath dictionary(helper.m_szMigemoDict, L"");

	// 名前を指定せずにロードする
	Migemo().InitDll();

	// ロードされたら辞書ロードも利用可能になるが辞書がないのでロードに失敗する
	EXPECT_THAT(Migemo().migemo_load_all(), IsFalse());

	// 辞書がないので結局利用不可
	EXPECT_THAT(Migemo().migemo_is_enable(), IsFalse());
}

TEST_F(CMigemoTest, test002)
{
	// C/Migemo設定に値を入れる
	auto& helper = pcShareData->GetDllShareDataPtr()->EditCommonSettings().m_sHelper;
	ScopedModulePath module(helper.m_szMigemoDll, L"migemo.dll");
	ScopedModulePath dictionary(helper.m_szMigemoDict, DictionaryPath().filename().c_str());

	// 名前を指定せずにロードする
	Migemo().InitDll();

	// 辞書ファイルを展開する
	extract_zip_resource(IDR_ZIPRES2, DictionaryPath());

	// ロードされたら辞書ロードも利用可能になる
	EXPECT_THAT(Migemo().migemo_load_all(), IsTrue());

	// 辞書が見付かるので利用可能になる
	EXPECT_THAT(Migemo().migemo_is_enable(), IsTrue());

	// 与えた文字列に対する正規表現が返る
	EXPECT_THAT(Migemo().migemo_query_w(L"さくらえでぃt"), StrEq(L"(ｻｸﾗｴﾃﾞｨ[ﾄﾃﾂﾁﾀ]|サクラエディ[トテツチタ]|さくらえでぃ[とてつちたｔt])"));
}

TEST_F(CMigemoTest, test003)
{
	// C/Migemo設定に値を入れる
	auto& helper = pcShareData->GetDllShareDataPtr()->EditCommonSettings().m_sHelper;
	ScopedModulePath module(helper.m_szMigemoDll, GetIniFileName().replace_filename( L"migemo.dll" ).c_str());
	ScopedModulePath dictionary(helper.m_szMigemoDict, DictionaryPath().c_str());

	// 名前を指定せずにロードする
	Migemo().InitDll();

	// 辞書ファイルを展開する
	extract_zip_resource(IDR_ZIPRES3, DictionaryPath());

	// ロードされたら辞書ロードも利用可能になる
	EXPECT_THAT(Migemo().migemo_load_all(), IsTrue());

	// 辞書が見付かるので利用可能になる
	EXPECT_THAT(Migemo().migemo_is_enable(), IsTrue());

	// 与えた文字列をSJISに変換できない場合、与えた文字列がそのまま返る
	EXPECT_THAT(Migemo().migemo_query_w(L"\U0001F6B9"), StrEq(L"\U0001F6B9"));
}

class CRegexKeywordTest : public ExtModuleTest {
protected:
	void SetUp() override { RecreateKeywords(); }
	void RecreateKeywords() { m_keywords.emplace(L"bregonig.dll"); }
	CRegexKeyword& Keywords() { return *m_keywords; }

private:
	std::optional<CRegexKeyword> m_keywords;
};

TEST_F(CRegexKeywordTest, CompiledRulesOwnTheirColorsAndAreRetiredBeforeModuleUnload)
{
	{
		auto type = std::make_unique<STypeConfig>();
		type->SetIdentity(7, 17);
		ASSERT_TRUE(type->InitializeRegexKeywords({ { COLORIDX_KEYWORD2, L"/word/k" } }));
		ASSERT_TRUE(Keywords().RegexKeySetTypes(type.get()));
	}
	const CStringRef text(L" word", 5);
	int length = -1;
	int color = COLORIDX_DEFAULT;
	ASSERT_TRUE(Keywords().RegexKeyLineStart());
	EXPECT_FALSE(Keywords().RegexIsKeyword(text, 0, &length, &color));
	ASSERT_TRUE(Keywords().RegexIsKeyword(text, 1, &length, &color));
	EXPECT_EQ(4, length);
	EXPECT_EQ(COLORIDX_KEYWORD2, color);
	ASSERT_TRUE(Keywords().DeinitDll());
	EXPECT_FALSE(Keywords().RegexKeyLineStart());
	EXPECT_FALSE(Keywords().RegexIsKeyword(text, 1, &length, &color));
}

TEST_F(CRegexKeywordTest, test001)
{
	auto pTypeConfig = std::make_unique<STypeConfig>();
	pTypeConfig->SetIdentity(0, 0);
	ASSERT_TRUE(pTypeConfig->InitializeRegexKeywords({
		{ COLORIDX_REGEX1, L"m/^#/k" }, { COLORIDX_REGEX2, L"m#^--#k" },
		{ COLORIDX_KEYWORD1, L"/^head/k" }, { COLORIDX_KEYWORD2, L"m/tail/k" },
		{ COLORIDX_REGEX1, L"m/[...)/k" },
	}));
	std::array<LPCWSTR, 5> patterns{ L"m/^#/k", L"m#^--#k", L"/^head/k", L"m/tail/k", L"m/[...)/k" };
	std::array<WCHAR, 64> expected;
	expected.fill(L'#');
	ASSERT_NO_FATAL_FAILURE(cxx::make_cstyle_array(expected, patterns));
	const auto units = std::accumulate(patterns.begin(), patterns.end(), std::size_t{ 1 },
		[](std::size_t count, const wchar_t* pattern) { return count + std::wcslen(pattern) + 1; });
	ASSERT_LE(units, expected.size());
	EXPECT_TRUE(std::equal(expected.begin(), expected.begin() + units, pTypeConfig->Syntax().RegexPatterns()));
	pTypeConfig->SetColorEnabled(COLORIDX_REGEX1, true);
	pTypeConfig->SetColorEnabled(COLORIDX_REGEX2, false);
	pTypeConfig->SetColorEnabled(COLORIDX_KEYWORD1, true);
	pTypeConfig->SetColorEnabled(COLORIDX_KEYWORD2, true);

	// RegexKeySetTypesを呼ぶと初期化が走る
	EXPECT_THAT(Keywords().RegexKeySetTypes(pTypeConfig.get()), IsTrue());

	EXPECT_THAT(Keywords().RegexKeyLineStart(), IsTrue());

	// m_idが同じならtrueを返して抜ける
	EXPECT_THAT(Keywords().RegexKeySetTypes(pTypeConfig.get()), IsTrue());

	EXPECT_THAT(Keywords().RegexKeyLineStart(), IsTrue());

	const CStringRef line1{ L"##test", _countof(L"##test") - 1 };
	const CStringRef line2{ L"//test", _countof(L"//test") - 1 };

	int nMatchLen = -1;
	int nMatchColor = COLORIDX_DEFAULT;

	EXPECT_THAT(Keywords().RegexIsKeyword(line1, 0, &nMatchLen, &nMatchColor), IsTrue());
	EXPECT_THAT(nMatchLen, 1);
	EXPECT_THAT(nMatchColor, COLORIDX_REGEX1);

	EXPECT_THAT(Keywords().RegexIsKeyword(line1, 0, &nMatchLen, &nMatchColor), IsTrue());

	nMatchLen = -1;
	nMatchColor = COLORIDX_DEFAULT;
	EXPECT_THAT(Keywords().RegexIsKeyword(line1, 0, &nMatchLen, &nMatchColor), IsTrue());
	EXPECT_THAT(nMatchLen, 1);
	EXPECT_THAT(nMatchColor, COLORIDX_REGEX1);

	EXPECT_THAT(Keywords().RegexIsKeyword(line1, 1, &nMatchLen, &nMatchColor), IsFalse());

	EXPECT_THAT(Keywords().RegexIsKeyword(line1, 2, &nMatchLen, &nMatchColor), IsFalse());

	EXPECT_THAT(Keywords().RegexIsKeyword(line2, 0, &nMatchLen, &nMatchColor), IsFalse());

	// m_idが違うならクリアして再初期化になる
	pTypeConfig->SetIdentity(0, 1);
	EXPECT_THAT(Keywords().RegexKeySetTypes(pTypeConfig.get()), IsTrue());

	pTypeConfig->EnableRegexKeywords(false);
	EXPECT_THAT(Keywords().RegexKeySetTypes(pTypeConfig.get()), IsFalse());

	RecreateKeywords();

	Keywords().DeinitDll();

	pTypeConfig->EnableRegexKeywords(true);
	EXPECT_THAT(Keywords().RegexKeySetTypes(pTypeConfig.get()), IsTrue());	// 戻り値、これで良いか検討必要。（RegexKeyCompileがfalseを返すケース。）

	Keywords().DeinitDll();

	EXPECT_THAT(Keywords().RegexKeyLineStart(), IsFalse());

	EXPECT_THAT(Keywords().RegexIsKeyword(line1, 0, &nMatchLen, &nMatchColor), IsFalse());

	EXPECT_THAT(Keywords().RegexKeySetTypes(nullptr), IsFalse());
}

TEST_F(CRegexKeywordTest, GetNewMagicNumber101)
{
	// 呼ぶだけ
	CRegexKeyword::GetNewMagicNumber();
}

} // namespace extmodule
