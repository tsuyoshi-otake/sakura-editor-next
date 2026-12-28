/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "pch.h"
#include "cxx/ResourceHolder.hpp"
#include "env/ShareDataTestSuite.hpp"
#include "mem/CMemory.h"
#include "platform/process/ChildProcessLaunch.h"
#include "uiparts/CImageListMgr.h"
#include "env/CommonSetting.h"
#include <algorithm>
#include "uiparts/CMenuDrawer.h"
#include "util/window.h"
#include "util/ole_convert.h"
#include <cstdint>

#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

namespace {

BOOL WINAPI RefuseControlCreation(LPCWSTR, LPWSTR command, LPSECURITY_ATTRIBUTES,
	LPSECURITY_ATTRIBUTES, BOOL inherit, DWORD flags, LPVOID environment, LPCWSTR directory,
	LPSTARTUPINFOW, LPPROCESS_INFORMATION child)
{
	EXPECT_FALSE(inherit);
	EXPECT_EQ(DWORD{ CREATE_DEFAULT_ERROR_MODE }, flags);
	EXPECT_EQ(nullptr, environment);
	EXPECT_EQ(nullptr, directory);
	command[0] = L'\0';
	// A failed call's output is undefined. A retry must start with fresh storage.
	EXPECT_EQ(0u, child->dwProcessId);
	child->dwProcessId = 42;
	::SetLastError(ERROR_ACCESS_DENIED);
	return FALSE;
}

TEST(NativeResourceLifetime, LaunchFailurePreservesTheErrorAndPublishesNoChild)
{
	using Launch = platform::process::ChildProcessLaunch;
	Launch::Handle process{ nullptr };
	DWORD id = 42;
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	wchar_t command[] = L"test -NOWIN";
	EXPECT_EQ(DWORD{ ERROR_ACCESS_DENIED }, Launch::Control(process, id, L"test", command, startup, RefuseControlCreation));
	EXPECT_EQ(0u, id);
	EXPECT_FALSE(process);
	EXPECT_EQ(L'\0', command[0]);

	STARTUPINFOEXW redirected{};
	redirected.StartupInfo.cb = sizeof(redirected);
	redirected.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	// Reject missing handle restrictions before calling the underlying API.
	command[0] = L't';
	EXPECT_FALSE(Launch::Redirected(process, L"test", command, redirected, nullptr,
		nullptr, nullptr, RefuseControlCreation));
	EXPECT_EQ(L't', command[0]);
	EXPECT_FALSE(process);

	Launch child;
	EXPECT_EQ(DWORD{ ERROR_INVALID_PARAMETER }, child.Start(L"test", command, redirected,
		CREATE_NO_WINDOW, TRUE, nullptr, nullptr, RefuseControlCreation));
	EXPECT_EQ(L't', command[0]);
	for (int attempt = 0; attempt != 2; ++attempt) {
		command[0] = L't';
		EXPECT_EQ(DWORD{ ERROR_ACCESS_DENIED }, child.Start(L"test", command, startup,
			CREATE_DEFAULT_ERROR_MODE, nullptr, RefuseControlCreation));
		EXPECT_EQ(L'\0', command[0]);
		EXPECT_EQ(nullptr, child.Info().hProcess);
		EXPECT_EQ(nullptr, child.Info().hThread);
		EXPECT_EQ(0u, child.Info().dwProcessId);
	}
}

DWORD GdiObjectCount()
{
	::GdiFlush();
	return ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
}

// Keep resource lifetime independent of profile-specific icon files.
class LifetimeTestIcons final : public CImageListMgr {
public:
	void SetCount(int count) { m_nIconCount = count; }

	bool InstallSheet(LONG width, LONG height)
	{
		BITMAPINFO info{};
		info.bmiHeader.biSize = sizeof(info.bmiHeader);
		info.bmiHeader.biWidth = width;
		info.bmiHeader.biHeight = -height;
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		void* bits = nullptr;
		cxx::ResourceHolder<&::DeleteObject, HBITMAP> source{
			::CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0) };
		if (!source || !bits) return false;
		auto* pixels = static_cast<uint32_t*>(bits);
		std::fill_n(pixels, static_cast<size_t>(width) * height, 0x00010203u);
		pixels[1] = 0x00030405u;

		cxx::ResourceHolder<&::DeleteObject, HBITMAP> result{
			ResizeToolIcons(source.release(), m_pBits, m_bmpWidth, m_bmpHeight, m_cTrans) };
		if (!result) return false;
		cxx::ResourceHolder<&::DeleteDC> dc{ ::CreateCompatibleDC(nullptr) };
		if (!dc || !::SelectObject(dc.get(), result.get())) return false;
		m_hDC = dc.release();
		m_hIconBitmap = result.release();
		return true;
	}

