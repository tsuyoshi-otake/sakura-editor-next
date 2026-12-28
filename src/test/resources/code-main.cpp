/*! @file */
/*
	Copyright (C) 2018-2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
 */

#include "pch.h"
#include "testing/StartEditorProcess.hpp"

#include <array>
#include <bit>

/*!
 * テストモジュールのエントリポイント
 */
int wmain(int argc, wchar_t **argv)
{
	// 言語ID(日本語、日本)を導出する
	const auto langId = MAKELANGID(LANG_JAPANESE, SUBLANG_JAPANESE_JAPAN);

	// コマンドラインに -PROF 指定がある場合、wWinMainを起動して終了する。
	if (std::wstring command(GetCommandLineW());
		std::regex_search(command, std::wregex(LR"(-PROF\b)", std::wregex::icase))) {
		// コマンドライン文字列の先頭に入っているアプリパスを除去する
		if (std::wsmatch m; std::regex_match(command, m, std::wregex(LR"(^(?:".+?"|\S+)\s+(.+))"))) {
			command = m[1];
		}

		// テスト実行時のロケールは日本語に固定する
		::SetThreadUILanguage(langId);	// スレッドのUI言語を変更

		// wWinMainを起動して結果を返して抜ける
		return testing::StartEditorProcess(command);
	}

	// WinMainを起動しない場合、標準のgmock_main同様の処理を実行する。
	// InitGoogleMock は Google Test の初期化も行うため、InitGoogleTest を別に呼ぶ必要はない。
	printf("Running main() from %s\n", std::source_location::current().file_name());
	testing::InitGoogleMock(&argc, argv);

	// コンソール出力のコードページをUTF-8にする
	::SetConsoleOutputCP(CP_UTF8);

	// terminate対策でスレッドトレースを出すようにする
	std::set_terminate(testing::OnTerminate);

	// テスト実行時のロケールは日本語に固定する
	::SetThreadUILanguage(langId);	// スレッドのUI言語を変更

	// コードページを導出
	const auto lcid = MAKELCID(langId, SORT_DEFAULT);
	std::array<WCHAR, LOCALE_NAME_MAX_LENGTH> localeName{};
	const auto len = ::LCIDToLocaleName(lcid, localeName.data(), static_cast<int>(localeName.size()), 0);
	if (len <= 0) return EXIT_FAILURE;

	alignas(DWORD) std::array<WCHAR, sizeof(DWORD) / sizeof(WCHAR)> encodedCodePage{};
	const auto count = ::GetLocaleInfoEx(localeName.data(), LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER,
		encodedCodePage.data(), static_cast<int>(encodedCodePage.size()));
	if (count != static_cast<int>(encodedCodePage.size())) return EXIT_FAILURE;
	const auto codePage = std::bit_cast<DWORD>(encodedCodePage);

	// Cロケールも日本語に固定
	::_wsetlocale(LC_ALL, std::format(L"{}.{}", localeName.data(), codePage).c_str());

	return RUN_ALL_TESTS();
}
