/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "tex/TexDocument.h"

#if defined(_MSC_VER) && __has_include(<winrt/Windows.Data.Pdf.h>)
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Graphics.Imaging.h>

#include <algorithm>
#include <chrono>
#include <cmath>

#pragma comment(lib, "windowsapp.lib")

namespace tex {
namespace {

using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Storage::Streams;
using namespace winrt::Windows::Data::Pdf;
using namespace winrt::Windows::Graphics::Imaging;

class Deadline final {
public:
	explicit Deadline(HANDLE cancel) : m_cancel(cancel) {}

	template<class Operation>
	auto Await(Operation operation) const
	{
		while (operation.Status() == AsyncStatus::Started) {
			const bool timedOut = Clock::now() >= m_deadline;
			if (timedOut || (m_cancel && ::WaitForSingleObject(m_cancel, 20) != WAIT_TIMEOUT)) {
				operation.Cancel();
				throw timedOut ? Status::TimedOut : Status::Cancelled;
			}
			if (!m_cancel) ::Sleep(20);
		}
		return operation.GetResults();
	}

private:
	using Clock = std::chrono::steady_clock;
	HANDLE m_cancel;
	Clock::time_point m_deadline = Clock::now() + std::chrono::seconds(20);
};

Page Decode(std::span<const std::uint8_t> bytes, unsigned number, HANDLE cancel)
{
	const Deadline deadline(cancel);
	InMemoryRandomAccessStream stream;
	DataWriter writer(stream);
	writer.WriteBytes(winrt::array_view<const std::uint8_t>(bytes.data(), bytes.data() + bytes.size()));
	if (deadline.Await(writer.StoreAsync()) != bytes.size()) return {};
	writer.DetachStream();
	stream.Seek(0);
	auto document = deadline.Await(PdfDocument::LoadFromStreamAsync(stream));
	const auto count = document.PageCount();
	if (!count || count > 4096 || number >= count || document.IsPasswordProtected()) return {};
	auto page = document.GetPage(number);
	const auto size = page.Size();
	if (!(size.Width > 0 && size.Height > 0 && std::isfinite(size.Width) && std::isfinite(size.Height))) return {};
	const double scale = 1920.0 / std::max(size.Width, size.Height);
	PdfPageRenderOptions options;
	options.DestinationWidth(static_cast<unsigned>(std::max(1.0, size.Width * scale)));
	options.DestinationHeight(static_cast<unsigned>(std::max(1.0, size.Height * scale)));
	InMemoryRandomAccessStream image;
	deadline.Await(page.RenderToStreamAsync(image, options));
	page.Close();
	image.Seek(0);
	auto decoder = deadline.Await(BitmapDecoder::CreateAsync(image));
	const auto width = decoder.PixelWidth(), height = decoder.PixelHeight();
	if (!width || !height || width > 1920 || height > 1920) return {};
	auto pixels = deadline.Await(decoder.GetPixelDataAsync(BitmapPixelFormat::Bgra8, BitmapAlphaMode::Ignore,
		BitmapTransform{}, ExifOrientationMode::IgnoreExifOrientation, ColorManagementMode::DoNotColorManage));
	auto data = pixels.DetachPixelData();
	if (data.size() != 4ULL * width * height) return {};
	return { Status::Ready, number, count, width, height, { data.begin(), data.end() } };
}

} // namespace

Page RenderPage(std::span<const std::uint8_t> bytes, unsigned number, HANDLE cancel)
{
	if (bytes.empty() || bytes.size() > kMaximumPdfBytes) return {};
	if (cancel && ::WaitForSingleObject(cancel, 0) != WAIT_TIMEOUT) return { Status::Cancelled };
	return platform::foundation::CallbackBoundary::Invoke([&]() -> Page {
		try {
			winrt::init_apartment(winrt::apartment_type::multi_threaded);
			struct Apartment {
				~Apartment()
				{
					// Decode has released its pages and streams. Let COM ask unused
					// servers to drop their devices while the graphics driver is
					// still alive. Preserve COM's normal delay for unloading DLLs.
					::CoFreeUnusedLibraries();
					winrt::uninit_apartment();
				}
			} apartment;
			return Decode(bytes, number, cancel);
		} catch (Status error) {
			return { error };
		} catch (const winrt::hresult_error& failure) {
			if (failure.code() == REGDB_E_CLASSNOTREG) return { Status::RendererUnavailable };
			return {};
		}
	}, [&]() -> Page {
		return {};
	});
}

} // namespace tex
#else
tex::Page tex::RenderPage(std::span<const std::uint8_t>, unsigned, HANDLE)
{
	return { Status::RendererUnavailable };
}
#endif