	bool Grow()
	{
		const auto height = m_bmpHeight;
		Extend();
		return m_bmpHeight == height + cy();
	}

};

class MenuResourceLifetime : public ::testing::Test, public env::ShareDataTestSuite {
public:
	static void SetUpTestSuite() { SetUpShareData(); }
	static void TearDownTestSuite() { TearDownShareData(); }
};

TEST(NativeResourceLifetime, AutomationCopiesOwnIndependentEmbeddedNullStrings)
{
	SysString input(L"A\0B", 3);
	ASSERT_NE(nullptr, input.Data);
	SysString text(input.Data);
	ASSERT_NE(nullptr, text.Data);
	ASSERT_NE(input.Data, text.Data);
	VARIANT borrowed{};
	borrowed.vt = VT_BSTR | VT_BYREF;
	borrowed.pbstrVal = &input.Data;
	Variant first(borrowed);
	ASSERT_EQ(VT_BSTR, first.Data.vt);
	Variant second(first);
	ASSERT_EQ(VT_BSTR, second.Data.vt);
	ASSERT_NE(nullptr, first.Data.bstrVal);
	ASSERT_NE(nullptr, second.Data.bstrVal);
	ASSERT_NE(input.Data, first.Data.bstrVal);
	ASSERT_NE(first.Data.bstrVal, second.Data.bstrVal);
	input.Data[0] = L'X';
	first.Receive(1);
	EXPECT_EQ(3, text.Length());
	EXPECT_EQ(L'A', text.Data[0]);
	EXPECT_EQ(std::wstring(L"A\0B", 3), std::wstring(second.StringValue(), ::SysStringLen(second.Data.bstrVal)));
}

TEST(NativeResourceLifetime, ConvertingBorrowedBstrCopiesItsFullLength)
{
	SysString input(L"A\0B", 3);
	ASSERT_NE(nullptr, input.Data);
	VARIANT borrowed{};
	borrowed.vt = VT_BSTR | VT_BYREF;
	borrowed.pbstrVal = &input.Data;
	std::wstring converted;
	ASSERT_TRUE(variant_to_wstr(borrowed, converted));
	ASSERT_EQ(std::wstring(L"A\0B", 3), converted);
	ASSERT_EQ(3, input.Length());
	input.Data[2] = L'C';
	EXPECT_EQ(L'B', converted[2]);
	EXPECT_EQ(L'C', input.Data[2]);
}

TEST(MenuIconSheet, TopDownPixelsAndOwnershipSurviveGrowthAndReset)
{
	const DWORD before = GdiObjectCount();
	{
		LifetimeTestIcons icons;
		ASSERT_FALSE(icons.InstallSheet(4, 4));
		ASSERT_EQ(before, GdiObjectCount());
		ASSERT_TRUE(icons.InstallSheet(MAX_TOOLBAR_ICON_X * 16, MAX_TOOLBAR_ICON_Y * 16));
		const DWORD loaded = GdiObjectCount();
		ASSERT_EQ(before + 2, loaded);
		uint32_t row[] = { 1u, 1u };
		ASSERT_TRUE(icons.DrawToolIcon(row, 0, true, 2, 1));
		EXPECT_EQ(0u, row[0]);
		EXPECT_EQ(0xFF030405u, row[1]);
		EXPECT_FALSE(icons.DrawToolIcon(row, icons.Count(), true, 2, 1));
		EXPECT_FALSE(icons.DrawToolIcon(row, -1, true, 2, 1));
		EXPECT_FALSE(icons.DrawToolIcon(row, 0, true, icons.cx() + 1, 1));
		EXPECT_EQ(0xFF030405u, row[1]);
		ASSERT_TRUE(icons.Grow());
		ASSERT_TRUE(icons.DrawToolIcon(row, 0, false, 2, 1));
		EXPECT_EQ(0x80030405u, row[1]);
		icons.ResetExtend();
		ASSERT_TRUE(icons.DrawToolIcon(row, 0, true, 2, 1));
		EXPECT_EQ(0xFF030405u, row[1]);
		EXPECT_EQ(loaded, GdiObjectCount());
	}
	EXPECT_EQ(before, GdiObjectCount());
}

TEST_F(MenuResourceLifetime, ToolbarButtonStateFollowsItsOwnCommand)
{
	const CMenuDrawer drawer;
	// Fixed toolbar numbers persisted in sakura.ini include a leading separator.
	const auto before = drawer.getButton(16);
	EXPECT_EQ(F_OPEN_HfromtoC, before.idCommand);
	EXPECT_NE(0, before.fsState & TBSTATE_ENABLED);

	// Disabled slots between commands, plus the last dummy in the fixed table.
	for (const int number : { 17, 18, 481 }) {
		const auto disabled = drawer.getButton(number);
		EXPECT_EQ(F_DISABLE, disabled.idCommand) << number;
		EXPECT_EQ(0, disabled.fsState & TBSTATE_ENABLED) << number;
	}

	const auto after = drawer.getButton(19);
	EXPECT_EQ(F_ACTIVATE_SQLPLUS, after.idCommand);
	EXPECT_NE(0, after.fsState & TBSTATE_ENABLED);
}

