/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "debug/runtime/LocalDebugService.h"

#include "debug/dap/DebugAdapterProcess.h"
#include "debug/runtime/LocalDebugSession.h"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <utility>

namespace debug::runtime {

struct LocalDebugService::Impl {
	explicit Impl(AdapterFactory factory) : create(std::move(factory)) {}

	bool Reject(std::wstring reason)
	{
		message = std::move(reason);
		changed = true;
		return false;
	}

	bool Start(LocalDebugLaunch launch)
	{
		// A restart gets an independent connection even for the same configuration.
		if (closed || !create || sequence == (std::numeric_limits<std::uint64_t>::max)()) return false;
		if (sessions.size() >= 8) {
			const auto retired = std::ranges::find_if(sessions, [](const auto& item) { return item->Terminal(); });
			if (retired == sessions.end()) return Reject(L"Stop a debug session before starting another.");
			if (active == retired->get()) active = nullptr;
			sessions.erase(retired);
		}
		auto adapter = create();
		if (!adapter) return Reject(L"Python debug adapter is unavailable.");
		auto session = std::make_unique<LocalDebugSession>(++sequence, std::move(launch), std::move(adapter), points);
		sessions.push_back(std::move(session));
		active = sessions.back().get();
		message.clear();
		changed = true;
		return active->Start();
	}

private:
	friend class LocalDebugService;
	AdapterFactory create;
	DebugBreakpoints points;
	std::vector<std::unique_ptr<LocalDebugSession>> sessions;
	LocalDebugSession* active{};
	std::uint64_t sequence{};
	std::wstring message;
	bool closed{};
	bool changed{};
};

LocalDebugService::LocalDebugService() : LocalDebugService(std::wstring{}) {}

LocalDebugService::LocalDebugService(std::wstring pythonPath)
	: LocalDebugService([path = std::move(pythonPath)] { return std::make_unique<dap::DebugAdapterProcess>(path); })
{
}

LocalDebugService::LocalDebugService(AdapterFactory createAdapter)
	: m_impl(std::make_unique<Impl>(std::move(createAdapter)))
{
}

LocalDebugService::~LocalDebugService()
{
	Shutdown();
}

bool LocalDebugService::Start(const launch::LaunchConfiguration& configuration, std::wstring workspaceFolder,
	std::wstring activeFile)
{
	if (m_impl->closed) return false;
	std::wstring error;
	auto launch = ResolveLocalDebugLaunch(configuration, workspaceFolder, activeFile, error);
	if (!launch) return m_impl->Reject(std::move(error));
	return m_impl->Start(std::move(*launch));
}

bool LocalDebugService::Poll()
{
	bool changed = std::exchange(m_impl->changed, false);
	for (auto& session : m_impl->sessions) {
		if (session->Poll()) changed = true;
	}
	return changed;
}

bool LocalDebugService::NeedsPolling() const noexcept
{
	return std::ranges::any_of(m_impl->sessions, [](const auto& session) { return !session->Terminal(); });
}

LocalDebugState LocalDebugService::State() const noexcept
{
	return m_impl->active ? m_impl->active->Info().state : LocalDebugState::Idle;
}

bool LocalDebugService::ToggleBreakpoint(std::wstring path, int line)
{
	if (m_impl->closed) return false;
	if (!IsLocalSourcePath(path) || line < 1) return m_impl->Reject(L"Choose a line in a saved local file.");
	path = std::filesystem::path(path).lexically_normal().native();
	auto& points = m_impl->points;
	const auto entry = std::ranges::find_if(points, [&](const auto& item) {
		return ::CompareStringOrdinal(item.first.c_str(), -1, path.c_str(), -1, TRUE) == CSTR_EQUAL;
	});
	if (entry != points.end()) path = entry->first;
	if (entry == points.end() && points.size() >= 64) return m_impl->Reject(L"Too many breakpoint files.");
	auto& lines = points[path];
	if (!lines.erase(line)) {
		if (lines.size() >= 256) return m_impl->Reject(L"Too many breakpoints in this file.");
		lines.insert(line);
	}
	if (lines.empty()) points.erase(path);
	m_impl->changed = true;
	m_impl->message.clear();
	for (auto& session : m_impl->sessions) session->UpdateBreakpoints(path);
	return true;
}

bool LocalDebugService::SelectSession(std::uint64_t id)
{
	if (m_impl->closed) return false;
	const auto& sessions = m_impl->sessions;
	const auto selected = std::ranges::find(sessions, id, [](const auto& session) { return session->Info().id; });
	if (selected == sessions.end()) return false;
	m_impl->active = selected->get();
	m_impl->message.clear();
	m_impl->changed = true;
	return true;
}

bool LocalDebugService::SelectFrame(std::int64_t id)
{
	return m_impl->active && m_impl->active->SelectFrame(id);
}

bool LocalDebugService::Continue()
{
	return m_impl->active && m_impl->active->Continue();
}

bool LocalDebugService::Stop()
{
	return m_impl->active && m_impl->active->Stop();
}

bool LocalDebugService::Restart()
{
	if (!m_impl->active || m_impl->closed) return false;
	auto launch = m_impl->active->Launch();
	m_impl->active->Shutdown();
	return m_impl->Start(std::move(launch));
}

bool LocalDebugService::Evaluate(std::wstring expression)
{
	return m_impl->active && m_impl->active->Evaluate(std::move(expression));
}

void LocalDebugService::Shutdown() noexcept
{
	if (m_impl->closed) return;
	m_impl->closed = true;
	for (auto& session : m_impl->sessions) session->Shutdown();
}

LocalDebugSnapshot LocalDebugService::Snapshot() const
{
	LocalDebugSnapshot result;
	for (const auto& session : m_impl->sessions) result.sessions.push_back(session->Info());
	for (const auto& [path, lines] : m_impl->points) {
		for (const auto line : lines) result.breakpoints.push_back({ path, line });
	}
	if (m_impl->active) m_impl->active->Project(result);
	if (!m_impl->message.empty()) result.diagnostic = m_impl->message;
	return result;
}

} // namespace debug::runtime
