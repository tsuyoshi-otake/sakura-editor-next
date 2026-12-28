// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

enum class TextMeasurementMode
{
    // Uses a method very similar to the official UAX #29 Extended Grapheme Cluster algorithm.
    Graphemes,
    // wcswidth() is a popular method on UNIX to measure text width. It basically treats
    // any zero-width character as a continuation of a preceding non-zero-width character.
    Wcswidth,
    // The old conhost algorithm is UCS-2 based and assigns a minimum width of 1 to all codepoints.
    // It had been extended to support UTF-16 after the introduction of Windows Terminal,
    // but retained the behavior of not supporting zero-width characters.
    Console,
};

// Use the same GraphemeState for successive GraphemeNext calls within one scan.
// Start with a new state after changing the measurement mode as the algorithms
// interpret the saved state differently.
struct GraphemeState
{
    // These are the [out] parameters for GraphemeNext.
    //
    // If a previous call returned false (= reached the end of the string), then on the first call with
    // the next string, beg/len will contain the parts of the grapheme cluster that are found in that
    // new string argument. That's true even if the two strings don't join to form a single cluster.
    // In that case beg/len will simply be an empty string. It basically tells you
    // "Yup, that cluster in the last string was complete after all".
    //
    // However, width will always be updated to represent the width of the current cluster.
    //
    // For instance, if the first string is a narrow emoji and the second one is U+FE0F, the first call will return
    // the emoji with a width of 1, and the second call will return U+FE0F with a width of 2.
    // You know these two belong together because the first call returned false.
    // The total width is not 1+2 but rather just 2.
    const wchar_t* beg = nullptr;
    int len = 0;
    // width will always be between 0 or 2.
    int width = 0;

    // When GraphemeNext returns false at the end of a string, these members
    // tell us whether the cluster joins with the start of the next string.
    // _state is stored ~flipped, so that we can differentiate between it being unset (0) and it being set to 0 (~0 = 255).
    int _state = 0;
    int _last = 0;
};

struct CodepointWidthDetector
{
    static CodepointWidthDetector& Singleton() noexcept;

    // Returns false if the end of the string has been reached.
    bool GraphemeNext(GraphemeState& s, const std::wstring_view& str) const noexcept;

    void Reset(TextMeasurementMode mode) noexcept;

private:
    static bool _graphemeNext(GraphemeState& s, const std::wstring_view& str) noexcept;
    static bool _graphemeNextWcswidth(GraphemeState& s, const std::wstring_view& str) noexcept;
    static bool _graphemeNextConsole(GraphemeState& s, const std::wstring_view& str) noexcept;

    // Ambiguous glyphs are considered narrow by default. See microsoft/terminal#2066.
    static constexpr int _ambiguousWidth = 1;
    TextMeasurementMode _mode = TextMeasurementMode::Graphemes;
};
