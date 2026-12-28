/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "cxx/WindowMessage.hpp"
#include <sakura/foundation/CallbackBoundary.h>
#include "terminal/presentation/RemotePasteCapture.h"

#include "cxx/com_pointer.hpp"
#include "cxx/FileHandle.hpp"
#include "workbench/WorkerRetirementService.h"

#include <shlobj.h>
#include <wincodec.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <set>
#include <span>
#include <thread>
#include <utility>

namespace terminal {
namespace {

using Status = TerminalRemotePasteStatus;
using Bytes = std::vector<std::uint8_t>;
using View = std::span<const std::uint8_t>;
std::atomic_size_t g_captureSlots{};

struct LockedData {
	const HGLOBAL handle;
	const void* data;
	explicit LockedData(HGLOBAL value) : handle(value), data(::GlobalLock(value)) {}
	~LockedData() { if (data) (void)::GlobalUnlock(handle); }
};

struct ComApartment {
	const HRESULT result = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	~ComApartment() { if (SUCCEEDED(result)) ::CoUninitialize(); }
};

Status SnapshotPaths(HGLOBAL memory, RemotePasteSnapshot& snapshot)
{
	// HDROP is a double-NUL-terminated path list. Bound the allocation and
	// check the terminator before handing the borrowed data to shell32.
	const auto size = ::GlobalSize(memory);
	if (size > (2u << 20)) return Status::TooLarge;
	if (size < sizeof(DROPFILES)) return Status::Failed;
	LockedData lock(memory);
	if (!lock.data) return Status::Failed;
	DROPFILES header{};
	std::memcpy(&header, lock.data, sizeof(header));
	const std::size_t unit = header.fWide ? sizeof(wchar_t) : 1;
	if (header.pFiles < sizeof(header) || header.pFiles > size - 2 * unit || header.pFiles % unit) return Status::Failed;
	const auto* data = static_cast<const std::uint8_t*>(lock.data);
	bool terminated = false;
	for (std::size_t i = header.pFiles; i <= size - 2 * unit; i += unit) {
		if (data[i] == 0 && data[i + 1] == 0 && (unit == 1 || (data[i + 2] == 0 && data[i + 3] == 0))) {
			terminated = true;
			break;
		}
	}
	if (!terminated) return Status::Failed;
	const auto drop = reinterpret_cast<HDROP>(memory);
	const auto count = ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
	if (!count) return Status::Failed;
	if (count > remote::kMaximumTransferFiles) return Status::TooLarge;
	for (UINT i = 0; i < count; ++i) {
		const UINT length = ::DragQueryFileW(drop, i, nullptr, 0);
		if (!length || length > 32767) return Status::Failed;
		std::wstring path(length + 1, L'\0');
		if (::DragQueryFileW(drop, i, path.data(), length + 1) != length) return Status::Failed;
		path.resize(length);
		snapshot.paths.push_back(std::move(path));
	}
	return Status::Capturing;
}

[[nodiscard]] std::uint32_t ReadBigEndian(const std::uint8_t* bytes) noexcept
{
	return (static_cast<std::uint32_t>(bytes[0]) << 24) | (static_cast<std::uint32_t>(bytes[1]) << 16)
		| (static_cast<std::uint32_t>(bytes[2]) << 8) | bytes[3];
}

// A clipboard HGLOBAL may have allocation padding after IEND. Preserve every
// byte of the actual PNG, without publishing adjacent allocator contents.
Status BoundPng(Bytes& bytes)
{
	constexpr std::uint8_t signature[]{ 137, 80, 78, 71, 13, 10, 26, 10 };
	if (bytes.size() < 33 || std::memcmp(bytes.data(), signature, sizeof(signature)) != 0
		|| ReadBigEndian(bytes.data() + 8) != 13 || std::memcmp(bytes.data() + 12, "IHDR", 4) != 0) return Status::Failed;
	const auto width = ReadBigEndian(bytes.data() + 16);
	const auto height = ReadBigEndian(bytes.data() + 20);
	if (!width || !height) return Status::Failed;
	const auto pixelBytes = bytes[24] > 8 ? 8u : 4u;
	if (width > kRemotePasteMaxDimension || height > kRemotePasteMaxDimension
		|| width * height > kRemotePasteMaxDecodedBytes / pixelBytes) return Status::TooLarge;
	for (std::size_t offset = 8; offset <= bytes.size() - 12;) {
		const auto length = ReadBigEndian(bytes.data() + offset);
		if (length > bytes.size() - offset - 12) return Status::Failed;
		if (std::memcmp(bytes.data() + offset + 4, "IEND", 4) == 0) {
			if (length) return Status::Failed;
			bytes.resize(offset + 12);
			return Status::Ready;
		}
		offset += 12 + length;
	}
	return Status::Failed;
}

Status VerifyPng(IWICImagingFactory* factory, Bytes& png)
{
	if (const auto status = BoundPng(png); status != Status::Ready) return status;
	cxx::com_pointer<IWICStream> stream;
	cxx::com_pointer<IWICBitmapDecoder> decoder;
	cxx::com_pointer<IWICBitmapFrameDecode> frame;
	cxx::com_pointer<IWICFormatConverter> converter;
	UINT width{}, height{};
	if (FAILED(factory->CreateStream(&stream))
		|| FAILED(stream->InitializeFromMemory(png.data(), static_cast<DWORD>(png.size())))
		|| FAILED(factory->CreateDecoder(GUID_ContainerFormatPng, nullptr, &decoder))
		|| FAILED(decoder->Initialize(stream, WICDecodeMetadataCacheOnDemand))
		|| FAILED(decoder->GetFrame(0, &frame))
		|| FAILED(frame->GetSize(&width, &height))
		|| width != ReadBigEndian(png.data() + 16) || height != ReadBigEndian(png.data() + 20)
		|| FAILED(factory->CreateFormatConverter(&converter))
		|| FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
			nullptr, 0, WICBitmapPaletteTypeCustom))) return Status::Failed;
	Bytes decoded(width * height * 4);
	return SUCCEEDED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(decoded.size()), decoded.data()))
		? Status::Ready : Status::Failed;
}

