/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"

#include <gtest/gtest.h>

#include <functional>

#include "workbench/controls/COverlayScrollbar.h"
#include "cxx/ResourceHolder.hpp"

namespace {

using workbench::controls::NormalizeOverlayScrollbarModel;
using workbench::controls::OverlayScrollbarModel;
using workbench::controls::ResolveOverlayScrollbarColors;

TEST(OverlayScrollbarThicknessTest, IsTheListScrollbarSizeScaledLikeMulDiv)
{
	EXPECT_EQ(10U, workbench::controls::kOverlayScrollbarThicknessDip);
	for (const unsigned int dpi : { 96U, 120U, 144U, 168U, 192U }) {
		EXPECT_EQ(::MulDiv(10, static_cast<int>(dpi), 96),
			workbench::controls::OverlayScrollbarThickness(dpi)) << dpi;
	}
	EXPECT_EQ(10, workbench::controls::OverlayScrollbarThickness(0U));
}

TEST(OverlayScrollbarModelTest, NormalizesNegativeExtentsAndOffset)
{
	const auto model = NormalizeOverlayScrollbarModel(OverlayScrollbarModel{ -1, -2, -3 });
	EXPECT_EQ(0, model.contentExtent);
	EXPECT_EQ(0, model.viewportExtent);
	EXPECT_EQ(0, model.offset);
}

TEST(OverlayScrollbarModelTest, HidesTheRangeWhenTheViewportCoversTheContent)
{
	const auto model = NormalizeOverlayScrollbarModel(OverlayScrollbarModel{ 80, 120, 45 });
	EXPECT_EQ(80, model.contentExtent);
	EXPECT_EQ(120, model.viewportExtent);
	EXPECT_EQ(0, model.offset);
}

TEST(OverlayScrollbarModelTest, ClampsOffsetToTheMaximumPixelOffset)
{
	const auto model = NormalizeOverlayScrollbarModel(OverlayScrollbarModel{ 500, 120, 900 });
	EXPECT_EQ(380, model.offset);
}

TEST(OverlayScrollbarModelTest, PreservesAnOffsetInsideThePixelRange)
{
	const auto model = NormalizeOverlayScrollbarModel(OverlayScrollbarModel{ 500, 120, 75 });
	EXPECT_EQ(75, model.offset);
}

TEST(OverlayScrollbarColorTest, ResolvesVsCodeLightSliderStatesOverTheOwningSurface)
{
	const auto palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Light);
	const auto colors = ResolveOverlayScrollbarColors(palette, palette.Color(theme::ColorRole::SideBar));

	EXPECT_EQ(RGB(0xF8, 0xF8, 0xF8), colors.Track(false));
	EXPECT_EQ(colors.Track(false), colors.Track(true));
	EXPECT_EQ(RGB(0xBD, 0xBD, 0xBD), colors.Thumb(false, false));
	EXPECT_EQ(RGB(0x90, 0x90, 0x90), colors.Thumb(true, false));
	EXPECT_EQ(RGB(0x63, 0x63, 0x63), colors.Thumb(false, true));
}

