/*! @file */
#include "WindowsTerminalCompat.h"

#include "../src/terminal/types/inc/utils.hpp"

namespace Microsoft::Console::Utils {

const wchar_t* FindActionableControlCharacter( const wchar_t* begin, const std::size_t length ) noexcept
{
	const auto* current = begin;
	const auto* const end = begin + length;
	for( ; current < end; ++current ) {
		const auto value = static_cast<unsigned int>(*current);
		if( value <= 0x1f || (value >= 0x7f && value <= 0x9f) ) break;
	}
	return current;
}

} // namespace Microsoft::Console::Utils