Status EncodeDib(IWICImagingFactory* factory, View dib, Bytes& png, std::stop_token stop)
{
	BITMAPINFOHEADER header{};
	if (dib.size() < sizeof(header)) return Status::Failed;
	std::memcpy(&header, dib.data(), sizeof(header));
	if ((header.biSize != sizeof(BITMAPINFOHEADER) && header.biSize != sizeof(BITMAPV4HEADER)
		&& header.biSize != sizeof(BITMAPV5HEADER)) || header.biSize > dib.size()
		|| header.biPlanes != 1 || header.biWidth <= 0 || !header.biHeight
		|| (header.biBitCount != 1 && header.biBitCount != 4 && header.biBitCount != 8
			&& header.biBitCount != 16 && header.biBitCount != 24 && header.biBitCount != 32)
		|| (header.biCompression != BI_RGB && header.biCompression != BI_BITFIELDS)) return Status::Failed;
	const auto width = static_cast<UINT>(header.biWidth);
	const auto height = static_cast<UINT>(header.biHeight < 0 ? -static_cast<std::int64_t>(header.biHeight) : header.biHeight);
	if (width > kRemotePasteMaxDimension || height > kRemotePasteMaxDimension
		|| width * height > kRemotePasteMaxDecodedBytes / 4) return Status::TooLarge;
	std::size_t offset = header.biSize;
	bool explicitAlpha = false;
	if (header.biSize == sizeof(BITMAPV5HEADER)) {
		BITMAPV5HEADER v5{};
		std::memcpy(&v5, dib.data(), sizeof(v5));
		// Embedded profiles may move the pixel array. Never interpret a
		// profile as pixels or follow a linked local color-profile path.
		if (v5.bV5ProfileSize) return Status::Failed;
	}
	if (header.biSize >= sizeof(BITMAPV4HEADER)) {
		BITMAPV4HEADER v4{};
		std::memcpy(&v4, dib.data(), sizeof(v4));
		explicitAlpha = v4.bV4AlphaMask == 0xFF000000u;
		if (v4.bV4AlphaMask && !explicitAlpha) return Status::Failed;
	}
	bool rgb565 = false;
	if (header.biCompression == BI_BITFIELDS) {
		// V4/V5 include their masks. Only a 40-byte header stores them
		// separately, between the header and the color table.
		std::array<DWORD, 3> masks{};
		if (dib.size() < sizeof(header) + sizeof(masks)) return Status::Failed;
		std::memcpy(masks.data(), dib.data() + sizeof(header), sizeof(masks));
		if (header.biBitCount == 16) {
			rgb565 = masks == std::array<DWORD, 3>{ 0xF800u, 0x07E0u, 0x001Fu };
			if (!rgb565 && masks != std::array<DWORD, 3>{ 0x7C00u, 0x03E0u, 0x001Fu }) return Status::Failed;
		} else if (header.biBitCount != 32 || masks != std::array<DWORD, 3>{ 0xFF0000u, 0x00FF00u, 0x0000FFu }) {
			return Status::Failed;
		}
		if (header.biSize == sizeof(header)) offset += sizeof(masks);
	}
	const UINT bits = header.biBitCount;
	const UINT colorCount = header.biClrUsed ? header.biClrUsed : bits <= 8 ? 1u << bits : 0;
	if ((bits <= 8 && colorCount > (1u << bits)) || colorCount > (dib.size() - offset) / sizeof(RGBQUAD)) {
		return Status::Failed;
	}
	const auto* colors = dib.data() + offset;
	offset += static_cast<std::size_t>(colorCount) * sizeof(RGBQUAD);
	const UINT stride = ((width * bits + 31u) / 32) * 4;
	if (height > (dib.size() - offset) / stride) return Status::Failed;
	Bytes pixels(width * height * 4);
	bool haveAlpha = explicitAlpha;
	for (UINT y = 0; y < height; ++y) {
		if (stop.stop_requested()) return Status::Cancelled;
		const auto* row = dib.data() + offset + (header.biHeight < 0 ? y : height - 1 - y) * stride;
		auto* output = pixels.data() + y * width * 4;
		for (UINT x = 0; x < width; ++x) {
			const auto* source = row + (x * bits) / 8;
			if (bits <= 8) {
				const UINT shift = 8 - bits - (x * bits) % 8;
				const UINT index = (*source >> shift) & ((1u << bits) - 1);
				if (index >= colorCount) return Status::Failed;
				std::memcpy(output, colors + index * sizeof(RGBQUAD), 3);
			} else if (bits == 16) {
				const UINT word = source[0] | (source[1] << 8);
				const UINT green = rgb565 ? 63 : 31;
				output[0] = static_cast<std::uint8_t>((word & 31) * 255 / 31);
				output[1] = static_cast<std::uint8_t>(((word >> 5) & green) * 255 / green);
				output[2] = static_cast<std::uint8_t>(((word >> (rgb565 ? 11 : 10)) & 31) * 255 / 31);
			} else {
				std::memcpy(output, source, 3);
			}
			output[3] = bits == 32 ? source[3] : 255;
			haveAlpha |= output[3] != 0;
			output += 4;
		}
	}
	// BI_RGB often has a zero-filled reserved byte. An explicit V5 alpha
	// mask, including an entirely transparent image, takes precedence.
	if (!haveAlpha) for (std::size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 255;

	png.resize(std::min(remote::kMaximumTransferBytes, pixels.size() * 2 + 65536));
	cxx::com_pointer<IWICStream> stream;
	cxx::com_pointer<IWICBitmapEncoder> encoder;
	cxx::com_pointer<IWICBitmapFrameEncode> frame;
	WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
	if (FAILED(factory->CreateStream(&stream))
		|| FAILED(stream->InitializeFromMemory(png.data(), static_cast<DWORD>(png.size())))
		|| FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))
		|| FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))
		|| FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr))
		|| FAILED(frame->SetSize(width, height)) || FAILED(frame->SetPixelFormat(&format))
		|| format != GUID_WICPixelFormat32bppBGRA
		|| FAILED(frame->WritePixels(height, width * 4, static_cast<UINT>(pixels.size()), pixels.data()))
		|| FAILED(frame->Commit()) || FAILED(encoder->Commit())) return Status::Failed;
	return BoundPng(png);
}

