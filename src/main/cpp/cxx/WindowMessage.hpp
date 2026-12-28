/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include <Windows.h>
#include <type_traits>

namespace cxx {

//! Types and conversions at a native message boundary. Derive the ABI from
//! the SDK, including target bitness. Never transfer ownership through a cast.
class WindowMessage final {
public:
	// Cppcheck 2.22 misreads methods taking a nested using + decltype
	// alias as data members. Keep the same SDK-derived types via typedef.
	typedef decltype(MSG::hwnd) Handle;
	typedef decltype(MSG::wParam) Word;
	typedef decltype(MSG::lParam) Long;

	template<class T>
	[[nodiscard]] static Word ToWord(T value) noexcept
	{
		return Encode<Word>(value);
	}

	template<class T>
	[[nodiscard]] static Long ToLong(T value) noexcept
	{
		return Encode<Long>(value);
	}

	//! For WS_CHILD only, CreateWindowEx interprets the menu argument as a
	//! control id. Widen signed ids (including -1) before the ABI conversion.
	[[nodiscard]] static HMENU ChildId(int id) noexcept
	{
		static_assert(sizeof(INT_PTR) == sizeof(HMENU));
		return reinterpret_cast<HMENU>(static_cast<INT_PTR>(id));
	}

	//! Send synchronously. Payload pointers and returned handles are borrowed.
	//! Use bool only for zero/nonzero replies. Signed error codes and packed
	//! values must keep their message-specific result type.
	template<class Result = LRESULT, class W = Word, class L = Long>
	static Result Send(Handle window, UINT message, W word = {}, L param = {})
	{
		const auto reply = ::SendMessageW(window, message, ToWord(word), ToLong(param));
		if constexpr (std::is_void_v<Result>) {
			return;
		} else if constexpr (std::is_pointer_v<Result>) {
			using Pointee = std::remove_pointer_t<Result>;
			static_assert(sizeof(Pointee*) == sizeof(reply));
			return reinterpret_cast<Result>(reply);
		} else if constexpr (std::is_same_v<Result, bool>) {
			return reply != 0;
		} else {
			static_assert(std::is_integral_v<Result> || std::is_enum_v<Result>);
			return static_cast<Result>(reply);
		}
	}

	//! Decode only a message or macro operand defined as a UTF-16 pointer.
	//! The sender retains the buffer until synchronous dispatch returns.
	//! The operand may be null or carry embedded NULs with a separate length.
	[[nodiscard]] static const wchar_t* BorrowedText(Long value) noexcept
	{
		static_assert(sizeof(Long) == sizeof(const wchar_t*));
		return value == 0 ? nullptr : reinterpret_cast<const wchar_t*>(value);
	}

	template<class T> requires std::is_integral_v<T>
	[[nodiscard]] static Handle Sender(T value) noexcept
	{
		static_assert(sizeof(T) == sizeof(Handle));
		return reinterpret_cast<Handle>(value);
	}

private:
	template<class Param, class T>
	static Param Encode(T value) noexcept
	{
		if constexpr (std::is_pointer_v<T>) return reinterpret_cast<Param>(value);
		else if constexpr (std::is_null_pointer_v<T>) return 0;
		else {
			static_assert(std::is_integral_v<T> || std::is_enum_v<T>);
			return static_cast<Param>(value);
		}
	}
};

} // namespace cxx
