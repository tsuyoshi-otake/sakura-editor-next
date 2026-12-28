/*!	@file
	@brief OLE Type wrapper

	@author 鬼
	@date 2003.0221
*/
/*
	Copyright (C) 2003, 鬼, Moca
	Copyright (C) 2018-2022, Sakura Editor Organization

	This source code is designed for sakura editor.
	Please contact the copyright holder to use this code for other purpose.

*/
#ifndef SAKURA_OLETYPES_035185FF_696C_4427_A550_9EA1EDF22BD4_H_
#define SAKURA_OLETYPES_035185FF_696C_4427_A550_9EA1EDF22BD4_H_
#pragma once

#include <string>
#include <Windows.h>
#include <OleAuto.h>

/*! BSTRのWrapper class

	データ構造はBSTRと互換性あり
*/
struct SysString
{
	BSTR Data;

	SysString() noexcept : Data(nullptr) {}
	SysString(const SysString& source) : SysString(source.Data, ::SysStringLen(source.Data)) {}
	explicit SysString(BSTR& source) : SysString(source, ::SysStringLen(source)) {}
	SysString(const wchar_t* text, size_t length) : Data(::SysAllocStringLen(text, static_cast<UINT>(length))) {}
	SysString(const char* text, size_t length)
	{
		std::wstring buf(length, L'\0');
		const int converted = ::MultiByteToWideChar(CP_ACP, 0, text, static_cast<int>(length),
			buf.data(), static_cast<int>(length));
		Data = ::SysAllocStringLen(buf.data(), converted);
	}
	~SysString() { ::SysFreeString(Data); }
	SysString& operator=(const SysString& source)
	{
		if (this != &source) {
			SysString copy(source);
			std::swap(Data, copy.Data);
		}
		return *this;
	}
	int Length() const noexcept { return static_cast<int>(::SysStringLen(Data)); }
	std::string ToAnsi() const
	{
		const int length = Length();
		if (!length) return {};
		const int bytes = ::WideCharToMultiByte(CP_ACP, 0, Data, length, nullptr, 0, nullptr, nullptr);
		if (!bytes) return {};
		std::string result(bytes, '\0');
		if (::WideCharToMultiByte(CP_ACP, 0, Data, length, result.data(), bytes, nullptr, nullptr) != bytes) return {};
		return result;
	}
	void GetW(std::wstring* str) const
	{
		str->assign(Data ? Data : L"", ::SysStringLen(Data));
	}
};

/*! VARIANTのWrapper class

	データ構造はVARIANTと互換性あり
*/
struct Variant
{
	VARIANT Data;

	//! VT_BSTR 変換後の読み取り専用文字列。次の変換・破棄まで有効。
	[[nodiscard]] const wchar_t* StringValue() const noexcept
	{
		return Data.vt == VT_BSTR && Data.bstrVal ? Data.bstrVal : L"";
	}
	Variant() noexcept { ::VariantInit(&Data); }
	Variant(Variant& source) : Variant(source.Data) {}
	// VariantCopyInd clears its destination before copying, including VT_BYREF inputs.
	explicit Variant(VARIANT& source) : Variant() { ::VariantCopyInd(&Data, &source); }
	~Variant() { ::VariantClear(&Data); }
	Variant& operator=(Variant& source)
	{
		if (this != &source) ::VariantCopyInd(&Data, &source.Data);
		return *this;
	}
	/*! SysStringをVariantにセットする
	
		セット後、SysStringの方は中身がNULLになる。
	*/
	void Receive(SysString &Source)
	{
		::VariantClear(&Data); 
		Data.vt = VT_BSTR; 
		Data.bstrVal = Source.Data; 
		Source.Data = nullptr; 
	}

	// 2003.06.25 Moca
	// intを戻り値として返す場合に対応
	int Receive(int i)
	{
		::VariantClear(&Data); 
		Data.vt = VT_I4;
		return Data.lVal = i;
	}
};
// Wrap requires the native layout on both 32-bit and 64-bit builds.
static_assert(sizeof(SysString) == sizeof(BSTR) && alignof(SysString) == alignof(BSTR));
static_assert(sizeof(Variant) == sizeof(VARIANT) && alignof(Variant) == alignof(VARIANT));

inline Variant* Wrap(VARIANT *Value)
{
	return reinterpret_cast<Variant*>(Value);
}

inline SysString* Wrap(BSTR *Value)
{
	return reinterpret_cast<SysString*>(Value);
}
#endif /* SAKURA_OLETYPES_035185FF_696C_4427_A550_9EA1EDF22BD4_H_ */
