/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include <windows.h>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tex {

inline constexpr std::size_t kMaximumPdfBytes = 32U << 20;

enum class Status {
	Ready, InvalidSource, EngineMissing, BuildFailed, TimedOut, Cancelled,
	PdfUnavailable, PdfInvalid, RendererUnavailable,
};

struct Pdf {
	Status status{ Status::PdfUnavailable };
	std::vector<std::uint8_t> bytes{};
	std::wstring detail{};
};

struct Page {
	Status status{ Status::PdfInvalid };
	unsigned number{}, count{}, width{}, height{};
	std::vector<std::uint8_t> bgra{};
};

//! Takes either a Win32 leaf or a decoded POSIX name. Never infer an
//! authority from its spelling. Empty means this is not a TeX source.
[[nodiscard]] std::wstring PdfName(std::wstring_view source);

//! Explicit local operations only. Compile in a fresh output directory,
//! collect this build's PDF and leave adjacent files untouched.
[[nodiscard]] Pdf LoadLocal(std::wstring_view source, bool build, HANDLE cancel);

//! Worker thread only. A page is always decoded from the caller's snapshot.
[[nodiscard]] Page RenderPage(std::span<const std::uint8_t> bytes, unsigned page, HANDLE cancel);

} // namespace tex
