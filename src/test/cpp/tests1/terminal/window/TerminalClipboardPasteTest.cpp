/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "../../FixtureTree.h"
#include "cxx/WindowMessage.hpp"

#include "terminal/presentation/TerminalClipboardPaste.h"
#include "terminal/presentation/RemotePasteCapture.h"
#include "terminal/model/TerminalModel.h"
#include "terminal/presentation/CTerminalWnd.h"
#include "terminal/input/SakuraTerminalInputAdapter.h"
#include "cxx/com_pointer.hpp"
#include "cxx/ResourceHolder.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <utility>
#include <shlobj.h>
#include <wincodec.h>

using terminal::FormatTerminalPastePath;
using terminal::SelectTerminalPasteImagesToRemove;
using terminal::TerminalPasteImageEntry;
using terminal::kMaxRetainedTerminalPasteImages;

namespace {

using Format = terminal::RemotePasteFormat;
using Capture = terminal::TerminalRemotePasteStatus;
using Bytes = std::vector<std::uint8_t>;
using ImageFormat = terminal::TerminalPasteImageFormat;
namespace fs = std::filesystem;

class PasteDirectory final {
public:
	PasteDirectory() = default;
	PasteDirectory(const PasteDirectory&) = delete;
	PasteDirectory& operator=(const PasteDirectory&) = delete;
	~PasteDirectory()
	{
		if (m_path.empty()) return;
		const auto error = fixture_tree::Remove(m_path);
		EXPECT_FALSE(error) << error.message();
	}

	bool Create()
	{
		std::wstring home(32768, L'\0');
		const auto count = ::GetEnvironmentVariableW(L"USERPROFILE", home.data(), static_cast<DWORD>(home.size()));
		if (!count || count >= home.size()) return false;
		home.resize(count);
		const auto root = fs::path(home) / L"tmp";
		if (!root.is_absolute()) return false;
		fs::create_directories(root);
		auto directory = root / (L"sakura-paste-test-" + std::to_wstring(::GetCurrentProcessId()) +
			L"-" + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()));
		if (!fs::create_directory(directory)) return false;
		m_path = std::move(directory);
		return true;
	}
	[[nodiscard]] const fs::path& Path() const noexcept { return m_path; }

private:
	fs::path m_path;
};

