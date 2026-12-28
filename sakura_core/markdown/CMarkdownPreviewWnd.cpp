/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"

#include "CMarkdownPreviewWnd.h"
#include "CSelectLang.h"
#include "sakura_rc.h"
#include "MarkdownRemoteImageFetcher.h"
#include "MarkdownPreviewWorkerRetirement.h"

#include <wincodec.h>
#define LUNASVG_BUILD_STATIC
#include <lunasvg.h>

#include "cxx/com_pointer.hpp"
#include <sakura/foundation/CallbackBoundary.h>
#include "theme/CThemeService.h"

#include <algorithm>
#include <cassert>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <iterator>
#include <limits>
#include <memory>
#include <system_error>
#include <utility>


namespace markdown {

constexpr wchar_t kPreviewWindowClass[] = L"SakuraMarkdownPreview";
constexpr int kDefaultDpi = 96;
constexpr unsigned int kStyleStrong = 1U;
constexpr unsigned int kStyleEmphasis = 2U;
constexpr unsigned int kStyleLink = 4U;
constexpr unsigned int kStyleStrikethrough = 8U;
constexpr std::size_t kInvalidImage = std::numeric_limits<std::size_t>::max();
constexpr std::size_t kMaximumCachedImages = 16;
constexpr std::uint64_t kMaximumEncodedImageBytes = 32ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kMaximumSourceImagePixels = 32ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaximumDecodedImagePixels = 16ULL * 1024ULL * 1024ULL;
constexpr UINT kMaximumDecodedImageEdge = 1600;
constexpr std::size_t kMaximumSvgTextOverlayWorkPixels = 16ULL * 1024ULL * 1024ULL;
constexpr UINT kCommitPreviewWorkMessage = WM_APP + 1;
constexpr UINT kContinueLayoutBuildMessage = WM_APP + 2;
constexpr std::size_t kMaximumLayoutBlocksPerSlice = 2;
constexpr std::size_t kMaximumWrappedLinesPerSlice = 32;
constexpr auto kMaximumLayoutSliceDuration = std::chrono::milliseconds(2);

namespace {

class ScopedComApartment final {
public:
	ScopedComApartment() noexcept
		: m_result(::CoInitializeEx(nullptr, COINIT_MULTITHREADED))
	{
	}

	~ScopedComApartment() noexcept
	{
		if (SUCCEEDED(m_result)) ::CoUninitialize();
	}

private:
	HRESULT m_result;
};

// Borrowed for just one worker request. The scheduler lock also guards
// replacement and close, so parsing and image I/O see the same cancellation.
class PreviewCancellation final : public platform::request::IRequestCancellation {
public:
	PreviewCancellation(std::stop_token stop, PreviewRenderKey key,
		std::mutex& mutex, const MarkdownPreviewAsyncState& scheduler) noexcept
		: m_stop(std::move(stop)), m_key(key), m_mutex(mutex), m_scheduler(scheduler)
	{
	}

	bool IsCancellationRequested() const noexcept override
	{
		if (m_stop.stop_requested()) return true;
		try {
			const std::lock_guard lock(m_mutex);
			return !m_scheduler.IsCurrent(m_key);
		}
		catch (const std::system_error&) {
			return true;
		}
	}

private:
	const std::stop_token m_stop;
	const PreviewRenderKey m_key;
	std::mutex& m_mutex;
	const MarkdownPreviewAsyncState& m_scheduler;
};

/*!
	@name VS Code preview typography

	Taken from `extensions/markdown-language-features/media/markdown.css` at the
	commit pinned in `upstream-parity-manifest.json`, and from the defaults of
	`markdown.preview.fontSize` (14) and `markdown.preview.lineHeight` (1.6).
	The values are CSS pixels, which are device-independent pixels, so they scale
	through ScaleDip() exactly as the rest of the layout does.

	The prose face is the Windows end of upstream's font stack: the stack starts
	with the Apple faces, then "Segoe WPC" and "Segoe UI". "Segoe UI Variable" is
	a different, Windows 11-only face that upstream never selects.
*/
///@{
constexpr wchar_t kPreviewProseFace[] = L"Segoe UI";
constexpr wchar_t kPreviewCodeFallbackFace[] = L"Consolas";
constexpr int kPreviewFontSizePx = 14;
constexpr int kPreviewLineHeightPx = 22;      //!< 14px * 1.6, matching the CSS fallback
constexpr int kPreviewCodeLineHeightPx = 19;  //!< 1.357em of 14px
constexpr int kPreviewHeadingLineHeightPermille = 1250;
constexpr int kPreviewHeadingWeight = FW_SEMIBOLD;  //!< CSS font-weight: 600
//! h1..h6 font sizes as `em` per-mille.
constexpr int kPreviewHeadingPermille[] = { 2000, 1500, 1250, 1000, 875, 850 };
//! Block separation: the browser default `p { margin-bottom: 1em }` upstream keeps.
constexpr int kPreviewBlockGapPx = 14;
//! markdown.css: h1..h6 { margin-top: 24px; margin-bottom: 16px }
/*!
	@name GFM table geometry

	`markdown.css` gives `td`/`th` `padding: 6px 13px` and a `1px solid` border on
	every cell, and shades every second body row. The values are CSS pixels, so
	they scale through ScaleDip() like the rest of the layout.
*/
///@{
constexpr int kPreviewTableCellPadXPx = 13;
constexpr int kPreviewTableCellPadYPx = 6;
constexpr int kPreviewTableBorderPx = 1;
//! A column is never squeezed below this, so a narrow pane still shows structure.
constexpr int kPreviewTableMinimumColumnPx = 32;
///@}
constexpr int kPreviewHeadingMarginTopPx = 24;
constexpr int kPreviewHeadingMarginBottomPx = 16;
///@}

/*!
	@brief Creates one preview face at `permille` of the base size

	VS Code's markdown.css sizes headings in `em` (2, 1.5, 1.25, 1, 0.875, 0.85).
	Per-mille rather than per-cent keeps 0.875em exact instead of rounding it to
	88%, which at 14px is a visible half-pixel of leading across a document.
*/
[[nodiscard]] HFONT CreatePreviewFont(const LOGFONT& base, int permille, bool bold,
	bool italic, bool underline, bool strikethrough) noexcept
{
	LOGFONT font = base;
	if (font.lfHeight == 0) {
		font.lfHeight = -16;
	}
	const auto sign = font.lfHeight < 0 ? -1 : 1;
	const LONG absoluteHeight = std::max<LONG>(1, font.lfHeight * sign);
	font.lfHeight = sign * std::max<LONG>(1, ::MulDiv(absoluteHeight, permille, 1000));
	font.lfWeight = bold ? kPreviewHeadingWeight : (font.lfWeight == 0 ? FW_NORMAL : font.lfWeight);
	font.lfItalic = italic ? TRUE : FALSE;
	font.lfUnderline = underline ? TRUE : FALSE;
	font.lfStrikeOut = strikethrough ? TRUE : FALSE;
	return ::CreateFontIndirectW(&font);
}

[[nodiscard]] bool IsWrapSpace(wchar_t value) noexcept
{
	return value == L' ' || value == L'\t';
}

[[nodiscard]] std::vector<CodeHighlightToken> ClipCodeHighlightTokens(
	const std::vector<CodeHighlightToken>& tokens, std::size_t lineStart, std::size_t lineLength)
{
	std::vector<CodeHighlightToken> clipped;
	if (tokens.empty() || lineLength == 0) return clipped;
	const auto maximumLength = std::numeric_limits<std::size_t>::max() - lineStart;
	const auto lineEnd = lineStart + std::min(lineLength, maximumLength);
	const auto first = std::lower_bound(tokens.begin(), tokens.end(), lineStart,
		[](const CodeHighlightToken& token, std::size_t start) {
			return token.End() <= start;
		});
	for (auto iterator = first; iterator != tokens.end() && iterator->Start() < lineEnd; ++iterator) {
		const auto tokenEnd = iterator->End();
		const auto start = std::max(lineStart, iterator->Start());
		const auto end = std::min(lineEnd, tokenEnd);
		if (start < end) clipped.push_back({ iterator->Kind(), start - lineStart, end - start });
	}
	return clipped;
}

class ScopedHandle final {
public:
	explicit ScopedHandle(HANDLE value = INVALID_HANDLE_VALUE) noexcept : m_value(value) {}
	~ScopedHandle()
	{
		if (m_value != INVALID_HANDLE_VALUE && m_value != nullptr) ::CloseHandle(m_value);
	}
	ScopedHandle(const ScopedHandle&) = delete;
	ScopedHandle& operator=(const ScopedHandle&) = delete;
	[[nodiscard]] HANDLE Get() const noexcept { return m_value; }
	[[nodiscard]] bool IsValid() const noexcept { return m_value != INVALID_HANDLE_VALUE && m_value != nullptr; }

private:
	HANDLE m_value;
};

[[nodiscard]] std::wstring GetFinalDosPath(HANDLE handle)
{
	const DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
	const auto required = ::GetFinalPathNameByHandleW(handle, nullptr, 0, flags);
	if (required == 0) return {};
	std::wstring path(required, L'\0');
	const auto written = ::GetFinalPathNameByHandleW(handle, path.data(), required, flags);
	if (written == 0 || written >= required) return {};
	path.resize(written);
	if (path.starts_with(L"\\\\?\\UNC\\")) path = L"\\\\" + path.substr(8);
	else if (path.starts_with(L"\\\\?\\")) path.erase(0, 4);
	std::replace(path.begin(), path.end(), L'/', L'\\');
	while (path.size() > 3 && path.back() == L'\\') path.pop_back();
	return path;
}

[[nodiscard]] bool IsFinalPathInside(std::wstring_view root, std::wstring_view candidate) noexcept
{
	if (root.empty() || candidate.size() < root.size()) return false;
	if (::CompareStringOrdinal(candidate.data(), static_cast<int>(root.size()), root.data(),
		static_cast<int>(root.size()), TRUE) != CSTR_EQUAL) return false;
	return candidate.size() == root.size() || root.back() == L'\\' || candidate[root.size()] == L'\\';
}

//! A top-down BGRA DIB belongs to its decoder until the entire image has
//! succeeded. Even a failure while copying cache metadata releases the DIB.
class DecodedBitmap final {
	struct DeleteDib final {
		void operator()(HBITMAP bitmap) const noexcept { ::DeleteObject(bitmap); }
	};
	using Bitmap = std::remove_pointer_t<HBITMAP>;
	using OwnedBitmap = std::unique_ptr<Bitmap, DeleteDib>;

public:
	DecodedBitmap() = default;
	DecodedBitmap(int width, int height, void*& bits) noexcept
		: m_bitmap(Create(width, height, bits))
		, m_width(m_bitmap ? width : 0)
		, m_height(m_bitmap ? height : 0) {}

	[[nodiscard]] HBITMAP Handle() const noexcept { return m_bitmap.get(); }
	[[nodiscard]] int Width() const noexcept { return m_width; }
	[[nodiscard]] int Height() const noexcept { return m_height; }

	// Only a cache insertion needs shared ownership. Preserve the deleter
	// across that transition, including a failed control-block allocation.
	[[nodiscard]] std::shared_ptr<Bitmap> TransferToCache()
	{
		return std::shared_ptr<Bitmap>{ std::move(m_bitmap) };
	}

private:
	[[nodiscard]] static OwnedBitmap Create(int width, int height, void*& bits) noexcept
	{
		BITMAPINFO info{};
		info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		info.bmiHeader.biWidth = width;
		info.bmiHeader.biHeight = -height;
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		bits = nullptr;
		OwnedBitmap candidate{ ::CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0) };
		if (!candidate || !bits) {
			bits = nullptr;
			return {};
		}
		return candidate;
	}

	OwnedBitmap m_bitmap;
	int m_width{};
	int m_height{};
};

[[nodiscard]] DecodedBitmap DecodeRasterFrame(
	IWICImagingFactory* factory, IWICBitmapFrameDecode* frame,
	std::size_t remainingPixels)
{
	DecodedBitmap result;
	if (factory == nullptr || frame == nullptr || remainingPixels == 0) return result;
	UINT width = 0;
	UINT height = 0;
	if (FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0
		|| static_cast<std::uint64_t>(width) * height > kMaximumSourceImagePixels) return result;

	UINT scaledWidth = width;
	UINT scaledHeight = height;
	if (scaledWidth > kMaximumDecodedImageEdge || scaledHeight > kMaximumDecodedImageEdge) {
		if (scaledWidth >= scaledHeight) {
			scaledHeight = (std::max)(1U, static_cast<UINT>(
				(static_cast<std::uint64_t>(scaledHeight) * kMaximumDecodedImageEdge) / scaledWidth));
			scaledWidth = kMaximumDecodedImageEdge;
		} else {
			scaledWidth = (std::max)(1U, static_cast<UINT>(
				(static_cast<std::uint64_t>(scaledWidth) * kMaximumDecodedImageEdge) / scaledHeight));
			scaledHeight = kMaximumDecodedImageEdge;
		}
	}
	const auto decodedPixels = static_cast<std::size_t>(scaledWidth) * scaledHeight;
	if (decodedPixels > remainingPixels) return result;

	cxx::com_pointer<IWICBitmapScaler> scaler;
	IWICBitmapSource* source = frame;
	if (scaledWidth != width || scaledHeight != height) {
#if defined(_MSC_VER)
		constexpr WICBitmapInterpolationMode kScalerMode = WICBitmapInterpolationModeHighQualityCubic;
#else
		constexpr WICBitmapInterpolationMode kScalerMode = WICBitmapInterpolationModeFant;
#endif
		if (FAILED(factory->CreateBitmapScaler(&scaler))
			|| FAILED(scaler->Initialize(frame, scaledWidth, scaledHeight, kScalerMode))) return result;
		source = scaler;
	}
	cxx::com_pointer<IWICFormatConverter> converter;
	if (FAILED(factory->CreateFormatConverter(&converter))
		|| FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA,
			WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return result;

	void* bits = nullptr;
	DecodedBitmap decoded(static_cast<int>(scaledWidth), static_cast<int>(scaledHeight), bits);
	if (!decoded.Handle()) return {};
	const UINT stride = scaledWidth * 4;
	const auto byteCount = static_cast<std::size_t>(stride) * scaledHeight;
	if (byteCount > std::numeric_limits<UINT>::max()
		|| FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(byteCount), static_cast<BYTE*>(bits)))) return {};
	return decoded;
}

// Both sources use the same WIC admission and frame limits. A failing codec
// leaves an empty bitmap, which renders the image's existing fallback text.
template<class OpenDecoder>
[[nodiscard]] DecodedBitmap DecodeWicRaster(std::size_t remainingPixels, OpenDecoder open) noexcept
{
	return platform::foundation::CallbackBoundary::Invoke([&]() -> DecodedBitmap {
		cxx::com_pointer<IWICImagingFactory> factory;
		if (FAILED(factory.CreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER))) return {};
		cxx::com_pointer<IWICBitmapDecoder> decoder;
		if (FAILED(open(factory, &decoder))) return {};
		cxx::com_pointer<IWICBitmapFrameDecode> frame;
		if (FAILED(decoder->GetFrame(0, &frame))) return {};
		return DecodeRasterFrame(factory, frame, remainingPixels);
	}, []() noexcept { return DecodedBitmap{}; });
}

