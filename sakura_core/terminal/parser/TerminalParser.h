/*! @file */
#pragma once

#include "terminal/parser/TerminalDispatch.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace terminal {

class SakuraTerminalInputAdapter;

class TerminalParser final {
public:
	using ResponseSink = TerminalDispatch::ResponseSink;
	//! A parser used without a protocol writer still tracks the adapter's modes.
	explicit TerminalParser( TerminalModel& model, SakuraTerminalInputAdapter* inputAdapter = nullptr );
	//! The adapter is borrowed. The parser owns the response callback.
	TerminalParser( TerminalModel& model, SakuraTerminalInputAdapter* inputAdapter, ResponseSink responseSink );
	~TerminalParser();
	TerminalParser( const TerminalParser& ) = delete;
	TerminalParser& operator=( const TerminalParser& ) = delete;
	void Feed( std::string_view utf8Bytes );
	void Flush();
	void Reset() noexcept;

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace terminal
