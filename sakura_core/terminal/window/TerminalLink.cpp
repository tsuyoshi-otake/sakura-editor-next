/*! @file */
#include "StdAfx.h"
#include "terminal/presentation/TerminalLink.h"
#include "terminal/model/TerminalReflow.h"

#include <algorithm>
#include <string_view>
#include <vector>

namespace terminal {
namespace {

bool IsDelimiter( wchar_t ch ) noexcept
{
	return ch <= L' ' || (ch >= 0x7f && ch <= 0x9f) ||
		std::wstring_view(L"\"'`<>\\|\u00a0\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008\u2009\u200a\u2028\u2029\u202f\u205f\u3000\u3001\u3002\u300c\u300d\u2018\u2019\u201c\u201d").find(ch) != std::wstring_view::npos;
}

bool StartsWith( std::wstring_view text, std::wstring_view prefix ) noexcept
{
	if( text.size() < prefix.size() ) return false;
	for( std::size_t i = 0; i < prefix.size(); ++i ) {
		const auto ch = text[i] >= L'A' && text[i] <= L'Z' ? text[i] + (L'a' - L'A') : text[i];
		if( ch != prefix[i] ) return false;
	}
	return true;
}

bool IsWordCharacter( wchar_t ch ) noexcept
{
	return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') ||
		(ch >= L'0' && ch <= L'9') || ch == L'_';
}

} // namespace

std::optional<std::wstring> ResolveRemoteTerminalWebLink(
	std::wstring_view uri, const TerminalRemotePortResolver& resolve )
{
	const bool secure = StartsWith(uri, L"https://");
	if( (!secure && !StartsWith(uri, L"http://")) || uri.size() > kTerminalLinkScanLimit
		|| std::any_of(uri.begin(), uri.end(), IsDelimiter) ) return std::nullopt;
	const auto prefix = secure ? 8u : 7u;
	const auto tail = uri.substr(prefix);
	const auto authority = tail.substr(0, tail.find_first_of(L"/?#"));
	const auto colon = authority.find(L':');
	auto host = std::wstring(authority.substr(0, colon));
	// Reject userinfo, percent-escaped hosts, non-ASCII lookalikes, and IPv6
	// literals. No ::1 mapping can be inferred from an IPv4-only lease.
	for( auto& ch : host ) {
		if( ch >= L'A' && ch <= L'Z' ) ch = static_cast<wchar_t>(ch + (L'a' - L'A'));
		if( !(ch >= L'a' && ch <= L'z') && !(ch >= L'0' && ch <= L'9')
			&& ch != L'.' && ch != L'-' ) return std::nullopt;
	}
	if( host.ends_with(L'.') ) host.pop_back();
	if( host.empty() || host.front() == L'.' || host.back() == L'.' || host.find(L"..") != host.npos ) {
		return std::nullopt;
	}
	auto number = [](std::wstring_view text, unsigned maxValue) -> std::optional<unsigned> {
		if( text.empty() || text.size() > 5 ) return std::nullopt;
		unsigned value{};
		for( auto ch : text ) {
			if( ch < L'0' || ch > L'9' ) return std::nullopt;
			value = value * 10 + (ch - L'0');
			if( value > maxValue ) return std::nullopt;
		}
		return value;
	};
	const auto port = colon == authority.npos ? std::optional(secure ? 443u : 80u)
		: number(authority.substr(colon + 1), 65535);
	if( !port || !*port ) return std::nullopt;
	if( host == L"localhost" || host == L"127.0.0.1" ) {
		if( !resolve ) return std::nullopt;
		const auto mapped = resolve(static_cast<std::uint16_t>(*port));
		if( !mapped || !*mapped ) return std::nullopt;
		return std::wstring(uri.substr(0, prefix)) + L"127.0.0.1:" + std::to_wstring(*mapped)
			+ std::wstring(tail.substr(authority.size()));
	}
	if( host.ends_with(L".localhost") ) return std::nullopt;
	// Browsers accept abbreviated, octal, hex and integer IPv4 spellings.
	// Only canonical dotted decimal is safe for a numeric host.
	const auto last = std::wstring_view(host).substr(host.rfind(L'.') + 1);
	if( last.starts_with(L"0x") || std::all_of(last.begin(), last.end(), [](wchar_t c) {
		return c >= L'0' && c <= L'9';
	}) ) {
		auto remaining = std::wstring_view(host);
		for( int i = 0; i < 4; ++i ) {
			const auto end = remaining.find(L'.');
			if( (end == remaining.npos) != (i == 3) ) return std::nullopt;
			const auto part = remaining.substr(0, end);
			const auto value = number(part, 255);
			if( !value || (part.size() > 1 && part.front() == L'0') ||
				(i == 0 && (*value == 0 || *value == 127)) ) return std::nullopt;
			if( i != 3 ) remaining.remove_prefix(end + 1);
		}
	}
	return std::wstring(uri);
}

std::optional<TerminalWebLink> DetectTerminalWebLink( const TerminalModel& model, TerminalSelectionPoint point )
{
	const auto* clickedRow = GetTerminalRow(model, point.row);
	if( !clickedRow || point.column >= clickedRow->Columns() ) return std::nullopt;
	while( point.column > 0 && clickedRow->CellAt(point.column).continuation ) --point.column;
	auto firstRow = point.row;
	std::size_t inspected = 0;
	while( firstRow > 0 ) {
		const auto* previous = GetTerminalRow(model, firstRow - 1);
		if( !previous || !previous->Wrapped() ) break;
		if( ++inspected > kTerminalLinkScanLimit ) return std::nullopt;
		--firstRow;
	}

	std::wstring text;
	std::vector<TerminalSelectionPoint> positions;
	std::optional<std::size_t> clickedOffset;
	inspected = 0;
	for( auto rowIndex = firstRow; ; ++rowIndex ) {
		const auto* row = GetTerminalRow(model, rowIndex);
		if( !row || row->Columns() > kTerminalLinkScanLimit - inspected ) return std::nullopt;
		inspected += row->Columns();
		// A wrapped row joins up to its last written cell (R5): the gap a
		// wide cell leaves at the right edge does not reach the URI text.
		const auto end = row->Wrapped() ? TerminalRowWrittenEnd(*row) : row->Columns();
		for( std::size_t column = 0; column < end; ++column ) {
			const auto& cell = row->CellAt(column);
			if( cell.continuation ) continue;
			const auto cellText = cell.Text().empty() ? std::wstring_view(L" ") : cell.Text();
			if( cellText.size() > kTerminalLinkScanLimit - text.size() ) return std::nullopt;
			if( point == TerminalSelectionPoint{ rowIndex, column } ) clickedOffset = text.size();
			text.append(cellText);
			positions.insert(positions.end(), cellText.size(), { rowIndex, column });
		}
		if( !row->Wrapped() ) break;
		// Even a malformed chain of empty rows has a fixed work bound.
		if( rowIndex - firstRow >= kTerminalLinkScanLimit ) return std::nullopt;
	}
	if( !clickedOffset ) return std::nullopt;

	for( std::size_t begin = 0; begin < text.size(); ++begin ) {
		const auto remaining = std::wstring_view(text).substr(begin);
		const auto prefixLength = StartsWith(remaining, L"https://") ? 8U : StartsWith(remaining, L"http://") ? 7U : 0U;
		if( prefixLength == 0 || (begin > 0 && IsWordCharacter(text[begin - 1])) ) continue;
		auto end = begin + prefixLength;
		int parentheses = 0, brackets = 0, braces = 0;
		for( ; end < text.size() && !IsDelimiter(text[end]); ++end ) {
			const auto ch = text[end];
			if( ch == L'(' ) ++parentheses;
			else if( ch == L')' && --parentheses < 0 ) break;
			else if( ch == L'[' ) ++brackets;
			else if( ch == L']' && --brackets < 0 ) break;
			else if( ch == L'{' ) ++braces;
			else if( ch == L'}' && --braces < 0 ) break;
		}
		while( end > begin + prefixLength && std::wstring_view(L".,;:!?").find(text[end - 1]) != std::wstring_view::npos ) --end;
		const auto uri = std::wstring_view(text).substr(begin, end - begin);
		const auto authority = uri.substr(prefixLength, uri.find_first_of(L"/?#", prefixLength) - prefixLength);
		const bool supported = !authority.empty() && authority.front() != L':' && authority != L".";
		if( supported && *clickedOffset >= begin && *clickedOffset < end ) {
			auto last = positions[end - 1];
			const auto* lastRow = GetTerminalRow(model, last.row);
			last.column += std::max<std::size_t>(1, lastRow->CellAt(last.column).width);
			return TerminalWebLink{ std::wstring(uri), positions[begin], last };
		}
		begin = std::max(begin, end - 1);
	}
	return std::nullopt;
}

} // namespace terminal