//! Decodes only after the opened file and allowed-root handles prove the final
//! target remains inside the parser-approved root. The decoder consumes the
//! verified handle, avoiding a path re-open between validation and decode.
[[nodiscard]] DecodedBitmap LoadVerifiedRaster(const ResourceReference& resource,
	std::size_t remainingPixels) noexcept
{
	DecodedBitmap result;
	if (resource.Disposition() != ResourceDisposition::ResolvedLocal
		|| resource.ResolvedPath().empty() || resource.AllowedRoot().empty() || remainingPixels == 0) return result;
	try {
		ScopedHandle root(::CreateFileW(resource.AllowedRoot().c_str(), FILE_READ_ATTRIBUTES,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS, nullptr));
		ScopedHandle file(::CreateFileW(resource.ResolvedPath().c_str(), GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
			FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
		if (!root.IsValid() || !file.IsValid()) return result;
		LARGE_INTEGER encodedSize{};
		BY_HANDLE_FILE_INFORMATION fileInfo{};
		if (!::GetFileSizeEx(file.Get(), &encodedSize) || encodedSize.QuadPart <= 0
			|| static_cast<std::uint64_t>(encodedSize.QuadPart) > kMaximumEncodedImageBytes
			|| !::GetFileInformationByHandle(file.Get(), &fileInfo)
			|| (fileInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return result;
		const auto finalRoot = GetFinalDosPath(root.Get());
		const auto finalFile = GetFinalDosPath(file.Get());
		if (!IsFinalPathInside(finalRoot, finalFile)) return result;

		return DecodeWicRaster(remainingPixels, [&](IWICImagingFactory* factory, IWICBitmapDecoder** decoder) {
			return factory->CreateDecoderFromFileHandle(reinterpret_cast<ULONG_PTR>(file.Get()), nullptr,
				WICDecodeMetadataCacheOnLoad, decoder);
		});
	}
	catch (const std::exception&) {
		// An unavailable final path cannot establish membership of the root.
		return {};
	}
}

[[nodiscard]] DecodedBitmap LoadEncodedRaster(
	const std::vector<std::uint8_t>& bytes, std::size_t remainingPixels) noexcept
{
	if (bytes.empty() || bytes.size() > kMaximumEncodedImageBytes
		|| bytes.size() > std::numeric_limits<DWORD>::max() || remainingPixels == 0) return {};
	cxx::com_pointer<IWICStream> stream;
	return DecodeWicRaster(remainingPixels, [&](IWICImagingFactory* factory, IWICBitmapDecoder** decoder) {
		auto status = factory->CreateStream(&stream);
		if (FAILED(status)) return status;
		status = stream->InitializeFromMemory(const_cast<BYTE*>(reinterpret_cast<const BYTE*>(bytes.data())),
			static_cast<DWORD>(bytes.size()));
		if (FAILED(status)) return status;
		return factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, decoder);
	});
}

[[nodiscard]] bool ContainsAsciiInsensitive(std::string_view text, std::string_view needle) noexcept
{
	if (needle.empty() || needle.size() > text.size()) return false;
	return std::search(text.begin(), text.end(), needle.begin(), needle.end(),
		[](char left, char right) {
			const auto fold = [](char value) {
				return value >= 'A' && value <= 'Z' ? static_cast<char>(value - 'A' + 'a') : value;
			};
			return fold(left) == fold(right);
		}) != text.end();
}

struct SvgTextRun;

class SvgTextContext final {
public:
	void Apply(std::string_view tag) noexcept;
	[[nodiscard]] bool IsHidden() const noexcept { return hidden; }
	[[nodiscard]] SvgTextRun Project(std::wstring text, double outputScaleX, double outputScaleY) const;

private:
	void ApplyTransform(std::string_view transform) noexcept;
	double scaleX = 1.0;
	double scaleY = 1.0;
	double translateX = 0.0;
	double translateY = 0.0;
	double x = 0.0;
	double y = 0.0;
	double fontSize = 16.0;
	COLORREF fill = RGB(0, 0, 0);
	bool anchorMiddle = false;
	bool anchorEnd = false;
	bool hidden = false;
};

struct SvgTextRun final {
	const std::wstring text;
	const double x = 0.0;
	const double baseline = 0.0;
	const double fontSize = 0.0;
	const COLORREF fill = RGB(0, 0, 0);
	const bool anchorMiddle = false;
	const bool anchorEnd = false;
};

[[nodiscard]] char FoldAscii(char value) noexcept
{
	return value >= 'A' && value <= 'Z' ? static_cast<char>(value - 'A' + 'a') : value;
}

[[nodiscard]] std::optional<std::string_view> SvgAttribute(
	std::string_view tag, std::string_view name) noexcept
{
	for (std::size_t offset = 0; offset + name.size() <= tag.size();) {
		const auto found = std::search(tag.begin() + offset, tag.end(), name.begin(), name.end(),
			[](char left, char right) { return FoldAscii(left) == FoldAscii(right); });
		if (found == tag.end()) return std::nullopt;
		const auto position = static_cast<std::size_t>(found - tag.begin());
		const bool leftBoundary = position == 0
			|| tag[position - 1] == '<' || tag[position - 1] == ' '
			|| tag[position - 1] == '\t' || tag[position - 1] == '\r' || tag[position - 1] == '\n';
		auto cursor = position + name.size();
		while (cursor < tag.size() && (tag[cursor] == ' ' || tag[cursor] == '\t')) ++cursor;
		if (!leftBoundary || cursor >= tag.size() || tag[cursor] != '=') {
			offset = position + 1;
			continue;
		}
		++cursor;
		while (cursor < tag.size() && (tag[cursor] == ' ' || tag[cursor] == '\t')) ++cursor;
		if (cursor >= tag.size() || (tag[cursor] != '"' && tag[cursor] != '\'')) return std::nullopt;
		const auto quote = tag[cursor++];
		const auto end = tag.find(quote, cursor);
		if (end == std::string_view::npos) return std::nullopt;
		return tag.substr(cursor, end - cursor);
	}
	return std::nullopt;
}

[[nodiscard]] std::optional<double> ParseSvgNumber(std::string_view value) noexcept
{
	double result = 0.0;
	const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
	if (parsed.ec != std::errc{} || !std::isfinite(result)) return std::nullopt;
	return result;
}

[[nodiscard]] std::optional<COLORREF> ParseSvgColor(std::string_view value) noexcept
{
	if (value.size() != 4 && value.size() != 7) return std::nullopt;
	if (value.front() != '#') return std::nullopt;
	const auto digit = [](char character) -> int {
		if (character >= '0' && character <= '9') return character - '0';
		const auto folded = FoldAscii(character);
		return folded >= 'a' && folded <= 'f' ? folded - 'a' + 10 : -1;
	};
	int red = 0;
	int green = 0;
	int blue = 0;
	if (value.size() == 4) {
		red = digit(value[1]);
		green = digit(value[2]);
		blue = digit(value[3]);
		if (red < 0 || green < 0 || blue < 0) return std::nullopt;
		red *= 17;
		green *= 17;
		blue *= 17;
	} else {
		const int digits[] = { digit(value[1]), digit(value[2]), digit(value[3]),
			digit(value[4]), digit(value[5]), digit(value[6]) };
		if (std::ranges::any_of(digits, [](int value) { return value < 0; })) return std::nullopt;
		red = digits[0] * 16 + digits[1];
		green = digits[2] * 16 + digits[3];
		blue = digits[4] * 16 + digits[5];
	}
	return RGB(red, green, blue);
}

void SvgTextContext::ApplyTransform(std::string_view transform) noexcept
{
	std::size_t offset = 0;
	while (offset < transform.size()) {
		const auto open = transform.find('(', offset);
		if (open == std::string_view::npos) break;
		auto nameStart = open;
		while (nameStart > offset && transform[nameStart - 1] != ' '
			&& transform[nameStart - 1] != '\t' && transform[nameStart - 1] != ',') --nameStart;
		const auto close = transform.find(')', open + 1);
		if (close == std::string_view::npos) break;
		const auto name = transform.substr(nameStart, open - nameStart);
		auto arguments = transform.substr(open + 1, close - open - 1);
		const auto delimiter = arguments.find_first_of(", ");
		const auto first = ParseSvgNumber(arguments.substr(0, delimiter));
		std::optional<double> second;
		if (delimiter != std::string_view::npos) {
			auto secondStart = arguments.find_first_not_of(", \t", delimiter);
			if (secondStart != std::string_view::npos) second = ParseSvgNumber(arguments.substr(secondStart));
		}
		if (first && ContainsAsciiInsensitive(name, "translate")) {
			translateX += scaleX * *first;
			translateY += scaleY * second.value_or(0.0);
		} else if (first && ContainsAsciiInsensitive(name, "scale")) {
			scaleX *= *first;
			scaleY *= second.value_or(*first);
		}
		offset = close + 1;
	}
}

void SvgTextContext::Apply(std::string_view tag) noexcept
{
	if (const auto value = SvgAttribute(tag, "x")) {
		if (const auto number = ParseSvgNumber(*value)) x = *number;
	}
	if (const auto value = SvgAttribute(tag, "y")) {
		if (const auto number = ParseSvgNumber(*value)) y = *number;
	}
	if (const auto value = SvgAttribute(tag, "font-size")) {
		if (const auto number = ParseSvgNumber(*value)) fontSize = *number;
	}
	if (const auto value = SvgAttribute(tag, "fill")) {
		if (const auto color = ParseSvgColor(*value)) fill = *color;
	}
	if (const auto value = SvgAttribute(tag, "text-anchor")) {
		anchorMiddle = ContainsAsciiInsensitive(*value, "middle");
		anchorEnd = ContainsAsciiInsensitive(*value, "end");
	}
	if (const auto value = SvgAttribute(tag, "aria-hidden")) {
		hidden = hidden || ContainsAsciiInsensitive(*value, "true");
	}
	if (const auto value = SvgAttribute(tag, "transform")) ApplyTransform(*value);
}

SvgTextRun SvgTextContext::Project(std::wstring text, double outputScaleX, double outputScaleY) const
{
	return { std::move(text), (translateX + scaleX * x) * outputScaleX,
		(translateY + scaleY * y) * outputScaleY, fontSize * std::abs(scaleY) * outputScaleY,
		fill, anchorMiddle, anchorEnd };
}

[[nodiscard]] std::wstring DecodeSvgText(std::string_view value)
{
	if (value.empty() || value.size() > 4096) return {};
	const auto required = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		value.data(), static_cast<int>(value.size()), nullptr, 0);
	if (required <= 0) return {};
	std::wstring decoded(static_cast<std::size_t>(required), L'\0');
	if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
		static_cast<int>(value.size()), decoded.data(), required) != required) return {};
	const std::pair<std::wstring_view, std::wstring_view> entities[] = {
		{ L"&amp;", L"&" }, { L"&lt;", L"<" }, { L"&gt;", L">" },
		{ L"&quot;", L"\"" }, { L"&apos;", L"'" }
	};
	for (const auto& [entity, replacement] : entities) {
		for (std::size_t position = 0; (position = decoded.find(entity, position)) != std::wstring::npos;) {
			decoded.replace(position, entity.size(), replacement);
			position += replacement.size();
		}
	}
	return decoded;
}

[[nodiscard]] std::optional<std::vector<SvgTextRun>> ExtractSvgTextRuns(
	std::string_view xml, double outputScaleX, double outputScaleY,
	const std::function<bool()>& isCancelled)
{
	std::vector<SvgTextContext> stack(1);
	std::vector<SvgTextRun> runs;
	std::size_t totalCharacters = 0;
	std::size_t cursor = 0;
	while (cursor < xml.size()) {
		if (isCancelled && isCancelled()) return std::nullopt;
		const auto open = xml.find('<', cursor);
		if (open == std::string_view::npos) break;
		const auto close = xml.find('>', open + 1);
		if (close == std::string_view::npos) break;
		const auto tag = xml.substr(open, close - open + 1);
		if (tag.size() >= 3 && tag[1] == '/') {
			if (stack.size() > 1) stack.pop_back();
			cursor = close + 1;
			continue;
		}
		if (tag.size() < 3 || tag[1] == '!' || tag[1] == '?') {
			cursor = close + 1;
			continue;
		}
		auto nameEnd = tag.find_first_of(" \t\r\n/>", 1);
		if (nameEnd == std::string_view::npos) break;
		std::string name(tag.substr(1, nameEnd - 1));
		std::ranges::transform(name, name.begin(), FoldAscii);
		auto context = stack.back();
		context.Apply(tag);
		const bool selfClosing = tag[tag.size() - 2] == '/';
		if (!selfClosing) stack.push_back(context);
		const auto textStart = close + 1;
		const auto nextOpen = xml.find('<', textStart);
		if (!selfClosing && nextOpen != std::string_view::npos
			&& (name == "text" || name == "tspan") && !context.IsHidden()) {
			auto raw = xml.substr(textStart, nextOpen - textStart);
			const auto first = raw.find_first_not_of(" \t\r\n");
			const auto last = raw.find_last_not_of(" \t\r\n");
			if (first != std::string_view::npos && last != std::string_view::npos) {
				const auto trimmed = raw.substr(first, last - first + 1);
				if (trimmed.size() > 4096) return std::nullopt;
				auto text = DecodeSvgText(trimmed);
				if (!text.empty()) {
					if (runs.size() >= 256 || text.size() > 4096 - totalCharacters) return std::nullopt;
					runs.push_back(context.Project(std::move(text), outputScaleX, outputScaleY));
					totalCharacters += runs.back().text.size();
				}
			}
		}
		cursor = close + 1;
	}
	return runs;
}

} // namespace