TEST(OverlayScrollbarWindowTest, ScrollbarControlCoversTheReservedModelRectangle)
{
	cxx::ResourceHolder<&::DestroyWindow> host{ ::CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED,
		0, 0, 320, 240, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_TRUE(host);
	const auto parent = host.get();
	const auto model = ::CreateWindowExW(0, WC_SCROLLBAR, L"",
		WS_CHILD | WS_VISIBLE | SBS_VERT, 40, 20, 17, 150,
		parent, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	ASSERT_NE(nullptr, model);

	SCROLLINFO info{ sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS };
	info.nMin = 0;
	info.nMax = 9;
	info.nPage = 10;
	info.nPos = 0;
	(void)::SetScrollInfo(model, SB_CTL, &info, FALSE);

	workbench::controls::COverlayScrollbar overlay;
	ASSERT_TRUE(overlay.Create(parent, model, [](int) {},
		workbench::controls::OverlayScrollbarSource::ScrollbarControl));
	overlay.SetBounds(RECT{ 40, 20, 57, 170 });
	overlay.Update();

	EXPECT_EQ(0, ::GetWindowLongPtrW(model, GWL_STYLE) & WS_VISIBLE);
	ASSERT_NE(nullptr, overlay.Get());
	EXPECT_NE(0, ::GetWindowLongPtrW(overlay.Get(), GWL_STYLE) & WS_VISIBLE);
	RECT modelRect{};
	RECT overlayRect{};
	ASSERT_TRUE(::GetWindowRect(model, &modelRect));
	ASSERT_TRUE(::GetWindowRect(overlay.Get(), &overlayRect));
	EXPECT_EQ(modelRect.left, overlayRect.left);
	EXPECT_EQ(modelRect.top, overlayRect.top);
	EXPECT_EQ(modelRect.right, overlayRect.right);
	EXPECT_EQ(modelRect.bottom, overlayRect.bottom);

	overlay.Destroy();
	EXPECT_TRUE(::IsWindow(model));
}

using ChildNotification = std::function<void(cxx::WindowMessage::Handle)>;

LRESULT CALLBACK ObserveChildCreation(cxx::WindowMessage::Handle parent, UINT message,
	cxx::WindowMessage::Word word, cxx::WindowMessage::Long param, UINT_PTR, DWORD_PTR context)
{
	if (message == WM_PARENTNOTIFY && LOWORD(word) == WM_CREATE) {
		const auto& notify = *reinterpret_cast<const ChildNotification*>(context);
		notify(cxx::WindowMessage::Sender(param));
	}
	return ::DefSubclassProc(parent, message, word, param);
}

TEST(OverlayScrollbarWindowTest, ParentCanReplaceTheChildDuringCreationWithoutLosingItsBinding)
{
	using namespace workbench::controls;
	const auto instance = ::GetModuleHandleW(nullptr);
	cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(0, WC_STATIC, L"", WS_POPUP,
		0, 0, 220, 40, nullptr, nullptr, instance, nullptr) };
	ASSERT_TRUE(parent);
	const auto target = ::CreateWindowExW(0, WC_STATIC, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
		0, 0, 200, 30, parent.get(), nullptr, instance, nullptr);
	ASSERT_NE(nullptr, target);
	COverlayScrollbar overlay(OverlayScrollbarOrientation::Horizontal);
	const auto create = [&] {
		return overlay.Create(parent.get(), target, [](int) {}, OverlayScrollbarSource::ExplicitModel);
	};
	bool notified = false;
	bool childBound = false;
	bool duplicateAccepted = false;
	bool replacementCreated = false;
	cxx::WindowMessage::Handle replacement{};
	ChildNotification notify = [&](cxx::WindowMessage::Handle child) {
		if (notified) return;
		notified = true;
		childBound = overlay.Get() == child;
		duplicateAccepted = create();
		overlay.Destroy();
		if (duplicateAccepted) return;
		replacementCreated = create();
		replacement = overlay.Get();
	};
	ASSERT_TRUE(::SetWindowSubclass(parent.get(), ObserveChildCreation, 1, reinterpret_cast<DWORD_PTR>(&notify)));
	const bool originalCreated = create();
	EXPECT_TRUE(::RemoveWindowSubclass(parent.get(), ObserveChildCreation, 1));
	ASSERT_TRUE(notified);
	EXPECT_TRUE(childBound);
	EXPECT_FALSE(duplicateAccepted);
	EXPECT_FALSE(originalCreated);
	ASSERT_TRUE(replacementCreated);
	ASSERT_EQ(replacement, overlay.Get());
	ASSERT_TRUE(::IsWindow(replacement));
	overlay.Destroy();
	EXPECT_FALSE(::IsWindow(replacement));
	EXPECT_TRUE(create());
}

TEST(OverlayScrollbarWindowTest, ReplacingTheBindingDuringTrackClickDoesNotCaptureTheNewWindow)
{
	using namespace workbench::controls;
	const auto instance = ::GetModuleHandleW(nullptr);
	cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(0, WC_STATIC, L"", WS_POPUP,
		0, 0, 220, 40, nullptr, nullptr, instance, nullptr) };
	ASSERT_TRUE(parent);
	const auto target = ::CreateWindowExW(0, WC_STATIC, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
		0, 0, 200, 30, parent.get(), nullptr, instance, nullptr);
	ASSERT_NE(nullptr, target);
	COverlayScrollbar overlay(OverlayScrollbarOrientation::Horizontal);
	const auto configure = [&] {
		overlay.SetBounds(RECT{0, 0, 200, 10});
		overlay.SetScrollModel({1000, 200, 0});
		overlay.Update();
	};
	int received = 0;
	int replacementCalls = 0;
	bool replaced = false;
	ASSERT_TRUE(overlay.Create(parent.get(), target, [&](int position) {
		received = position;
		overlay.Destroy();
		replaced = overlay.Create(parent.get(), target, [&](int) { ++replacementCalls; },
			OverlayScrollbarSource::ExplicitModel);
		if (replaced) configure();
	}, OverlayScrollbarSource::ExplicitModel));
	configure();
	cxx::WindowMessage::Send<void>(overlay.Get(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(130, 5));
	ASSERT_TRUE(replaced);
	EXPECT_GT(received, 0);
	ASSERT_NE(nullptr, overlay.Get());
	EXPECT_NE(overlay.Get(), ::GetCapture());
	cxx::WindowMessage::Send<void>(overlay.Get(), WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(165, 5));
	EXPECT_EQ(0, replacementCalls);
	// Native teardown clears the binding even when the wrapper outlives its window.
	ASSERT_TRUE(::DestroyWindow(overlay.Get()));
	EXPECT_EQ(nullptr, overlay.Get());
	overlay.Destroy();
}

} // namespace
