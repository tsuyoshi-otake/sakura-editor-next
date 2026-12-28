/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "util/os.h"

#include "terminal/presentation/TerminalClipboardPaste.h"

#include "cxx/com_pointer.hpp"
#include "cxx/FileHandle.hpp"
#include "cxx/ResourceHolder.hpp"

#include <wincodec.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <system_error>
#include <vector>

namespace terminal {
namespace {

std::atomic<std::uint32_t> g_pasteNameCounter{ 0 };

[[nodiscard]] bool PathNeedsQuotes(std::wstring_view path) noexcept
{
	return path.find_first_of(L" \t\"&|<>^%") != std::wstring_view::npos;
}

[[nodiscard]] std::optional<std::filesystem::path> EnsurePasteDirectory()
{
	wchar_t tempRoot[MAX_PATH]{};
	const DWORD length = ::GetTempPathW(static_cast<DWORD>(std::size(tempRoot)), tempRoot);
	if (length == 0 || length >= std::size(tempRoot)) return std::nullopt;
	std::error_code error;
	std::filesystem::path directory = std::filesystem::path(tempRoot) / L"sakura-editor" / L"terminal-paste";
	std::filesystem::create_directories(directory, error);
	if (error) return std::nullopt;
	return directory;
}

// The clipboard owns all borrowed handles. A read can allocate, reenter
// window code or fail early, but each successful open has one close.
class ClipboardRead final {
public:
	explicit ClipboardRead(cxx::WindowMessage::Handle owner) noexcept : m_open(::OpenClipboard(owner) != FALSE) {}
	~ClipboardRead() { if (m_open) (void)::CloseClipboard(); }
	ClipboardRead(const ClipboardRead&) = delete;
	ClipboardRead& operator=(const ClipboardRead&) = delete;

	[[nodiscard]] HANDLE Get(UINT format) const noexcept
	{
		if (!m_open || !format || !::IsClipboardFormatAvailable(format)) return nullptr;
		return ::GetClipboardData(format);
	}

private:
	const bool m_open;
};

// Own a complete path, never a pointer into a stack formatting buffer. Only a
// successful exclusive creation permits a failed conversion to remove a file.
class PasteImageFile final {
public:
	explicit PasteImageFile(std::filesystem::path directory) : m_path(std::move(directory))
	{
		const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::system_clock::now().time_since_epoch()).count();
		const auto sequence = g_pasteNameCounter.fetch_add(1, std::memory_order_relaxed);
		m_path /= L"paste-" + std::to_wstring(millis) + L"-" + std::to_wstring(sequence) + L".png";
	}
	~PasteImageFile() { if (m_reserved) (void)::DeleteFileW(m_path.c_str()); }
	PasteImageFile(const PasteImageFile&) = delete;
	PasteImageFile& operator=(const PasteImageFile&) = delete;

	[[nodiscard]] bool Reserve() noexcept
	{
		if (m_reserved) return true;
		const auto file = cxx::AdoptFileHandle(::CreateFileW(m_path.c_str(), GENERIC_WRITE, 0, nullptr,
			CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr));
		m_reserved = file.get() != nullptr;
		return m_reserved;
	}

	[[nodiscard]] const std::filesystem::path& Path() const noexcept { return m_path; }
	[[nodiscard]] std::wstring Publish()
	{
		auto published = m_path.wstring();
		m_reserved = false;
		return published;
	}

private:
	std::filesystem::path m_path;
	bool m_reserved{};
};

[[nodiscard]] std::int64_t FileWriteTime(const std::filesystem::path& path)
{
	std::error_code error;
	const auto writeTime = std::filesystem::last_write_time(path, error);
	if (error) return 0;
	return static_cast<std::int64_t>(writeTime.time_since_epoch().count());
}

void PrunePasteDirectory(const std::filesystem::path& directory, const std::filesystem::path& keep)
{
	std::vector<TerminalPasteImageEntry> entries;
	std::error_code error;
	for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
		const auto& item = *it;
		if (!item.is_regular_file(error) || error) continue;
		if (item.path().extension() != L".png") continue;
		entries.push_back({ item.path().wstring(), FileWriteTime(item.path()) });
	}
	for (const auto& doomed : SelectTerminalPasteImagesToRemove(
		std::move(entries), kMaxRetainedTerminalPasteImages, keep.wstring())) {
		std::error_code removeError;
		std::filesystem::remove(doomed, removeError);
	}
}