detail::SvgTextOverlayResult detail::OverlaySvgText(
	BYTE* destination, int width, int height, std::size_t destinationStride,
	std::string_view xml, double sourceWidth, double sourceHeight,
	std::size_t workPixelBudget, const std::function<bool()>& isCancelled) noexcept
{
	if (destination == nullptr || width <= 0 || height <= 0
		|| width > static_cast<int>(kMaximumDecodedImageEdge)
		|| height > static_cast<int>(kMaximumDecodedImageEdge)
		|| destinationStride < static_cast<std::size_t>(width) * 4
		|| destinationStride > static_cast<std::size_t>(kMaximumDecodedImageEdge) * 4
		|| !std::isfinite(sourceWidth) || !std::isfinite(sourceHeight)
		|| sourceWidth <= 0.0 || sourceHeight <= 0.0) return detail::SvgTextOverlayResult::Failed;
	std::optional<SvgTextOverlayResult> stop;
	const auto cancelled = [&]() {
		// Extraction also queries this predicate. Keep a one-shot cancellation
		// distinct from a broken observer, including inside a pixel scan.
		if (!stop && isCancelled) {
			if (!platform::foundation::CallbackBoundary::Try([&] {
				if (isCancelled()) stop = SvgTextOverlayResult::Cancelled;
			})) stop = SvgTextOverlayResult::Failed;
		}
		return stop.has_value();
	};
	try {
		if (cancelled()) return *stop;
		const auto runs = ExtractSvgTextRuns(xml, width / sourceWidth, height / sourceHeight, cancelled);
		if (cancelled()) return *stop;
		if (!runs) return detail::SvgTextOverlayResult::WorkBudgetExceeded;
		if (runs->empty()) return detail::SvgTextOverlayResult::Completed;
		// Stage the whole overlay. A cancellation or exhausted budget must not
		// expose only a prefix of the SVG's text runs to the image cache.
		std::vector<BYTE> staged(destination, destination + destinationStride * static_cast<std::size_t>(height));
		void* maskBits = nullptr;
		const DecodedBitmap maskBitmap(width, height, maskBits);
		const cxx::ResourceHolder<&::DeleteDC> maskDc{ ::CreateCompatibleDC(nullptr) };
		if (!maskBitmap.Handle() || !maskDc) return SvgTextOverlayResult::Failed;
		const auto oldBitmap = ::SelectObject(maskDc, maskBitmap.Handle());
		if (!oldBitmap || oldBitmap == HGDI_ERROR) return SvgTextOverlayResult::Failed;
		// Restore the previous selection before destroying its replacement.
		cxx::ResourceHolder<&::SelectObject> restoreBitmap(maskDc.get());
		restoreBitmap = oldBitmap;
		::SetBkMode(maskDc, TRANSPARENT);
		::SetTextColor(maskDc, RGB(255, 255, 255));
		const auto maskStride = static_cast<std::size_t>(width) * 4;
		std::size_t workPixels = 0;
		for (const auto& run : *runs) {
			if (cancelled()) return *stop;
			constexpr double kMaximumSafeCoordinate = static_cast<double>((std::numeric_limits<int>::max)() / 2);
			const auto& text = run.text;
			if (!std::isfinite(run.x) || !std::isfinite(run.baseline) || !std::isfinite(run.fontSize)
				|| std::abs(run.x) > kMaximumSafeCoordinate || std::abs(run.baseline) > kMaximumSafeCoordinate
				|| run.fontSize > static_cast<double>(kMaximumDecodedImageEdge)) {
				return detail::SvgTextOverlayResult::Failed;
			}
			const auto fontPixels = static_cast<int>(std::lround((std::clamp)(
				run.fontSize, 1.0, static_cast<double>(kMaximumDecodedImageEdge))));
			const cxx::ResourceHolder<&::DeleteObject, HFONT> font{ ::CreateFontW(-fontPixels, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
				DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
				DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI") };
			if (!font) return SvgTextOverlayResult::Failed;
			const auto oldFont = ::SelectObject(maskDc, font.get());
			if (!oldFont || oldFont == HGDI_ERROR) return SvgTextOverlayResult::Failed;
			cxx::ResourceHolder<&::SelectObject> restoreFont(maskDc.get());
			restoreFont = oldFont;
			SIZE extent{};
			TEXTMETRIC metrics{};
			const bool measured = ::GetTextExtentPoint32W(maskDc, text.data(), static_cast<int>(text.size()), &extent)
				&& ::GetTextMetricsW(maskDc, &metrics);
			if (!measured) {
				return detail::SvgTextOverlayResult::Failed;
			}
			std::int64_t left = std::llround(run.x);
			if (run.anchorMiddle) left -= extent.cx / 2;
			else if (run.anchorEnd) left -= extent.cx;
			const std::int64_t top = std::llround(run.baseline) - metrics.tmAscent;
			// Advance width does not include every glyph's overhang. Include a
			// font-sized margin so ordinary negative bearings are not clipped.
			const std::int64_t margin = (std::max)(fontPixels, static_cast<int>(metrics.tmMaxCharWidth));
			const auto clip = [](std::int64_t value, int limit) {
				return static_cast<int>((std::clamp)(value, std::int64_t{0}, static_cast<std::int64_t>(limit)));
			};
			const auto clippedLeft = clip(left - margin, width);
			const auto clippedTop = clip(top - margin, height);
			const auto clippedRight = clip(left + extent.cx + margin, width);
			const auto clippedBottom = clip(top + metrics.tmHeight + margin, height);
			const auto scanWidth = (std::max)(0, clippedRight - clippedLeft);
			const auto scanHeight = (std::max)(0, clippedBottom - clippedTop);
			// Each visited pixel is cleared in the mask and then alpha-composited.
			const auto runWork = 2 * static_cast<std::size_t>(scanWidth)
				* static_cast<std::size_t>(scanHeight);
			if (runWork > workPixelBudget - (std::min)(workPixels, workPixelBudget)) {
				return detail::SvgTextOverlayResult::WorkBudgetExceeded;
			}
			workPixels += runWork;
			if (scanWidth == 0 || scanHeight == 0) {
				continue;
			}
			for (int row = clippedTop; row < clippedBottom; ++row) {
				if (cancelled()) return *stop;
				std::memset(static_cast<BYTE*>(maskBits) + static_cast<std::size_t>(row) * maskStride
					+ static_cast<std::size_t>(clippedLeft) * 4, 0,
					static_cast<std::size_t>(scanWidth) * 4);
			}
			if (left < (std::numeric_limits<int>::min)() || left > (std::numeric_limits<int>::max)()
				|| top < (std::numeric_limits<int>::min)() || top > (std::numeric_limits<int>::max)()
				|| !::TextOutW(maskDc, static_cast<int>(left), static_cast<int>(top),
					text.data(), static_cast<int>(text.size()))) {
				return detail::SvgTextOverlayResult::Failed;
			}

			const BYTE red = GetRValue(run.fill);
			const BYTE green = GetGValue(run.fill);
			const BYTE blue = GetBValue(run.fill);
			for (int row = clippedTop; row < clippedBottom; ++row) {
				if (cancelled()) return *stop;
				auto* target = staged.data() + static_cast<std::size_t>(row) * destinationStride;
				const auto* mask = static_cast<const BYTE*>(maskBits) + static_cast<std::size_t>(row) * maskStride;
				for (int column = clippedLeft; column < clippedRight; ++column) {
					if ((column & 63) == 0 && cancelled()) return *stop;
					const auto index = static_cast<std::size_t>(column) * 4;
					const BYTE alpha = (std::max)({ mask[index], mask[index + 1], mask[index + 2] });
					if (alpha == 0) continue;
					const unsigned inverse = 255U - alpha;
					target[index] = static_cast<BYTE>((blue * alpha + target[index] * inverse + 127U) / 255U);
					target[index + 1] = static_cast<BYTE>((green * alpha + target[index + 1] * inverse + 127U) / 255U);
					target[index + 2] = static_cast<BYTE>((red * alpha + target[index + 2] * inverse + 127U) / 255U);
					target[index + 3] = static_cast<BYTE>((255U * alpha + target[index + 3] * inverse + 127U) / 255U);
				}
			}
		}
		if (cancelled()) return *stop;
		std::memcpy(destination, staged.data(), staged.size());
		return detail::SvgTextOverlayResult::Completed;
	}
	catch (const std::exception&) {
		return detail::SvgTextOverlayResult::Failed;
	}
}

namespace {

[[nodiscard]] DecodedBitmap LoadSvgRaster(
	const std::vector<std::uint8_t>& bytes, std::size_t remainingPixels,
	const std::function<bool()>& isCancelled = {}) noexcept
{
	constexpr std::size_t kMaximumSvgBytes = 2U * 1024U * 1024U;
	constexpr std::size_t kMaximumSvgElements = 20000;
	if (bytes.empty() || bytes.size() > kMaximumSvgBytes || remainingPixels == 0) return {};
	const std::string_view xml(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	// LunaSVG is an in-process static renderer: it does not execute scripts or
	// fetch URLs. Reject active/XML expansion, nested images, data payloads and
	// external references before parsing as an additional fail-closed boundary.
	if (!ContainsAsciiInsensitive(xml, "<svg")
		|| ContainsAsciiInsensitive(xml, "<!doctype")
		|| ContainsAsciiInsensitive(xml, "<!entity")
		|| ContainsAsciiInsensitive(xml, "<script")
		|| ContainsAsciiInsensitive(xml, "<foreignobject")
		|| ContainsAsciiInsensitive(xml, "<image")
		|| ContainsAsciiInsensitive(xml, "data:")
		|| ContainsAsciiInsensitive(xml, "href=\"http")
		|| ContainsAsciiInsensitive(xml, "href='http")
		|| ContainsAsciiInsensitive(xml, "href=\"//")
		|| ContainsAsciiInsensitive(xml, "href='//")
		|| ContainsAsciiInsensitive(xml, "url(http")
		|| ContainsAsciiInsensitive(xml, "url('//")
		|| ContainsAsciiInsensitive(xml, "url(\"//")
		|| static_cast<std::size_t>(std::ranges::count(xml, '<')) > kMaximumSvgElements) return {};

	return platform::foundation::CallbackBoundary::Invoke([&]() -> DecodedBitmap {
		auto document = lunasvg::Document::loadFromData(xml.data(), xml.size());
		if (!document) return {};
		const auto sourceWidth = document->width();
		const auto sourceHeight = document->height();
		if (!std::isfinite(sourceWidth) || !std::isfinite(sourceHeight)
			|| sourceWidth <= 0.0f || sourceHeight <= 0.0f
			|| static_cast<double>(sourceWidth) > (std::numeric_limits<int>::max)()
			|| static_cast<double>(sourceHeight) > (std::numeric_limits<int>::max)()
			|| sourceWidth * sourceHeight > static_cast<float>(kMaximumSourceImagePixels)) return {};
		auto width = static_cast<int>(std::ceil(sourceWidth));
		auto height = static_cast<int>(std::ceil(sourceHeight));
		if (width > static_cast<int>(kMaximumDecodedImageEdge)
			|| height > static_cast<int>(kMaximumDecodedImageEdge)) {
			const auto scale = static_cast<float>(kMaximumDecodedImageEdge)
				/ static_cast<float>((std::max)(width, height));
			width = (std::max)(1, static_cast<int>(std::floor(width * scale)));
			height = (std::max)(1, static_cast<int>(std::floor(height * scale)));
		}
		if (static_cast<std::size_t>(width) * height > remainingPixels) return {};
		auto rendered = document->renderToBitmap(
			static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), 0x00000000);
		if (!rendered.valid() || rendered.data() == nullptr
			|| rendered.stride() < static_cast<std::uint32_t>(width) * 4U) return {};

		void* bits = nullptr;
		DecodedBitmap bitmap(width, height, bits);
		if (!bitmap.Handle()) return {};
		const auto stride = static_cast<std::size_t>(width) * 4;
		for (int row = 0; row < height; ++row) {
			std::memcpy(static_cast<BYTE*>(bits) + static_cast<std::size_t>(row) * stride,
				rendered.data() + static_cast<std::size_t>(row) * rendered.stride(), stride);
		}
		const auto overlayResult = detail::OverlaySvgText(static_cast<BYTE*>(bits), width, height,
			stride, xml, sourceWidth, sourceHeight, kMaximumSvgTextOverlayWorkPixels, isCancelled);
		if (overlayResult != detail::SvgTextOverlayResult::Completed) return {};
		return bitmap;
	}, []() noexcept { return DecodedBitmap{}; });
}

[[nodiscard]] DecodedBitmap LoadRemoteImage(
	const RemoteImageFetchResult& fetched, std::size_t remainingPixels,
	const std::function<bool()>& isCancelled = {}) noexcept
{
	if (!fetched) return {};
	if (fetched.MediaType() == L"image/svg+xml") {
		return LoadSvgRaster(*fetched.Bytes(), remainingPixels, isCancelled);
	}
	return LoadEncodedRaster(*fetched.Bytes(), remainingPixels);
}

} // namespace

CMarkdownPreviewWnd::~CMarkdownPreviewWnd()
{
	Close();
	DeleteFonts();
	DeleteImages();
}

bool CMarkdownPreviewWnd::Create(cxx::WindowMessage::Handle parent)
{
	if (m_hWnd != nullptr) {
		return true;
	}
	if (parent == nullptr) {
		return false;
	}

	static bool classRegistered = false;
	if (!classRegistered) {
		WNDCLASSW windowClass{};
		windowClass.style = CS_HREDRAW | CS_VREDRAW;
		windowClass.lpfnWndProc = &CMarkdownPreviewWnd::WindowProc;
		windowClass.hInstance = ::GetModuleHandleW(nullptr);
		windowClass.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
		windowClass.lpszClassName = kPreviewWindowClass;
		if (::RegisterClassW(&windowClass) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
			return false;
		}
		classRegistered = true;
	}

	m_hWnd = ::CreateWindowExW(0, kPreviewWindowClass, L"",
		WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | WS_TABSTOP,
		0, 0, 0, 0, parent, nullptr, ::GetModuleHandleW(nullptr), this);
	if (m_hWnd == nullptr) {
		return false;
	}
	// The preview owns one pixel-based scroll model. The overlay only presents
	// that model and never creates or hides a native non-client scrollbar.
	if (!m_overlayScrollbar.Create(parent, m_hWnd,
		[this](int position) { ScrollTo(position, true); },
		workbench::controls::OverlayScrollbarSource::ExplicitModel)) {
		::DestroyWindow(m_hWnd);
		m_hWnd = nullptr;
		return false;
	}
	if (!m_frameSurface.Open().Accepted()) {
		m_overlayScrollbar.Destroy();
		::DestroyWindow(m_hWnd);
		m_hWnd = nullptr;
		return false;
	}
	RebuildFonts();
	RebuildPaintResources();
	RebuildLayout();
	auto retirement = MarkdownPreviewWorkerRetirement::TryReserve();
	if (!retirement) {
		m_overlayScrollbar.Destroy();
		::DestroyWindow(m_hWnd);
		m_hWnd = nullptr;
		return false;
	}
	try {
		m_worker = std::make_unique<PreviewWorker>(std::move(*retirement), m_hWnd, m_remoteImageFetcher);
	}
	catch (const std::exception&) {
		// Worker-state allocation and thread start share the same rollback.
		m_overlayScrollbar.Destroy();
		::DestroyWindow(m_hWnd);
		m_hWnd = nullptr;
		return false;
	}
	return true;
}

void CMarkdownPreviewWnd::Close() noexcept
{
	const auto window = m_hWnd;
	if (window) ::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
	DetachWindow();
	if (window) ::DestroyWindow(window);
}

void CMarkdownPreviewWnd::DetachWindow() noexcept
{
	// Explicit close and a parent destroying its children must invalidate the
	// same observers and posted wakes before another window can be created.
	auto worker = std::move(m_worker);
	m_presentationTimer.Stop();
	m_backpressured = {};
	ResetTextSelection();
	m_hWnd = nullptr;
	m_selectionText.clear();
	m_findCallback = {}; m_copyCommand = {}; m_copySink = {}; m_workspaceLink = {};
	m_preparationCallback = {};
	m_sourceLineCallback = {};
	m_lastNotifiedSourceLine.reset();
	m_deferredCompletion.reset();
	CancelLayoutBuild();
	m_layoutContinuationPosted = false;
	m_transientLayout = false;
	(void)m_nativeSurface.Close();
	m_nativeSurface.SetSink({});
	m_nativeSurfaceTarget.reset();
	(void)m_frameSurface.Close();
	m_overlayScrollbar.Destroy();
	m_backBuffer.Reset();
	worker.reset();
}

CMarkdownPreviewWnd::WorkerState::WorkerState(
	cxx::WindowMessage::Handle target, std::shared_ptr<IMarkdownRemoteImageFetcher> fetcher)
	: m_completionTarget(target), m_remoteImageFetcher(std::move(fetcher))
{
}

CMarkdownPreviewWnd::PreviewWorker::PreviewWorker(MarkdownPreviewWorkerRetirement::Reservation reservation,
	cxx::WindowMessage::Handle target, std::shared_ptr<IMarkdownRemoteImageFetcher> fetcher)
	: m_retirement(std::move(reservation))
	, m_state(std::make_shared<WorkerState>(target, std::move(fetcher)))
	, m_thread([state = m_state](std::stop_token stopToken) { state->Run(stopToken); })
{
}

CMarkdownPreviewWnd::PreviewWorker::~PreviewWorker()
{
	m_state->Close();
	m_thread.request_stop();
	// The only owner of both the live thread and its preallocated slot.
	[[maybe_unused]] const auto status = MarkdownPreviewWorkerRetirement::Retire(
		std::move(m_thread), std::move(m_retirement), std::move(m_state));
	assert(status == workbench::WorkerRetirementStatus::Retired);
}

void CMarkdownPreviewWnd::WorkerState::Close() noexcept
{
	// Release captured producers and their resources outside the scheduler lock.
	std::optional<PreviewWorkItem> abandoned;
	std::optional<PreviewWorkCompletion> unpublished;
	{
		std::lock_guard lock(m_mutex);
		m_completionTarget = nullptr;
		++m_lifetimeEpoch;
		m_asyncState.Close();
		if (m_pendingWork) {
			abandoned.emplace(std::move(*m_pendingWork));
			m_pendingWork.reset();
		}
		unpublished = std::exchange(m_completedWork, std::nullopt);
		m_completionWakePosted = false;
	}
	m_condition.notify_one();
}

bool CMarkdownPreviewWnd::WorkerState::IsAttached() noexcept
{
	const std::lock_guard lock(m_mutex);
	return m_completionTarget != nullptr;
}

void CMarkdownPreviewWnd::SetDocument(Document document)
{
	if (m_frameSurface.IsOpen()
		&& !m_frameSurface.NotifyContent().Accepted()) {
		// A closed/exhausted surface cannot publish a replacement. Keep the
		// current document as the last-good projection instead of exposing a
		// partially applied native state.
		return;
	}
	m_deferredCompletion.reset();
	ResetTextSelection();
	m_selectionContentCurrent = true;
	m_document = std::move(document);
	m_codeHighlights.clear();
	m_inlineStyleRuns.clear();
	m_preparedImages.clear();
	m_preparedImagePixels = 0;
	m_layoutImagesPrepared = false;
	if (m_transientLayout) {
		m_layoutDirty = true;
		return;
	}
	RebuildLayout();
}

bool CMarkdownPreviewWnd::QueueDocument(std::wstring source, ParseOptions options,
	bool truncated, PreviewRenderKey key,
	std::shared_ptr<IMarkdownRemoteImageFetcher> workspaceImages)
{
	return QueueWork({ key, std::move(source), std::move(options), truncated, std::move(workspaceImages) });
}

bool CMarkdownPreviewWnd::QueuePreparedDocument(std::function<Document()> prepare, PreviewRenderKey key)
{
	return prepare && QueueWork({ key, std::move(prepare) });
}

bool CMarkdownPreviewWnd::QueueWork(PreviewWorkItem work)
{
	if (!m_worker) return false;
	const auto state = m_worker->State();
	if (!state->Queue(std::move(work))) return false;
	m_deferredCompletion.reset();
	ResetTextSelection();
	return true;
}

bool CMarkdownPreviewWnd::WorkerState::Queue(PreviewWorkItem work)
{
	std::optional<PreviewWorkItem> replaced;
	{
		std::lock_guard lock(m_mutex);
		if (m_asyncState.Queue(work.key) == PreviewQueueAction::RejectedClosed) return false;
		// Replacing this optional is the bounded latest-pending-one contract.
		if (m_pendingWork) replaced.emplace(std::move(*m_pendingWork));
		m_pendingWork.emplace(std::move(work));
	}
	m_condition.notify_one();
	return true;
}

void CMarkdownPreviewWnd::SetPreparationCallback(std::function<void(PreviewRenderKey, bool)> callback)
{
	m_preparationCallback = callback ? std::make_shared<const PreparationCallback>(std::move(callback)) : nullptr;
}

bool CMarkdownPreviewWnd::WorkerState::Prepare(const PreviewWorkItem& work, const std::stop_token& stop,
	PreviewWorkCompletion& completion)
{
	const PreviewCancellation cancellation(stop, work.key, m_mutex, m_asyncState);
	if (work.prepare) {
		if (!platform::foundation::CallbackBoundary::Try([&] { completion.document = work.prepare(); })) return false;
	} else {
		completion.document = ParseMarkdown(work.source, work.options);
	}
	completion.codeHighlights.resize(completion.document.Blocks().size());
	completion.inlineStyleRuns.resize(completion.document.Blocks().size());
	for (std::size_t index = 0; index < completion.document.Blocks().size(); ++index) {
		if (cancellation.IsCancellationRequested()) return false;
		const auto& block = completion.document.Blocks()[index];
		completion.inlineStyleRuns[index] = BuildInlineStyleRuns(block.Text().size(), block.InlineSpans()).TakeRuns();
		if (block.Kind() == BlockKind::CodeBlock) {
			completion.codeHighlights[index] = HighlightMarkdownCode(block.Language(), block.Text());
		}
		if (block.Kind() == BlockKind::Image && !PrepareImages(block, work, cancellation, completion))
			return false;
	}
	return true;
}

bool CMarkdownPreviewWnd::WorkerState::PrepareImages(const Block& block, const PreviewWorkItem& work,
	const platform::request::IRequestCancellation& cancellation, PreviewWorkCompletion& completion)
{
	for (const auto& imageNode : block.Images()) {
		if (cancellation.IsCancellationRequested()) return false;
		const auto& resource = imageNode.Source();
		const bool local = resource.Disposition() == ResourceDisposition::ResolvedLocal;
		const bool remote = resource.Disposition() == ResourceDisposition::ResolvedHttps;
		const bool workspace = resource.Disposition() == ResourceDisposition::ResolvedWorkspace;
		if (!local && !remote && !workspace) continue;
		const auto& identity = resource.ImageIdentity();
		const auto& fetcher = workspace ? work.workspaceImages : m_remoteImageFetcher;
		const auto duplicate = std::ranges::find_if(completion.decodedImages,
			[&resource](const CachedImage& image) { return image.Matches(resource); });
		if (duplicate != completion.decodedImages.end()
			|| completion.decodedImages.size() >= kMaximumCachedImages
			|| completion.decodedImagePixels >= kMaximumDecodedImagePixels) continue;
		const auto remaining = kMaximumDecodedImagePixels - completion.decodedImagePixels;
		DecodedBitmap decoded;
		if (local) {
			decoded = LoadVerifiedRaster(resource, remaining);
		} else if (fetcher) {
			RemoteImageFetchResult fetched;
			if (!platform::foundation::CallbackBoundary::Try([&] {
				fetched = fetcher->Fetch(identity, &cancellation);
			}) || cancellation.IsCancellationRequested()) return false;
			decoded = LoadRemoteImage(fetched, remaining,
				[&cancellation] { return cancellation.IsCancellationRequested(); });
		}
		const auto& cached = completion.decodedImages.emplace_back(resource,
			decoded.TransferToCache(), decoded.Width(), decoded.Height());
		completion.decodedImagePixels += cached.Pixels();
	}
	return true;
}

void CMarkdownPreviewWnd::WorkerState::Run(std::stop_token stopToken) noexcept
{
	const ScopedComApartment comApartment;
	while (!stopToken.stop_requested()) {
		std::optional<PreviewWorkItem> work;
		{
			std::unique_lock lock(m_mutex);
			// Close changes the predicate under this same mutex, so a shutdown
			// racing the transition to sleep cannot lose the wake-up.
			m_condition.wait(lock, [this] {
				return m_asyncState.Phase() == PreviewAsyncPhase::Closed || m_pendingWork.has_value();
			});
			if (m_asyncState.Phase() == PreviewAsyncPhase::Closed) return;
			const auto key = m_asyncState.TakeNext();
			if (!key || !m_pendingWork || m_pendingWork->key != *key) continue;
			work.emplace(std::move(*m_pendingWork));
			m_pendingWork.reset();
		}

		PreviewWorkCompletion completion(work->key, work->truncated);
		bool prepared;
		try {
			prepared = Prepare(*work, stopToken, completion);
		}
		catch (const std::exception&) {
			// Parser, highlighter and cache construction are one transaction.
			// Drop any partial generation before taking the scheduler lock.
			prepared = false;
		}
		if (!prepared) completion.Fail();

		std::lock_guard lock(m_mutex);
		const auto action = m_asyncState.Complete(work->key, !completion.failed);
		if (action == PreviewCompletionAction::DiscardClosed) return;
		if (action == PreviewCompletionAction::DiscardStale) continue;
		m_completedWork = std::move(completion);
		if (m_completionWakePosted) continue;
		// Posting is asynchronous. Keep it under the same lock as detachment so
		// no worker can retain a copied window handle across Close().
		if (m_completionTarget && ::PostMessageW(m_completionTarget, kCommitPreviewWorkMessage,
			cxx::WindowMessage::ToWord(this), cxx::WindowMessage::ToLong(m_lifetimeEpoch))) {
			m_completionWakePosted = true;
		} else {
			m_completedWork.reset();
			m_asyncState.MarkDeliveryFailed(work->key);
		}
	}
}

std::optional<CMarkdownPreviewWnd::PreviewWorkCompletion>
CMarkdownPreviewWnd::WorkerState::TakeCompletion(std::uint64_t epoch)
{
	std::lock_guard lock(m_mutex);
	m_completionWakePosted = false;
	if (epoch != m_lifetimeEpoch || !m_completedWork || !m_asyncState.IsCurrent(m_completedWork->key)) {
		m_completedWork.reset();
		return std::nullopt;
	}
	m_asyncState.MarkDelivered(m_completedWork->key);
	return std::exchange(m_completedWork, std::nullopt);
}

void CMarkdownPreviewWnd::CommitCompletedWork(const WorkerState* sender, std::uint64_t epoch)
{
	if (!m_worker) return;
	const auto state = m_worker->State();
	if (sender != state.get()) return;
	auto completion = state->TakeCompletion(epoch);
	if (!completion) return;
	if (!completion->failed && m_transientLayout) {
		// Keep the currently painted line/image generation intact until the drag
		// commits. A newer completion replaces this one through the scheduler's
		// latest-result contract.
		m_deferredCompletion = std::move(completion);
		m_layoutDirty = true;
		return;
	}
	const auto key = completion->key;
	const bool accepted = AdoptPreparation(std::move(*completion));
	if (accepted) RebuildLayout();
	NotifyPreparation(key, accepted);
}

bool CMarkdownPreviewWnd::AdoptPreparation(PreviewWorkCompletion&& completion)
{
	// Preparation commits the model only. Both direct and deferred failures
	// must leave the previously published document and its images untouched.
	if (completion.failed || !m_frameSurface.NotifyContent().Accepted()) return false;
	ResetTextSelection();
	m_selectionContentCurrent = true;
	m_document = std::move(completion.document);
	m_codeHighlights = std::move(completion.codeHighlights);
	m_inlineStyleRuns = std::move(completion.inlineStyleRuns);
	m_preparedImages = std::move(completion.decodedImages);
	m_preparedImagePixels = completion.decodedImagePixels;
	m_layoutImagesPrepared = true;
	m_sourceTruncated = completion.truncated;
	return true;
}

void CMarkdownPreviewWnd::NotifyPreparation(PreviewRenderKey key, bool succeeded) noexcept
{
	const auto callback = m_preparationCallback;
	if (!callback || !m_worker) return;
	const auto lifetime = m_worker->State();
	// An observer can detach itself, close the window or immediately reopen it.
	// Close only the offending lifetime if a callback violates its contract.
	if (!platform::foundation::CallbackBoundary::Try([&] { (*callback)(key, succeeded); })
		&& lifetime->IsAttached()) Close();
}

void CMarkdownPreviewWnd::SetSourceTruncated(bool truncated)
{
	if (m_sourceTruncated == truncated) {
		return;
	}
	if (m_frameSurface.IsOpen()
		&& !m_frameSurface.NotifyContent().Accepted()) {
		return;
	}
	m_sourceTruncated = truncated;
	if (m_transientLayout) {
		m_layoutDirty = true;
		return;
	}
	RebuildLayout();
}

CMarkdownPreviewWnd::Colors::Colors(const theme::ThemePalette& palette)
	: background(palette.Color(theme::ColorRole::Canvas).ToColorRef())
	, codeBackground(palette.Color(theme::ColorRole::Raised).ToColorRef())
	, border(palette.Color(theme::ColorRole::Border).ToColorRef())
	, primaryText(palette.Color(theme::ColorRole::PrimaryText).ToColorRef())
	, secondaryText(palette.Color(theme::ColorRole::SecondaryText).ToColorRef())
	, link(palette.Color(theme::ColorRole::Accent).ToColorRef())
	// Upstream webview/Markdown CSS leaves native text selection to the platform.
	, selectionBackground(::GetSysColor(COLOR_HIGHLIGHT))
	, selectionText(::GetSysColor(COLOR_HIGHLIGHTTEXT))
{
}

void CMarkdownPreviewWnd::SetPalette(const theme::ThemePalette& palette)
{
	if (m_frameSurface.IsOpen()) (void)m_frameSurface.NotifyLayout();
	m_colors = Colors(palette);
	m_overlayColors = workbench::controls::ResolveOverlayScrollbarColors(palette, palette.Color(theme::ColorRole::Canvas));
	UpdateOverlayScrollbar();
	RebuildPaintResources();
	if (m_hWnd != nullptr) {
		::InvalidateRect(m_hWnd, nullptr, FALSE);
	}
}

void CMarkdownPreviewWnd::SetEditorFont(const LOGFONT& font, unsigned int dpi)
{
	if (m_hasEditorFont && m_editorFontDpi == dpi && std::memcmp(&m_editorFont, &font, sizeof(LOGFONT)) == 0) {
		return;
	}
	m_editorFont = font;
	m_editorFontDpi = dpi == 0 ? kDefaultDpi : dpi;
	m_hasEditorFont = true;
	if (m_frameSurface.IsOpen()) (void)m_frameSurface.NotifyLayout();
	if (m_transientLayout) {
		m_fontResourcesDirty = true;
		m_layoutDirty = true;
		return;
	}
	RebuildFonts();
	RebuildLayout();
}

void CMarkdownPreviewWnd::Layout(const RECT& bounds, unsigned int dpi, bool transient)
{
	const auto effectiveDpi = dpi == 0 ? kDefaultDpi : dpi;
	const bool dpiChanged = m_dpi != effectiveDpi;
	if (dpiChanged) {
		m_dpi = effectiveDpi;
		m_fontResourcesDirty = true;
		m_layoutDirty = true;
	}
	m_transientLayout = transient;
	if (m_hWnd == nullptr) return;
	if (!transient && m_frameSurface.IsOpen()) {
		// A committed native layout is a new frame projection. The request is
		// only publishable later through CommitGdiFrame(), after the enclosing
		// frame's GDI flush.
		(void)m_frameSurface.NotifyLayout();
	}

	const int width = std::max(0L, bounds.right - bounds.left);
	const int height = std::max(0L, bounds.bottom - bounds.top);
	const bool widthChanged = width != m_layoutWidth;
	m_suppressSizeLayout = true;
	// Geometry is projected without copying or painting intermediate pixels. A
	// transient drag publishes the sibling bounds first; the enclosing frame
	// commits one no-erase invalidation after all children have been projected.
	::SetWindowPos(m_hWnd, nullptr, bounds.left, bounds.top, width, height,
		SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW);
	m_suppressSizeLayout = false;

	if (transient) {
		// The committed content range and scroll offset remain authoritative
		// throughout the drag. Only the sibling overlay geometry follows the
		// transient window rectangle.
		UpdateOverlayScrollbar();
		// Paint this child before the parent flushes the editor group. A queued
		// invalidation can otherwise survive one sample when a worker completion
		// arrives during a large-document drag, leaving old-width pixels on screen
		// while PrintWindow already renders the current geometry.
		::RedrawWindow(m_hWnd, nullptr, nullptr, RDW_INVALIDATE | RDW_NOERASE);
		return;
	}
	if (m_fontResourcesDirty) {
		RebuildFonts();
		RebuildPaintResources();
		m_fontResourcesDirty = false;
	}
	std::optional<PreviewRenderKey> preparedKey;
	if (m_deferredCompletion) {
		auto deferred = std::exchange(m_deferredCompletion, std::nullopt);
		preparedKey = deferred->key;
		if (!AdoptPreparation(std::move(*deferred))) {
			NotifyPreparation(*preparedKey, false);
			return;
		}
		m_layoutDirty = true;
	}
	if (m_layoutDirty || dpiChanged || widthChanged) {
		m_layoutDirty = false;
		RebuildLayout();
	} else {
		UpdateScrollBar();
		::InvalidateRect(m_hWnd, nullptr, FALSE);
	}
	if (preparedKey) NotifyPreparation(*preparedKey, true);
}

void CMarkdownPreviewWnd::Show(bool visible) noexcept
{
	if (m_hWnd != nullptr) {
		(void)m_frameSurface.SetVisible(visible);
		(void)SetNativeSurfaceVisible(visible);
		::ShowWindow(m_hWnd, visible ? SW_SHOWNA : SW_HIDE);
		// The overlay is a sibling window, so it does not inherit the hide.
		UpdateOverlayScrollbar();
	}
}

LRESULT CALLBACK CMarkdownPreviewWnd::WindowProc(cxx::WindowMessage::Handle hwnd, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	CMarkdownPreviewWnd* preview = nullptr;
	if (message == WM_NCCREATE) {
		const auto create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
		preview = static_cast<CMarkdownPreviewWnd*>(create->lpCreateParams);
		preview->m_hWnd = hwnd;
		::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(preview));
	} else {
		preview = reinterpret_cast<CMarkdownPreviewWnd*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	}
	if (preview != nullptr) {
		// No observer exception may cross the native procedure. Only close
		// this binding: a callback can itself detach and create a replacement.
		return platform::foundation::CallbackBoundary::Invoke([&] {
			return preview->HandleMessage(message, wParam, lParam);
		}, [hwnd, preview]() noexcept -> LRESULT {
			if (::GetWindowLongPtrW(hwnd, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(preview)) {
				preview->Close();
			}
			return 0;
		});
	}
	return ::DefWindowProcW(hwnd, message, wParam, lParam);
}

void CMarkdownPreviewWnd::RetryBackpressuredFrame(std::uint64_t generation)
{
	// The host callback may destroy this window or publish another layout.
	if (!m_layoutBuild && !m_transientLayout && m_nativeSurfaceTarget && m_backpressured
		&& ::IsWindowVisible(m_hWnd) && m_worker) {
		const auto lifetime = m_worker->State();
		const auto target = *m_nativeSurfaceTarget;
		const auto check = m_backpressured;
		if (check(target) && lifetime->IsAttached() && m_layoutGeneration == generation
			&& ::IsWindowVisible(m_hWnd)) {
			// An ordinary paint cannot arm another check.
			::InvalidateRect(m_hWnd, nullptr, FALSE);
		}
	}
}

LRESULT CMarkdownPreviewWnd::HandleMessage(UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	if (HandleSelectionMessage(message, wParam, lParam)) return 0;
	switch (message) {
	case kCommitPreviewWorkMessage:
		CommitCompletedWork(reinterpret_cast<const WorkerState*>(wParam), static_cast<std::uint64_t>(lParam));
		return 0;

	case kContinueLayoutBuildMessage:
		m_layoutContinuationPosted = false;
		ContinueLayoutBuild();
		return 0;

	case WM_TIMER:
		if (m_presentationTimer.Matches(wParam)) {
			m_presentationTimer.Stop();
			RetryBackpressuredFrame(m_layoutGeneration);
			return 0;
		}
		break;

	case WM_NCDESTROY: {
		const auto hwnd = m_hWnd;
		::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
		DetachWindow();
		return ::DefWindowProcW(hwnd, message, wParam, lParam);
	}

	case WM_ERASEBKGND:
		return 1;

	case WM_SHOWWINDOW:
		(void)SetNativeSurfaceVisible(wParam != FALSE);
		return 0;

	case WM_SIZE:
		SyncNativeSurfaceSize(
			LOWORD(lParam) != 0 && HIWORD(lParam) != 0
				? static_cast<std::uint32_t>(LOWORD(lParam)) : 0,
			LOWORD(lParam) != 0 && HIWORD(lParam) != 0
				? static_cast<std::uint32_t>(HIWORD(lParam)) : 0);
		if (m_suppressSizeLayout || m_transientLayout) {
			UpdateOverlayScrollbar();
		} else if (static_cast<int>(LOWORD(lParam)) != m_layoutWidth) {
			if (m_frameSurface.IsOpen()) (void)m_frameSurface.NotifyLayout();
			RebuildLayout();
		} else {
			// Wrapping is width-dependent only. A height-only resize updates the
			// viewport and clamps the pixel scroll model without touching m_lines.
			if (m_frameSurface.IsOpen()) (void)m_frameSurface.NotifyLayout();
			UpdateScrollBar();
			::InvalidateRect(m_hWnd, nullptr, FALSE);
		}
		return 0;

	case WM_DPICHANGED:
		m_dpi = HIWORD(wParam) == 0 ? kDefaultDpi : HIWORD(wParam);
		if (m_frameSurface.IsOpen()) (void)m_frameSurface.NotifyLayout();
		m_fontResourcesDirty = true;
		m_layoutDirty = true;
		if (!m_transientLayout) {
			RebuildFonts();
			RebuildPaintResources();
			m_fontResourcesDirty = false;
			m_layoutDirty = false;
			RebuildLayout();
		}
		return 0;

	case WM_PAINT: {
		PAINTSTRUCT paint{};
		const auto dc = ::BeginPaint(m_hWnd, &paint);
		Paint(dc, paint.rcPaint);
		::EndPaint(m_hWnd, &paint);
		// This child can repaint after the enclosing layout handler has returned.
		// Its own completed GDI batch is therefore the authoritative publication
		// boundary for an asynchronously prepared layout generation.
		(void)::GdiFlush();
		(void)m_frameSurface.CommitGdiFrame();
		// An asynchronous child paint can be the last paint in a frame. Do
		// not leave its new pixels waiting for a parent resize or hide/show.
		(void)m_nativeSurface.PublishPending();
		return 0;
	}

	case WM_VSCROLL: {
		int position = m_scrollY;
		switch (LOWORD(wParam)) {
		case SB_LINEUP: position -= ScaleDip(36); break;
		case SB_LINEDOWN: position += ScaleDip(36); break;
		case SB_PAGEUP: position -= ScaleDip(180); break;
		case SB_PAGEDOWN: position += ScaleDip(180); break;
		case SB_TOP: position = 0; break;
		case SB_BOTTOM: position = m_maxScroll; break;
		case SB_THUMBPOSITION:
		case SB_THUMBTRACK:
			// No native thumb exists. HIWORD(wParam) is only 16 bits and cannot
			// represent the preview's pixel range, so explicit-model thumb input
			// is accepted solely through COverlayScrollbar's callback.
			return 0;
		default:
			break;
		}
		ScrollTo(position, true);
		return 0;
	}

	case WM_MOUSEWHEEL:
		ScrollBy(-::MulDiv(GET_WHEEL_DELTA_WPARAM(wParam), ScaleDip(54), WHEEL_DELTA));
		return 0;

	case WM_LBUTTONDOWN:
		::SetFocus(m_hWnd);
		return 0;

	case WM_GETDLGCODE:
		return DLGC_WANTARROWS | DLGC_WANTCHARS;

	case WM_KEYDOWN:
		switch (wParam) {
		case VK_UP: ScrollBy(-ScaleDip(36)); return 0;
		case VK_DOWN: ScrollBy(ScaleDip(36)); return 0;
		case VK_HOME: ScrollTo(0, true); return 0;
		case VK_END: ScrollTo(m_maxScroll, true); return 0;
		case VK_PRIOR: ScrollBy(-ScaleDip(180)); return 0;
		case VK_NEXT: ScrollBy(ScaleDip(180)); return 0;
		case VK_SPACE: ScrollBy((::GetKeyState(VK_SHIFT) & 0x8000) != 0 ? -ScaleDip(180) : ScaleDip(180)); return 0;
		default: break;
		}
		break;

	default:
		break;
	}
	return ::DefWindowProcW(m_hWnd, message, wParam, lParam);
}

void CMarkdownPreviewWnd::RebuildFonts()
{
	DeleteFonts();
	// The preview's own size comes from markdown.preview.fontSize, not from the
	// editor's document font. Upstream applies the editor font family to code
	// spans only (--vscode-editor-font-family), so that is all m_editorFont is
	// consulted for here.
	LOGFONT font{};
	font.lfHeight = -ScaleDip(kPreviewFontSizePx);
	font.lfWeight = FW_NORMAL;
	font.lfCharSet = DEFAULT_CHARSET;
	// VS Code renders through DirectWrite with subpixel antialiasing. CLEARTYPE
	// is GDI's equivalent, and must be set on every face the preview creates:
	// a face left at DEFAULT_QUALITY falls back to greyscale antialiasing and
	// reads as a visibly different weight beside the editor.
	font.lfQuality = CLEARTYPE_QUALITY;

	LOGFONT mathFont = font;
	(void)wcscpy_s(mathFont.lfFaceName, LF_FACESIZE, L"Cambria Math");
	for (std::size_t index = 0; index < m_mathFonts.size(); ++index) {
		mathFont.lfHeight = -ScaleDip(math::kFontSizes[index]);
		m_mathFonts[index] = ::CreateFontIndirectW(&mathFont);
	}
	LOGFONT proseFont = font;
	(void)wcscpy_s(proseFont.lfFaceName, LF_FACESIZE, kPreviewProseFace);
	LOGFONT codeFont = font;
	codeFont.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
	if (m_hasEditorFont && m_editorFont.lfFaceName[0] != L'\0') {
		(void)wcscpy_s(codeFont.lfFaceName, LF_FACESIZE, m_editorFont.lfFaceName);
	} else {
		(void)wcscpy_s(codeFont.lfFaceName, LF_FACESIZE, kPreviewCodeFallbackFace);
	}

	const auto* const headingPercentages = kPreviewHeadingPermille;
	for (std::size_t style = 0; style < m_bodyFonts.size(); ++style) {
		const auto styleValue = static_cast<unsigned int>(style);
		const bool strong = (styleValue & kStyleStrong) != 0;
		const bool emphasis = (styleValue & kStyleEmphasis) != 0;
		const bool link = (styleValue & kStyleLink) != 0;
		const bool strikethrough = (styleValue & kStyleStrikethrough) != 0;
		m_bodyFonts[style] = CreatePreviewFont(proseFont, 1000, strong, emphasis, link, strikethrough);
		m_codeFonts[style] = CreatePreviewFont(codeFont, 1000, strong, emphasis, link, strikethrough);
		if (m_codeFonts[style] == nullptr) {
			LOGFONT fallback = codeFont;
			(void)wcscpy_s(fallback.lfFaceName, LF_FACESIZE, kPreviewCodeFallbackFace);
			m_codeFonts[style] = CreatePreviewFont(fallback, 1000, strong, emphasis, link, strikethrough);
		}
		for (std::size_t heading = 0; heading < m_headingFonts.size(); ++heading) {
			m_headingFonts[heading][style] = CreatePreviewFont(proseFont, headingPercentages[heading],
				true, emphasis, link, strikethrough);
		}
	}
}

void CMarkdownPreviewWnd::RevealSourceLine(std::size_t sourceLine)
{
	m_revealSourceLine = sourceLine;
	if (const auto top = PreviewTopForSourceLine(m_lines, sourceLine)) ScrollTo(*top, false);
}

void CMarkdownPreviewWnd::SetSourceLineCallback(std::function<void(std::size_t)> callback)
{
	m_sourceLineCallback = std::move(callback);
	m_lastNotifiedSourceLine.reset();
}

void CMarkdownPreviewWnd::DeleteFonts() noexcept
{
	const auto clearFonts = [](auto& fonts) {
		for (auto& font : fonts) {
			if (font) ::DeleteObject(std::exchange(font, nullptr));
		}
	};
	for (auto& variants : m_headingFonts) clearFonts(variants);
	clearFonts(m_mathFonts);
	clearFonts(m_bodyFonts);
	clearFonts(m_codeFonts);
}

void CMarkdownPreviewWnd::RebuildPaintResources()
{
	m_paint.Rebuild(m_colors, std::max(1, ScaleDip(1)), std::max(2, ScaleDip(2)));
}

void CMarkdownPreviewWnd::PaintResources::Rebuild(const Colors& colors, int ruleWidth, int thickWidth) noexcept
{
	// Return the old palette's quota before allocating any replacements.
	*this = PaintResources{};
	m_background = Brush{ ::CreateSolidBrush(colors.background) };
	m_raised = Brush{ ::CreateSolidBrush(colors.codeBackground) };
	m_border = Brush{ ::CreateSolidBrush(colors.border) };
	m_arrow = Brush{ ::CreateSolidBrush(colors.secondaryText) };
	m_rule = Pen{ ::CreatePen(PS_SOLID, ruleWidth, colors.border) };
	m_solid = Pen{ ::CreatePen(PS_SOLID, ruleWidth, colors.secondaryText) };
	m_dotted = Pen{ ::CreatePen(PS_DOT, 1, colors.secondaryText) };
	m_thick = Pen{ ::CreatePen(PS_SOLID, thickWidth, colors.secondaryText) };
}

HBRUSH CMarkdownPreviewWnd::PaintResources::Background() const noexcept
{
	return m_background ? m_background.get() : static_cast<HBRUSH>(::GetStockObject(WHITE_BRUSH));
}

HBRUSH CMarkdownPreviewWnd::PaintResources::Raised() const noexcept
{
	return m_raised ? m_raised.get() : static_cast<HBRUSH>(::GetStockObject(LTGRAY_BRUSH));
}

HBRUSH CMarkdownPreviewWnd::PaintResources::Border() const noexcept
{
	return m_border ? m_border.get() : static_cast<HBRUSH>(::GetStockObject(GRAY_BRUSH));
}

HBRUSH CMarkdownPreviewWnd::PaintResources::Arrow() const noexcept
{
	return m_arrow ? m_arrow.get() : static_cast<HBRUSH>(::GetStockObject(GRAY_BRUSH));
}

HPEN CMarkdownPreviewWnd::PaintResources::Rule() const noexcept
{
	return m_rule ? m_rule.get() : static_cast<HPEN>(::GetStockObject(BLACK_PEN));
}

HPEN CMarkdownPreviewWnd::PaintResources::Edge(mermaid::EdgeStyle style) const noexcept
{
	HPEN selected = nullptr;
	switch (style) {
	case mermaid::EdgeStyle::Solid: selected = m_solid.get(); break;
	case mermaid::EdgeStyle::Dotted: selected = m_dotted.get(); break;
	case mermaid::EdgeStyle::Thick: selected = m_thick.get(); break;
	default: return Rule();
	}
	return selected ? selected : static_cast<HPEN>(::GetStockObject(BLACK_PEN));
}

void CMarkdownPreviewWnd::DeleteImages() noexcept
{
	DeleteCachedImages(m_images);
	m_decodedImagePixels = 0;
}

void CMarkdownPreviewWnd::DeleteCachedImages(std::vector<CachedImage>& images) noexcept
{
	images.clear();
}

std::size_t CMarkdownPreviewWnd::GetOrLoadImage(const ResourceReference& resource)
{
	const bool local = resource.Disposition() == ResourceDisposition::ResolvedLocal;
	const bool remote = resource.Disposition() == ResourceDisposition::ResolvedHttps;
	if (!local && !remote && resource.Disposition() != ResourceDisposition::ResolvedWorkspace)
		return kInvalidImage;
	for (std::size_t index = 0; index < m_images.size(); ++index) {
		const auto& image = m_images[index];
		if (image.Matches(resource)) {
			return image.Handle() == nullptr ? kInvalidImage : index;
		}
	}
	// QueueDocument generations decode every admitted local image on their
	// worker. A missing entry is blocked/failed/over-budget and must not fall
	// back to synchronous WIC work on the UI layout slice.
	if (m_layoutImagesPrepared || !local) return kInvalidImage;
	if (m_images.size() >= kMaximumCachedImages || m_decodedImagePixels >= kMaximumDecodedImagePixels) {
		return kInvalidImage;
	}
	auto decoded = LoadVerifiedRaster(resource, kMaximumDecodedImagePixels - m_decodedImagePixels);
	const auto& cached = m_images.emplace_back(resource,
		decoded.TransferToCache(), decoded.Width(), decoded.Height());
	if (!cached.Handle()) return kInvalidImage;
	m_decodedImagePixels += cached.Pixels();
	return m_images.size() - 1;
}

void CMarkdownPreviewWnd::RebuildLayout()
{
	if (m_hWnd == nullptr) {
		return;
	}
	CancelLayoutBuild();
	const auto scrollAnchor = m_revealSourceLine
		? std::optional<PreviewScrollAnchor>{}
		: CapturePreviewScrollAnchor(m_lines, m_scrollY);
	RECT client{};
	::GetClientRect(m_hWnd, &client);
	// markdown.css: body { padding: 0 26px; padding-top: 1em; }
	// Direct Document callers can reuse the current cache. A worker generation
	// always begins with its own decoded images and matching pixel budget.
	m_layoutBuild.emplace(++m_layoutGeneration, std::max(0L, client.right - client.left),
		ScaleDip(kPreviewFontSizePx), scrollAnchor, m_layoutImagesPrepared ? m_preparedImages : m_images,
		m_layoutImagesPrepared ? m_preparedImagePixels : m_decodedImagePixels);
	// Keep WM_SIZE and document commit bounded. The published vectors remain the
	// last-known-good generation until the coalesced continuation completes.
	ScheduleLayoutBuildContinuation();
}

void CMarkdownPreviewWnd::SwapLayoutBuffers(LayoutBuildState& build) noexcept
{
	m_lines.swap(build.lines);
	m_selectionText.swap(build.selectionText);
	m_images.swap(build.images);
	m_diagrams.swap(build.diagrams);
	std::swap(m_decodedImagePixels, build.decodedImagePixels);
}

void CMarkdownPreviewWnd::ContinueLayoutBuild()
{
	if (m_hWnd == nullptr || !m_layoutBuild) return;
	auto& build = *m_layoutBuild;
	const auto generation = build.generation;
	const auto sliceStarted = std::chrono::steady_clock::now();
	const int clientWidth = build.clientWidth;
	auto& top = build.top;
	const int leftPadding = ScaleDip(26);
	const int rightPadding = ScaleDip(26);

	const auto dc = ::GetDC(m_hWnd);
	if (dc != nullptr) {
		cxx::ResourceHolder<&::ReleaseDC> releaseDc(m_hWnd);
		releaseDc = dc;
		// Existing paint data remains the last-known-good generation. Helpers use
		// the member vectors, so expose staging only while this UI slice executes.
		SwapLayoutBuffers(build);
		const bool measured = platform::foundation::CallbackBoundary::Try([&] {
		const auto lineGap = ScaleDip(kPreviewBlockGapPx);
		const auto sliceDeadline = sliceStarted + kMaximumLayoutSliceDuration;
		std::size_t processedBlocks = 0;
		std::size_t remainingLineBudget = kMaximumWrappedLinesPerSlice;
		const auto appendLiteralBlock = [&](const Block& literalBlock,
			const CodeHighlightResult* codeHighlight) {
			for (;;) {
				if (!build.wrappedText) {
					if (build.blockTextOffset > literalBlock.Text().size()) return true;
					const auto start = build.blockTextOffset;
					const auto end = literalBlock.Text().find(L'\n', start);
					const auto length = end == std::wstring::npos
						? literalBlock.Text().size() - start : end - start;
					const auto sourceLine = literalBlock.SourceLine() + build.blockSourceLineOffset;
					build.blockTextOffset = end == std::wstring::npos
						? literalBlock.Text().size() + 1 : end + 1;
					if (end != std::wstring::npos) ++build.blockSourceLineOffset;
					BeginWrappedTextView(build,
						std::wstring_view(literalBlock.Text()).substr(start, length), sourceLine,
						FontKind::Code, LineKind::Code, leftPadding,
						std::max(1, clientWidth - leftPadding - rightPadding), start);
				}
				if (!ContinueWrappedText(dc, build, codeHighlight, sliceDeadline,
					&remainingLineBudget)) return false;
				m_selectionText += L'\n';
				if (build.blockTextOffset > literalBlock.Text().size()) return true;
				if (remainingLineBudget == 0 || std::chrono::steady_clock::now() >= sliceDeadline) {
					return false;
				}
			}
		};
		while (build.nextBlock < m_document.Blocks().size()
			&& processedBlocks < kMaximumLayoutBlocksPerSlice
			&& remainingLineBudget > 0) {
			const auto blockIndex = build.nextBlock;
			const auto& block = m_document.Blocks()[blockIndex];
			const auto* inlineRuns = blockIndex < m_inlineStyleRuns.size()
				? &m_inlineStyleRuns[blockIndex] : nullptr;
			bool blockComplete = true;
			switch (block.Kind()) {
			case BlockKind::Heading: {
				const auto level = std::clamp(block.Level(), 1, 6);
				const auto font = static_cast<FontKind>(static_cast<int>(FontKind::Heading1) + level - 1);
				if (build.blockStage == 0) {
					// CSS margins collapse, so the heading's 24px top margin replaces the
					// previous block's gap rather than adding to it. h1 has margin-top 0.
					if (blockIndex != 0 && level != 1) {
						top += std::max(0, ScaleDip(kPreviewHeadingMarginTopPx) - lineGap);
					}
					BeginWrappedText(build, block, font, LineKind::Text, leftPadding,
						std::max(1, clientWidth - leftPadding - rightPadding),
						-1, 0, 0, false, inlineRuns);
					build.blockStage = 1;
				}
				blockComplete = ContinueWrappedText(dc, build, nullptr, sliceDeadline,
					&remainingLineBudget);
				if (blockComplete) top += ScaleDip(kPreviewHeadingMarginBottomPx);
				break;
			}
			case BlockKind::Paragraph:
				if (build.blockStage == 0) {
					BeginWrappedText(build, block, FontKind::Body, LineKind::Text, leftPadding,
						std::max(1, clientWidth - leftPadding - rightPadding),
						-1, 0, 0, false, inlineRuns);
					build.blockStage = 1;
				}
				blockComplete = ContinueWrappedText(dc, build, nullptr, sliceDeadline,
					&remainingLineBudget);
				if (blockComplete) top += lineGap;
				break;

			case BlockKind::BulletListItem:
			case BlockKind::OrderedListItem: {
				auto displayMarker = block.Marker();
				switch (block.TaskState()) {
				case TaskListState::NotTask:
					break;
				case TaskListState::Unchecked:
					displayMarker.append(L"\x2610 ");
					break;
				case TaskListState::Checked:
					displayMarker.append(L"\x2611 ");
					break;
				}
				const auto indent = leftPadding + ScaleDip(18) * std::max(0, block.Level());
				const auto oldFont = static_cast<HFONT>(::SelectObject(dc, GetFont(FontKind::Body)));
				SIZE markerExtent{};
				(void)::GetTextExtentPoint32W(dc, displayMarker.data(),
					static_cast<int>(displayMarker.size()), &markerExtent);
				::SelectObject(dc, oldFont);
				const auto fullWidth = std::max(1, clientWidth - indent - rightPadding);
				const auto continuationLeft = indent + markerExtent.cx;
				if (build.blockStage == 0) {
					BeginWrappedText(build, block, FontKind::Body, LineKind::Text, indent,
						fullWidth, continuationLeft,
						std::max(1, fullWidth - static_cast<int>(markerExtent.cx)), 0, false, nullptr, displayMarker);
					build.blockStage = 1;
				}
				blockComplete = ContinueWrappedText(dc, build, nullptr, sliceDeadline,
					&remainingLineBudget);
				break;
			}

			case BlockKind::BlockQuote:
				if (build.blockStage == 0) {
					BeginWrappedText(build, block, FontKind::Body, LineKind::Quote,
						leftPadding + ScaleDip(12),
						std::max(1, clientWidth - leftPadding - rightPadding - ScaleDip(12)),
						-1, 0, 0, false, inlineRuns);
					build.blockStage = 1;
				}
				blockComplete = ContinueWrappedText(dc, build, nullptr, sliceDeadline,
					&remainingLineBudget);
				if (blockComplete) top += lineGap;
				break;

			case BlockKind::CodeBlock: {
				const auto* codeHighlight = blockIndex < m_codeHighlights.size()
					&& m_codeHighlights[blockIndex].has_value()
					? &*m_codeHighlights[blockIndex] : nullptr;
				blockComplete = appendLiteralBlock(block, codeHighlight);
				if (blockComplete) top += lineGap;
				break;
			}

			case BlockKind::Image: {
				std::vector<std::size_t> imageIndices;
				imageIndices.reserve(block.Images().size());
				// Cache admission follows source order, including at the pixel budget.
				std::ranges::for_each(block.Images(), [this, &imageIndices](const auto& imageNode) {
					imageIndices.push_back(GetOrLoadImage(imageNode.Source()));
				});
				const auto unavailable = std::ranges::find(imageIndices, kInvalidImage);
				if (!imageIndices.empty() && unavailable == imageIndices.end()) {
					const int availableWidth = std::max(1, clientWidth - leftPadding - rightPadding);
					const int imageGap = ScaleDip(4);
					int rowLeft = leftPadding;
					int rowTop = top;
					int rowHeight = 0;
					for (const auto imageIndex : imageIndices) {
						const auto& image = m_images[imageIndex];
						int displayWidth = std::min(image.Width(), availableWidth);
						int displayHeight = std::max(1, ::MulDiv(image.Height(), displayWidth, image.Width()));
						const int maximumHeight = std::max(1, ScaleDip(520));
						if (displayHeight > maximumHeight) {
							displayWidth = std::max(1, ::MulDiv(displayWidth, maximumHeight, displayHeight));
							displayHeight = maximumHeight;
						}
						if (rowLeft != leftPadding
							&& rowLeft + displayWidth > leftPadding + availableWidth) {
							rowTop += rowHeight + imageGap;
							rowLeft = leftPadding;
							rowHeight = 0;
						}
						RenderLine imageLine(block.SourceLine(), rowTop);
						imageLine.left = rowLeft;
						imageLine.height = displayHeight;
						imageLine.kind = LineKind::Image;
						imageLine.imageIndex = imageIndex;
						imageLine.width = displayWidth;
						m_lines.push_back(std::move(imageLine));
						rowLeft += displayWidth + imageGap;
						rowHeight = std::max(rowHeight, displayHeight);
					}
					top = rowTop + rowHeight + lineGap;
				} else {
					const auto unavailableIndex = unavailable == imageIndices.end()
						? 0U : static_cast<std::size_t>(unavailable - imageIndices.begin());
					const auto* imageNode = unavailableIndex < block.Images().size()
						? &block.Images()[unavailableIndex] : nullptr;
					const auto disposition = imageNode != nullptr
						? imageNode->Source().Disposition() : ResourceDisposition::Invalid;
					std::wstring fallbackText = disposition == ResourceDisposition::ExternalBlocked
						|| disposition == ResourceDisposition::UnsafeSchemeBlocked
						|| disposition == ResourceDisposition::OutsideAllowedRoots
						? L"Blocked image" : L"Image unavailable";
					if (imageNode != nullptr && !imageNode->AltText().empty()) {
						fallbackText.append(L": ");
						fallbackText.append(imageNode->AltText());
					}
					if (build.blockStage == 0) {
						const auto fallback = Block::Paragraph(std::move(fallbackText), block.SourceLine());
						BeginWrappedText(build, fallback, FontKind::Body, LineKind::Notice,
							leftPadding, std::max(1, clientWidth - leftPadding - rightPadding),
							-1, 0, 0, true);
						build.blockStage = 1;
					}
					blockComplete = ContinueWrappedText(dc, build, nullptr, sliceDeadline,
						&remainingLineBudget);
					if (blockComplete) top += lineGap;
				}
				break;
			}

			case BlockKind::Table: {
				AppendTable(dc, block, leftPadding,
					std::max(1, clientWidth - leftPadding - rightPadding), &top);
				top += lineGap;
				break;
			}

			case BlockKind::FrontMatter:
				switch (block.FrontMatter()) {
				case FrontMatterMode::Hide:
					break;
				case FrontMatterMode::Table:
					while (build.blockSourceLineOffset < block.FrontMatterFields().size()) {
						if (!build.wrappedText) {
							const auto& field = block.FrontMatterFields()[build.blockSourceLineOffset++];
							std::vector<InlineSpan> labels;
							if (!field.Name().empty()) labels.emplace_back(InlineKind::Strong, 0, field.Name().size());
							const auto renderedField = Block::StyledParagraph(field.Name() + L": " + field.Value(),
								block.SourceLine(), std::move(labels));
							BeginWrappedText(build, renderedField, FontKind::Body, LineKind::Table,
								leftPadding, std::max(1, clientWidth - leftPadding - rightPadding),
								-1, 0, 0, true);
						}
						if (!ContinueWrappedText(dc, build, nullptr, sliceDeadline,
							&remainingLineBudget)) {
							blockComplete = false;
							break;
						}
						if (remainingLineBudget == 0
							|| std::chrono::steady_clock::now() >= sliceDeadline) {
							blockComplete = build.blockSourceLineOffset == block.FrontMatterFields().size();
							break;
						}
					}
					if (blockComplete) top += lineGap;
					break;
				case FrontMatterMode::CodeBlock: {
					blockComplete = appendLiteralBlock(block, nullptr);
					if (blockComplete) top += lineGap;
					break;
				}
				}
				break;

			case BlockKind::Math:
			case BlockKind::MermaidDiagram: {
				if (build.blockStage == 0) {
					const int width = std::max(1, clientWidth - leftPadding - rightPadding);
					const bool rendered = block.Kind() == BlockKind::Math
						? AppendDisplayEquation(dc, block, leftPadding, width, build)
						: AppendMermaidDiagram(dc, block, leftPadding, width, &top);
					if (rendered) {
						build.blockStage = 3;
					} else {
						std::wstring noticeText;
						const auto feature = block.Kind() == BlockKind::Math ? L"Math" : L"Mermaid";
						switch (block.FallbackKind()) {
						case NativeFallbackKind::None:
						case NativeFallbackKind::LiteralSource:
							noticeText = block.Kind() == BlockKind::Math
								? std::wstring(CSelectLang::LoadStringW(STR_WORKBENCH_MARKDOWN_MATH_SOURCE))
								: L"Mermaid rendering is unavailable. Showing source.";
							break;
						case NativeFallbackKind::UnsupportedSyntax:
							noticeText = feature + std::wstring(L" syntax is unsupported; showing literal source.");
							break;
						case NativeFallbackKind::LimitExceeded:
							noticeText = feature + std::wstring(L" exceeded native limits; showing bounded literal source.");
							break;
						}
						const auto notice = Block::Paragraph(std::move(noticeText), block.SourceLine());
						BeginWrappedText(build, notice, FontKind::Body, LineKind::Notice,
							leftPadding, std::max(1, clientWidth - leftPadding - rightPadding),
							-1, 0, 0, true);
						build.blockStage = 1;
					}
				}
				if (build.blockStage == 1) {
					if (!ContinueWrappedText(dc, build, nullptr, sliceDeadline,
						&remainingLineBudget)) {
						blockComplete = false;
						break;
					}
					build.blockStage = 2;
				}
				if (build.blockStage == 2) blockComplete = appendLiteralBlock(block, nullptr);
				if (blockComplete) top += lineGap;
				break;
			}

			case BlockKind::HorizontalRule:
				{
					auto& rule = m_lines.emplace_back(block.SourceLine(), top);
					rule.left = leftPadding;
					rule.height = std::max(ScaleDip(12), 1);
					rule.kind = LineKind::Rule;
					top += rule.height + lineGap;
				}
				break;
			}
			if (!blockComplete) break;
			if (!m_selectionText.empty()) m_selectionText += L'\n';
			build.FinishBlock();
			++processedBlocks;
			if (std::chrono::steady_clock::now() - sliceStarted >= kMaximumLayoutSliceDuration) {
				break;
			}
		}
		const bool blocksComplete = build.nextBlock == m_document.Blocks().size();
		if (blocksComplete && m_sourceTruncated) {
			const auto notice = Block::Paragraph(L"Preview truncated: showing the first 2 MiB or 200,000 lines.",
				m_document.Blocks().empty() ? 0 : m_document.Blocks().back().SourceLine());
			AppendWrappedText(dc, notice, FontKind::Body, LineKind::Notice, leftPadding,
				std::max(1, clientWidth - leftPadding - rightPadding), &top);
			top += lineGap;
		}
		});
		SwapLayoutBuffers(build);
		if (!measured) {
			m_layoutDirty = true;
			CancelLayoutBuild();
			return;
		}
	} else {
		m_layoutDirty = true;
		CancelLayoutBuild();
		return;
	}
	if (!m_layoutBuild || m_layoutBuild->generation != generation) return;
	if (m_layoutBuild->nextBlock != m_document.Blocks().size()) {
		ScheduleLayoutBuildContinuation();
		return;
	}
	CommitLayoutBuild();
}

void CMarkdownPreviewWnd::CommitLayoutBuild()
{
	if (!m_layoutBuild) return;
	auto completed = std::move(*m_layoutBuild);
	m_layoutBuild.reset();
	DeleteImages();
	m_lines = std::move(completed.lines);
	m_selectionText = std::move(completed.selectionText);
	m_selectionAvailable = m_selectionContentCurrent;
	m_selectionAnchor = std::min(m_selectionAnchor, m_selectionText.size());
	m_selectionCaret = std::min(m_selectionCaret, m_selectionText.size());
	m_images = std::move(completed.images);
	m_diagrams = std::move(completed.diagrams);
	m_decodedImagePixels = completed.decodedImagePixels;
	m_layoutWidth = completed.clientWidth;
	m_contentHeight = completed.top + ScaleDip(12);
	if (m_frameSurface.IsOpen()) (void)m_frameSurface.NotifyContent();
	UpdateScrollBar();
	if (m_revealSourceLine) {
		RevealSourceLine(*m_revealSourceLine);
	} else if (completed.scrollAnchor) {
		if (const auto restored = RestorePreviewScrollAnchor(m_lines, *completed.scrollAnchor)) {
			ScrollTo(*restored, false);
		}
	}
	::InvalidateRect(m_hWnd, nullptr, FALSE);
	// A successful submission can still lose its last frame to a busy
	// non-blocking swap chain. Coalesce layout changes into one check after
	// the burst, never a polling timer and never a retry from WM_PAINT.
	m_presentationTimer.Stop();
	if (m_backpressured && m_nativeSurface.IsRegistered() && ::IsWindowVisible(m_hWnd)) {
		(void)m_presentationTimer.Arm(m_hWnd, static_cast<UINT_PTR>(completed.generation), 100);
	}
}

void CMarkdownPreviewWnd::CancelLayoutBuild() noexcept
{
	if (!m_layoutBuild) return;
	DeleteCachedImages(m_layoutBuild->images);
	m_layoutBuild.reset();
}

void CMarkdownPreviewWnd::ScheduleLayoutBuildContinuation() noexcept
{
	if (m_layoutContinuationPosted || m_hWnd == nullptr || !m_layoutBuild) return;
	if (::PostMessageW(m_hWnd, kContinueLayoutBuildMessage, 0, 0)) {
		m_layoutContinuationPosted = true;
		return;
	}
	// Keep the published generation intact. A later layout notification may
	// retry; failure to queue must never expose a partial staging generation.
	m_layoutDirty = true;
	CancelLayoutBuild();
}

void CMarkdownPreviewWnd::UpdateScrollBar()
{
	if (m_hWnd == nullptr) {
		return;
	}
	RECT client{};
	::GetClientRect(m_hWnd, &client);
	const int page = std::max(0, static_cast<int>(client.bottom - client.top));
	m_maxScroll = std::max(0, m_contentHeight - page);
	m_scrollY = std::clamp(m_scrollY, 0, m_maxScroll);
	m_overlayScrollbar.SetScrollModel({ m_contentHeight, page, m_scrollY });
	UpdateOverlayScrollbar();
}

void CMarkdownPreviewWnd::UpdateOverlayScrollbar()
{
	m_overlayScrollbar.SetDpi(m_dpi);
	m_overlayScrollbar.SetColors(m_overlayColors);
	m_overlayScrollbar.Update();
}

void CMarkdownPreviewWnd::ScrollTo(int position, bool notifySource)
{
	if (notifySource) m_revealSourceLine.reset();
	const auto bounded = std::clamp(position, 0, m_maxScroll);
	if (bounded == m_scrollY) {
		return;
	}
	m_scrollY = bounded;
	RECT client{};
	::GetClientRect(m_hWnd, &client);
	m_overlayScrollbar.SetScrollModel({ m_contentHeight,
		std::max(0, static_cast<int>(client.bottom - client.top)), m_scrollY });
	UpdateOverlayScrollbar();
	::InvalidateRect(m_hWnd, nullptr, FALSE);
	if (notifySource) NotifySourceLineForScroll();
}

void CMarkdownPreviewWnd::ScrollBy(int delta, bool notifySource)
{
	ScrollTo(m_scrollY + delta, notifySource);
}

void CMarkdownPreviewWnd::NotifySourceLineForScroll()
{
	if (!m_sourceLineCallback || m_lines.empty()) return;
	const auto sourceLine = SourceLineForPreviewScroll(m_lines, m_scrollY);
	if (!sourceLine || m_lastNotifiedSourceLine == sourceLine) return;
	m_lastNotifiedSourceLine = sourceLine;
	// The scrollbar can enter here without passing through our window procedure.
	const auto lifetime = m_worker ? m_worker->State() : nullptr;
	if (!platform::foundation::CallbackBoundary::Try([&] {
		const auto callback = m_sourceLineCallback;
		callback(*sourceLine);
	}) && lifetime && lifetime->IsAttached()) Close();
}

void CMarkdownPreviewWnd::Paint(HDC dc, const RECT& paintRect)
{
	RECT client{};
	::GetClientRect(m_hWnd, &client);
	const int width = std::max(0L, client.right - client.left);
	const int height = std::max(0L, client.bottom - client.top);
	if (width == 0 || height == 0) {
		SyncNativeSurfaceSize(0, 0);
		return;
	}
	SyncNativeSurfaceSize(static_cast<std::uint32_t>(width),
		static_cast<std::uint32_t>(height));

	// Keep all line drawing offscreen.  The cached brushes/pens below avoid an
	// allocation for every wrapped line while the memory surface prevents the
	// scroll bar and glyph runs from visibly tearing during rapid updates.
	const bool buffered = m_backBuffer.Ensure(dc, width, height);
	const HDC targetDc = buffered ? m_backBuffer.Dc() : dc;
	::FillRect(targetDc, &client, m_paint.Background());

	const auto first = std::lower_bound(m_lines.begin(), m_lines.end(), m_scrollY,
		[](const RenderLine& line, int scrollY) { return line.Top() + line.height <= scrollY; });
	for (auto iterator = first; iterator != m_lines.end(); ++iterator) {
		const auto top = iterator->Top() - m_scrollY;
		if (top >= client.bottom) {
			break;
		}
		if (top + iterator->height <= paintRect.top) {
			continue;
		}
		DrawLine(targetDc, *iterator, top);
	}
	if (buffered) {
		(void)m_backBuffer.Present(dc, paintRect);
	}
	// Capture only after the retained buffer has been painted. Publication
	// follows the GDI flush in WM_PAINT. This method only copies
	// the requested dirty rectangle into the bounded immutable mailbox.
	const auto sourceDc = buffered ? m_backBuffer.Dc() : dc;
	(void)m_nativeSurface.CapturePending(sourceDc, paintRect);
}

void CMarkdownPreviewWnd::SetNativeSurfaceSink(NativeSurfaceSink sink) noexcept
{
	m_nativeSurface.SetSink(std::move(sink));
	if (m_nativeSurfaceTarget && m_nativeSurface.HasTarget()
		&& !m_nativeSurface.IsRegistered()) {
		(void)m_nativeSurface.Register(*m_nativeSurfaceTarget);
	}
}

bool CMarkdownPreviewWnd::SetNativeSurfaceTarget(
	const NativeSurfaceTarget& target) noexcept
{
	if (target.surfaceId != m_frameSurface.StableSurfaceId()) return false;
	const auto proposed = target;
	const auto result = m_nativeSurface.IsRegistered()
		? m_nativeSurface.Update(proposed) : m_nativeSurface.Register(proposed);
	if (result.status != workbench::rendering::EFrameNativeSurfacePayloadStatus::Invalid
		&& result.status != workbench::rendering::EFrameNativeSurfacePayloadStatus::Stale) {
		m_nativeSurfaceTarget.emplace(proposed);
	}
	return result.Accepted();
}

bool CMarkdownPreviewWnd::SetNativeSurfaceVisible(const bool visible) noexcept
{
	if (!m_nativeSurfaceTarget) return false;
	return SetNativeSurfaceTarget(
		m_nativeSurfaceTarget->WithVisibility(visible, m_nativeSurfaceTarget->minimized));
}

void CMarkdownPreviewWnd::ClearNativeSurfaceTarget() noexcept
{
	(void)m_nativeSurface.Close();
	m_nativeSurfaceTarget.reset();
}

CMarkdownPreviewWnd::NativeSurfaceResult
CMarkdownPreviewWnd::PublishNativeSurface() noexcept
{
	return m_nativeSurface.PublishPending();
}

void CMarkdownPreviewWnd::SyncNativeSurfaceSize(
	const std::uint32_t width, const std::uint32_t height) noexcept
{
	if (!m_nativeSurfaceTarget) return;
	if (const auto target = m_nativeSurfaceTarget->Resized(width, height)) {
		(void)SetNativeSurfaceTarget(*target);
	}
}

workbench::rendering::FrameSurfaceAdapterResult CMarkdownPreviewWnd::SetFrameHost(
	std::string_view hostId) noexcept
{
	return m_frameSurface.SetHost(hostId);
}

workbench::rendering::FrameSurfaceAdapterResult CMarkdownPreviewWnd::NotifyFrameDeviceEpoch(
	std::uint64_t deviceEpoch) noexcept
{
	return m_frameSurface.NotifyDeviceEpoch(deviceEpoch);
}

std::optional<workbench::rendering::FrameSurfaceAdapterSnapshot>
CMarkdownPreviewWnd::CommitGdiFrame() noexcept
{
	return m_frameSurface.CommitGdiFrame();
}

bool CMarkdownPreviewWnd::AppendMermaidDiagram(HDC dc, const Block& block, int left,
	int availableWidth, int* top)
{
	const auto font = GetFont(FontKind::Body, 0, false);
	const auto oldFont = ::SelectObject(dc, font);
	TEXTMETRICW metrics{};
	::GetTextMetricsW(dc, &metrics);
	const mermaid::LayoutMetrics layout{
		.nodePaddingX = ScaleDip(12),
		.nodePaddingY = ScaleDip(7),
		.rankSeparation = ScaleDip(40),
		.nodeSeparation = ScaleDip(24),
		.minimumNodeWidth = ScaleDip(44),
		.lineHeight = std::max<int>(metrics.tmHeight, ScaleDip(16)),
		.edgeLabelPadding = ScaleDip(4),
	};
	mermaid::Diagram diagram;
	const auto outcome = mermaid::BuildFlowchart(block.Text(), layout, mermaid::BuildLimits{},
		[dc](std::wstring_view label) {
			SIZE size{};
			::GetTextExtentPoint32W(dc, label.data(), static_cast<int>(label.size()), &size);
			return static_cast<int>(size.cx);
		}, &diagram);
	::SelectObject(dc, oldFont);
	if (outcome != mermaid::BuildOutcome::Supported) {
		return false;
	}

	// A diagram wider than the pane would be silently cut off, and this preview
	// has no horizontal scrolling, so centre what fits and let the caller keep
	// the literal source when it does not.
	if (diagram.Width() > availableWidth) {
		return false;
	}
	const auto margin = ScaleDip(8);
	m_diagrams.push_back(std::move(diagram));
	RenderLine line(block.SourceLine(), *top + margin);
	line.kind = LineKind::Diagram;
	line.font = FontKind::Body;
	line.left = left + std::max(0, (availableWidth - m_diagrams.back().Width()) / 2);
	line.width = m_diagrams.back().Width();
	line.height = m_diagrams.back().Height();
	line.diagramIndex = m_diagrams.size() - 1;
	m_lines.push_back(std::move(line));
	*top += m_diagrams.back().Height() + margin * 2;
	return true;
}

void CMarkdownPreviewWnd::DrawDiagram(HDC dc, const mermaid::Diagram& diagram, int left, int top) const
{
	const auto borderPen = m_paint.Rule();
	const auto fillBrush = m_paint.Raised();
	// The head has to be the stroke's colour, not the border's, or an arrow
	// reads as a separate outlined shape sitting at the end of the line.
	const auto edgeBrush = m_paint.Arrow();

	// Edges first, so a node's fill covers the stub that ends underneath it.
	for (const auto& edge : diagram.Edges()) {
		if (edge.Points().size() < 2) continue;
		const auto oldPen = static_cast<HPEN>(::SelectObject(dc, m_paint.Edge(edge.Style())));
		::MoveToEx(dc, left + edge.Points().front().x, top + edge.Points().front().y, nullptr);
		for (std::size_t index = 1; index < edge.Points().size(); ++index) {
			::LineTo(dc, left + edge.Points()[index].x, top + edge.Points()[index].y);
		}
		if (edge.Arrow()) {
			const auto& tip = edge.Points().back();
			const auto& previous = edge.Points()[edge.Points().size() - 2];
			const double dx = static_cast<double>(tip.x - previous.x);
			const double dy = static_cast<double>(tip.y - previous.y);
			const auto length = std::max(1.0, std::sqrt(dx * dx + dy * dy));
			const auto ux = dx / length;
			const auto uy = dy / length;
			const auto size = static_cast<double>(std::max(6, ScaleDip(7)));
			const auto baseX = tip.x - ux * size;
			const auto baseY = tip.y - uy * size;
			const auto spread = size * 0.45;
			POINT head[3] = {
				{ left + tip.x, top + tip.y },
				{ left + static_cast<int>(baseX - uy * spread), top + static_cast<int>(baseY + ux * spread) },
				{ left + static_cast<int>(baseX + uy * spread), top + static_cast<int>(baseY - ux * spread) },
			};
			const auto oldBrush = static_cast<HBRUSH>(::SelectObject(dc, edgeBrush));
			(void)::Polygon(dc, head, 3);
			::SelectObject(dc, oldBrush);
		}
		::SelectObject(dc, oldPen);
	}

	const auto font = GetFont(FontKind::Body, 0, false);
	const auto oldFont = ::SelectObject(dc, font);
	::SetBkMode(dc, TRANSPARENT);

	// Edge labels sit on top of their line, on the page background, so the
	// stroke does not read through the text.
	for (const auto& edge : diagram.Edges()) {
		if (edge.Label().empty()) continue;
		const auto center = edge.LabelCenter();
		SIZE size{};
		::GetTextExtentPoint32W(dc, edge.Label().c_str(), static_cast<int>(edge.Label().size()), &size);
		const auto pad = std::max(2, ScaleDip(3));
		RECT labelRect{
			left + center.x - size.cx / 2 - pad,
			top + center.y - size.cy / 2,
			left + center.x - size.cx / 2 + size.cx + pad,
			top + center.y - size.cy / 2 + size.cy,
		};
		::FillRect(dc, &labelRect, m_paint.Background());
		::SetTextColor(dc, m_colors.secondaryText);
		::TextOutW(dc, labelRect.left + pad, labelRect.top,
			edge.Label().c_str(), static_cast<int>(edge.Label().size()));
	}

	for (const auto& node : diagram.Nodes()) {
		const auto x = left + node.X();
		const auto y = top + node.Y();
		const auto right = x + node.Width();
		const auto bottom = y + node.Height();
		const auto oldPen = static_cast<HPEN>(::SelectObject(dc, borderPen));
		const auto oldBrush = static_cast<HBRUSH>(::SelectObject(dc, fillBrush));
		switch (node.Shape()) {
		case mermaid::NodeShape::Rectangle:
			(void)::Rectangle(dc, x, y, right, bottom);
			break;
		case mermaid::NodeShape::Rounded:
			(void)::RoundRect(dc, x, y, right, bottom, ScaleDip(8), ScaleDip(8));
			break;
		case mermaid::NodeShape::Stadium:
			(void)::RoundRect(dc, x, y, right, bottom, node.Height(), node.Height());
			break;
		case mermaid::NodeShape::Circle:
			(void)::Ellipse(dc, x, y, right, bottom);
			break;
		case mermaid::NodeShape::Rhombus: {
			POINT points[4] = { { x + node.Width() / 2, y }, { right, y + node.Height() / 2 },
				{ x + node.Width() / 2, bottom }, { x, y + node.Height() / 2 } };
			(void)::Polygon(dc, points, 4);
			break;
		}
		case mermaid::NodeShape::Hexagon: {
			const auto notch = std::min(node.Width() / 4, node.Height() / 2);
			POINT points[6] = { { x + notch, y }, { right - notch, y }, { right, y + node.Height() / 2 },
				{ right - notch, bottom }, { x + notch, bottom }, { x, y + node.Height() / 2 } };
			(void)::Polygon(dc, points, 6);
			break;
		}
		}
		::SelectObject(dc, oldBrush);
		::SelectObject(dc, oldPen);

		SIZE size{};
		::GetTextExtentPoint32W(dc, node.Label().c_str(), static_cast<int>(node.Label().size()), &size);
		::SetTextColor(dc, m_colors.primaryText);
		::TextOutW(dc, x + (node.Width() - size.cx) / 2, y + (node.Height() - size.cy) / 2,
			node.Label().c_str(), static_cast<int>(node.Label().size()));
	}
	::SelectObject(dc, oldFont);
}

const math::Layout* CMarkdownPreviewWnd::RenderLine::EquationAt(std::size_t start) const noexcept
{
	const auto match = std::ranges::lower_bound(equations, start, {}, &Equation::start);
	return match != equations.end() && match->start == start ? &match->layout : nullptr;
}

std::optional<math::Layout> CMarkdownPreviewWnd::MeasureEquation(HDC dc, std::wstring_view source,
	bool display, LayoutBuildState& build) const
{
	if (source.size() > build.mathBudget) return {};
	build.mathBudget -= source.size();
	return math::Typeset(source, display, [this, dc](std::wstring_view text, int index) {
		const auto font = m_mathFonts[index];
		if (!font) return math::Metrics{};
		const auto previous = ::SelectObject(dc, font);
		// Cambria Math reserves full line metrics for stacked operators.
		// Measure each glyph's ink around its baseline instead, with the
		// nominal em box as a floor for punctuation, spaces and plain text.
		const int em = ScaleDip(math::kFontSizes[index]);
		int ascent = em * 3 / 4, descent = std::max(1, em / 5);
		SIZE size{};
		const bool measured = ::GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &size);
		if (text.size() == 1) {
			MAT2 identity{};
			identity.eM11.value = identity.eM22.value = 1;
			GLYPHMETRICS ink{};
			if (::GetGlyphOutlineW(dc, text.front(), GGO_METRICS, &ink, 0, nullptr, &identity) != GDI_ERROR) {
				ascent = std::max(ascent, static_cast<int>(ink.gmptGlyphOrigin.y));
				descent = std::max(descent, static_cast<int>(ink.gmBlackBoxY) - static_cast<int>(ink.gmptGlyphOrigin.y));
			}
		}
		::SelectObject(dc, previous);
		return measured ? math::Metrics{ size.cx, ascent, descent } : math::Metrics{};
	});
}

bool CMarkdownPreviewWnd::AppendDisplayEquation(HDC dc, const Block& block, int left, int width,
	LayoutBuildState& build)
{
	if (block.FallbackKind() != NativeFallbackKind::LiteralSource) return false;
	auto layout = MeasureEquation(dc, block.Text(), true, build);
	if (!layout || layout->width > width) return false;
	RenderLine line(block.SourceLine(), build.top);
	line.text = block.Text();
	line.textOffset = m_selectionText.size();
	m_selectionText += line.text;
	line.left = left + (width - layout->width) / 2;
	line.height = layout->ascent + layout->descent + ScaleDip(8);
	line.equationBaseline = layout->ascent + ScaleDip(4);
	line.width = layout->width;
	line.styleRuns.push_back({ 0, line.text.size(), InlineStyleMask(InlineStyleFlag::Math) });
	line.equations.push_back({ 0, std::move(*layout) });
	build.top += line.height;
	m_lines.push_back(std::move(line));
	return true;
}

void CMarkdownPreviewWnd::DrawEquation(HDC dc, const math::Layout& equation, int left, int baseline) const
{
	const auto color = m_colors.primaryText;
	::SetTextColor(dc, color);
	const auto align = ::SetTextAlign(dc, TA_LEFT | TA_BASELINE);
	for (const auto& glyph : equation.glyphs) {
		const auto old = ::SelectObject(dc, m_mathFonts[glyph.font]);
		::TextOutW(dc, left + glyph.x, baseline + glyph.baseline, glyph.text.data(), static_cast<int>(glyph.text.size()));
		::SelectObject(dc, old);
	}
	::SetTextAlign(dc, align);
	const auto pen = ::SelectObject(dc, ::GetStockObject(DC_PEN));
	const auto previousColor = ::SetDCPenColor(dc, color);
	for (const auto& stroke : equation.strokes) {
		::MoveToEx(dc, left + stroke.x1, baseline + stroke.y1, nullptr);
		::LineTo(dc, left + stroke.x2, baseline + stroke.y2);
	}
	::SetDCPenColor(dc, previousColor);
	::SelectObject(dc, pen);
}

void CMarkdownPreviewWnd::DrawLine(HDC dc, const RenderLine& line, int top) const
{
	RECT client{};
	::GetClientRect(m_hWnd, &client);
	if (line.kind == LineKind::Rule) {
		const auto oldPen = static_cast<HPEN>(::SelectObject(dc, m_paint.Rule()));
		::MoveToEx(dc, line.left, top + line.height / 2, nullptr);
		::LineTo(dc, std::max<LONG>(line.left, client.right - ScaleDip(14)), top + line.height / 2);
		::SelectObject(dc, oldPen);
		return;
	}
	if (line.kind == LineKind::Image) {
		if (line.imageIndex < m_images.size() && m_images[line.imageIndex].Handle() != nullptr) {
			const auto& image = m_images[line.imageIndex];
			const auto imageDc = ::CreateCompatibleDC(dc);
			if (imageDc != nullptr) {
				const auto oldBitmap = static_cast<HBITMAP>(::SelectObject(imageDc, image.Handle()));
				BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
				(void)::AlphaBlend(dc, line.left, top, line.width, line.height,
					imageDc, 0, 0, image.Width(), image.Height(), blend);
				::SelectObject(imageDc, oldBitmap);
				::DeleteDC(imageDc);
			}
		}
		return;
	}
	if (line.kind == LineKind::Diagram) {
		if (line.diagramIndex < m_diagrams.size()) {
			DrawDiagram(dc, m_diagrams[line.diagramIndex], line.left, top);
		}
		return;
	}
	if (line.kind == LineKind::Code) {
		RECT codeRect{ ScaleDip(6), top, std::max<LONG>(ScaleDip(6), client.right - ScaleDip(6)), top + line.height };
		::FillRect(dc, &codeRect, m_paint.Raised());
	} else if (line.kind == LineKind::Quote) {
		RECT quoteBar{ ScaleDip(10), top, ScaleDip(13), top + line.height };
		::FillRect(dc, &quoteBar, m_paint.Border());
	} else if (line.kind == LineKind::Notice) {
		RECT noticeRect{ ScaleDip(8), top, std::max<LONG>(ScaleDip(8), client.right - ScaleDip(8)), top + line.height };
		::FillRect(dc, &noticeRect, m_paint.Raised());
	} else if (line.kind == LineKind::TableFill) {
		// Sized by the table, not by the pane: a GFM table is only as wide as its
		// columns, so shading the full client width would be wrong.
		RECT fillRect{ line.left, top, line.left + line.width, top + line.height };
		::FillRect(dc, &fillRect, m_paint.Raised());
		return;
	} else if (line.kind == LineKind::TableBorderH || line.kind == LineKind::TableBorderV) {
		RECT ruleRect = line.kind == LineKind::TableBorderH
			? RECT{ line.left, top, line.left + line.width, top + std::max(1, line.height) }
			: RECT{ line.left, top, line.left + std::max(1, line.width), top + line.height };
		::FillRect(dc, &ruleRect, m_paint.Border());
		return;
	}

	::SetBkMode(dc, TRANSPARENT);
	int left = line.left;
	auto drawSegment = [&](std::wstring_view text, unsigned int style, bool inlineCode,
		bool inlineImage, std::optional<COLORREF> explicitColor = std::nullopt) {
		if (text.empty()) {
			return;
		}
		const auto font = GetFont(line.font, style, inlineCode);
		const auto oldFont = ::SelectObject(dc, font);
		const bool link = (style & kStyleLink) != 0;
		::SetTextColor(dc, explicitColor.value_or(link ? m_colors.link
		: (line.kind == LineKind::Quote || line.kind == LineKind::Notice || inlineImage
			? m_colors.secondaryText : m_colors.primaryText)));
		SIZE extent{};
		(void)::GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &extent);
		if (inlineCode) {
			RECT codeRect{ left - ScaleDip(1), top, left + extent.cx + ScaleDip(1), top + line.height };
			::FillRect(dc, &codeRect, m_paint.Raised());
		}
		int y = top;
		if (!line.equations.empty()) {
			TEXTMETRICW metrics{};
			if (::GetTextMetricsW(dc, &metrics)) y += line.equationBaseline - metrics.tmAscent;
		}
		(void)::TextOutW(dc, left, y, text.data(), static_cast<int>(text.size()));
		left += extent.cx;
		::SelectObject(dc, oldFont);
	};
	const auto codeTokenColor = [this](CodeTokenKind kind) noexcept {
		switch (kind) {
		case CodeTokenKind::Comment:
		case CodeTokenKind::Punctuation:
			return m_colors.secondaryText;
		case CodeTokenKind::Keyword:
		case CodeTokenKind::Type:
		case CodeTokenKind::Operator:
		case CodeTokenKind::Preprocessor:
		case CodeTokenKind::Tag:
		case CodeTokenKind::Attribute:
		case CodeTokenKind::Heading:
		case CodeTokenKind::Link:
			return m_colors.link;
		case CodeTokenKind::Literal:
		case CodeTokenKind::Number:
		case CodeTokenKind::String:
		case CodeTokenKind::Variable:
		case CodeTokenKind::Emphasis:
		case CodeTokenKind::Code:
			return m_colors.primaryText;
		}
		return m_colors.primaryText;
	};

	if (!line.codeTokens.empty()) {
		std::size_t position = 0;
		for (const auto& token : line.codeTokens) {
			if (token.Start() > position) {
				drawSegment(std::wstring_view(line.text).substr(position, token.Start() - position),
					0, false, false);
			}
			drawSegment(std::wstring_view(line.text).substr(token.Start(), token.Length()),
				0, false, false, codeTokenColor(token.Kind()));
			position = token.End();
		}
		if (position < line.text.size()) {
			drawSegment(std::wstring_view(line.text).substr(position), 0, false, false);
		}
		DrawSelection(dc, line, top);
		return;
	}

	// Style boundaries were normalized once during layout. Paint is a single
	// branch-reduced sweep over non-overlapping runs, never a segment×span scan.
	for (const auto& run : line.styleRuns) {
		unsigned int style = 0;
		if (run.Has(InlineStyleFlag::Strong)) style |= kStyleStrong;
		if (run.Has(InlineStyleFlag::Emphasis)) style |= kStyleEmphasis;
		if (run.Has(InlineStyleFlag::Link)) style |= kStyleLink;
		if (run.Has(InlineStyleFlag::Strikethrough)) style |= kStyleStrikethrough;
		if (run.Has(InlineStyleFlag::Math)) {
			if (const auto* equation = line.EquationAt(run.start)) {
				DrawEquation(dc, *equation, left, top + line.equationBaseline);
				left += equation->width;
				continue;
			}
		}
		drawSegment(std::wstring_view(line.text).substr(run.start, run.length), style,
			run.Has(InlineStyleFlag::Code), run.Has(InlineStyleFlag::Image));
	}
	DrawSelection(dc, line, top);
}

