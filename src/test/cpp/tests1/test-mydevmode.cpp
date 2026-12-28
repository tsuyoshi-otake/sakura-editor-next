/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "pch.h"
#include <tchar.h>
#include <Windows.h>

#include "basis/primitive.h"
#include "print/CPrint.h"

#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <span>
#include <limits>
#include <memory>
#include <string>

// Independent legacy record, including the physical order of the three
// bounded names. Existing profiles and other processes use the same layout.
struct LegacyDeviceMode {
	const BOOL missing;
	const WCHAR driver[_MAX_PATH + 1];
	const WCHAR device[_MAX_PATH + 1];
	const WCHAR output[_MAX_PATH + 1];
	const DWORD fields;
	const short orientation;
	const short paper;
	const short length;
	const short width;
};
static_assert(alignof(MYDEVMODE) == alignof(LegacyDeviceMode));
static_assert(sizeof(MYDEVMODE) == sizeof(LegacyDeviceMode));

/*! テストのベースとなる値 */
static constexpr LegacyDeviceMode legacyMode = {
	FALSE, //BOOL	m_bPrinterNotFound;
	{L"m_szPrinterDriverName"}, //WCHAR	m_szPrinterDriverName[_MAX_PATH + 1];
	{L"m_szPrinterDeviceName"}, //WCHAR	m_szPrinterDeviceName[_MAX_PATH + 1];
	{L"m_szPrinterOutputName"}, //WCHAR	m_szPrinterOutputName[_MAX_PATH + 1];
	std::numeric_limits<DWORD>::min(), //DWORD	dmFields;
	std::numeric_limits<short>::min(), //short	dmOrientation;
	std::numeric_limits<short>::min(), //short	dmPaperSize;
	std::numeric_limits<short>::min(), //short	dmPaperLength;
	std::numeric_limits<short>::min(), //short	dmPaperWidth;
};
// Read the full record as it appears in shared memory. On MSVC 19.44,
// static initialization through bit_cast produced an empty device name.
static const auto myDevMode = [] {
	MYDEVMODE mode{};
	std::memcpy(&mode, &legacyMode, sizeof(mode));
	return mode;
}();

TEST(MYDEVMODETest, DeviceNamesCommitOnlyAfterAllThreeRangesAreValid)
{
	constexpr auto first = sizeof(DEVNAMES) / sizeof(WCHAR);
	std::array<WCHAR, first + 6> packed{};
	DEVNAMES offsets{ WORD(first), WORD(first + 2), WORD(first + 4), 0 };
	std::memcpy(packed.data(), &offsets, sizeof(offsets));
	packed[first] = L'D';
	packed[first + 2] = L'名';
	packed[first + 4] = L'P';
	MYDEVMODE device;
	EXPECT_STREQ(L"", device.DeviceName());
	ASSERT_TRUE(device.CaptureNames(packed));
	EXPECT_STREQ(L"名", device.DeviceName());
	const auto captured = device;
	packed[first + 2] = L'X';
	EXPECT_FALSE(device.CaptureNames(std::span(packed).first(packed.size() - 1)));
	EXPECT_EQ(captured, device);
	offsets.wDriverOffset = 0;
	std::memcpy(packed.data(), &offsets, sizeof(offsets));
	EXPECT_FALSE(device.CaptureNames(packed));
	EXPECT_EQ(captured, device);
	offsets.wDriverOffset = WORD(first);
	offsets.wOutputOffset = WORD(packed.size());
	std::memcpy(packed.data(), &offsets, sizeof(offsets));
	EXPECT_FALSE(device.CaptureNames(packed));
	EXPECT_FALSE(device.CaptureNames({}));
	EXPECT_EQ(captured, device);
}