[[nodiscard]] bool SavePngBlock(HGLOBAL data, const std::filesystem::path& path)
{
	const auto size = ::GlobalSize(data);
	if (!size || size > (std::numeric_limits<DWORD>::max)()) return false;
	const auto* bytes = ::GlobalLock(data);
	if (!bytes) return false;
	const cxx::ResourceHolder<&::GlobalUnlock> unlock(data);
	const auto file = cxx::AdoptFileHandle(::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
		TRUNCATE_EXISTING, FILE_ATTRIBUTE_TEMPORARY, nullptr));
	if (!file.get()) return false;
	DWORD written = 0;
	return ::WriteFile(file.get(), bytes, static_cast<DWORD>(size), &written, nullptr) && written == size;
}

[[nodiscard]] bool EncodeBitmapSourceToPngFile(IWICImagingFactory* factory, IWICBitmapSource* source,
	const std::filesystem::path& path)
{
	if (factory == nullptr || source == nullptr) return false;
	cxx::com_pointer<IWICStream> stream;
	if (FAILED(factory->CreateStream(&stream))
		|| FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) {
		return false;
	}
	cxx::com_pointer<IWICBitmapEncoder> encoder;
	if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))
		|| FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) {
		return false;
	}
	cxx::com_pointer<IWICBitmapFrameEncode> frame;
	cxx::com_pointer<IPropertyBag2> properties;
	if (FAILED(encoder->CreateNewFrame(&frame, &properties))
		|| FAILED(frame->Initialize(properties))
		|| FAILED(frame->WriteSource(source, nullptr))
		|| FAILED(frame->Commit())
		|| FAILED(encoder->Commit())) {
		return false;
	}
	return true;
}

[[nodiscard]] std::uint64_t DibPaletteByteCount(const BITMAPINFOHEADER& header) noexcept
{
	if (header.biCompression == BI_BITFIELDS && header.biSize == sizeof(BITMAPINFOHEADER)) return 12;
	if (header.biClrUsed != 0) return std::uint64_t{header.biClrUsed} * sizeof(RGBQUAD);
	if (header.biBitCount <= 8) return (std::uint64_t{1} << header.biBitCount) * sizeof(RGBQUAD);
	return 0;
}

// Copy the borrowed DIB while locked, and transfer only the private copy to
// COM. Failure leaves memory with its original owner on either side.
[[nodiscard]] bool CopyDibToStream(HGLOBAL data, IStream** stream)
{
	const auto size = ::GlobalSize(data);
	if (size < sizeof(BITMAPINFOHEADER) || size > (std::numeric_limits<DWORD>::max)() - sizeof(BITMAPFILEHEADER)) return false;
	const auto* bytes = ::GlobalLock(data);
	if (!bytes) return false;
	const cxx::ResourceHolder<&::GlobalUnlock> unlock(data);
	BITMAPINFOHEADER header{};
	std::memcpy(&header, bytes, sizeof(header));
	if (header.biSize < sizeof(header) || header.biWidth <= 0 || !header.biHeight) return false;
	const auto pixelOffset = header.biSize + DibPaletteByteCount(header);
	if (pixelOffset >= size) return false;

	BITMAPFILEHEADER fileHeader{};
	fileHeader.bfType = 0x4D42;
	fileHeader.bfOffBits = static_cast<DWORD>(sizeof(BITMAPFILEHEADER) + pixelOffset);
	fileHeader.bfSize = static_cast<DWORD>(sizeof(BITMAPFILEHEADER) + size);
	cxx::ResourceHolder<&::GlobalFree> memory(::GlobalAlloc(GMEM_MOVEABLE, fileHeader.bfSize));
	if (!memory.get()) return false;
	{
		auto* target = static_cast<std::uint8_t*>(::GlobalLock(memory.get()));
		if (!target) return false;
		const cxx::ResourceHolder<&::GlobalUnlock> unlockCopy(memory.get());
		std::memcpy(target, &fileHeader, sizeof(fileHeader));
		std::memcpy(target + sizeof(fileHeader), bytes, size);
	}
	if (FAILED(::CreateStreamOnHGlobal(memory.get(), TRUE, stream))) return false;
	(void)memory.release();
	return true;
}

