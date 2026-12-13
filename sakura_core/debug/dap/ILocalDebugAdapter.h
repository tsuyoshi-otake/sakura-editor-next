/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "debug/dap/DapSession.h"

namespace debug::dap {

//! Each local session exclusively owns one adapter and its DAP byte stream.
class ILocalDebugAdapter : public IDapByteTransport {
public:
	virtual bool Start() = 0;
	//! Nonblocking. True plus empty data is idle. False is terminal.
	virtual bool Poll(std::string& bytes) = 0;
	[[nodiscard]] virtual std::wstring Error() const = 0;
};

} // namespace debug::dap