Bytes ReadImage(const fs::path& path)
{
	std::ifstream input(path, std::ios::binary);
	return Bytes(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

// Every clipboard fixture is a private allocation. No test opens, replaces,
// empties or restores the desktop clipboard.
class PasteBlock final {
public:
	PasteBlock(const void* data, std::size_t size) : m_data(::GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, size))
	{
		if (!m_data.get()) return;
		auto* memory = ::GlobalLock(m_data.get());
		if (!memory) {
			m_data.reset(nullptr);
			return;
		}
		const cxx::ResourceHolder<&::GlobalUnlock> unlock(m_data.get());
		if (size) std::memcpy(memory, data, size);
	}
	explicit PasteBlock(const Bytes& data) : PasteBlock(data.data(), data.size()) {}
	PasteBlock(const PasteBlock&) = delete;
	PasteBlock& operator=(const PasteBlock&) = delete;
	[[nodiscard]] HGLOBAL Get() const noexcept { return m_data.get(); }
	[[nodiscard]] UINT LockCount() const noexcept { return ::GlobalFlags(m_data.get()) & GMEM_LOCKCOUNT; }
	[[nodiscard]] HGLOBAL Release() noexcept { return m_data.release(); }

private:
	cxx::ResourceHolder<&::GlobalFree> m_data;
};

// The reader owns the malformed block throughout fallback. Record the lock
// count before throwing so unwinding cannot repair a premature second read.
class FailingImageReader final {
public:
	explicit FailingImageReader(const Bytes& malformed) : m_block(malformed) {}
	[[nodiscard]] bool Ready() const noexcept { return m_block.Get() != nullptr; }
	[[nodiscard]] const std::vector<ImageFormat>& Requests() const noexcept { return m_requests; }
	[[nodiscard]] std::optional<UINT> LocksAtFallback() const noexcept { return m_locksAtFallback; }

	HGLOBAL operator()(ImageFormat format)
	{
		m_requests.push_back(format);
		switch (format) {
		case ImageFormat::Png:
			return nullptr;
		case ImageFormat::DibV5:
			return m_block.Get();
		case ImageFormat::Dib:
			m_locksAtFallback = m_block.LockCount();
			throw std::runtime_error("clipboard source");
		}
		throw std::logic_error("unexpected clipboard format");
	}

private:
	const PasteBlock m_block;
	std::vector<ImageFormat> m_requests;
	std::optional<UINT> m_locksAtFallback;
};

template<class Header>
Bytes Dib(const Header& header, std::initializer_list<std::uint8_t> pixels)
{
	Bytes data(sizeof(Header));
	std::memcpy(data.data(), &header, sizeof(Header));
	data.insert(data.end(), pixels.begin(), pixels.end());
	return data;
}

terminal::RemotePasteSnapshot Snapshot(Format format, const Bytes& data)
{
	const PasteBlock block(data);
	return terminal::SnapshotRemoteFormats([&](Format requested) {
		return requested == format ? block.Get() : nullptr;
	});
}

Bytes FileDrop(const std::vector<std::wstring>& paths)
{
	DROPFILES header{};
	header.pFiles = sizeof(header);
	header.fWide = TRUE;
	Bytes data(sizeof(header));
	std::memcpy(data.data(), &header, sizeof(header));
	for (const auto& path : paths) {
		const auto* name = reinterpret_cast<const std::uint8_t*>(path.c_str());
		data.insert(data.end(), name, name + (path.size() + 1) * sizeof(wchar_t));
	}
	data.resize(data.size() + sizeof(wchar_t));
	return data;
}

void ExpectPixels(Bytes& png, UINT width, UINT height, const Bytes& bgra)
{
	struct Apartment {
		const HRESULT result = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		~Apartment() { if (SUCCEEDED(result)) ::CoUninitialize(); }
	} apartment;
	ASSERT_TRUE(SUCCEEDED(apartment.result) || apartment.result == RPC_E_CHANGED_MODE);
	cxx::com_pointer<IWICImagingFactory> factory;
	ASSERT_TRUE(SUCCEEDED(factory.CreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER)));
	cxx::com_pointer<IWICStream> stream;
	cxx::com_pointer<IWICBitmapDecoder> decoder;
	cxx::com_pointer<IWICBitmapFrameDecode> frame;
	ASSERT_TRUE(SUCCEEDED(factory->CreateStream(&stream)));
	ASSERT_TRUE(SUCCEEDED(stream->InitializeFromMemory(png.data(), static_cast<DWORD>(png.size()))));
	ASSERT_TRUE(SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder)));
	ASSERT_TRUE(SUCCEEDED(decoder->GetFrame(0, &frame)));
	UINT actualWidth{}, actualHeight{};
	ASSERT_TRUE(SUCCEEDED(frame->GetSize(&actualWidth, &actualHeight)));
	ASSERT_EQ(width, actualWidth);
	ASSERT_EQ(height, actualHeight);
	cxx::com_pointer<IWICBitmapSource> converted;
	ASSERT_TRUE(SUCCEEDED(::WICConvertBitmapSource(GUID_WICPixelFormat32bppBGRA, frame, &converted)));
	Bytes pixels(width * height * 4);
	ASSERT_TRUE(SUCCEEDED(converted->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()), pixels.data())));
	EXPECT_EQ(bgra, pixels);
}

} // namespace

TEST(TerminalClipboardPaste, RejectsMissingOwnerBeforeOpeningTheClipboard)
{
	EXPECT_FALSE(terminal::WriteTerminalClipboardText(nullptr, L"no owner"));
}