TEST(MYDEVMODETest, PaperFieldsRespectDriverSupportOnBothSidesOfTheRoundTrip)
{
	DEVMODE source{};
	source.dmFields = DM_ORIENTATION | DM_PAPERSIZE | DM_COLOR;
	source.dmOrientation = DMORIENT_LANDSCAPE;
	source.dmPaperSize = DMPAPER_LETTER;
	source.dmPaperLength = 1111;
	source.dmPaperWidth = 2222;
	auto value = myDevMode;
	ASSERT_STREQ(legacyMode.device, value.DeviceName());
	value.CapturePaper(source);
	const auto stored = std::bit_cast<LegacyDeviceMode>(value);
	EXPECT_EQ(DM_ORIENTATION | DM_PAPERSIZE, stored.fields);
	EXPECT_EQ(source.dmPaperLength, stored.length);
	EXPECT_EQ(source.dmPaperWidth, stored.width);
	EXPECT_STREQ(legacyMode.driver, stored.driver);
	EXPECT_STREQ(legacyMode.device, stored.device);
	EXPECT_STREQ(legacyMode.output, stored.output);
	EXPECT_STREQ(legacyMode.device, value.DeviceName());
	DEVMODE target{};
	target.dmFields = DM_PAPERSIZE | DM_COPIES;
	target.dmCopies = 3;
	value.ApplyPaper(target);
	EXPECT_EQ(DM_PAPERSIZE | DM_COPIES, target.dmFields);
	EXPECT_EQ(3, target.dmCopies);
	EXPECT_EQ(source.dmPaperSize, target.dmPaperSize);
	EXPECT_EQ(source.dmOrientation, target.dmOrientation);
	EXPECT_EQ(source.dmPaperLength, target.dmPaperLength);
	EXPECT_EQ(source.dmPaperWidth, target.dmPaperWidth);

	value.UsePreviewPaper(2100, 2970);
	const auto preview = std::bit_cast<LegacyDeviceMode>(value);
	EXPECT_EQ(DM_ORIENTATION | DM_PAPERSIZE | DM_PAPERLENGTH | DM_PAPERWIDTH, preview.fields);
	EXPECT_EQ(DMPAPER_A4, preview.paper);
	EXPECT_EQ(DMORIENT_PORTRAIT, preview.orientation);
	EXPECT_EQ(2970, preview.length);
	EXPECT_EQ(2100, preview.width);
}

/*!
 * @brief 等価演算子のテスト
 *  コピーコンストラクタ(trivial)でインスタンスを生成し、等価比較を行う
 */
TEST(MYDEVMODETest, operatorEqualByCopy)
{
	// コピーコンストラクタ経由で初期化
	MYDEVMODE value = myDevMode;

	EXPECT_TRUE(value == myDevMode);
	EXPECT_FALSE(value != myDevMode);
	ASSERT_EQ(myDevMode, value);
}

/*!
 * @brief 等価演算子のテスト
 *  自分自身との等価比較を行う
 */
TEST(MYDEVMODETest, operatorEqualBySelf)
{
	// 初期値はなんでもよいが一応指定しておく
	MYDEVMODE value = myDevMode;

	EXPECT_TRUE(value == value);
	EXPECT_FALSE(value != value);
	ASSERT_EQ(value, value);
}

/*!
 * @brief 等価演算子のテスト
 *  memcpyでメンバが割当たっていない領域を含めてコピーし、等価比較を行う
 */
TEST(MYDEVMODETest, operatorEqualByMemCpy)
{
	// デフォルトで初期化
	MYDEVMODE value;

	// メモリ領域全体をコピーしてまったく同じにする
	assert(sizeof(value) == sizeof(myDevMode));
	::memcpy_s(&value, sizeof(value), &myDevMode, sizeof(myDevMode));

	EXPECT_TRUE(value == myDevMode);
	EXPECT_FALSE(value != myDevMode);
	ASSERT_EQ(myDevMode, value);
}

/*!
 * @brief 否定の等価演算子のテスト
 *  メンバの値を変えて、等価比較を行う
 *
 *  合格条件：メンバの値が1つでも違ったら不一致を検出できること。
 */
TEST(MYDEVMODETest, operatorNotEqual)
{
	// デフォルトで初期化
	MYDEVMODE value;

	// メモリ領域全体をコピーしてまったく同じにする
	assert(sizeof(value) == sizeof(myDevMode));
	::memcpy_s(&value, sizeof(value), &myDevMode, sizeof(myDevMode));

	EXPECT_TRUE(value == myDevMode);
	EXPECT_EQ(myDevMode, value);

	const auto bytes = std::as_writable_bytes(std::span(&value, 1));
	const auto original = std::as_bytes(std::span(&myDevMode, 1));
	const auto check = [&](std::size_t offset, const auto& replacement) {
		ASSERT_LE(offset + sizeof(replacement), bytes.size());
		std::memcpy(bytes.data() + offset, &replacement, sizeof(replacement));
		EXPECT_NE(myDevMode, value) << offset;
		std::memcpy(bytes.data() + offset, original.data() + offset, sizeof(replacement));
		EXPECT_EQ(myDevMode, value) << offset;
	};
	check(offsetof(LegacyDeviceMode, missing), BOOL{ TRUE });
	check(offsetof(LegacyDeviceMode, driver), L"PrinterDriverName");
	check(offsetof(LegacyDeviceMode, device), L"PrinterDeviceName");
	check(offsetof(LegacyDeviceMode, output), L"PrinterOutputName");
	check(offsetof(LegacyDeviceMode, fields), (std::numeric_limits<DWORD>::max)());
	check(offsetof(LegacyDeviceMode, orientation), (std::numeric_limits<short>::max)());
	check(offsetof(LegacyDeviceMode, paper), (std::numeric_limits<short>::max)());
	check(offsetof(LegacyDeviceMode, length), (std::numeric_limits<short>::max)());
	check(offsetof(LegacyDeviceMode, width), (std::numeric_limits<short>::max)());
}

