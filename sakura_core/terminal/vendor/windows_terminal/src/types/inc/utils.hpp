/*++
Copyright (c) Microsoft Corporation

Module Name:
- utils.hpp

Abstract:
- Helpful cross-lib utilities

Author(s):
- Mike Griese (migrie) 12-Jun-2018
--*/

#pragma once

namespace Microsoft::Console::Utils
{
    struct Pipe
    {
        wil::unique_hfile server;
        wil::unique_hfile client;
    };

    // Function Description:
    // - Returns -1, 0 or +1 to indicate the sign of the passed-in value.
    template<typename T>
    constexpr int Sign(T val) noexcept
    {
        return (T{ 0 } < val) - (val < T{ 0 });
    }

    bool IsValidHandle(const HANDLE handle) noexcept;
    bool HandleWantsOverlappedIo(HANDLE handle) noexcept;
    Pipe CreatePipe(DWORD bufferSize);
    Pipe CreateOverlappedPipe(DWORD openMode, DWORD bufferSize);
    HRESULT GetOverlappedResultSameThread(const OVERLAPPED* overlapped, DWORD* bytesTransferred) noexcept;

    std::wstring GuidToString(const GUID& guid);
    std::wstring GuidToPlainString(const GUID& guid);
    GUID GuidFromString(_Null_terminated_ const wchar_t* str);
    GUID GuidFromPlainString(_Null_terminated_ const wchar_t* str);
    GUID CreateGuid();

    std::string ColorToHexString(const til::color color);
    til::color ColorFromHexString(const std::string_view wstr);
    std::optional<til::color> ColorFromXTermColor(const std::wstring_view wstr) noexcept;
    std::optional<til::color> ColorFromXParseColorSpec(const std::wstring_view wstr) noexcept;
    til::color ColorFromHLS(const int h, const int l, const int s) noexcept;
    std::tuple<int, int, int> ColorToHLS(const til::color color) noexcept;
    til::color ColorFromRGB100(const int r, const int g, const int b) noexcept;
    std::tuple<int, int, int> ColorToRGB100(const til::color color) noexcept;

    bool HexToUint(const wchar_t wch, unsigned int& value) noexcept;
    bool StringToUint(const std::wstring_view wstr, unsigned int& value);
    std::vector<std::wstring_view> SplitString(const std::wstring_view wstr, const wchar_t delimiter) noexcept;

    // The imported parser/input subset has no FilterStringForPaste implementation
    // or callers. Its FilterOption flags and operators belong to the omitted
    // paste API. Sakura owns clipboard input in EncodeTerminalClipboardPaste.

    constexpr uint16_t EndianSwap(uint16_t value)
    {
        return (value & 0xFF00) >> 8 |
               (value & 0x00FF) << 8;
    }

    constexpr uint32_t EndianSwap(uint32_t value)
    {
        return (value & 0xFF000000) >> 24 |
               (value & 0x00FF0000) >> 8 |
               (value & 0x0000FF00) << 8 |
               (value & 0x000000FF) << 24;
    }

    constexpr unsigned long EndianSwap(unsigned long value)
    {
        return gsl::narrow_cast<unsigned long>(EndianSwap(gsl::narrow_cast<uint32_t>(value)));
    }

    constexpr GUID EndianSwap(GUID value)
    {
        value.Data1 = EndianSwap(value.Data1);
        value.Data2 = EndianSwap(value.Data2);
        value.Data3 = EndianSwap(value.Data3);
        return value;
    }

    GUID CreateV5Uuid(const GUID& namespaceGuid, const std::span<const std::byte> name);

    bool CanUwpDragDrop();
    bool IsRunningElevated();

    // This function is only ever used by the ConPTY connection in
    // TerminalConnection. However, that library does not have a good system of
    // tests set up. Since this function has a plethora of edge cases that would
    // be beneficial to have tests for, we're hosting it in this lib, so it can
    // be easily tested.
    std::tuple<std::wstring, std::wstring> MangleStartingDirectoryForWSL(std::wstring_view commandLine,
                                                                         std::wstring_view startingDirectory);

    // Similar to MangleStartingDirectoryForWSL, this function is only ever used
    // in TerminalPage::_PasteFromClipboardHandler, but putting it here makes
    // testing easier.
    std::wstring_view TrimPaste(std::wstring_view textView) noexcept;

    const wchar_t* FindActionableControlCharacter(const wchar_t* beg, const size_t len) noexcept;

    bool IsValidDirectory(const wchar_t* path) noexcept;

    // Same deal, but in TerminalPage::_evaluatePathForCwd
    std::wstring EvaluateStartingDirectory(std::wstring_view cwd, std::wstring_view startingDirectory);

    bool IsWindows11() noexcept;

    bool IsLikelyToBeEmojiOrSymbolIcon(std::wstring_view text) noexcept;
}