int CMarkdownPreviewWnd::MeasureRenderLine(HDC dc, const RenderLine& line) const
{
	int width = 0;
	const auto measureRun = [&](std::wstring_view text, unsigned int style, bool inlineCode) {
		if (text.empty()) return;
		const auto oldFont = ::SelectObject(dc, GetFont(line.font, style, inlineCode));
		SIZE extent{};
		(void)::GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &extent);
		::SelectObject(dc, oldFont);
		width += extent.cx;
	};
	if (line.styleRuns.empty()) {
		measureRun(line.text, 0, false);
		return width;
	}
	for (const auto& run : line.styleRuns) {
		unsigned int style = 0;
		if (run.Has(InlineStyleFlag::Strong)) style |= kStyleStrong;
		if (run.Has(InlineStyleFlag::Emphasis)) style |= kStyleEmphasis;
		if (run.Has(InlineStyleFlag::Link)) style |= kStyleLink;
		if (run.Has(InlineStyleFlag::Strikethrough)) style |= kStyleStrikethrough;
		if (const auto* equation = line.EquationAt(run.start)) {
			width += equation->width;
			continue;
		}
		measureRun(std::wstring_view(line.text).substr(run.start, run.length), style,
			run.Has(InlineStyleFlag::Code));
	}
	return width;
}