/*!
 * @brief 否定の等価演算子のテスト
 *  文字列メンバの末尾(通常はNUL文字)が異なるパターンを検出できるかチェックする
 */
TEST(MYDEVMODETest, operatorNotEqualAntiLazyCode)
{
	// デフォルトで初期化
	MYDEVMODE value, other;

	// スタック変数のアドレスをchar*にキャストしてデータを書き替える
	char* buf1 = reinterpret_cast<char*>(&value);
	::memset(buf1, 'a', sizeof(MYDEVMODE));
	char* buf2 = reinterpret_cast<char*>(&other);
	::memset(buf2, 'a', sizeof(MYDEVMODE));

	// まったく同じなので等価になる
	EXPECT_TRUE(value == other);
	EXPECT_FALSE(value != other);
	EXPECT_EQ(other, value);

	// 文字列メンバをNUL終端する
	constexpr auto last = offsetof(LegacyDeviceMode, driver) + _MAX_PATH * sizeof(WCHAR);
	const WCHAR terminator = 0;
	std::memcpy(buf1 + last, &terminator, sizeof(terminator));

	// NUL終端された文字列 != NUL終端されてない文字列、となるはず。
	EXPECT_FALSE(value == other);
	EXPECT_TRUE(value != other);
	EXPECT_NE(other, value);
}

/*!
 * @brief 等価比較演算子が一般保護違反を犯さないことを保証する非機能要件テスト
 *
 *  通常、ここまでやる必要はないが、修正の理由が「安全のため」なので、
 *  実際にどういうケースで一般保護例外違反となるか、コード的に発生させる方法の共有を兼ねて実装したもの。
 */
TEST(MYDEVMODETest, StrategyForSegmentationFault)
{
	// システムのページサイズを取得する
	SYSTEM_INFO systemInfo = { 0 };
	::GetSystemInfo(&systemInfo);

	// システムページサイズ
	const auto pageSize = systemInfo.dwPageSize;
	// 確保領域サイズ(2ページ分)
	const auto allocSize = static_cast<std::size_t>(pageSize) * 2;
	ASSERT_GE(pageSize, 2 * sizeof(MYDEVMODE));

	// 2ページをまとめて予約・コミットし、先頭アドレスを一度だけ解放する。
	const auto releaseReservation = [](void* base) noexcept { (void)::VirtualFree(base, 0, MEM_RELEASE); };
	std::unique_ptr<void, decltype(releaseReservation)> reservation{
		::VirtualAlloc(nullptr, allocSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE), releaseReservation
	};
	ASSERT_NE(nullptr, reservation.get());
	auto* const buf1 = static_cast<wchar_t*>(reservation.get());

	// 確保したメモリ全域をASCII文字'a'で埋める
	::wmemset(buf1, L'a', allocSize / sizeof(*buf1));

	// 2ページ目の保護モードをNOACCESSにする。
	DWORD flOldProtect = 0;
	auto* const guardPage = static_cast<std::byte*>(reservation.get()) + pageSize;
	ASSERT_NE(FALSE, ::VirtualProtect(guardPage, pageSize, PAGE_NOACCESS, &flOldProtect));

	// メモリデータをテスト対象型にマップする。実態として配列のように扱えるポインタを取得している。
	MYDEVMODE* pValues = reinterpret_cast<MYDEVMODE*>(buf1);

	// 例外判定用の巨大な文字列を作る。これは2ページ分のサイズを持つ巨大データ。
	std::wstring largeString(pageSize, L'a');
	const auto pLargeStr = largeString.c_str();

	/* DEATHテストで例外ケースの判定を行う。
	 * 1ページ目は終端のない 'a' の列で、pLargeStr はそれより長い。
	 * wcscmp は保護した2ページ目を読んで一般保護違反(access violation)を起こす。
	 *
	 * 想定結果：一般保護違反で落ちる
	 * 備考：例外メッセージは無視する(例外が起きたことが検知できればよいから。)
	 */
	volatile int ret = 0;
	ASSERT_DEATH({ ret = ::wcscmp(pValues[0].DeviceName(), pLargeStr); }, ".*");
	(void)ret;

	// 等価比較演算子を使った場合には落ちないことを確認する
	EXPECT_TRUE(pValues[0] == pValues[1]);
	EXPECT_FALSE(pValues[0] != pValues[1]);

	// MEM_RELEASE は残りの仮想メモリをデコミットし、予約範囲全体を解放する。
	// ASSERT で途中終了した場合も同じ所有者が先頭アドレスを一度だけ返す。
	reservation.reset();
}
