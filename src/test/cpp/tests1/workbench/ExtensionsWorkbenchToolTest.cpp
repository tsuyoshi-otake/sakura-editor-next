/*! @file */
/*
Copyright (C) 2026, Sakura Editor Organization

SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "../senp/TestExtensionPackages.h"
#include "cxx/WindowMessage.hpp"

#include <numeric>
#include <algorithm>
#include <iterator>
#include <gtest/gtest.h>

#include <shellapi.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "dlg/ModalDialogCloser.hpp"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "senp/SenpManagementService.h"
#include "senp/SenpRuntimeService.h"
#include "workbench/SenpWindowExtensions.h"
#include "workbench/extensions/CExtensionsWorkbenchTool.h"

namespace {
using cxx::WindowMessage;

[[nodiscard]] cxx::ResourceHolder<&::DestroyWindow> CreateExtensionsParent(const wchar_t* title)
{
	return cxx::ResourceHolder<&::DestroyWindow>(::CreateWindowExW(0, L"STATIC", title, WS_POPUP,
		0, 0, 800, 600, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr));
}

class MemorySurface final {
public:
	MemorySurface(int width, int height)
	{
		m_dc = ::CreateCompatibleDC(nullptr);
		if (m_dc == nullptr) return;
		BITMAPINFO info{};
		info.bmiHeader.biSize = sizeof(info.bmiHeader);
		info.bmiHeader.biWidth = width;
		info.bmiHeader.biHeight = -height;
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		void* bits = nullptr;
		m_bitmap = ::CreateDIBSection(m_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
		if (m_bitmap != nullptr) m_previous = ::SelectObject(m_dc, m_bitmap);
	}
	~MemorySurface()
	{
		if (m_previous != nullptr) ::SelectObject(m_dc, m_previous);
		if (m_bitmap != nullptr) ::DeleteObject(m_bitmap);
		if (m_dc != nullptr) ::DeleteDC(m_dc);
	}
	MemorySurface(const MemorySurface&) = delete;
	MemorySurface& operator=(const MemorySurface&) = delete;

	[[nodiscard]] bool IsValid() const noexcept
	{
		return m_dc != nullptr && m_bitmap != nullptr && m_previous != nullptr;
	}
	[[nodiscard]] HDC Dc() const noexcept { return m_dc; }
	[[nodiscard]] LRESULT PrintClient(cxx::WindowMessage::Handle window) const noexcept
	{
		return ::SendMessageW(window, WM_PRINTCLIENT, cxx::WindowMessage::ToWord(m_dc), 0);
	}
	[[nodiscard]] COLORREF Pixel(int x, int y) const noexcept { return ::GetPixel(m_dc, x, y); }

private:
	HDC m_dc = nullptr;
	HBITMAP m_bitmap = nullptr;
	HGDIOBJ m_previous = nullptr;
};

int MeasureActionButtonWidth(WindowMessage::Handle view, WindowMessage::Handle button, std::wstring_view label)
{
	HDC dc = ::GetDC(view);
	if (dc == nullptr) return 0;
	SIZE textSize{};
	const HFONT font = reinterpret_cast<HFONT>(::SendMessageW(button, WM_GETFONT, 0, 0));
	const HGDIOBJ previousFont = font == nullptr ? nullptr : ::SelectObject(dc, font);
	const BOOL measured = ::GetTextExtentPoint32W(
		dc, label.data(), static_cast<int>(label.size()), &textSize);
	if (previousFont != nullptr) ::SelectObject(dc, previousFont);
	::ReleaseDC(view, dc);
	if (measured == FALSE) return 0;
	// 5-DIP horizontal padding + 1-DIP border on both sides at 96 DPI.
	return textSize.cx + 2 * (5 + 1);
}

std::wstring ExtensionActionLabel(bool installed)
{
	return std::wstring(CSelectLang::LoadStringW(installed
		? STR_WORKBENCH_EXTENSIONS_UNINSTALL : STR_WORKBENCH_EXTENSIONS_INSTALL));
}

class TemporaryPackageFile final {
public:
	explicit TemporaryPackageFile(std::wstring_view suffix)
	{
		wchar_t tempPath[MAX_PATH]{};
		wchar_t candidate[MAX_PATH]{};
		if (::GetTempPathW(static_cast<DWORD>(std::size(tempPath)), tempPath) == 0
			|| ::GetTempFileNameW(tempPath, L"sen", 0, candidate) == 0) {
			return;
		}
		(void)::DeleteFileW(candidate);
		m_path = std::filesystem::path(candidate);
		m_path += std::wstring(suffix);
		const HANDLE file = ::CreateFileW(m_path.c_str(), GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
			FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE) {
			m_path.clear();
			return;
		}
		::CloseHandle(file);
	}
	~TemporaryPackageFile()
	{
		if (!m_path.empty()) (void)::DeleteFileW(m_path.c_str());
	}
	TemporaryPackageFile(const TemporaryPackageFile&) = delete;
	TemporaryPackageFile& operator=(const TemporaryPackageFile&) = delete;
	TemporaryPackageFile(TemporaryPackageFile&& other) noexcept
		: m_path(std::move(other.m_path))
	{
		other.m_path.clear();
	}
	TemporaryPackageFile& operator=(TemporaryPackageFile&& other) noexcept
	{
		if (this == &other) return *this;
		if (!m_path.empty()) (void)::DeleteFileW(m_path.c_str());
		m_path = std::move(other.m_path);
		other.m_path.clear();
		return *this;
	}

	[[nodiscard]] bool IsValid() const noexcept { return !m_path.empty(); }
	[[nodiscard]] const std::filesystem::path& Path() const noexcept { return m_path; }

private:
	std::filesystem::path m_path;
};

class DropFilesPayload final {
public:
	explicit DropFilesPayload(const std::vector<std::wstring>& paths)
	{
		const auto characterCount = std::accumulate(paths.begin(), paths.end(), std::size_t{ 1 },
			[](std::size_t count, const auto& path) { return count + path.size() + 1; });
		const SIZE_T bytes = sizeof(DROPFILES) + characterCount * sizeof(wchar_t);
		m_global = ::GlobalAlloc(GHND, bytes);
		if (m_global == nullptr) return;
		auto* drop = static_cast<DROPFILES*>(::GlobalLock(m_global));
		if (drop == nullptr) {
			::GlobalFree(m_global);
			m_global = nullptr;
			return;
		}
		drop->pFiles = sizeof(DROPFILES);
		drop->fWide = TRUE;
		auto* target = reinterpret_cast<wchar_t*>(
			reinterpret_cast<std::byte*>(drop) + sizeof(DROPFILES));
		for (const auto& path : paths) {
			std::memcpy(target, path.c_str(), (path.size() + 1) * sizeof(wchar_t));
			target += path.size() + 1;
		}
		*target = L'\0';
		::GlobalUnlock(m_global);
	}
	~DropFilesPayload()
	{
		if (m_global != nullptr) (void)::GlobalFree(m_global);
	}
	DropFilesPayload(const DropFilesPayload&) = delete;
	DropFilesPayload& operator=(const DropFilesPayload&) = delete;

	[[nodiscard]] bool IsValid() const noexcept { return m_global != nullptr; }
	[[nodiscard]] HDROP Release() noexcept
	{
		const HDROP drop = reinterpret_cast<HDROP>(m_global);
		m_global = nullptr;
		return drop;
	}

private:
	HGLOBAL m_global = nullptr;
};

bool SendDrop(WindowMessage::Handle view, const std::vector<std::wstring>& paths)
{
	if (!::IsWindow(view)) return false;
	DropFilesPayload payload(paths);
	if (!payload.IsValid()) return false;
	(void)::SendMessageW(view, WM_DROPFILES,
		WindowMessage::ToWord(payload.Release()), 0);
	return true;
}

class FakeManagementService final : public senp::ISenpManagementService {
public:
	[[nodiscard]] senp::ManagementOperationResult Start() override
	{
		return { senp::EManagementOperationStatus::Succeeded, Snapshot() };
	}
	[[nodiscard]] senp::ManagementOperationResult InstallDeveloperPackage(
		std::wstring_view packagePath, bool enable) override
	{
		developerInstallPaths.emplace_back(packagePath);
		developerInstallEnabled.push_back(enable);
		return { senp::EManagementOperationStatus::Succeeded, Snapshot() };
	}
	[[nodiscard]] senp::ManagementOperationResult InstallBuiltInPackage(
		std::wstring_view extensionId) override
	{
		lastBuiltInInstall = std::wstring(extensionId);
		for (auto& extension : entries) {
			if (extension.Id() != extensionId) continue;
			senp::test::Revise(extension, { .installed = true, .enabled = true });
		}
		return { senp::EManagementOperationStatus::Succeeded, Snapshot() };
	}
	[[nodiscard]] senp::ManagementOperationResult UninstallBuiltInPackage(
		std::wstring_view extensionId) override
	{
		lastBuiltInUninstall = std::wstring(extensionId);
		if (failUninstall) return Failure();
		for (auto& extension : entries) {
			if (extension.Id() != extensionId) continue;
			senp::test::Revise(extension, { .installed = false, .enabled = false });
		}
		return { senp::EManagementOperationStatus::Succeeded, Snapshot() };
	}
	[[nodiscard]] senp::ManagementOperationResult SetExtensionEnabled(
		std::wstring_view extensionId, bool enabled) override
	{
		lastEnabledId = std::wstring(extensionId);
		lastEnabledValue = enabled;
		for (auto& extension : entries) {
			if (extension.Id() != extensionId) continue;
			senp::test::Revise(extension, { .enabled = enabled });
		}
		return { senp::EManagementOperationStatus::Succeeded, Snapshot() };
	}
	[[nodiscard]] senp::ManagementOperationResult UninstallPackage(
		std::wstring_view stateName) override
	{
		lastPackageUninstall = std::wstring(stateName);
		if (failUninstall) return Failure();
		const auto stem = std::wstring_view(stateName).substr(
			0, stateName.size() > 5 ? stateName.size() - 5 : 0);
		std::erase_if(entries, [&](const auto& extension) {
			return extension.Id() == stem || extension.StateName() == stateName;
		});
		return { senp::EManagementOperationStatus::Succeeded, Snapshot() };
	}
	[[nodiscard]] senp::ManagementOperationResult Refresh() override
	{
		return { senp::EManagementOperationStatus::Succeeded, Snapshot() };
	}
	void Stop() noexcept override {}
	[[nodiscard]] senp::ManagementSnapshot Snapshot() const override
	{
		return { state, Revision(), entries };
	}
	[[nodiscard]] std::uint64_t Revision() const override { return revision.load(); }

	void SetReady() { state = senp::EManagementState::Ready; }
	void SetRevision(std::uint64_t value) noexcept { revision.store(value); }
	void AddExtension(const senp::ExtensionListing& listing) { entries.emplace_back(listing); }
	void AddExtension(senp::ExtensionDescriptor extension) { entries.push_back(std::move(extension)); }
	void FailUninstall() noexcept { failUninstall = true; }
	[[nodiscard]] const auto& LastBuiltInInstall() const noexcept { return lastBuiltInInstall; }
	[[nodiscard]] const auto& LastBuiltInUninstall() const noexcept { return lastBuiltInUninstall; }
	[[nodiscard]] const auto& LastEnabledId() const noexcept { return lastEnabledId; }
	[[nodiscard]] const auto& LastPackageUninstall() const noexcept { return lastPackageUninstall; }
	[[nodiscard]] bool LastEnabledValue() const noexcept { return lastEnabledValue; }
	[[nodiscard]] const auto& DeveloperInstallPaths() const noexcept { return developerInstallPaths; }
	[[nodiscard]] const auto& DeveloperInstallEnabled() const noexcept { return developerInstallEnabled; }

private:

	// A failed operation keeps the previous snapshot and carries the tool's
	// diagnostic, as the real service does.
	[[nodiscard]] senp::ManagementOperationResult Failure() const
	{
		return { senp::EManagementOperationStatus::Failed, { state, Revision(), entries, L"package store busy" } };
	}

	// Runtime workers read revisions concurrently with UI invalidation. The
	// descriptor cohort itself is populated before the runtime starts.
	std::atomic<std::uint64_t> revision{};
	senp::EManagementState state{ senp::EManagementState::Created };
	std::vector<senp::ExtensionDescriptor> entries;
	bool failUninstall = false;
	std::wstring lastBuiltInInstall;
	std::wstring lastBuiltInUninstall;
	std::wstring lastEnabledId;
	std::wstring lastPackageUninstall;
	bool lastEnabledValue = false;
	std::vector<std::wstring> developerInstallPaths;
	std::vector<bool> developerInstallEnabled;
};

class DropViewFixture final {
public:
	DropViewFixture() = default;
	~DropViewFixture()
	{
		tool.Close();
	}
	DropViewFixture(const DropViewFixture&) = delete;
	DropViewFixture& operator=(const DropViewFixture&) = delete;

	bool Initialize()
	{
		parent = CreateExtensionsParent(L"Extensions drop test parent");
		if (!parent || !tool.Create(parent.get())) return false;
		tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
		service.SetReady();
		tool.SetManagementService(&service);
		tool.SetExtensionsChangedCallback([this] { ++extensionsChanged; });
		return true;
	}

	[[nodiscard]] auto& Tool() noexcept { return tool; }
	[[nodiscard]] const auto& Service() const noexcept { return service; }
	[[nodiscard]] int ExtensionsChanged() const noexcept { return extensionsChanged; }

private:
	cxx::ResourceHolder<&::DestroyWindow> parent;
	workbench::extensions::CExtensionsWorkbenchTool tool;
	FakeManagementService service;
	int extensionsChanged = 0;
};

TEST(ExtensionsWorkbenchTool, CreatesNativeViewDuringSynchronousWindowMessages)
{
	auto parent = CreateExtensionsParent(L"Extensions test parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	const bool created = tool.Create(parent);
	EXPECT_TRUE(created) << "CreateWindowExW failed with error " << ::GetLastError();
	if (!created) return;

	const auto view = tool.GetHwnd();
	ASSERT_NE(nullptr, view);
	EXPECT_TRUE(::IsWindow(view));
	EXPECT_EQ(parent.get(), ::GetParent(view));
	wchar_t className[64]{};
	ASSERT_GT(::GetClassNameW(view, className, static_cast<int>(std::size(className))), 0);
	EXPECT_STREQ(L"SakuraSenpExtensionsView", className);

	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	RECT bounds{};
	ASSERT_TRUE(::GetWindowRect(view, &bounds));
	EXPECT_EQ(480, bounds.right - bounds.left);
	EXPECT_EQ(320, bounds.bottom - bounds.top);

	tool.Close();
	EXPECT_EQ(nullptr, tool.GetHwnd());
	EXPECT_FALSE(::IsWindow(view));
}

TEST(ExtensionsWorkbenchTool, NativeParentDestructionReleasesTheViewBeforeClose)
{
	auto parent = CreateExtensionsParent(L"Extensions teardown test parent");
	ASSERT_NE(nullptr, parent.get());
	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	const auto view = tool.GetHwnd();
	ASSERT_TRUE(::IsWindow(view));
	parent.reset(nullptr);
	EXPECT_FALSE(::IsWindow(view));
	EXPECT_EQ(nullptr, tool.GetHwnd());
	EXPECT_FALSE(SendDrop(view, { L"closed.senp" }));
	tool.Close();
	tool.Close();
}

TEST(ExtensionsWorkbenchTool, UsesOneCompactListWithoutSearchOrSectionHeaders)
{
	auto parent = CreateExtensionsParent(L"Extensions theme test parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	const auto view = tool.GetHwnd();
	ASSERT_NE(nullptr, view);
	EXPECT_EQ(nullptr, ::GetDlgItem(view, 1));
	EXPECT_EQ(nullptr, ::GetDlgItem(view, 2));
	EXPECT_EQ(nullptr, ::FindWindowExW(view, nullptr, L"EDIT", nullptr));

	FakeManagementService service;
	service.SetReady();
	service.AddExtension({
		.id = L"sakura.indent-rainbow",
		.displayName = L"Indent Rainbow",
		.version = L"0.1.0",
		.publisher = L"sakura.builtin",
		.description = L"Colors indentation levels in the active editor.",
		.installed = true,
		.builtIn = true,
		.enabled = true,
	});
	tool.SetManagementService(&service);

	auto palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	palette = palette.WithColors({
		{ theme::ColorRole::SideBar, { 0x10, 0x11, 0x12 } },
		{ theme::ColorRole::Raised, { 0x20, 0x21, 0x22 } },
		{ theme::ColorRole::PrimaryText, { 0xD0, 0xD1, 0xD2 } },
		{ theme::ColorRole::DisabledText, { 0x70, 0x71, 0x72 } },
		{ theme::ColorRole::Accent, { 0x30, 0x90, 0xD0 } },
		{ theme::ColorRole::Border, { 0x61, 0x62, 0x63 } },
	});
	tool.SetPalette(palette);

	MemorySurface surface(480, 320);
	ASSERT_TRUE(surface.IsValid());
	ASSERT_EQ(0, surface.PrintClient(view));
	// The first extension starts at the top of the ViewContainer body. There is
	// no search header, Built-in section, Installed section, or README card.
	EXPECT_EQ(palette.Color(theme::ColorRole::SideBar).ToColorRef(), surface.Pixel(2, 0));
	EXPECT_EQ(palette.Color(theme::ColorRole::SideBar).ToColorRef(), surface.Pixel(2, 71));
}

TEST(ExtensionsWorkbenchTool, RuntimeDiagnosticJoinsTheBannerStrip)
{
	auto parent = CreateExtensionsParent(L"Extensions diagnostic parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	FakeManagementService service;
	service.SetReady();
	service.AddExtension({
		.id = L"sakura.indent-rainbow",
		.displayName = L"Indent Rainbow",
		.installed = true,
		.builtIn = true,
		.enabled = true,
	});
	tool.SetManagementService(&service);

	const auto rowActionTop = [&tool] {
		const auto button = ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", nullptr);
		EXPECT_NE(nullptr, button);
		RECT bounds{};
		::GetWindowRect(button, &bounds);
		::MapWindowPoints(HWND_DESKTOP, tool.GetHwnd(), reinterpret_cast<POINT*>(&bounds), 2);
		return bounds.top;
	};
	const auto undisturbed = rowActionTop();
	// The runtime's crash retirement shares the banner the management
	// diagnostic already reserves: the row moves down by the strip's height.
	tool.SetRuntimeDiagnosticQuery([] {
		return std::wstring(L"Extension host terminated unexpectedly 3 times within the last 5 minutes: ext.a");
	});
	EXPECT_EQ(undisturbed + 44, rowActionTop());
	// A cleared diagnostic gives the strip back.
	tool.SetRuntimeDiagnosticQuery({});
	EXPECT_EQ(undisturbed, rowActionTop());
}

TEST(ExtensionsWorkbenchTool, AnInvalidListingRowGetsNoRowAction)
{
	auto parent = CreateExtensionsParent(L"Extensions invalid row parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	FakeManagementService service;
	service.SetReady();
	service.AddExtension({
		.id = L"pkg-broken",
		.displayName = L"pkg-broken",
		.installed = true,
		.invalidCode = L"checksumMismatch",
		.invalidMessage = L"module/extension.wasm",
	});
	tool.SetManagementService(&service);
	// A row the package tool could not read, and that names no state file to
	// remove, has no row action at all: never a button that cannot work.
	EXPECT_EQ(nullptr, ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", nullptr));
}

TEST(ExtensionsWorkbenchTool, AnInvalidListingRowShowsOnlyUninstall)
{
	auto parent = CreateExtensionsParent(L"Extensions invalid row parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	FakeManagementService service;
	service.SetReady();
	service.AddExtension({
		.id = L"pkg-broken",
		.displayName = L"pkg-broken",
		.installed = true,
		.invalidCode = L"checksumMismatch",
		.invalidMessage = L"module/extension.wasm",
		.stateName = L"pkg-broken.json",
	});
	tool.SetManagementService(&service);
	// The only action on an unreadable state row is Uninstall: never Enable
	// or Install.
	const auto uninstall = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_UNINSTALL));
	EXPECT_NE(nullptr, ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", uninstall.c_str()));
	const auto enable = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_ENABLE));
	const auto install = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_INSTALL));
	EXPECT_EQ(nullptr, ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", enable.c_str()));
	EXPECT_EQ(nullptr, ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", install.c_str()));
}

TEST(ExtensionsWorkbenchTool, UninstallsAnInvalidRowByItsStateFileName)
{
	auto parent = CreateExtensionsParent(L"Extensions invalid uninstall parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	FakeManagementService service;
	service.SetReady();
	service.AddExtension({
		.id = L"pkg-broken",
		.displayName = L"pkg-broken",
		.installed = true,
		.invalidCode = L"checksumMismatch",
		.stateName = L"pkg-broken.json",
	});
	tool.SetManagementService(&service);
	int modals = 0;
	tool.SetMessageBoxHook([&modals](WindowMessage::Handle, const std::wstring&, const std::wstring&, UINT) {
		++modals;
		return IDOK;
	});

	const auto uninstall = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_UNINSTALL));
	const auto button = ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", uninstall.c_str());
	ASSERT_NE(nullptr, button);
	(void)::SendMessageW(button, BM_CLICK, 0, 0);
	// VS Code uninstalls on the click: no confirmation. The service is invoked
	// with the state file name, never the manifest id of a corrupt state row.
	EXPECT_EQ(0, modals);
	EXPECT_EQ(L"pkg-broken.json", service.LastPackageUninstall());
	EXPECT_EQ(nullptr, ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", nullptr));
}

TEST(ExtensionsWorkbenchTool, AnInstalledDeveloperRowShowsDisableAndUninstall)
{
	auto parent = CreateExtensionsParent(L"Extensions dev row parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	FakeManagementService service;
	service.SetReady();
	service.AddExtension({
		.id = L"dev-pkg",
		.displayName = L"Dev Package",
		.installed = true,
		.enabled = true,
		.trust = L"developer",
	});
	tool.SetManagementService(&service);
	// VS Code parity: an installed extension offers Disable and Uninstall.
	const auto disable = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_DISABLE));
	const auto enable = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_ENABLE));
	const auto uninstall = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_UNINSTALL));
	EXPECT_NE(nullptr, ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", disable.c_str()));
	EXPECT_NE(nullptr, ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", uninstall.c_str()));
	EXPECT_EQ(nullptr, ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", enable.c_str()));
}

TEST(ExtensionsWorkbenchTool, TogglesADeveloperPackageEnabledStateFromItsRowButton)
{
	auto parent = CreateExtensionsParent(L"Extensions dev toggle parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	FakeManagementService service;
	service.SetReady();
	service.AddExtension({
		.id = L"dev-pkg",
		.displayName = L"Dev Package",
		.installed = true,
		.enabled = true,
		.trust = L"developer",
	});
	tool.SetManagementService(&service);

	const auto disable = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_DISABLE));
	const auto button = ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", disable.c_str());
	ASSERT_NE(nullptr, button);
	(void)::SendMessageW(button, BM_CLICK, 0, 0);
	EXPECT_EQ(L"dev-pkg", service.LastEnabledId());
	EXPECT_FALSE(service.LastEnabledValue());
	// After disabling, the same slot flips to Enable.
	const auto enable = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_ENABLE));
	EXPECT_NE(nullptr, ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", enable.c_str()));
}

TEST(ExtensionsWorkbenchTool, UninstallsADeveloperPackageWithTheStableIdStateName)
{
	auto parent = CreateExtensionsParent(L"Extensions dev uninstall parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	FakeManagementService service;
	service.SetReady();
	service.AddExtension({
		.id = L"dev-pkg",
		.displayName = L"Dev Package",
		.installed = true,
		.enabled = true,
		.trust = L"developer",
	});
	tool.SetManagementService(&service);
	int modals = 0;
	tool.SetMessageBoxHook([&modals](WindowMessage::Handle, const std::wstring&, const std::wstring&, UINT) {
		++modals;
		return IDOK;
	});

	const auto uninstall = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_UNINSTALL));
	const auto button = ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", uninstall.c_str());
	ASSERT_NE(nullptr, button);
	(void)::SendMessageW(button, BM_CLICK, 0, 0);
	EXPECT_EQ(0, modals);
	// Uninstall for an installed package uses `<id>.json` as the state name.
	EXPECT_EQ(L"dev-pkg.json", service.LastPackageUninstall());
	EXPECT_EQ(nullptr, ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", nullptr));
}

TEST(ExtensionsWorkbenchTool, AFailedUninstallKeepsTheRowAndReportsTheDiagnostic)
{
	auto parent = CreateExtensionsParent(L"Extensions modal close parent");
	ASSERT_NE(nullptr, parent.get());

	auto tool = std::make_unique<workbench::extensions::CExtensionsWorkbenchTool>();
	ASSERT_TRUE(tool->Create(parent));
	tool->Layout(RECT{ 0, 0, 480, 320 }, 96);
	auto service = std::make_unique<FakeManagementService>();
	service->SetReady();
	service->AddExtension({
		.id = L"dev-pkg",
		.displayName = L"Dev Package",
		.installed = true,
		.enabled = true,
		.trust = L"developer",
	});
	service->FailUninstall();
	auto* toolPtr = tool.get();
	tool->SetManagementService(service.get());
	int changed = 0;
	tool->SetExtensionsChangedCallback([&changed] { ++changed; });
	std::vector<std::pair<std::wstring, std::wstring>> modals;
	tool->SetMessageBoxHook([&modals](WindowMessage::Handle, const std::wstring& message, const std::wstring& title, UINT) {
		modals.emplace_back(message, title);
		return IDOK;
	});

	const auto uninstall = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_UNINSTALL));
	const auto button = ::FindWindowExW(toolPtr->GetHwnd(), nullptr, L"BUTTON", uninstall.c_str());
	ASSERT_NE(nullptr, button);
	(void)::SendMessageW(button, BM_CLICK, 0, 0);
	EXPECT_EQ(L"dev-pkg.json", service->LastPackageUninstall());
	ASSERT_EQ(1u, modals.size());
	EXPECT_EQ(L"package store busy", modals[0].first);
	EXPECT_EQ(std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_UNINSTALL_FAILED)),
		modals[0].second);
	EXPECT_EQ(0, changed);
	// The previous snapshot stands: the row and its actions are still there.
	EXPECT_NE(nullptr, ::FindWindowExW(toolPtr->GetHwnd(), nullptr, L"BUTTON", uninstall.c_str()));
}

TEST(ExtensionsWorkbenchTool, AFailureModalThatClosesTheToolEndsTheUninstall)
{
	auto parent = CreateExtensionsParent(L"Extensions modal close parent");
	ASSERT_NE(nullptr, parent.get());

	auto tool = std::make_unique<workbench::extensions::CExtensionsWorkbenchTool>();
	ASSERT_TRUE(tool->Create(parent));
	tool->Layout(RECT{ 0, 0, 480, 320 }, 96);
	auto service = std::make_unique<FakeManagementService>();
	service->SetReady();
	service->AddExtension({
		.id = L"dev-pkg",
		.displayName = L"Dev Package",
		.installed = true,
		.enabled = true,
		.trust = L"developer",
	});
	service->FailUninstall();
	auto* toolPtr = tool.get();
	tool->SetManagementService(service.get());
	int changed = 0;
	tool->SetExtensionsChangedCallback([&changed] { ++changed; });
	// The failure report pumps messages: a Close() arriving there nulls the
	// service and destroys the window. Nothing after the modal may use either.
	int modals = 0;
	tool->SetMessageBoxHook([toolPtr, &modals](WindowMessage::Handle, const std::wstring&, const std::wstring&, UINT) {
		++modals;
		toolPtr->Close();
		return IDOK;
	});

	const auto uninstall = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_UNINSTALL));
	const auto button = ::FindWindowExW(toolPtr->GetHwnd(), nullptr, L"BUTTON", uninstall.c_str());
	ASSERT_NE(nullptr, button);
	(void)::SendMessageW(button, BM_CLICK, 0, 0);
	EXPECT_EQ(1, modals);
	EXPECT_EQ(L"dev-pkg.json", service->LastPackageUninstall());
	EXPECT_EQ(0, changed);
	EXPECT_EQ(nullptr, toolPtr->GetHwnd());
}

TEST(ExtensionsWorkbenchTool, AFailedBuiltInUninstallReportsThroughTheModalSeam)
{
	auto parent = CreateExtensionsParent(L"Extensions built-in failure parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	FakeManagementService service;
	service.SetReady();
	service.AddExtension({
		.id = L"sakura-indent-rainbow",
		.displayName = L"Indent Rainbow",
		.installed = true,
		.builtIn = true,
		.enabled = true,
	});
	service.FailUninstall();
	tool.SetManagementService(&service);
	int changed = 0;
	tool.SetExtensionsChangedCallback([&changed] { ++changed; });
	// Built-in failures use the same seam as every other modal, so a Close()
	// during them falls under the same post-modal rule.
	std::vector<std::wstring> titles;
	tool.SetMessageBoxHook([&titles](WindowMessage::Handle, const std::wstring&, const std::wstring& title, UINT) {
		titles.push_back(title);
		return IDOK;
	});

	const auto uninstall = std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_UNINSTALL));
	const auto button = ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", uninstall.c_str());
	ASSERT_NE(nullptr, button);
	(void)::SendMessageW(button, BM_CLICK, 0, 0);
	EXPECT_EQ(L"sakura-indent-rainbow", service.LastBuiltInUninstall());
	ASSERT_EQ(1u, titles.size());
	EXPECT_EQ(std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_UNINSTALL_FAILED)), titles[0]);
	EXPECT_EQ(0, changed);
}

TEST(ExtensionsWorkbenchTool, FailedTrustPromptNeverInstallsThePackage)
{
	DropViewFixture fixture;
	ASSERT_TRUE(fixture.Initialize());
	TemporaryPackageFile package(L".senp");
	ASSERT_TRUE(package.IsValid());
	for (const bool throws : { false, true }) {
		int calls = 0;
		fixture.Tool().SetMessageBoxHook([&](auto, const std::wstring&, const std::wstring&, UINT) {
			++calls;
			if (throws) throw std::runtime_error("prompt failed");
			return 0;
		});
		ASSERT_TRUE(SendDrop(fixture.Tool().GetHwnd(), { package.Path().wstring() }));
		EXPECT_EQ(1, calls);
		EXPECT_TRUE(fixture.Service().DeveloperInstallPaths().empty());
		EXPECT_EQ(0, fixture.ExtensionsChanged());
	}
}

TEST(ExtensionsWorkbenchTool, ReplacingTheServiceDuringThePromptDiscardsTheTrustChoice)
{
	FakeManagementService replacement;
	DropViewFixture fixture;
	ASSERT_TRUE(fixture.Initialize());
	TemporaryPackageFile package(L".senp");
	ASSERT_TRUE(package.IsValid());
	fixture.Tool().SetMessageBoxHook([&](auto, const std::wstring&, const std::wstring&, UINT) {
		fixture.Tool().SetManagementService(&replacement);
		return IDYES;
	});
	ASSERT_TRUE(SendDrop(fixture.Tool().GetHwnd(), { package.Path().wstring() }));
	EXPECT_TRUE(fixture.Service().DeveloperInstallPaths().empty());
	EXPECT_TRUE(replacement.DeveloperInstallPaths().empty());
	EXPECT_EQ(0, fixture.ExtensionsChanged());
}

TEST(ExtensionsWorkbenchTool, AModalDuringDeveloperInstallRunsNoServiceCall)
{
	DropViewFixture fixture;
	ASSERT_TRUE(fixture.Initialize());
	TemporaryPackageFile package(L".senp");
	ASSERT_TRUE(package.IsValid());
	auto* toolPtr = &fixture.Tool();
	fixture.Tool().SetMessageBoxHook([toolPtr](WindowMessage::Handle, const std::wstring&, const std::wstring&, UINT) {
		// A Close() arriving while the confirmation modal pumps messages must
		// not let the handler reach the nulled service afterwards.
		toolPtr->Close();
		return IDYES;
	});
	// The drop path drives InstallDeveloperPackagePath's modal per package.
	const auto view = toolPtr->GetHwnd();
	ASSERT_NE(nullptr, view);
	(void)SendDrop(view, { package.Path().wstring() });
	EXPECT_TRUE(fixture.Service().DeveloperInstallPaths().empty());
	EXPECT_TRUE(fixture.Service().DeveloperInstallEnabled().empty());
	EXPECT_EQ(nullptr, toolPtr->GetHwnd());
}

TEST(ExtensionsWorkbenchTool, RowStatusPaintsTheWindowExclusionBeforeThePackageState)
{
	using Tool = workbench::extensions::CExtensionsWorkbenchTool;
	using Exclusion = workbench::SenpWindowExtensionExclusion;
	using Kind = workbench::SenpWindowExtensionExclusionKind;
	const auto label = [](UINT id) { return std::wstring(CSelectLang::LoadStringW(id)); };

	senp::ExtensionDescriptor extension({ .id = L"dev.extension", .installed = true, .enabled = true });

	// No exclusion: the row reports the runtime compatibility a package listed
	// for another ABI carries, then the plain enable state.
	senp::test::Revise(extension, { .runtime = senp::RuntimeContribution{ 2, {}, {}, {}, false } });
	EXPECT_EQ(label(STR_WORKBENCH_EXTENSIONS_STATUS_INCOMPATIBLE),
		Tool::ComposeExtensionRowStatus(extension, nullptr));
	senp::test::Revise(extension, { .runtime = senp::RuntimeContribution{ 2, {} } });
	EXPECT_EQ(label(STR_WORKBENCH_EXTENSIONS_STATUS_ENABLED),
		Tool::ComposeExtensionRowStatus(extension, nullptr));
	senp::test::Revise(extension, { .builtIn = true });
	EXPECT_EQ(label(STR_WORKBENCH_EXTENSIONS_STATUS_BUILT_IN),
		Tool::ComposeExtensionRowStatus(extension, nullptr));

	// An excluded package says why. An incompatible runtime and a declaration
	// conflict carry their own labels; other exclusions name a short reason.
	const Exclusion conflict{ Kind::Conflict, L"structure" };
	EXPECT_EQ(label(STR_WORKBENCH_EXTENSIONS_STATUS_CONFLICT),
		Tool::ComposeExtensionRowStatus(extension, &conflict));
	const Exclusion incompatible{ Kind::Incompatible, L"runtime" };
	EXPECT_EQ(label(STR_WORKBENCH_EXTENSIONS_STATUS_INCOMPATIBLE),
		Tool::ComposeExtensionRowStatus(extension, &incompatible));
	const Exclusion unsupported{ Kind::Unsupported, L"actions" };
	EXPECT_EQ(label(STR_WORKBENCH_EXTENSIONS_STATUS_UNSUPPORTED) + L": actions",
		Tool::ComposeExtensionRowStatus(extension, &unsupported));

	// An invalid listing row still wins over every other status.
	senp::test::Revise(extension, { .invalidCode = L"checksumMismatch" });
	EXPECT_TRUE(Tool::ComposeExtensionRowStatus(extension, &conflict)
		.starts_with(label(STR_WORKBENCH_EXTENSIONS_STATUS_INVALID)));

	// The painted row consumes the query the window hands it.
	auto parent = CreateExtensionsParent(L"Extensions status test parent");
	ASSERT_NE(nullptr, parent.get());
	Tool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	FakeManagementService service;
	service.SetReady();
	service.AddExtension(extension);
	tool.SetManagementService(&service);
	int queries = 0;
	tool.SetExtensionExclusionQuery([&](std::wstring_view id) {
		++queries;
		EXPECT_EQ(L"dev.extension", id);
		return std::optional(unsupported);
	});
	MemorySurface surface(480, 320);
	ASSERT_TRUE(surface.IsValid());
	ASSERT_EQ(0, surface.PrintClient(tool.GetHwnd()));
	EXPECT_EQ(1, queries);
	tool.Close();
}

TEST(ExtensionsWorkbenchTool, InstallsAnAvailableBuiltInFromItsRowButton)
{
	auto parent = CreateExtensionsParent(L"Extensions install test parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	FakeManagementService service;
	service.SetReady();
	service.AddExtension({
		.id = L"sakura-indent-rainbow",
		.displayName = L"Indent Rainbow",
		.version = L"0.1.0",
		.publisher = L"sakura.builtin",
		.description = L"Colors indentation levels in the active editor.",
		.installed = false,
		.builtIn = true,
	});
	tool.SetManagementService(&service);
	int extensionsChanged = 0;
	tool.SetExtensionsChangedCallback([&extensionsChanged] { ++extensionsChanged; });

	auto palette = theme::CThemeService::PaletteFor(theme::ThemeMode::Dark);
	palette = palette.WithColors({ { theme::ColorRole::ButtonBackground, { 0x11, 0x82, 0xC4 } } });
	tool.SetPalette(palette);
	const auto installLabel = ExtensionActionLabel(false);
	const auto uninstallLabel = ExtensionActionLabel(true);
	const auto button = ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", installLabel.c_str());
	ASSERT_NE(nullptr, button);
	EXPECT_NE(0L, ::GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE);
	EXPECT_NE(0L, ::GetWindowLongPtrW(button, GWL_STYLE) & WS_TABSTOP);
	EXPECT_EQ(BS_OWNERDRAW, ::GetWindowLongPtrW(button, GWL_STYLE) & BS_TYPEMASK);
	RECT bounds{};
	ASSERT_TRUE(::GetWindowRect(button, &bounds));
	::MapWindowPoints(nullptr, tool.GetHwnd(), reinterpret_cast<POINT*>(&bounds), 2);
	const int expectedInstallWidth = MeasureActionButtonWidth(tool.GetHwnd(), button, installLabel);
	EXPECT_GT(expectedInstallWidth, 0);
	EXPECT_EQ(480 - 10 - expectedInstallWidth, bounds.left);
	EXPECT_EQ(50, bounds.top);
	EXPECT_EQ(470, bounds.right);
	EXPECT_EQ(66, bounds.bottom);
	EXPECT_EQ(expectedInstallWidth, bounds.right - bounds.left);

	MemorySurface surface(expectedInstallWidth, 16);
	ASSERT_TRUE(surface.IsValid());
	constexpr COLORREF sentinel = RGB(0x64, 0x24, 0x13);
	ASSERT_TRUE(::SetPixelV(surface.Dc(), 2, 2, sentinel));
	ASSERT_EQ(1, ::SendMessageW(button, WM_ERASEBKGND,
		WindowMessage::ToWord(surface.Dc()), 0));
	EXPECT_EQ(sentinel, surface.Pixel(2, 2));
	const DRAWITEMSTRUCT draw{ ODT_BUTTON, static_cast<UINT>(::GetDlgCtrlID(button)), 0,
		ODA_DRAWENTIRE, 0, button, surface.Dc(), RECT{ 0, 0, expectedInstallWidth, 16 }, 0 };
	ASSERT_EQ(TRUE, ::SendMessageW(tool.GetHwnd(), WM_DRAWITEM, draw.CtlID,
		WindowMessage::ToLong(&draw)));
	EXPECT_EQ(sentinel, surface.Pixel(2, 2));
	ASSERT_EQ(0, surface.PrintClient(button));
	EXPECT_EQ(sentinel, surface.Pixel(2, 2));
	MemorySurface viewport(480, 320);
	ASSERT_TRUE(viewport.IsValid());
	ASSERT_EQ(0, viewport.PrintClient(tool.GetHwnd()));
	EXPECT_EQ(palette.Color(theme::ColorRole::ButtonBackground).ToColorRef(), viewport.Pixel(bounds.left + 2, bounds.top + 2));

	(void)::SendMessageW(button, BM_CLICK, 0, 0);
	EXPECT_EQ(L"sakura-indent-rainbow", service.LastBuiltInInstall());
	EXPECT_EQ(1, extensionsChanged);
	EXPECT_EQ(nullptr, ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", installLabel.c_str()));
	const auto uninstall = ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", uninstallLabel.c_str());
	ASSERT_NE(nullptr, uninstall);
	RECT uninstallBounds{};
	ASSERT_TRUE(::GetWindowRect(uninstall, &uninstallBounds));
	::MapWindowPoints(nullptr, tool.GetHwnd(), reinterpret_cast<POINT*>(&uninstallBounds), 2);
	const int expectedUninstallWidth =
		MeasureActionButtonWidth(tool.GetHwnd(), uninstall, uninstallLabel);
	EXPECT_GT(expectedUninstallWidth, 0);
	EXPECT_EQ(480 - 10 - expectedUninstallWidth, uninstallBounds.left);
	EXPECT_EQ(50, uninstallBounds.top);
	EXPECT_EQ(470, uninstallBounds.right);
	EXPECT_EQ(66, uninstallBounds.bottom);
	EXPECT_EQ(expectedUninstallWidth, uninstallBounds.right - uninstallBounds.left);
}

TEST(ExtensionsWorkbenchTool, UninstallsAnInstalledBuiltInFromItsRowButton)
{
	auto parent = CreateExtensionsParent(L"Extensions uninstall test parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 320 }, 96);
	FakeManagementService service;
	service.SetReady();
	service.AddExtension({
		.id = L"sakura-indent-rainbow",
		.displayName = L"Indent Rainbow",
		.version = L"0.1.0",
		.publisher = L"sakura.builtin",
		.description = L"Colors indentation levels in the active editor.",
		.installed = true,
		.builtIn = true,
		.enabled = true,
	});
	tool.SetManagementService(&service);
	int extensionsChanged = 0;
	tool.SetExtensionsChangedCallback([&extensionsChanged] { ++extensionsChanged; });

	const auto installLabel = ExtensionActionLabel(false);
	const auto uninstallLabel = ExtensionActionLabel(true);
	const auto button = ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", uninstallLabel.c_str());
	ASSERT_NE(nullptr, button);
	RECT bounds{};
	ASSERT_TRUE(::GetWindowRect(button, &bounds));
	::MapWindowPoints(nullptr, tool.GetHwnd(), reinterpret_cast<POINT*>(&bounds), 2);
	const int expectedUninstallWidth =
		MeasureActionButtonWidth(tool.GetHwnd(), button, uninstallLabel);
	EXPECT_GT(expectedUninstallWidth, 0);
	EXPECT_EQ(480 - 10 - expectedUninstallWidth, bounds.left);
	EXPECT_EQ(50, bounds.top);
	EXPECT_EQ(470, bounds.right);
	EXPECT_EQ(66, bounds.bottom);
	EXPECT_EQ(expectedUninstallWidth, bounds.right - bounds.left);
	(void)::SendMessageW(button, BM_CLICK, 0, 0);
	EXPECT_EQ(L"sakura-indent-rainbow", service.LastBuiltInUninstall());
	EXPECT_EQ(1, extensionsChanged);
	EXPECT_EQ(nullptr, ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", uninstallLabel.c_str()));
	const auto install = ::FindWindowExW(tool.GetHwnd(), nullptr, L"BUTTON", installLabel.c_str());
	ASSERT_NE(nullptr, install);
	RECT installBounds{};
	ASSERT_TRUE(::GetWindowRect(install, &installBounds));
	::MapWindowPoints(nullptr, tool.GetHwnd(), reinterpret_cast<POINT*>(&installBounds), 2);
	const int expectedInstallWidth =
		MeasureActionButtonWidth(tool.GetHwnd(), install, installLabel);
	EXPECT_EQ(480 - 10 - expectedInstallWidth, installBounds.left);
	EXPECT_EQ(50, installBounds.top);
	EXPECT_EQ(470, installBounds.right);
	EXPECT_EQ(66, installBounds.bottom);
	EXPECT_EQ(expectedInstallWidth, installBounds.right - installBounds.left);
}

TEST(ExtensionsWorkbenchTool, ComposesRowStatusAndSecondaryActionAcrossWidthsAndThemes)
{
	auto parent = CreateExtensionsParent(L"Extensions viewport test parent");
	ASSERT_NE(nullptr, parent.get());
	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 400, 320 }, 96);
	FakeManagementService service;
	service.SetReady();
	service.AddExtension({
		.id = L"sakura-viewport-fixture",
		.displayName = L"Extension fixture",
		.version = L"0.1.0",
		.publisher = L"sakura.builtin",
		.description = L"A compact built-in extension row.",
		.installed = true,
		.builtIn = true,
		.enabled = true,
	});
	tool.SetManagementService(&service);
	const auto view = tool.GetHwnd();
	const auto uninstall = ExtensionActionLabel(true);
	const auto button = ::FindWindowExW(view, nullptr, L"BUTTON", uninstall.c_str());
	ASSERT_NE(nullptr, button);
	const std::wstring status(CSelectLang::LoadStringW(STR_WORKBENCH_EXTENSIONS_STATUS_BUILT_IN));
	ASSERT_FALSE(status.empty());
	const int statusWidth = MeasureActionButtonWidth(view, button, status) - 12;
	ASSERT_GT(statusWidth, 0);
	MemorySurface surface(400, 320);
	ASSERT_TRUE(surface.IsValid());
	const auto hasInk = [&surface](RECT bounds, COLORREF background) {
		for (int y = bounds.top; y < bounds.bottom; ++y) {
			for (int x = bounds.left; x < bounds.right; ++x) {
				if (surface.Pixel(x, y) != background) return true;
			}
		}
		return false;
	};
	for (const auto mode : { theme::ThemeMode::Dark, theme::ThemeMode::Light }) {
		const auto palette = theme::CThemeService::PaletteFor(mode);
		tool.SetPalette(palette);
		const COLORREF background = palette.Color(theme::ColorRole::SideBar).ToColorRef();
		for (const int width : { 400, 280, 218, 400 }) {
			SCOPED_TRACE(width);
			tool.Layout(RECT{ 0, 0, width, 320 }, 96);
			EXPECT_EQ(button, ::FindWindowExW(view, nullptr, L"BUTTON", uninstall.c_str()));
			RECT action{};
			ASSERT_TRUE(::GetWindowRect(button, &action));
			::MapWindowPoints(nullptr, view, reinterpret_cast<POINT*>(&action), 2);
			const LONG textLeft = width == 218 ? 52 : 64;
			EXPECT_GE(action.left - 6, textLeft + statusWidth);
			ASSERT_EQ(0, surface.PrintClient(view));
			EXPECT_EQ(background, surface.Pixel(action.left + 1, action.top + 1));
			EXPECT_TRUE(hasInk(action, background));
			EXPECT_TRUE(hasInk(RECT{ textLeft, 4, width - 10, 24 }, background));
			EXPECT_TRUE(hasInk(RECT{ textLeft, 24, width - 10, 45 }, background));
			EXPECT_TRUE(hasInk(RECT{ textLeft, 50, textLeft + statusWidth, 66 }, background));

			::SendMessageW(button, WM_MOUSEMOVE, 0, MAKELPARAM(1, 1));
			ASSERT_EQ(0, surface.PrintClient(view));
			EXPECT_EQ(palette.Color(theme::ColorRole::ListHoverBackground).ToColorRef(), surface.Pixel(action.left + 1, action.top + 1));
			::SendMessageW(button, WM_MOUSELEAVE, 0, 0);
		}
	}
}

TEST(ExtensionsWorkbenchTool, InstallsOneDroppedSenpPackageAfterDeveloperConfirmation)
{
	DropViewFixture fixture;
	ASSERT_TRUE(fixture.Initialize());
	TemporaryPackageFile package(L".SENP");
	ASSERT_TRUE(package.IsValid());

	const std::wstring path = package.Path().wstring();
	{
		dialog::ModalDialogCloser closer([](WindowMessage::Handle dialog) {
			::SendMessageW(dialog, WM_COMMAND, MAKELONG(IDYES, BN_CLICKED), 0);
		});
		ASSERT_TRUE(SendDrop(fixture.Tool().GetHwnd(), { path }));
	}

	ASSERT_EQ(1u, fixture.Service().DeveloperInstallPaths().size());
	EXPECT_EQ(path, fixture.Service().DeveloperInstallPaths().front());
	ASSERT_EQ(1u, fixture.Service().DeveloperInstallEnabled().size());
	EXPECT_TRUE(fixture.Service().DeveloperInstallEnabled().front());
	EXPECT_EQ(1, fixture.ExtensionsChanged());
}

TEST(ExtensionsWorkbenchTool, InstallsMultipleDroppedSenpPackagesInOrder)
{
	DropViewFixture fixture;
	ASSERT_TRUE(fixture.Initialize());
	TemporaryPackageFile first(L".senp");
	TemporaryPackageFile second(L".sEnP");
	ASSERT_TRUE(first.IsValid());
	ASSERT_TRUE(second.IsValid());
	const std::vector<std::wstring> paths{ first.Path().wstring(), second.Path().wstring() };

	{
		dialog::ModalDialogCloser closer([](WindowMessage::Handle dialog) {
			::SendMessageW(dialog, WM_COMMAND, MAKELONG(IDYES, BN_CLICKED), 0);
		});
		ASSERT_TRUE(SendDrop(fixture.Tool().GetHwnd(), paths));
	}

	EXPECT_EQ(paths, fixture.Service().DeveloperInstallPaths());
	ASSERT_EQ(2u, fixture.Service().DeveloperInstallEnabled().size());
	EXPECT_TRUE(fixture.Service().DeveloperInstallEnabled()[0]);
	EXPECT_TRUE(fixture.Service().DeveloperInstallEnabled()[1]);
	EXPECT_EQ(2, fixture.ExtensionsChanged());
}

TEST(ExtensionsWorkbenchTool, RejectsDroppedBatchAtomicallyWhenAnyPathIsNotSenp)
{
	DropViewFixture fixture;
	ASSERT_TRUE(fixture.Initialize());
	TemporaryPackageFile valid(L".senp");
	TemporaryPackageFile invalid(L".txt");
	ASSERT_TRUE(valid.IsValid());
	ASSERT_TRUE(invalid.IsValid());
	const std::vector<std::wstring> paths{ valid.Path().wstring(), invalid.Path().wstring() };

	{
		dialog::ModalDialogCloser closer([](WindowMessage::Handle dialog) {
			::SendMessageW(dialog, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
		});
		ASSERT_TRUE(SendDrop(fixture.Tool().GetHwnd(), paths));
	}

	EXPECT_TRUE(fixture.Service().DeveloperInstallPaths().empty());
	EXPECT_TRUE(fixture.Service().DeveloperInstallEnabled().empty());
	EXPECT_EQ(0, fixture.ExtensionsChanged());
}

TEST(ExtensionsWorkbenchTool, RejectsDroppedBatchAtomicallyWhenOverPackageLimit)
{
	DropViewFixture fixture;
	ASSERT_TRUE(fixture.Initialize());
	constexpr std::size_t packageLimit = 16;
	std::vector<TemporaryPackageFile> packages;
	packages.reserve(packageLimit + 1);
	for (std::size_t index = 0; index <= packageLimit; ++index) {
		packages.emplace_back(L".senp");
		ASSERT_TRUE(packages.back().IsValid());
	}
	std::vector<std::wstring> paths;
	paths.reserve(packages.size());
	std::ranges::transform(packages, std::back_inserter(paths),
		[](const auto& package) { return package.Path().wstring(); });

	{
		dialog::ModalDialogCloser closer([](WindowMessage::Handle dialog) {
			::SendMessageW(dialog, WM_COMMAND, MAKELONG(IDOK, BN_CLICKED), 0);
		});
		ASSERT_TRUE(SendDrop(fixture.Tool().GetHwnd(), paths));
	}

	EXPECT_TRUE(fixture.Service().DeveloperInstallPaths().empty());
	EXPECT_TRUE(fixture.Service().DeveloperInstallEnabled().empty());
	EXPECT_EQ(0, fixture.ExtensionsChanged());
}

TEST(ExtensionsWorkbenchTool, RuntimeInvalidationRequeuesLinesCachedBeforeInstall)
{
	FakeManagementService service;
	service.SetReady();
	service.SetRevision(1);
	auto runtime = senp::CreateWin32SenpRuntimeService(service);
	ASSERT_TRUE(runtime->Start());

	constexpr std::wstring_view line = L"        value";
	EXPECT_FALSE(runtime->RequestIndentDecorations(line, 4, 0).has_value());
	std::optional<std::vector<senp::IndentDecoration>> completed;
	const auto firstDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	do {
		completed = runtime->RequestIndentDecorations(line, 4, 0);
		if (!completed) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	} while (!completed && std::chrono::steady_clock::now() < firstDeadline);
	ASSERT_TRUE(completed.has_value());
	EXPECT_TRUE(completed->empty());

	service.SetRevision(2);
	runtime->NotifyExtensionsChanged();
	// The pre-install empty result cannot satisfy the first post-install paint.
	EXPECT_FALSE(runtime->RequestIndentDecorations(line, 4, 0).has_value());
	const auto secondDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	do {
		completed = runtime->RequestIndentDecorations(line, 4, 0);
		if (!completed) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	} while (!completed && std::chrono::steady_clock::now() < secondDeadline);
	EXPECT_TRUE(completed.has_value());
	runtime->Stop();
}

TEST(ExtensionsWorkbenchTool, UsesSharedOverlayScrollbarForOverflowingViews)
{
	auto parent = CreateExtensionsParent(L"Extensions scroll test parent");
	ASSERT_NE(nullptr, parent.get());

	workbench::extensions::CExtensionsWorkbenchTool tool;
	ASSERT_TRUE(tool.Create(parent));
	tool.Layout(RECT{ 0, 0, 480, 240 }, 96);
	const auto view = tool.GetHwnd();
	ASSERT_NE(nullptr, view);
	EXPECT_EQ(0, ::GetWindowLongPtrW(view, GWL_STYLE) & WS_VSCROLL);

	FakeManagementService service;
	service.SetReady();
	for (int index = 0; index < 8; ++index) {
		service.AddExtension({
			.id = L"sakura.builtin-" + std::to_wstring(index),
			.displayName = L"Built-in Extension",
			.version = L"0.1.0",
			.publisher = L"sakura.builtin",
			.description = L"A compact built-in extension row.",
			.builtIn = true,
			.enabled = true,
		});
	}
	tool.SetManagementService(&service);

	const auto scrollbar = ::FindWindowExW(
		view, nullptr, L"SakuraWorkbenchOverlayScrollbar", nullptr);
	ASSERT_NE(nullptr, scrollbar);
	EXPECT_NE(0L, ::GetWindowLongPtrW(scrollbar, GWL_STYLE) & WS_VISIBLE);
	RECT bounds{};
	ASSERT_TRUE(::GetWindowRect(scrollbar, &bounds));
	::MapWindowPoints(nullptr, view, reinterpret_cast<POINT*>(&bounds), 2);
	EXPECT_EQ(470, bounds.left);
	EXPECT_EQ(0, bounds.top);
	EXPECT_EQ(480, bounds.right);
	EXPECT_EQ(240, bounds.bottom);
}

} // namespace