void CMarkdownPreviewWnd::AppendTable(HDC dc, const Block& block, int left, int availableWidth, int* top)
{
	if (block.TableRows().empty()) return;

	const auto widest = std::ranges::max_element(block.TableRows(), {},
		[](const auto& row) { return row.Cells().size(); });
	const auto columnCount = widest->Cells().size();
	if (columnCount == 0) return;

	const auto cellPadX = ScaleDip(kPreviewTableCellPadXPx);
	const auto cellPadY = ScaleDip(kPreviewTableCellPadYPx);
	const auto border = std::max(1, ScaleDip(kPreviewTableBorderPx));
	const auto minimumContent = std::max(1, ScaleDip(kPreviewTableMinimumColumnPx) - 2 * cellPadX);

	// One temporary block per cell keeps the existing wrapping and inline-style
	// machinery: a cell is just a very narrow paragraph.
	const auto makeCellBlock = [&block](const TableCell& cell, bool header) {
		auto spans = cell.InlineSpans();
		if (header && !cell.Text().empty()) {
			// GFM header cells are th, which markdown.css sets to weight 600.
			spans.emplace_back(InlineKind::Strong, 0, cell.Text().size());
		}
		return Block::StyledParagraph(cell.Text(), block.SourceLine(), std::move(spans));
	};

	// Natural content width per column, measured with the face each cell will use.
	std::vector<int> content(columnCount, 0);
	for (const auto& row : block.TableRows()) {
		for (std::size_t column = 0; column < row.Cells().size(); ++column) {
			RenderLine probe(block.SourceLine(), 0);
			probe.font = FontKind::Body;
			const auto cellBlock = makeCellBlock(row.Cells()[column], row.Header());
			probe.text = cellBlock.Text();
			probe.styleRuns = BuildInlineStyleRuns(probe.text.size(), cellBlock.InlineSpans()).TakeRuns();
			content[column] = std::max(content[column], MeasureRenderLine(dc, probe));
		}
	}

	// comfy-table's dynamic arrangement: columns that already fit keep their
	// natural width, and only the ones still too wide share what is left. The
	// narrowest column is settled first, so a single wide column cannot starve
	// the others.
	const auto chromeWidth = static_cast<int>(columnCount + 1) * border
		+ static_cast<int>(columnCount) * 2 * cellPadX;
	int budget = std::max(static_cast<int>(columnCount) * minimumContent, availableWidth - chromeWidth);
	std::vector<std::size_t> order(columnCount);
	for (std::size_t column = 0; column < columnCount; ++column) order[column] = column;
	std::stable_sort(order.begin(), order.end(),
		[&content](std::size_t a, std::size_t b) { return content[a] < content[b]; });
	std::vector<int> columnWidth(columnCount, 0);
	auto unsettled = static_cast<int>(columnCount);
	for (const auto column : order) {
		const auto share = std::max(minimumContent, budget / std::max(1, unsettled));
		columnWidth[column] = std::max(minimumContent, std::min(content[column], share));
		budget -= columnWidth[column];
		--unsettled;
	}

	std::vector<int> columnLeft(columnCount + 1, 0);
	columnLeft[0] = left;
	for (std::size_t column = 0; column < columnCount; ++column) {
		columnLeft[column + 1] = columnLeft[column] + border + cellPadX
			+ columnWidth[column] + cellPadX;
	}
	const auto tableRight = columnLeft[columnCount] + border;
	const auto tableWidth = tableRight - left;

	const auto appendHorizontalRule = [&](int ruleTop) {
		RenderLine rule(block.SourceLine(), ruleTop);
		rule.kind = LineKind::TableBorderH;
		rule.left = left;
		rule.width = tableWidth;
		rule.height = border;
		m_lines.push_back(std::move(rule));
	};

	appendHorizontalRule(*top);
	*top += border;

	const auto lineHeight = GetLineHeight(dc, FontKind::Body);
	std::size_t bodyRowIndex = 0;
	for (const auto& row : block.TableRows()) {
		const auto rowTop = *top;
		const auto rowLineKind = row.Header() ? LineKind::TableHeader : LineKind::Table;
		const auto rowStart = m_lines.size();

		// The shading is emitted first and in line-height slices so that the row
		// stays sorted by bottom edge, which is what the paint loop binary-searches
		// on, and so that it never paints over the text that follows it.
		const bool shaded = !row.Header() && (bodyRowIndex % 2) == 1;
		if (!row.Header()) ++bodyRowIndex;

		int rowBottom = rowTop + cellPadY;
		std::vector<std::pair<std::size_t, std::size_t>> cellRanges;
		cellRanges.reserve(columnCount);
		const auto shadeStart = m_lines.size();
		for (std::size_t column = 0; column < columnCount; ++column) {
			const auto cellStart = m_lines.size();
			int cellTop = rowTop + cellPadY;
			if (column < row.Cells().size()) {
				const auto cellBlock = makeCellBlock(row.Cells()[column], row.Header());
				if (!cellBlock.Text().empty()) {
					AppendWrappedText(dc, cellBlock, FontKind::Body, rowLineKind,
						columnLeft[column] + border + cellPadX, columnWidth[column], &cellTop);
				}
			}
			m_selectionText += column + 1 < columnCount ? L'\t' : L'\n';
			cellRanges.emplace_back(cellStart, m_lines.size());
			rowBottom = std::max(rowBottom, cellTop);
		}
		const auto rowHeight = std::max(lineHeight + 2 * cellPadY,
			rowBottom - rowTop + cellPadY);

		// Alignment is applied after wrapping, because it needs the measured
		// width of each produced line rather than the column's width.
		for (std::size_t column = 0; column < columnCount; ++column) {
			const auto alignment = column < block.TableAlignments().size()
				? block.TableAlignments()[column] : TableAlignment::Default;
			if (alignment == TableAlignment::Default || alignment == TableAlignment::Left) continue;
			for (auto index = cellRanges[column].first; index < cellRanges[column].second; ++index) {
				const auto measured = MeasureRenderLine(dc, m_lines[index]);
				const auto slack = std::max(0, columnWidth[column] - measured);
				m_lines[index].left += alignment == TableAlignment::Center ? slack / 2 : slack;
			}
		}

		if (row.Header() || shaded) {
			std::vector<RenderLine> shading;
			for (int offset = 0; offset < rowHeight; offset += lineHeight) {
				RenderLine fill(block.SourceLine(), rowTop + offset);
				fill.kind = LineKind::TableFill;
				fill.left = left;
				fill.width = tableWidth;
				fill.height = std::min(lineHeight, rowHeight - offset);
				shading.push_back(std::move(fill));
			}
			m_lines.insert(m_lines.begin() + static_cast<std::ptrdiff_t>(shadeStart),
				std::make_move_iterator(shading.begin()), std::make_move_iterator(shading.end()));
		}

		for (std::size_t column = 0; column <= columnCount; ++column) {
			RenderLine rule(block.SourceLine(), rowTop);
			rule.kind = LineKind::TableBorderV;
			rule.left = columnLeft[column];
			rule.width = border;
			rule.height = rowHeight;
			m_lines.push_back(std::move(rule));
		}

		// Cells were laid out independently, so the row's lines are interleaved by
		// column. The paint loop requires the whole list sorted by bottom edge.
		std::stable_sort(m_lines.begin() + static_cast<std::ptrdiff_t>(rowStart), m_lines.end(),
			[](const RenderLine& a, const RenderLine& b) {
				return a.Top() + a.height < b.Top() + b.height;
			});

		*top = rowTop + rowHeight;
		appendHorizontalRule(*top);
		*top += border;
	}
}