TEST_F(MenuResourceLifetime, RecreateReleasesPreviousBitmaps)
{
	LifetimeTestIcons icons;
	icons.SetCount(4);
	const DWORD before = GdiObjectCount();
	{
		CMenuDrawer drawer;
		for (int iteration = 0; iteration < 20; ++iteration) {
			drawer.Create(::GetModuleHandleW(nullptr), icons);
		}
		EXPECT_EQ(before + 4, GdiObjectCount());
	}
	EXPECT_EQ(before, GdiObjectCount());
}

TEST_F(MenuResourceLifetime, ShrinkingAndClearingReleaseRemovedBitmaps)
{
	LifetimeTestIcons icons;
	const DWORD before = GdiObjectCount();
	{
		CMenuDrawer drawer;
		icons.SetCount(6);
		drawer.Create(::GetModuleHandleW(nullptr), icons);
		ASSERT_EQ(before + 6, GdiObjectCount());
		icons.SetCount(2);
		drawer.Create(::GetModuleHandleW(nullptr), icons);
		EXPECT_EQ(before + 2, GdiObjectCount());
		icons.SetCount(0);
		drawer.Create(::GetModuleHandleW(nullptr), icons);
		EXPECT_EQ(before, GdiObjectCount());
	}
	EXPECT_EQ(before, GdiObjectCount());
}

TEST_F(MenuResourceLifetime, AcceleratorMatchingPreservesSelectionAndExecution)
{
	LifetimeTestIcons icons;
	icons.SetCount(0);
	CMenuDrawer drawer;
	drawer.Create(::GetModuleHandleW(nullptr), icons);
	cxx::ResourceHolder<&::DestroyMenu> menu{ ::CreatePopupMenu() };
	ASSERT_NE(nullptr, menu.get());
	// A command with no toolbar mapping keeps this test independent of icons.
	constexpr int noIconCommand = -2;
	// An insertion that failed must not reserve an accelerator for a later item.
	drawer.MyAppendMenu(nullptr, MF_STRING, F_FILENEW, L"&Zed", L"", FALSE, noIconCommand);
	drawer.MyAppendMenu(menu, MF_STRING, F_FILENEW, L"&Alpha", L"", FALSE, noIconCommand);
	drawer.MyAppendMenu(menu, MF_STRING, F_FILEOPEN, L"&Beta", L"", FALSE, noIconCommand);
	drawer.MyAppendMenu(menu, MF_STRING, F_FILESAVE, L"&Another", L"", FALSE, noIconCommand);
	ASSERT_EQ(3, ::GetMenuItemCount(menu));
	const auto invoke = [&](wchar_t key) {
		return drawer.OnMenuChar(menu.get(), key);
	};
	EXPECT_EQ(MAKELONG(0, MNC_IGNORE), invoke(L'Z'));
	EXPECT_EQ(MAKELONG(1, MNC_EXECUTE), invoke(L'B'));
	EXPECT_EQ(MAKELONG(0, MNC_SELECT), invoke(L'A'));
	MENUITEMINFOW state{ sizeof(state) };
	state.fMask = MIIM_STATE;
	state.fState = MFS_HILITE;
	ASSERT_TRUE(::SetMenuItemInfoW(menu, 0, TRUE, &state));
	EXPECT_EQ(MAKELONG(2, MNC_SELECT), invoke(L'a'));
	state.fState = 0;
	ASSERT_TRUE(::SetMenuItemInfoW(menu, 0, TRUE, &state));
	state.fState = MFS_HILITE;
	ASSERT_TRUE(::SetMenuItemInfoW(menu, 2, TRUE, &state));
	EXPECT_EQ(MAKELONG(0, MNC_SELECT), invoke(L'A'));
	drawer.ResetContents();
	EXPECT_EQ(MAKELONG(0, MNC_IGNORE), invoke(L'A'));
}

void RecordHandleRelease(int* context, int weight, int* handle)
{
	*context += weight;
	++*handle;
}