[[nodiscard]] bool SaveDibBlock(HGLOBAL data, const std::filesystem::path& path)
{
	cxx::com_pointer<IStream> stream;
	if (!CopyDibToStream(data, &stream)) return false;
	cxx::com_pointer<IWICImagingFactory> factory;
	if (FAILED(factory.CreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER))) return false;
	cxx::com_pointer<IWICBitmapDecoder> decoder;
	if (FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) return false;
	cxx::com_pointer<IWICBitmapFrameDecode> frame;
	return SUCCEEDED(decoder->GetFrame(0, &frame)) && EncodeBitmapSourceToPngFile(factory, frame, path);
}

} // namespace

std::vector<std::wstring> SelectTerminalPasteImagesToRemove(
	std::vector<TerminalPasteImageEntry> entries,
	std::size_t keepNewest,
	std::wstring_view keepPath)
{
	std::sort(entries.begin(), entries.end(),
		[](const TerminalPasteImageEntry& left, const TerminalPasteImageEntry& right) {
			return left.NewerThan(right);
		});
	std::vector<std::wstring> doomed;
	for (std::size_t index = 0; index < entries.size(); ++index) {
		if (index < keepNewest) continue;
		auto path = std::move(entries[index]).TakePath();
		if (!keepPath.empty() && path == keepPath) continue;
		doomed.push_back(std::move(path));
	}
	return doomed;
}

std::wstring FormatTerminalPastePath(std::wstring_view path)
{
	if (path.empty()) return {};
	if (!PathNeedsQuotes(path)) return std::wstring(path);
	std::wstring quoted;
	quoted.reserve(path.size() + 2);
	quoted.push_back(L'"');
	for (const wchar_t ch : path) {
		// Windows command-line convention: escape an embedded quote by doubling it.
		if (ch == L'"') quoted.append(L"\"\"");
		else quoted.push_back(ch);
	}
	quoted.push_back(L'"');
	return quoted;
}

std::optional<std::wstring> SaveTerminalPasteImage(const std::filesystem::path& directory,
	const std::function<HGLOBAL(TerminalPasteImageFormat)>& read)
{
	if (!read || !directory.is_absolute()) return std::nullopt;
	PasteImageFile file(directory);
	using Format = TerminalPasteImageFormat;
	for (const auto format : { Format::Png, Format::DibV5, Format::Dib }) {
		const auto data = read(format);
		if (!data) continue;
		if (!file.Reserve()) return std::nullopt;
		const bool saved = format == Format::Png
			? SavePngBlock(data, file.Path()) : SaveDibBlock(data, file.Path());
		if (saved) return file.Publish();
	}
	return std::nullopt;
}

std::optional<std::wstring> SaveClipboardImageAsPng(cxx::WindowMessage::Handle owner)
{
	const auto directory = EnsurePasteDirectory();
	if (!directory) return std::nullopt;
	const auto png = ::RegisterClipboardFormatW(L"PNG");
	std::optional<std::wstring> path;
	{
		const ClipboardRead clipboard(owner);
		path = SaveTerminalPasteImage(*directory, [&](TerminalPasteImageFormat format) {
			const UINT id = format == TerminalPasteImageFormat::Png ? png :
				format == TerminalPasteImageFormat::DibV5 ? CF_DIBV5 : CF_DIB;
			return static_cast<HGLOBAL>(clipboard.Get(id));
		});
	}
	if (path) PrunePasteDirectory(*directory, *path);
	return path;
}

std::vector<std::wstring> ReadClipboardFileDropPaths(cxx::WindowMessage::Handle owner)
{
	std::vector<std::wstring> paths;
	if (!::IsClipboardFormatAvailable(CF_HDROP)) return paths;
	const ClipboardRead clipboard(owner);
	if (const HANDLE data = clipboard.Get(CF_HDROP)) {
		const auto drop = static_cast<HDROP>(data);
		const UINT count = ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
		paths.reserve(count);
		for (UINT index = 0; index < count; ++index) {
			const UINT length = ::DragQueryFileW(drop, index, nullptr, 0);
			if (length == 0 || length == (std::numeric_limits<UINT>::max)()) continue;
			std::wstring path(length + 1, L'\0');
			const auto copied = ::DragQueryFileW(drop, index, path.data(), length + 1);
			if (copied && copied <= length) {
				path.resize(copied);
				paths.push_back(std::move(path));
			}
		}
	}
	return paths;
}

bool WriteTerminalClipboardText(cxx::WindowMessage::Handle owner, std::wstring_view text)
{
	return PublishUnicodeClipboardText(owner, text);
}

} // namespace terminal