void CMarkdownPreviewWnd::AppendWrappedText(HDC dc, const Block& block, FontKind font, LineKind kind,
	int left, int availableWidth, int* top, int continuationLeft, int continuationWidth,
	const CodeHighlightResult* codeHighlight, std::size_t codeSourceOffset)
{
	LayoutBuildState build;
	build.top = *top;
	BeginWrappedText(build, block, font, kind, left, availableWidth,
		continuationLeft, continuationWidth, codeSourceOffset);
	while (build.wrappedText) {
		auto budget = std::numeric_limits<std::size_t>::max();
		(void)ContinueWrappedText(dc, build, codeHighlight,
			std::chrono::steady_clock::time_point::max(), &budget);
	}
	*top = build.top;
}

void CMarkdownPreviewWnd::BeginWrappedText(LayoutBuildState& build, const Block& block,
	FontKind font, LineKind kind, int left, int availableWidth, int continuationLeft,
	int continuationWidth, std::size_t codeSourceOffset, bool retainText,
	const std::vector<InlineStyleRun>* preparedRuns, std::wstring_view displayMarker)
{
	// The marker is short and local to layout. Keep the potentially large
	// list body as a view into the current document across continuation slices.
	const auto marker = displayMarker.empty() ? std::wstring_view(block.Marker()) : displayMarker;
	build.wrappedText.emplace();
	auto& state = *build.wrappedText;
	state.markerLength = marker.size();
	if (retainText) {
		state.ownedText = marker;
		state.ownedText.append(block.Text());
		state.text = state.ownedText;
	} else if (!marker.empty()) {
		state.marker = marker;
		state.body = block.Text();
		state.segmented = true;
	} else {
		state.text = block.Text();
	}
	if (preparedRuns != nullptr && marker.empty() && !retainText) {
		state.preparedRuns = preparedRuns;
	} else {
		state.normalizedRuns = BuildInlineStyleRuns(state.Size(), block.InlineSpans(), marker.size()).TakeRuns();
	}
	state.font = font;
	state.kind = kind;
	state.left = left;
	state.availableWidth = std::max(1, availableWidth);
	state.continuationLeft = continuationLeft;
	state.continuationWidth = continuationWidth;
	state.nextForcedBreak = state.FindBreak(0);
	state.sourceLine = block.SourceLine();
	state.codeSourceOffset = codeSourceOffset;
}