Status ReadFiles(const std::vector<std::wstring>& paths, remote::RemoteTransferRequest& request,
	std::stop_token stop)
{
	if (paths.empty() || paths.size() > remote::kMaximumTransferFiles) return Status::Failed;
	std::size_t remaining = remote::kMaximumTransferBytes;
	std::set<std::wstring> names;
	for (const auto& path : paths) {
		if (stop.stop_requested()) return Status::Cancelled;
		// Never interpret arbitrary clipboard text, UNC devices or streams
		// as files. Only a local, regular disk file can enter this channel.
		if (path.size() < 4 || path[1] != L':' || path[2] != L'\\'
			|| path.find(L':', 2) != path.npos || path.find(L'/') != path.npos
			|| path.find(L'\0') != path.npos) return Status::Failed;
		const auto drive = ::GetDriveTypeW(path.substr(0, 3).c_str());
		if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE) return Status::Failed;
		auto name = path.substr(path.rfind(L'\\') + 1);
		if (!remote::ValidTransferLeafName(name) || !names.insert(name).second) return Status::Failed;
		const auto file = cxx::AdoptFileHandle(::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
			nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
		BY_HANDLE_FILE_INFORMATION info{};
		if (!file || ::GetFileType(file.get()) != FILE_TYPE_DISK
			|| !::GetFileInformationByHandle(file.get(), &info)
			|| (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) {
			return Status::Failed;
		}
		if (info.nFileSizeHigh || info.nFileSizeLow > remaining) return Status::TooLarge;
		Bytes content(info.nFileSizeLow);
		for (std::size_t offset = 0; offset < content.size();) {
			if (stop.stop_requested()) return Status::Cancelled;
			const auto count = static_cast<DWORD>(std::min<std::size_t>(content.size() - offset, 65536));
			DWORD received{};
			if (!::ReadFile(file.get(), content.data() + offset, count, &received, nullptr) || !received) return Status::Failed;
			offset += received;
		}
		remaining -= content.size();
		request.files.push_back({ std::move(name), std::move(content) });
	}
	return Status::Ready;
}

} // namespace

