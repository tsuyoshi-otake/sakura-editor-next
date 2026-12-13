/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "remote/session/RemoteProcess.h"

#include <Windows.h>
#include <chrono>
#include <thread>

namespace remote::test {

inline std::wstring FixtureVariable(const wchar_t* name)
{
	const auto size = ::GetEnvironmentVariableW(name, nullptr, 0);
	if (!size || size > 32768) return {};
	std::wstring value(size, L'\0');
	const auto length = ::GetEnvironmentVariableW(name, value.data(), size);
	if (!length || length >= size) return {};
	value.resize(length);
	return value;
}

template<class Predicate>
bool Until(RemoteSession& session, Predicate predicate, std::chrono::seconds duration = std::chrono::seconds(3))
{
	const auto end = std::chrono::steady_clock::now() + duration;
	do {
		session.Poll();
		if (predicate()) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	} while (std::chrono::steady_clock::now() < end);
	return false;
}

inline bool WaitState(RemoteSession& session, RemoteSessionState expected)
{
	return Until(session, [&] { return session.Snapshot().state == expected; });
}

} // namespace remote::test
