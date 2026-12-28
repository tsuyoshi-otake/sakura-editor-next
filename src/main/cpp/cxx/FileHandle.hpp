/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <Windows.h>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>

#include "cxx/ResourceHolder.hpp"

namespace cxx {

//! Transfer a CreateFile result to a unique owner. CloseHandle must never
//! receive INVALID_HANDLE_VALUE, including on a failed assertion or early exit.
[[nodiscard]] inline ResourceHolder<&::CloseHandle> AdoptFileHandle(HANDLE file) noexcept
{
	return ResourceHolder<&::CloseHandle>{ file == INVALID_HANDLE_VALUE ? nullptr : file };
}

} // namespace cxx