void CMarkdownPreviewWnd::BeginWrappedTextView(LayoutBuildState& build, std::wstring_view text,
	std::size_t sourceLine, FontKind font, LineKind kind, int left, int availableWidth,
	std::size_t codeSourceOffset)
{
	build.wrappedText.emplace();
	auto& state = *build.wrappedText;
	state.text = text;
	state.normalizedRuns = BuildInlineStyleRuns(text.size(), {}).TakeRuns();
	state.font = font;
	state.kind = kind;
	state.left = left;
	state.availableWidth = std::max(1, availableWidth);
	state.nextForcedBreak = state.FindBreak(0);
	state.sourceLine = sourceLine;
	state.codeSourceOffset = codeSourceOffset;
}

std::size_t CMarkdownPreviewWnd::WrappedTextBuildState::Size() const noexcept
{
	return segmented ? marker.size() + body.size() : text.size();
}

wchar_t CMarkdownPreviewWnd::WrappedTextBuildState::At(std::size_t offset) const noexcept
{
	if (!segmented) return text[offset];
	return offset < marker.size()
		? marker[offset] : body[offset - marker.size()];
}

std::size_t CMarkdownPreviewWnd::WrappedTextBuildState::FindBreak(std::size_t offset) const noexcept
{
	if (!segmented) return text.find(L'\n', offset);
	if (offset < marker.size()) {
		const auto markerBreak = marker.find(L'\n', offset);
		if (markerBreak != std::wstring::npos) return markerBreak;
		offset = marker.size();
	}
	const auto bodyBreak = body.find(L'\n', offset - marker.size());
	return bodyBreak == std::wstring::npos
		? std::wstring::npos : marker.size() + bodyBreak;
}