TEST(TerminalClipboardPaste, StagedPngOwnsItsPathAndReleasesBorrowedMemory)
{
	PasteDirectory directory;
	ASSERT_TRUE(directory.Create());
	const Bytes source{ 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
	std::optional<std::wstring> saved;
	{
		const PasteBlock block(source);
		ASSERT_TRUE(block.Get());
		saved = terminal::SaveTerminalPasteImage(fs::path(directory.Path()), [&](ImageFormat format) {
			EXPECT_EQ(ImageFormat::Png, format);
			return block.Get();
		});
		ASSERT_TRUE(saved);
		EXPECT_EQ(0U, block.LockCount());
	}
	const fs::path path(*saved);
	EXPECT_EQ(directory.Path(), path.parent_path());
	EXPECT_EQ(L".png", path.extension());
	EXPECT_TRUE(path.filename().wstring().starts_with(L"paste-"));
	const auto staged = ReadImage(path);
	ASSERT_GE(staged.size(), source.size());
	EXPECT_TRUE(std::equal(source.begin(), source.end(), staged.begin()));
}

TEST(TerminalClipboardPaste, FailedDibAndReaderExceptionDiscardTheReservation)
{
	PasteDirectory directory;
	ASSERT_TRUE(directory.Create());
	BITMAPINFOHEADER header{};
	header.biSize = sizeof(header);
	header.biWidth = 1;
	header.biHeight = 1;
	header.biBitCount = 24;
	header.biPlanes = 1;
	header.biClrUsed = 0x40000000u;
	FailingImageReader reader(Dib(header, { 0, 0, 0, 0 }));
	ASSERT_TRUE(reader.Ready());
	EXPECT_THROW((void)terminal::SaveTerminalPasteImage(directory.Path(), std::ref(reader)), std::runtime_error);
	EXPECT_EQ((std::vector<ImageFormat>{ ImageFormat::Png, ImageFormat::DibV5, ImageFormat::Dib }), reader.Requests());
	EXPECT_EQ(std::optional<UINT>{ 0U }, reader.LocksAtFallback());
	EXPECT_TRUE(fs::is_empty(directory.Path()));
	const PasteBlock truncated(Bytes{ 1, 2 });
	ASSERT_TRUE(truncated.Get());
	EXPECT_FALSE(terminal::SaveTerminalPasteImage(directory.Path(), [&](ImageFormat format) {
		return format == ImageFormat::Dib ? truncated.Get() : nullptr;
	}));
	EXPECT_EQ(0U, truncated.LockCount());
	EXPECT_TRUE(fs::is_empty(directory.Path()));
}

TEST(TerminalClipboardPaste, StagedDibReleasesTheBorrowedBlockBeforeReturn)
{
	struct Apartment {
		const HRESULT result = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		~Apartment() { if (SUCCEEDED(result)) ::CoUninitialize(); }
	} apartment;
	ASSERT_TRUE(SUCCEEDED(apartment.result) || apartment.result == RPC_E_CHANGED_MODE);
	PasteDirectory directory;
	ASSERT_TRUE(directory.Create());
	BITMAPINFOHEADER header{};
	header.biSize = sizeof(header);
	header.biWidth = 1;
	header.biHeight = 1;
	header.biBitCount = 24;
	header.biPlanes = 1;
	std::optional<std::wstring> saved;
	{
		const PasteBlock block(Dib(header, { 16, 32, 64, 0 }));
		ASSERT_TRUE(block.Get());
		saved = terminal::SaveTerminalPasteImage(directory.Path(), [&](ImageFormat format) {
			return format == ImageFormat::Dib ? block.Get() : nullptr;
		});
		ASSERT_TRUE(saved);
		EXPECT_EQ(0U, block.LockCount());
	}
	auto image = ReadImage(*saved);
	ASSERT_FALSE(image.empty());
	ExpectPixels(image, 1, 1, { 16, 32, 64, 255 });
}

TEST(TerminalClipboardPaste, RemoteDibV5PreservesStraightAlphaAndPngBytesOutliveTheSource)
{
	BITMAPV5HEADER v5{};
	v5.bV5Size = sizeof(v5);
	v5.bV5Width = 2;
	v5.bV5Height = -1;
	v5.bV5Planes = 1;
	v5.bV5BitCount = 32;
	v5.bV5Compression = BI_BITFIELDS;
	v5.bV5RedMask = 0xff0000;
	v5.bV5GreenMask = 0xff00;
	v5.bV5BlueMask = 0xff;
	v5.bV5AlphaMask = 0xff000000;
	auto image = terminal::PrepareRemotePaste(Snapshot(Format::DibV5,
		Dib(v5, { 0, 0, 0, 0, 32, 64, 128, 180 })));
	ASSERT_EQ(Capture::Ready, image.status);
	ASSERT_EQ(1u, image.request.files.size());
	auto& file = image.request.files.front();
	EXPECT_EQ(L"paste.png", file.name);
	ExpectPixels(file.bytes, 2, 1, { 0, 0, 0, 0, 32, 64, 128, 180 });
	auto snapshot = Snapshot(Format::Png, file.bytes);
	const Bytes expected = file.bytes;
	file.bytes.clear();
	auto copied = terminal::PrepareRemotePaste(std::move(snapshot));
	ASSERT_EQ(Capture::Ready, copied.status);
	ASSERT_EQ(1u, copied.request.files.size());
	EXPECT_EQ(expected, copied.request.files.front().bytes);
	auto transparent = terminal::PrepareRemotePaste(Snapshot(Format::DibV5, Dib(v5, { 0, 0, 0, 0, 0, 0, 0, 0 })));
	ASSERT_EQ(Capture::Ready, transparent.status);
	ExpectPixels(transparent.request.files.front().bytes, 2, 1, Bytes(8));
}

TEST(TerminalClipboardPaste, RemoteDibHandlesRowPaddingOrientationAndDecodedLimits)
{
	BITMAPINFOHEADER header{};
	header.biSize = sizeof(header);
	header.biWidth = 1;
	header.biHeight = 2;
	header.biPlanes = 1;
	header.biBitCount = 24;
	auto image = terminal::PrepareRemotePaste(Snapshot(Format::Dib, Dib(header, { 1, 2, 3, 0, 4, 5, 6, 0 })));
	ASSERT_EQ(Capture::Ready, image.status);
	ExpectPixels(image.request.files.front().bytes, 1, 2, { 4, 5, 6, 255, 1, 2, 3, 255 });
	auto forged = image.request.files.front().bytes;
	forged[16] = 1; // huge IHDR width before WIC sees the compressed data
	EXPECT_EQ(Capture::TooLarge, terminal::PrepareRemotePaste(Snapshot(Format::Png, forged)).status);
	header.biWidth = 100;
	EXPECT_EQ(Capture::Failed, terminal::PrepareRemotePaste(Snapshot(Format::Dib, Dib(header, {}))).status);
	header.biWidth = header.biHeight = 8192;
	EXPECT_EQ(Capture::TooLarge, terminal::PrepareRemotePaste(Snapshot(Format::Dib, Dib(header, {}))).status);
	header.biWidth = 1;
	header.biHeight = LONG_MIN;
	EXPECT_EQ(Capture::TooLarge, terminal::PrepareRemotePaste(Snapshot(Format::Dib, Dib(header, {}))).status);
	header.biHeight = 1;
	header.biBitCount = 1;
	auto indexed = terminal::PrepareRemotePaste(Snapshot(Format::Dib,
		Dib(header, { 0, 0, 0, 0, 20, 30, 40, 0, 0x80, 0, 0, 0 })));
	ASSERT_EQ(Capture::Ready, indexed.status);
	ExpectPixels(indexed.request.files.front().bytes, 1, 1, { 20, 30, 40, 255 });
	header.biBitCount = 16;
	auto rgb555 = terminal::PrepareRemotePaste(Snapshot(Format::Dib, Dib(header, { 0x00, 0x7c, 0, 0 })));
	ASSERT_EQ(Capture::Ready, rgb555.status);
	ExpectPixels(rgb555.request.files.front().bytes, 1, 1, { 0, 0, 255, 255 });
}

TEST(TerminalClipboardPaste, RemoteFormatsKeepTextSeparateAndNeverInterpretTextAsAFileRequest)
{
	constexpr wchar_t text[] = L"C:\\not-a-drop.png\r\n";
	const PasteBlock unicode(text, sizeof(text));
	const PasteBlock png(Bytes{ 1, 2, 3, 4 });
	auto useful = terminal::SnapshotRemoteFormats([&](Format format) {
		return format == Format::Text ? unicode.Get() : format == Format::Png ? png.Get() : nullptr;
	});
	EXPECT_EQ(Format::Text, useful.format);
	EXPECT_EQ(L"C:\\not-a-drop.png", useful.text);
	EXPECT_TRUE(terminal::PrepareRemotePaste(std::move(useful)).request.files.empty());
	constexpr wchar_t empty[] = L"\t \n";
	const PasteBlock whitespace(empty, sizeof(empty));
	auto fallback = terminal::SnapshotRemoteFormats([&](Format format) {
		return format == Format::Text ? whitespace.Get() : format == Format::Png ? png.Get() : nullptr;
	});
	EXPECT_EQ(Format::Png, fallback.format);
	EXPECT_EQ(Capture::Failed, terminal::PrepareRemotePaste(std::move(fallback)).status);
	const std::vector<std::wstring> names{ L"C:\\folder\\\u753b\u50cf 1.png", L"C:\\folder\\a'b.txt" };
	const PasteBlock drop(FileDrop(names));
	auto files = terminal::SnapshotRemoteFormats([&](Format format) {
		return format == Format::Files ? drop.Get() : format == Format::Text ? unicode.Get() : nullptr;
	});
	EXPECT_EQ(Format::Files, files.format);
	EXPECT_EQ(names, files.paths);
	EXPECT_TRUE(files.text.empty());
}

TEST(TerminalClipboardPaste, RemoteCaptureBoundsConcurrentSnapshotsAndRejectsInvalidDropsAtomically)
{
	{
		auto first = Snapshot(Format::Png, Bytes{ 1 });
		auto second = Snapshot(Format::Dib, Bytes{ 2 });
		EXPECT_EQ(Capture::Capturing, first.status);
		EXPECT_EQ(Capture::Capturing, second.status);
		EXPECT_EQ(Capture::Busy, Snapshot(Format::Png, Bytes{ 3 }).status);
	}
	const auto tooMany = FileDrop(std::vector<std::wstring>(remote::kMaximumTransferFiles + 1, L"C:\\test"));
	EXPECT_EQ(Capture::TooLarge, Snapshot(Format::Files, tooMany).status);
	auto invalid = terminal::PrepareRemotePaste(Snapshot(Format::Files, FileDrop({ L"\\\\host\\share\\file" })));
	EXPECT_EQ(Capture::Failed, invalid.status);
	EXPECT_TRUE(invalid.request.files.empty());
	std::stop_source cancelled;
	cancelled.request_stop();
	EXPECT_EQ(Capture::Cancelled, terminal::PrepareRemotePaste(
		Snapshot(Format::Files, FileDrop({ L"C:\\unopened" })), cancelled.get_token()).status);
}

TEST(TerminalClipboardPaste, RemotePaneResetCancelsAFileCaptureAndFencesIncompleteInput)
{
	const cxx::ResourceHolder<&::DestroyWindow> parent{ ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
		0, 0, 400, 300, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr) };
	ASSERT_NE(nullptr, parent.get());
	terminal::TerminalModel model{ 80, 24 };
	std::vector<Capture> events;
	std::uint64_t id{};
	int fences{};
	terminal::CTerminalWnd viewport;
	ASSERT_TRUE(viewport.Create(parent.get(), ::GetModuleHandleW(nullptr)));
	viewport.SetModel(&model);
	viewport.SetInputSink([](std::span<const std::uint8_t>) {
		ADD_FAILURE() << "remote file request reached ordinary input";
		return terminal::TerminalQueueInputResult::Accepted;
	});
	viewport.SetRemoteFilePasteSink([&](terminal::TerminalRemotePaste paste) {
		events.push_back(paste.status);
		if (!id) id = paste.captureId;
		EXPECT_EQ(id, paste.captureId);
		return true;
	});
	viewport.SetRemoteInputFence([&] { ++fences; });
	ASSERT_TRUE(viewport.CanPasteRemoteFiles());
	const auto revision = viewport.RemoteInputRevision();
	const auto window = viewport.GetHwnd();
	(void)::SendMessageW(window, WM_IME_STARTCOMPOSITION, 0, 0);
	EXPECT_FALSE(viewport.CanPasteRemoteFiles());
	(void)::SendMessageW(window, WM_IME_ENDCOMPOSITION, 0, 0);
	(void)::SendMessageW(window, WM_CHAR, 0xd800, 0);
	EXPECT_FALSE(viewport.CanPasteRemoteFiles());
	EXPECT_GE(fences, 2);
	viewport.ResetSessionInputState();
	EXPECT_GT(viewport.RemoteInputRevision(), revision);
	ASSERT_TRUE(viewport.CanPasteRemoteFiles());
	PasteBlock drop(FileDrop({ L"\\\\host\\share\\file" }));
	ASSERT_NE(nullptr, drop.Get());
	(void)::SendMessageW(window, WM_DROPFILES, cxx::WindowMessage::ToWord(drop.Release()), 0);
	ASSERT_EQ((std::vector<Capture>{ Capture::Capturing }), events);
	EXPECT_NE(0u, id);
	viewport.ResetSessionInputState();
	viewport.CancelRemoteFilePaste();
	viewport.Close();
	EXPECT_EQ((std::vector<Capture>{ Capture::Capturing, Capture::Cancelled }), events);
}