struct RemotePasteReservation {
	bool acquired{};
	RemotePasteReservation()
	{
		acquired = g_captureSlots.fetch_add(1) < kRemotePasteMaxCaptures;
		if (!acquired) --g_captureSlots;
	}
	~RemotePasteReservation() { if (acquired) --g_captureSlots; }
};

RemotePasteSnapshot SnapshotRemoteFormats(const std::function<HGLOBAL(RemotePasteFormat)>& read)
{
	RemotePasteSnapshot snapshot;
	for (const auto format : { RemotePasteFormat::Files, RemotePasteFormat::Text, RemotePasteFormat::Png,
		RemotePasteFormat::DibV5, RemotePasteFormat::Dib }) {
		const auto data = read(format);
		if (!data) continue;
		snapshot.format = format;
		if (format != RemotePasteFormat::Text) {
			snapshot.reservation = std::make_shared<RemotePasteReservation>();
			if (!snapshot.reservation->acquired) {
				snapshot.status = Status::Busy;
				return snapshot;
			}
		}
		if (format == RemotePasteFormat::Files) {
			snapshot.status = SnapshotPaths(data, snapshot);
			return snapshot;
		}
		const auto size = ::GlobalSize(data);
		if (size > remote::kMaximumTransferBytes) {
			snapshot.status = Status::TooLarge;
			return snapshot;
		}
		LockedData lock(data);
		if (!lock.data || !size) return snapshot;
		if (format == RemotePasteFormat::Text) {
			const auto* text = static_cast<const wchar_t*>(lock.data);
			const auto capacity = size / sizeof(wchar_t);
			const auto length = wcsnlen_s(text, capacity);
			if (length == capacity) return snapshot;
			const std::wstring_view view(text, length);
			const auto last = view.find_last_not_of(L" \t\r\n");
			if (last == view.npos) continue;
			snapshot.text.assign(view.substr(0, last + 1));
			snapshot.status = Status::Ready;
			return snapshot;
		}
		const auto* first = static_cast<const std::uint8_t*>(lock.data);
		snapshot.bytes.assign(first, first + size);
		snapshot.status = Status::Capturing;
		return snapshot;
	}
	return snapshot;
}

RemotePasteSnapshot SnapshotRemoteDrop(HDROP drop)
{
	return SnapshotRemoteFormats([drop](RemotePasteFormat format) {
		return format == RemotePasteFormat::Files ? reinterpret_cast<HGLOBAL>(drop) : nullptr;
	});
}

static UINT NativeClipboardFormat(RemotePasteFormat format, UINT png) noexcept
{
	switch (format) {
	case RemotePasteFormat::Files: return 0;
	case RemotePasteFormat::Text: return CF_UNICODETEXT;
	case RemotePasteFormat::Png: return png;
	case RemotePasteFormat::DibV5: return CF_DIBV5;
	case RemotePasteFormat::Dib: return CF_DIB;
	}
	return 0;
}

