/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "remote/tasks/RemoteTaskWorkspace.h"
#include "remote/identity/RemoteIdentity.h"
#include "remote/files/RemoteFiles.h"
#include "workbench/tasks/RuntimeTaskTerminalSessionFactory.h"
#include "workbench/tasks/TaskProblemCollector.h"

namespace remote {
namespace tasks = workbench::tasks;

// A terminal observer can still be publishing after a run is marked
// exited. Its generation book shares ownership of these two sinks, so the
// last delivery can finish without retaining the session or the HWND.
struct RemoteTaskWorkspace::Projection {
private:
	friend class RemoteTaskWorkspace;
	workbench::problems::MarkerService markers;
	workbench::output::OutputService output;
	tasks::CTaskMarkerGenerationBook generations;
};

workbench::problems::MarkerService& RemoteTaskWorkspace::Markers() noexcept
{
	return m_projection->markers;
}

workbench::output::OutputService& RemoteTaskWorkspace::Output() noexcept
{
	return m_projection->output;
}

RemoteTaskWorkspace::RemoteTaskWorkspace(RemoteSession& session, RemoteFiles& files,
	std::shared_ptr<terminal::CTerminalRuntimeService> runtime)
	: m_session(session), m_catalog(session, files), m_projection(std::make_shared<Projection>())
{
	const auto& state = session.Snapshot();
	if (!runtime || !session.IsConnected() || !BuildRemoteProjectIdentity(state)) return;
	const auto root = RemoteFileUri(state.options);
	if (!root) return;
	auto factory = tasks::CreateRemoteRuntimeTaskTerminalSessionFactory(std::move(runtime), *root, state.epoch);
	if (!factory) return;
	auto observer = tasks::MakeTaskRunObserverFactory(Markers(), Output(),
		std::shared_ptr<tasks::CTaskMarkerGenerationBook>(m_projection, &m_projection->generations),
		tasks::RemoteTaskObservation{ *root, state.epoch });
	const tasks::TaskExecutionServiceLimits limits{ .maximumActiveRuns = 4 };
	m_execution = std::make_unique<tasks::TaskExecutionService>(std::move(factory), limits, std::move(observer));
	m_epoch = state.epoch;
}

RemoteTaskWorkspace::~RemoteTaskWorkspace()
{
	Disconnect();
}

bool RemoteTaskWorkspace::Ready() const noexcept
{
	return m_epoch && m_session.IsConnected() && m_session.Snapshot().epoch == m_epoch;
}

bool RemoteTaskWorkspace::Busy() const noexcept
{
	return m_prompting || m_catalog.Busy();
}

void RemoteTaskWorkspace::Load(std::function<void(std::wstring)> callback)
{
	if (!callback) return;
	if (!Ready()) return callback(L"disconnected");
	if (Busy()) return callback(L"busy");
	m_catalog.Load(std::move(callback));
}

tasks::TaskCommandSelection RemoteTaskWorkspace::Select(std::wstring_view group) const
{
	if (!Ready() || Busy()) return {};
	const auto folder = RemoteFileUri(m_session.Snapshot().options);
	if (!folder) return {};
	return tasks::SelectTaskCommandCandidates({ { *folder, m_catalog.Snapshot() } }, group);
}

void RemoteTaskWorkspace::Start(Definition definition, std::string operation, Confirm confirm, Completion complete)
{
	if (!complete) return;
	if (!Ready() || definition.Generation() != m_epoch) return complete(L"disconnected", {});
	if (Busy()) return complete(L"busy", {});
	if (!confirm) return complete(L"cancelled", {});
	m_prompting = true;
	bool consent = false;
	if (!platform::foundation::CallbackBoundary::Try([&] { consent = confirm(definition); })) {
		m_prompting = false;
		return complete(L"prompt_failed", {});
	}
	m_prompting = false;
	if (!Ready()) return complete(L"disconnected", {});
	if (!consent) return complete(L"cancelled", {});

	// Validate may complete inline. Keep a separate copy for the actual
	// launch, so argument evaluation order cannot move the selection early.
	tasks::TaskExecutionStartRequest request{ tasks::TaskExecutionOperation{ std::move(operation) }, definition };
	m_catalog.Validate(definition, [this, request = std::move(request), complete = std::move(complete)](bool current) {
		if (!Ready()) return complete(L"disconnected", {});
		if (!current) return complete(L"conflict", {});
		const auto result = m_execution->Start(request);
		complete(result.Succeeded() ? L"" : L"launch_failed", result);
	});
}

tasks::TaskExecutionServiceSnapshot RemoteTaskWorkspace::Snapshot() const
{
	return m_execution ? m_execution->Snapshot() : tasks::TaskExecutionServiceSnapshot{ .stopped = true };
}

void RemoteTaskWorkspace::Disconnect() noexcept
{
	if (!m_epoch) return;
	m_epoch = 0;
	m_catalog.Reset();
	if (m_execution) (void)m_execution->Stop();
}

} // namespace remote
