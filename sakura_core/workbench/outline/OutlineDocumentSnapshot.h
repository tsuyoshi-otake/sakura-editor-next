/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#pragma once

#include "workbench/outline/OutlineViewLifecycle.h"

#include <cstddef>
#include <exception>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::outline {

//! Immutable input captured on the editor thread for built-in Outline parsing.
//!
//! The object is populated before it is published as a shared_ptr<const ...>.
//! Nothing in this value refers back to CEditDoc, CDocLine, CLayout, a window, or
//! process-global settings.  Logical positions are returned by the worker;
//! native layout/control work remains on the editor thread.
struct OutlineDocumentSnapshot final {
	// Presentation strings and settings belong to the same document version
	// as the captured text. Workers never read LS() or global settings.
	struct Metadata final {
		const OutlineDocumentVersion documentVersion{};
		const std::wstring filePath{};
		const bool extendedLineDelimiters = false;
		const std::wstring cppAnonymousName{};
		const std::wstring cppDefinitionPosition{};
		const std::wstring javaDefinitionPosition{};
		const std::map<int, std::wstring> appendText{};
	};

	struct LineSpan final {
		const std::size_t offset;
		const std::size_t length;
	};

	OutlineDocumentSnapshot() = default;
	explicit OutlineDocumentSnapshot( const Metadata& source, std::wstring textWithEol = {},
		std::vector<LineSpan> lines = {} )
		: metadata(source), m_text(std::move(textWithEol)), m_lines(std::move(lines)) {}

	const Metadata metadata{};

	[[nodiscard]] bool ReserveLines( std::size_t count )
	{
		if( count > MaxLogical || count > m_lines.max_size() ) return false;
		m_lines.reserve(count);
		return true;
	}

	//! Append a logical line and its NUL separator before publication. No index
	//! is published until all the text is owned, even on allocation failure.
	[[nodiscard]] bool AppendLine( std::wstring_view line )
	{
		const auto offset = m_text.size();
		if( line.size() > MaxLogical || line.size() >= m_text.max_size() - offset
			|| m_lines.size() >= MaxLogical || m_lines.size() == m_lines.max_size() ) return false;
		try {
			if( !line.empty() ) m_text.append(line.data(), line.size());
			m_text.push_back(L'\0');
			m_lines.push_back({ offset, line.size() });
		}
		catch( const std::exception& ) {
			m_text.resize(offset);
			throw;
		}
		return true;
	}

	//! The result includes any EOL and is NUL-terminated, including empty
	//! lines. The view remains valid until the next append or destruction.
	[[nodiscard]] std::optional<std::wstring_view> Line( std::size_t index ) const noexcept
	{
		if( index >= m_lines.size() ) return std::nullopt;
		const auto& span = m_lines[index];
		// Subtract first: even malformed offsets and lengths cannot wrap.
		if( span.length > MaxLogical || span.offset >= m_text.size()
			|| span.length >= m_text.size() - span.offset
			|| m_text[span.offset + span.length] != L'\0' ) return std::nullopt;
		return std::wstring_view(m_text.data() + span.offset, span.length);
	}

	[[nodiscard]] bool IsValid() const noexcept
	{
		if( !metadata.documentVersion.IsValid() || m_lines.size() > MaxLogical ) return false;
		for( std::size_t index = 0; index < m_lines.size(); ++index ) {
			if( !Line(index) ) return false;
		}
		return true;
	}

	[[nodiscard]] int LineCount() const noexcept
	{
		return m_lines.size() <= MaxLogical ? static_cast<int>(m_lines.size()) : 0;
	}

private:
	static constexpr auto MaxLogical = static_cast<std::size_t>((std::numeric_limits<int>::max)());
	std::wstring m_text;
	std::vector<LineSpan> m_lines;
};

} // namespace workbench::outline
