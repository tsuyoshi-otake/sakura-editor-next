/*! @file
 * @brief Local Python debug adapter stdio and process lifetime.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "debug/dap/ILocalDebugAdapter.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace debug::dap {

//! Each Start creates a fresh process tree and private byte stream. Only the
//! host chooses a Python installation; launch.json never chooses the adapter.
//! The session owns framing, handshake deadlines and request completion.
class DebugAdapterProcess final : public ILocalDebugAdapter {
public:
	explicit DebugAdapterProcess(std::wstring pythonPath = {});
	~DebugAdapterProcess() override;
	DebugAdapterProcess(const DebugAdapterProcess&) = delete;
	DebugAdapterProcess& operator=(const DebugAdapterProcess&) = delete;

	[[nodiscard]] bool Start() override;
	[[nodiscard]] bool Start(const std::wstring& absolutePythonPath);
	//! Copies and queues the whole frame or fails the connection.
	[[nodiscard]] bool Send(std::string_view bytes) noexcept override;
	//! Caller-driven progress. True with empty bytes means idle. EOF and
	//! failures return false after any buffered stdout has been delivered.
	[[nodiscard]] bool Poll(std::string& bytes) override;
	void Close() noexcept override;
	[[nodiscard]] std::wstring Error() const override;

private:
	class Connection;
	bool StartLocked(const std::wstring& path);
	bool Fail(const wchar_t* reason) noexcept;

	const std::wstring m_pythonPath;
	std::mutex m_mutex;
	std::unique_ptr<Connection> m_connection;
	// All failure reasons are static literals. Publish the diagnostic after
	// releasing the failed connection so readers never need its I/O lock.
	std::atomic<const wchar_t*> m_error{ L"" };
};

} // namespace debug::dap