std::wstring CMarkdownPreviewWnd::WrappedTextBuildState::CopyRange(std::size_t offset, std::size_t length) const
{
	if (!segmented) return std::wstring(text.substr(offset, length));
	std::wstring result;
	result.reserve(length);
	if (offset < marker.size()) {
		const auto fromMarker = std::min(length, marker.size() - offset);
		result.append(marker, offset, fromMarker);
		offset += fromMarker;
		length -= fromMarker;
	}
	if (length != 0) result.append(body.substr(offset - marker.size(), length));
	return result;
}

void CMarkdownPreviewWnd::WrappedTextBuildState::Advance(std::size_t next) noexcept
{
	start = next;
	if (nextForcedBreak != std::wstring::npos && start > nextForcedBreak) {
		nextForcedBreak = FindBreak(start);
	}
}

bool CMarkdownPreviewWnd::ContinueWrappedText(HDC dc, LayoutBuildState& build,
	const CodeHighlightResult* codeHighlight,
	std::chrono::steady_clock::time_point deadline, std::size_t* remainingLineBudget)
{
	if (!build.wrappedText) return true;
	if (remainingLineBudget == nullptr || *remainingLineBudget == 0) return false;
	auto& state = *build.wrappedText;
	const auto selectedFont = GetFont(state.font);
	const auto oldFont = ::SelectObject(dc, selectedFont);
	const auto lineHeight = GetLineHeight(dc, state.font);
	TEXTMETRICW textMetrics{};
	(void)::GetTextMetricsW(dc, &textMetrics);
	const auto averageCharacterWidth = std::max(1, static_cast<int>(textMetrics.tmAveCharWidth));
	int currentLeft = state.start == 0 || state.continuationLeft < 0
		? state.left : state.continuationLeft;
	int currentWidth = state.start == 0 || state.continuationLeft < 0
		? state.availableWidth : std::max(1, state.continuationWidth);
	do {
		const auto remaining = state.Size() - state.start;
		const auto forcedLength = state.nextForcedBreak == std::wstring::npos
			? remaining : std::min(remaining, state.nextForcedBreak - state.start);
		std::size_t length = forcedLength;
		if (forcedLength > 0) {
			// Never measure the whole remaining block for every wrapped row. That
			// made one long paragraph O(N^2). Grow a bounded probe geometrically;
			// the sum of measured characters is now linear in the input length.
			const auto estimatedFit = static_cast<std::size_t>(currentWidth)
				/ static_cast<std::size_t>(averageCharacterWidth);
			std::size_t probeLength = std::min(forcedLength,
				std::max<std::size_t>(64, estimatedFit * 2 + 1));
			for (;;) {
				int fit = 0;
				SIZE measured{};
				std::wstring probeStorage;
				const wchar_t* probeData = nullptr;
				if (!state.segmented) {
					probeData = state.text.data() + state.start;
				} else if (state.start >= state.marker.size()) {
					probeData = state.body.data() + state.start - state.marker.size();
				} else if (state.start + probeLength <= state.marker.size()) {
					probeData = state.marker.data() + state.start;
				} else {
					probeStorage = state.CopyRange(state.start, probeLength);
					probeData = probeStorage.data();
				}
				(void)::GetTextExtentExPointW(dc, probeData,
					static_cast<int>(probeLength), currentWidth, &fit, nullptr, &measured);
				fit = std::max(1, fit);
				if (static_cast<std::size_t>(fit) < probeLength || probeLength == forcedLength) {
					length = std::min(forcedLength, static_cast<std::size_t>(fit));
					break;
				}
				const auto nextProbe = probeLength > forcedLength / 2
					? forcedLength : probeLength * 2;
				if (nextProbe == probeLength) {
					length = probeLength;
					break;
				}
				probeLength = nextProbe;
			}
			if (length < forcedLength) {
				std::size_t breakAt = length;
				while (breakAt > 0 && !IsWrapSpace(state.At(state.start + breakAt - 1))) {
					--breakAt;
				}
				if (breakAt > 0) {
					length = breakAt;
				}
			}
		}
		// `forcedLength` stops measurement at the next GFM hard line break. Keep
		// its index across wrapped rows so a newline-free long block is scanned
		// once, not once per output row.
		while (length > 0 && IsWrapSpace(state.At(state.start + length - 1))) {
			--length;
		}
		const auto& styleRuns = state.preparedRuns ? *state.preparedRuns : state.normalizedRuns;
		// Math is atomic. A formula wider in source than in print may fit
		// on a row of its own. Never typeset half a clipped command.
		const auto end = state.start + length;
		const auto last = std::lower_bound(styleRuns.begin(), styleRuns.end(), end,
			[](const auto& run, std::size_t offset) { return run.End() < offset; });
		std::optional<math::Layout> wholeEquation;
		if (last != styleRuns.end() && last->Has(InlineStyleFlag::Math)
			&& last->start >= state.start && last->start < end && last->End() > end
			&& last->length <= math::kMaximumExpression && last->End() <= state.start + forcedLength) {
			if (last->start > state.start) {
				length = last->start - state.start;
			} else if (!codeHighlight && state.kind != LineKind::Table) {
				wholeEquation = MeasureEquation(dc, state.CopyRange(state.start, last->length), false, build);
				// If layout fails, keep wrapping the literal as normal text.
				if (wholeEquation && wholeEquation->width <= currentWidth) length = last->length;
			}
		}
		const auto sourceStart = state.start;
		auto nextStart = std::min(state.Size(), state.start + std::max<std::size_t>(1, length));
		while (nextStart < state.Size()
			&& (IsWrapSpace(state.At(nextStart)) || state.At(nextStart) == L'\n')) ++nextStart;
		RenderLine renderLine(state.sourceLine, build.top);
		renderLine.textOffset = m_selectionText.size();
		if (state.kind == LineKind::Text || state.kind == LineKind::Quote) {
			renderLine.blockIndex = build.nextBlock;
			renderLine.blockOffset = state.start;
			renderLine.markerLength = state.markerLength;
		}
		renderLine.text = state.CopyRange(state.start, length);
		m_selectionText += state.CopyRange(sourceStart, nextStart - sourceStart);
		renderLine.styleRuns = ClipInlineStyleRuns(styleRuns, state.start, length);
		renderLine.left = currentLeft;
		renderLine.height = lineHeight;
		renderLine.font = state.font;
		renderLine.kind = state.kind;
		if (codeHighlight != nullptr) {
			renderLine.codeTokens = ClipCodeHighlightTokens(
				codeHighlight->Tokens(), state.codeSourceOffset + state.start, length);
		}
		if (!codeHighlight && state.kind != LineKind::Table) {
			int above = textMetrics.tmAscent, below = textMetrics.tmDescent;
			for (const auto& run : renderLine.styleRuns) {
				if (!run.Has(InlineStyleFlag::Math)) continue;
				const auto offset = state.start + run.start;
				const auto original = std::ranges::lower_bound(styleRuns, offset, {}, &InlineStyleRun::start);
				if (original == styleRuns.end() || original->start != offset || original->length != run.length)
					continue;
				auto equation = wholeEquation ? std::move(wholeEquation)
					: MeasureEquation(dc, std::wstring_view(renderLine.text).substr(run.start, run.length), false, build);
				if (!equation || equation->width > currentWidth) continue;
				above = std::max(above, equation->ascent);
				below = std::max(below, equation->descent);
				renderLine.equations.push_back({ run.start, std::move(*equation) });
			}
			if (!renderLine.equations.empty()) {
				renderLine.equationBaseline = above + ScaleDip(2);
				renderLine.height = std::max(renderLine.height, above + below + ScaleDip(4));
			}
		}
		build.top += renderLine.height;
		m_lines.push_back(std::move(renderLine));
		--*remainingLineBudget;
		// Finish the row even if it exhausted the slice. Resuming at end
		// would enter the do-loop again and append a phantom empty line.
		if (nextStart == state.Size()) break;
		state.Advance(nextStart);
		if (state.continuationLeft >= 0) {
			currentLeft = state.continuationLeft;
			currentWidth = std::max(1, state.continuationWidth);
		}
		if (*remainingLineBudget == 0 || std::chrono::steady_clock::now() >= deadline) {
			::SelectObject(dc, oldFont);
			return false;
		}
	} while (true);
	::SelectObject(dc, oldFont);
	build.wrappedText.reset();
	return true;
}

HFONT CMarkdownPreviewWnd::GetFont(FontKind kind, unsigned int style, bool inlineCode) const noexcept
{
	const auto styleIndex = static_cast<std::size_t>(
		style & (kStyleStrong | kStyleEmphasis | kStyleLink | kStyleStrikethrough));
	if (kind == FontKind::Code || inlineCode) {
		const auto font = m_codeFonts[styleIndex];
		return font != nullptr ? font : static_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
	}
	if (kind == FontKind::Body) {
		const auto font = m_bodyFonts[styleIndex];
		return font != nullptr ? font : static_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
	}
	const auto index = static_cast<std::size_t>(static_cast<int>(kind) - static_cast<int>(FontKind::Heading1));
	const auto font = m_headingFonts[index][styleIndex];
	return font != nullptr ? font : static_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
}

/*!
	@brief The line box height for one font kind

	VS Code sets line-height in CSS rather than deriving it from the face: 22px
	for prose, 1.357em for code, and 1.25em for headings. The measured text
	height is still the floor, so a face with unusually tall metrics cannot be
	clipped by a smaller CSS box.
*/
int CMarkdownPreviewWnd::GetLineHeight(HDC dc, FontKind kind) const
{
	const auto oldFont = ::SelectObject(dc, GetFont(kind));
	TEXTMETRICW metrics{};
	::GetTextMetricsW(dc, &metrics);
	::SelectObject(dc, oldFont);

	int cssHeight = ScaleDip(kPreviewLineHeightPx);
	if (kind == FontKind::Code) {
		cssHeight = ScaleDip(kPreviewCodeLineHeightPx);
	} else if (kind != FontKind::Body) {
		const auto heading = static_cast<std::size_t>(
			static_cast<int>(kind) - static_cast<int>(FontKind::Heading1));
		const auto headingSize = ::MulDiv(ScaleDip(kPreviewFontSizePx),
			kPreviewHeadingPermille[heading], 1000);
		cssHeight = ::MulDiv(headingSize, kPreviewHeadingLineHeightPermille, 1000);
	}
	return std::max<LONG>(1, std::max<LONG>(metrics.tmHeight, cssHeight));
}

int CMarkdownPreviewWnd::ScaleDip(int dip) const noexcept
{
	const auto dpi = m_dpi == 0 ? kDefaultDpi : m_dpi;
	return ::MulDiv(dip, static_cast<int>(dpi), kDefaultDpi);
}

} // namespace markdown