RemotePasteSnapshot SnapshotRemoteClipboard(cxx::WindowMessage::Handle owner)
{
	const auto png = ::RegisterClipboardFormatW(L"PNG");
	if (!::OpenClipboard(owner)) return {};
	struct ClipboardLock {
		~ClipboardLock() { (void)::CloseClipboard(); }
	} clipboard;
	// Explorer also advertises its Windows path as text. A failed file
	// snapshot must never fall through to that rendering.
	if (::IsClipboardFormatAvailable(CF_HDROP)) {
		return SnapshotRemoteDrop(static_cast<HDROP>(::GetClipboardData(CF_HDROP)));
	}
	return SnapshotRemoteFormats([png](RemotePasteFormat format) {
		const auto id = NativeClipboardFormat(format, png);
		return id && ::IsClipboardFormatAvailable(id) ? static_cast<HGLOBAL>(::GetClipboardData(id)) : nullptr;
	});
}

TerminalRemotePaste PrepareRemotePaste(RemotePasteSnapshot snapshot, std::stop_token stop)
{
	TerminalRemotePaste result;
	if (stop.stop_requested()) {
		result.status = Status::Cancelled;
		return result;
	}
	if (snapshot.format == RemotePasteFormat::Text) return result;
	if (snapshot.status != Status::Capturing) {
		result.status = snapshot.status;
		return result;
	}
	if (snapshot.format == RemotePasteFormat::Files) {
		result.status = ReadFiles(snapshot.paths, result.request, stop);
	} else {
		if (snapshot.bytes.empty() || snapshot.bytes.size() > remote::kMaximumTransferBytes) return result;
		ComApartment apartment;
		if (FAILED(apartment.result) && apartment.result != RPC_E_CHANGED_MODE) return result;
		cxx::com_pointer<IWICImagingFactory> factory;
		if (FAILED(factory.CreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER))) return result;
		Bytes png;
		if (snapshot.format == RemotePasteFormat::Png) {
			png = std::move(snapshot.bytes);
			result.status = VerifyPng(factory, png);
		} else {
			result.status = EncodeDib(factory, snapshot.bytes, png, stop);
		}
		if (result.status == Status::Ready) result.request.files.push_back({ L"paste.png", std::move(png) });
	}
	if (stop.stop_requested()) result.status = Status::Cancelled;
	if (result.status != Status::Ready) result.request.files.clear();
	return result;
}

struct RemotePasteCapture::Job {
private:
	friend class RemotePasteCapture;
	std::stop_source stop;
	std::mutex mutex;
	std::shared_ptr<RemotePasteReservation> reservation;
	std::optional<TerminalRemotePaste> completed;
};

TerminalRemotePasteStatus RemotePasteCapture::Start(RemotePasteSnapshot snapshot) noexcept
{
	if (m_job) return Status::Busy;
	if (snapshot.status != Status::Capturing) return snapshot.status;
	return platform::foundation::CallbackBoundary::Invoke([&]() -> Status {
		auto& retirement = workbench::WorkerRetirementService::Instance();
		auto slot = retirement.TryReserve();
		if (!slot) return Status::Busy;
		auto job = std::make_shared<Job>();
		job->reservation = snapshot.reservation;
		std::thread worker([job](RemotePasteSnapshot captured) {
			TerminalRemotePaste result;
			if (!platform::foundation::CallbackBoundary::Try([&] { result = PrepareRemotePaste(std::move(captured), job->stop.get_token()); })) { result.status = Status::Failed; }
			const std::lock_guard lock(job->mutex);
			job->completed.emplace(std::move(result));
		}, std::move(snapshot));
		(void)retirement.Retire(std::move(worker), std::move(*slot), job);
		m_job = std::move(job);
		return Status::Capturing;
	}, [&]() -> Status {
		return Status::Failed;
	});
}

std::optional<TerminalRemotePaste> RemotePasteCapture::Take()
{
	const auto job = m_job;
	if (!job) return std::nullopt;
	const std::lock_guard lock(job->mutex);
	if (!job->completed) return std::nullopt;
	m_job.reset();
	return std::move(job->completed);
}

void RemotePasteCapture::Cancel() noexcept
{
	if (auto job = std::move(m_job)) (void)job->stop.request_stop();
}

} // namespace terminal