TEST(TerminalClipboardPaste, LeavesSimplePathsUnquoted)
{
	EXPECT_EQ(L"C:\\Temp\\paste.png", FormatTerminalPastePath(L"C:\\Temp\\paste.png"));
	EXPECT_EQ(L"", FormatTerminalPastePath(L""));
}

TEST(TerminalClipboardPaste, QuotesPathsWithSpacesAndEscapesEmbeddedQuotes)
{
	EXPECT_EQ(L"\"C:\\Users\\Demo User\\paste.png\"",
		FormatTerminalPastePath(L"C:\\Users\\Demo User\\paste.png"));
	EXPECT_EQ(L"\"C:\\odd\"\"name.png\"", FormatTerminalPastePath(L"C:\\odd\"name.png"));
}

TEST(TerminalClipboardPaste, KeepsOnlyTheNewestPasteImages)
{
	std::vector<TerminalPasteImageEntry> entries{
		{ L"a.png", 10 },
		{ L"b.png", 30 },
		{ L"c.png", 20 },
		{ L"d.png", 40 },
	};
	const auto doomed = SelectTerminalPasteImagesToRemove(std::move(entries), 2);
	ASSERT_EQ(2u, doomed.size());
	EXPECT_NE(doomed.end(), std::find(doomed.begin(), doomed.end(), L"a.png"));
	EXPECT_NE(doomed.end(), std::find(doomed.begin(), doomed.end(), L"c.png"));
}

TEST(TerminalClipboardPaste, NeverRemovesTheJustSavedPasteImage)
{
	// Newest-first retention would drop `keep.png`, but the just-saved path is
	// protected so a clock quirk cannot delete the file whose path was pasted.
	std::vector<TerminalPasteImageEntry> entries{
		{ L"keep.png", 1 },
		{ L"old1.png", 100 },
		{ L"old2.png", 90 },
	};
	const auto doomed = SelectTerminalPasteImagesToRemove(std::move(entries), 1, L"keep.png");
	ASSERT_EQ(1u, doomed.size());
	EXPECT_EQ(L"old2.png", doomed.front());
	EXPECT_EQ(32u, kMaxRetainedTerminalPasteImages);
}