TEST(NativeResourceLifetime, ResourceHolderTransfersContextAndReleasesExactlyOnce)
{
	using Owner = cxx::ResourceHolder<&RecordHandleRelease>;
	static_assert(std::is_same_v<Owner::pointer, int*>);
	static_assert(std::is_same_v<Owner::bound_tuple_t, std::tuple<int*, int>>);
	static_assert(!std::is_copy_constructible_v<Owner>);
	static_assert(!std::is_constructible_v<Owner, int*>);
	static_assert(sizeof(Owner) == sizeof(Owner::holder_type));
	static_assert(sizeof(Owner::Releaser) == sizeof(Owner::bound_tuple_t));
	using Bitmap = cxx::ResourceHolder<&::DeleteObject, HBITMAP>;
	static_assert(std::is_same_v<Bitmap::resource_type, HBITMAP>);
	static_assert(std::is_nothrow_constructible_v<Bitmap, HBITMAP>);
	static_assert(!std::is_convertible_v<HBITMAP, Bitmap>);

	int original = 0, replacement = 0;
	int first = 0, second = 0, detached = 0, last = 0;
	{
		Owner source(&original, 1);
		source = &first;
		Owner target(&replacement, 2);
		target = &second;
		ASSERT_EQ(&second, target.get());
		target = std::move(source);
		EXPECT_FALSE(source);
		EXPECT_EQ(1, second);
		EXPECT_EQ(2, replacement);
		target.reset(&detached);
		EXPECT_EQ(1, first);
		EXPECT_EQ(1, original);
		EXPECT_EQ(&detached, target.release());
		target.reset(nullptr);
		target = &last;
		target.updateBound(&replacement, 3);
		EXPECT_EQ(0, last);
		EXPECT_EQ(2, replacement);
	}
	EXPECT_EQ(1, original);
	EXPECT_EQ(5, replacement);
	EXPECT_EQ(1, first);
	EXPECT_EQ(1, second);
	EXPECT_EQ(0, detached);
	EXPECT_EQ(1, last);
	// release() handed the caller the remaining obligation, with no connection to the rebound owner.
	int caller = 0;
	RecordHandleRelease(&caller, 7, &detached);
	EXPECT_EQ(1, detached);
	EXPECT_EQ(7, caller);
	EXPECT_EQ(5, replacement);
}

TEST(NativeResourceLifetime, WindowFontReleasesFontAfterScope)
{
	const auto instance = ::GetModuleHandleW(nullptr);
	cxx::ResourceHolder<&::DestroyWindow> window{ ::CreateWindowExW(0,
		L"STATIC", L"", WS_POPUP, 0, 0, 16, 16,
		nullptr, nullptr, instance, nullptr) };
	ASSERT_NE(nullptr, window.get());
	LOGFONTW font{};
	font.lfHeight = -16;
	HFONT selectedFont = nullptr;
	LOGFONTW selectedFontData{};
	{
		CDCFont owner(font, window);
		const HDC dc = owner.GetHDC();
		ASSERT_NE(nullptr, dc);
		selectedFont = static_cast<HFONT>(::GetCurrentObject(dc, OBJ_FONT));
		ASSERT_NE(nullptr, selectedFont);
		ASSERT_NE(::GetStockObject(SYSTEM_FONT), selectedFont);
		ASSERT_EQ(sizeof(selectedFontData),
			::GetObjectW(selectedFont, sizeof(selectedFontData), &selectedFontData));
	}
	::GdiFlush();
	// GetObjectType can retain the type even after a font handle is deleted.
	EXPECT_EQ(0, ::GetObjectW(selectedFont, sizeof(selectedFontData), &selectedFontData));
}

TEST(NativeResourceLifetime, RepeatedWindowFontScopesDoNotAccumulateGdiObjects)
{
	LOGFONTW font{};
	font.lfHeight = -16;
	{ CDCFont warmup(font); }
	const DWORD before = GdiObjectCount();
	for (int iteration = 0; iteration < 128; ++iteration) {
		CDCFont owner(font);
		ASSERT_NE(nullptr, owner.GetHDC());
	}
	EXPECT_EQ(before, GdiObjectCount());
}

#if defined(_MSC_VER) && defined(_DEBUG)
TEST(NativeResourceLifetime, MemoryBufferReleasesCopyMoveGrowthAndResetAllocations)
{
	const std::array<char, 1024> data{};
	_CrtMemState before{}, after{};
	_CrtMemCheckpoint(&before);
	for (int iteration = 0; iteration < 128; ++iteration) {
		CMemory source(data.data(), data.size());
		CMemory copy(source);
		copy.AppendRawData(data.data(), data.size());
		CMemory moved(std::move(copy));
		source = std::move(moved);
		source.AllocBuffer(8192);
		source.ShrinkBuffer();
		copy = source;
		source.Reset();
	}
	_CrtMemCheckpoint(&after);
	EXPECT_EQ(before.lCounts[_NORMAL_BLOCK], after.lCounts[_NORMAL_BLOCK]);
	EXPECT_EQ(before.lSizes[_NORMAL_BLOCK], after.lSizes[_NORMAL_BLOCK]);
}
#endif

} // namespace
