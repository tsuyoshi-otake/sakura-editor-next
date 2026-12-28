/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "cxx/WindowMessage.hpp"
#include "workbench/editor/SenpReadonlyEditorController.h"
#include "workbench/editor/EditorCommandIds.h"
#include "workbench/editor/CDiffSurface.h"
#include "workbench/editor/SenpTextResourceView.h"

#include <algorithm>
#include <utility>

namespace workbench::editor {
using platform::foundation::CallbackBoundary;
namespace {
class CallbackScope final {
public:
	explicit CallbackScope(bool& active) noexcept : m_active(active) { m_active = true; }
	~CallbackScope() { m_active = false; }
private:
	bool& m_active;
};
}

SenpReadonlyEditorController::SenpReadonlyEditorController(EditorCoreService& core, cxx::WindowMessage::Handle parent,
	cxx::WindowMessage::Handle legacySurface, cxx::WindowMessage::Handle legacyFocus, std::string legacyInputId)
	: m_workbench(core), m_switcher(m_workbench, parent), m_legacySurface(legacySurface, legacyFocus),
	  m_legacyInputId(std::move(legacyInputId))
{
}

SenpReadonlyEditorController::~SenpReadonlyEditorController() { (void)Shutdown(); }

SenpReadonlyEditorController::Release SenpReadonlyEditorController::ReleaseSurface(
	std::map<std::string, Surface, std::less<>>::iterator found) noexcept
{
	if (found == m_surfaces.end()) return Release::Released;
	// A busy switcher still borrows the window. Keep its owner and finalizer
	// until the next coalesced Core notification can complete the unbind.
	if (m_callbackActive || !m_switcher.Unbind(found->first)) return Release::Deferred;
	CallbackScope callbackScope(m_callbackActive);
	auto callback = std::move(found->second.m_commands.closed);
	m_surfaces.erase(found);
	if (callback && !CallbackBoundary::Try(callback)) return Release::Failed;
	return Release::Released;
}

SenpReadonlyOpenResult SenpReadonlyEditorController::Open(SenpReadonlyScope scope,
	std::wstring resourceId, std::wstring title, cxx::WindowMessage::Handle surface, cxx::WindowMessage::Handle focus,
	SenpReadonlySurfaceCommands commands)
{
	if (m_closed || m_callbackActive) return { SenpReadonlyStatus::Closed };
	return BindInput(m_workbench.Open(std::move(scope), std::move(resourceId), std::move(title)),
		Surface({ surface, focus }, std::move(commands)));
}

SenpReadonlyOpenResult SenpReadonlyEditorController::BindInput(SenpReadonlyOpenResult result, Surface surface)
{
	if (result.status != SenpReadonlyStatus::Succeeded && result.status != SenpReadonlyStatus::Reused)
		return result;
	if (const auto existing = m_surfaces.find(result.InputId()); existing != m_surfaces.end()) {
		// Reopening an index or HEAD URI may resolve different content. Stage
		// the replacement first so a failed read cannot empty the active tab.
		if (surface.m_snapshot || surface.m_diff) {
			if (static_cast<bool>(surface.m_snapshot) != static_cast<bool>(existing->second.m_snapshot)
				|| static_cast<bool>(surface.m_diff) != static_cast<bool>(existing->second.m_diff)
				|| !m_switcher.Replace(result.InputId(), surface.m_native))
				return { SenpReadonlyStatus::Failed };
			existing->second = std::move(surface);
		}
		return result;
	}
	// Stage the owner before lending the window. Nothing that can allocate
	// remains after a successful bind, so rollback cannot lose a live borrow.
	const bool bound = CallbackBoundary::Invoke([&] {
		const auto [entry, inserted] = m_surfaces.try_emplace(result.InputId(), std::move(surface));
		return inserted && m_switcher.Bind(entry->first, entry->second.m_native);
	}, []() noexcept { return false; });
	if (bound) return result;
	m_surfaces.erase(result.InputId());
	if (result.status == SenpReadonlyStatus::Succeeded) {
		const auto retired = CallbackBoundary::Invoke([&] { return m_workbench.Close(result.InputId()); },
			[]() noexcept { return SenpReadonlyStatus::Failed; });
		if (retired != SenpReadonlyStatus::Succeeded && retired != SenpReadonlyStatus::NotFound)
			return std::move(result).FailedBinding();
	}
	return { SenpReadonlyStatus::Failed };
}

SenpReadonlyStatus SenpReadonlyEditorController::OpenGit(cxx::WindowMessage::Handle parent, std::wstring resourceUri, std::wstring title,
	std::wstring_view text, const theme::ThemePalette& palette, unsigned int dpi,
	std::function<bool(std::wstring_view)> copy)
{
	if (m_closed || m_callbackActive) return SenpReadonlyStatus::Closed;
	if (title.empty() || title.size() > 512) return SenpReadonlyStatus::Invalid;
	auto view = std::make_shared<SenpTextResourceView>(title, std::move(copy));
	if (!view->Create(parent)) return SenpReadonlyStatus::Failed;
	view->SetStyle(palette, dpi);
	if (!view->LoadSnapshot(text)) return SenpReadonlyStatus::Failed;
	Surface surface({ view->Window(), view->FocusWindow() }, {
		.copy = [view] { return view->Copy(); },
		.selectAll = [view] { view->SelectAll(); },
		.showFind = [view] { view->ShowFind(true); },
		.find = [view](bool previous) {
			const auto status = view->FindCurrent(previous);
			return status == SenpTextFindResult::Found || status == SenpTextFindResult::Wrapped;
		},
		.refreshStrings = [view] { view->RefreshStrings(); },
	}, view);
	return PresentGitInput(BindInput(m_workbench.OpenGit(std::move(resourceUri), std::move(title)),
		std::move(surface)));
}

bool SenpReadonlyEditorController::HandleGitDiffKey(std::string_view inputId, std::uint32_t key, bool extend, bool control)
{
	const auto found = m_surfaces.find(inputId);
	if (found == m_surfaces.end()) return false;
	const auto& view = found->second.m_diff;
	return view && view->GetHwnd() == ::GetFocus() && view->HandleSelectionKey(key, extend, control);
}

SenpReadonlyStatus SenpReadonlyEditorController::OpenGitDiff(std::wstring resourceUri,
	std::shared_ptr<CDiffSurface> view)
{
	if (m_closed || m_callbackActive) return SenpReadonlyStatus::Closed;
	if (!view || !view->HasDiff() || !::IsWindow(view->GetHwnd()) || view->Title().empty()
		|| view->Title().size() > 256) return SenpReadonlyStatus::Invalid;
	Surface surface({ view->GetHwnd(), view->GetHwnd() }, {});
	surface.m_diff = view;
	return PresentGitInput(BindInput(m_workbench.OpenGit(std::move(resourceUri), view->Title()),
		std::move(surface)));
}

SenpReadonlyStatus SenpReadonlyEditorController::PresentGitInput(SenpReadonlyOpenResult registration)
{
	if (registration.status != SenpReadonlyStatus::Succeeded && registration.status != SenpReadonlyStatus::Reused)
		return registration.status;
	const auto shown = Show(registration.InputId());
	if (shown != SenpReadonlyStatus::Succeeded && registration.status == SenpReadonlyStatus::Succeeded)
		(void)Close(registration.InputId());
	return shown;
}

void SenpReadonlyEditorController::SetGitStyle(const theme::ThemePalette& palette, unsigned int dpi)
{
	for (const auto& [id, surface] : m_surfaces) {
		if (surface.m_snapshot) surface.m_snapshot->SetStyle(palette, dpi);
		if (surface.m_diff) surface.m_diff->SetPalette(palette);
	}
}

SenpReadonlyStatus SenpReadonlyEditorController::Show(const std::string_view inputId, const bool focus)
{
	if (m_closed || m_callbackActive) return SenpReadonlyStatus::Closed;
	if (inputId != m_legacyInputId && !m_surfaces.contains(inputId)) return SenpReadonlyStatus::NotFound;
	return m_switcher.Show(inputId, focus) == SenpSurfaceProjection::Applied
		? SenpReadonlyStatus::Succeeded : SenpReadonlyStatus::Failed;
}

SenpReadonlyStatus SenpReadonlyEditorController::Close(const std::string_view inputId) noexcept
{
	if (m_callbackActive) return SenpReadonlyStatus::Conflict;
	return CallbackBoundary::Invoke([&] {
		// The argument can name the registration that Close erases.
		const std::string id(inputId);
		const auto status = m_workbench.Close(id);
		if (status != SenpReadonlyStatus::Succeeded && status != SenpReadonlyStatus::NotFound) return status;
		const auto released = ReleaseSurface(m_surfaces.find(id));
		(void)Apply();
		return released == Release::Failed ? SenpReadonlyStatus::Failed : status;
	}, []() noexcept { return SenpReadonlyStatus::Failed; });
}

SenpReadonlyStatus SenpReadonlyEditorController::Revoke(const SenpReadonlyScope& scope) noexcept
{
	if (m_closed || m_callbackActive) return SenpReadonlyStatus::Closed;
	return CallbackBoundary::Invoke([&] {
		const auto cohort = scope;
		const auto inputs = m_workbench.Inputs();
		auto terminal = SenpReadonlyStatus::Succeeded;
		for (const auto& input : inputs) {
			if (input.IsGit() || input.scope != cohort) continue;
			const auto status = Close(input.inputId);
			if (status != SenpReadonlyStatus::Succeeded && status != SenpReadonlyStatus::NotFound) terminal = status;
		}
		return terminal;
	}, []() noexcept { return SenpReadonlyStatus::Failed; });
}

bool SenpReadonlyEditorController::Remove(const std::string_view inputId) noexcept
{
	if (m_closed || m_callbackActive) return false;
	const auto found = m_surfaces.find(inputId);
	if (found == m_surfaces.end()) return true;
	const auto released = ReleaseSurface(found);
	if (released == Release::Deferred) return false;
	(void)Apply();
	return released == Release::Released;
}

SenpSurfaceProjection SenpReadonlyEditorController::Project(const RECT* bounds, const bool focus) noexcept
{
	if (m_closed) return SenpSurfaceProjection::Closed;
	if (m_callbackActive) return SenpSurfaceProjection::Unavailable;
	return CallbackBoundary::Invoke([&] {
		const auto snapshot = m_workbench.Snapshot();
		const auto exists = [&](std::string_view id) {
			return std::ranges::any_of(snapshot.group.inputs, [&](const auto& input) {
				return input.descriptor.inputId == id;
			});
		};
		bool finalized = true;
		for (auto it = m_surfaces.begin(); it != m_surfaces.end();) {
			if (exists(it->first)) { ++it; continue; }
			const auto released = ReleaseSurface(it++);
			if (released == Release::Deferred) return SenpSurfaceProjection::Unavailable;
			if (released == Release::Failed) finalized = false;
		}
		if (::IsWindow(m_legacySurface.Window()) && exists(m_legacyInputId)) {
			// False also means the exact surface is already bound, the common path.
			(void)m_switcher.Bind(m_legacyInputId, m_legacySurface);
		}
		const auto projected = bounds ? m_switcher.Layout(*bounds) : m_switcher.Apply(focus);
		return finalized ? projected : SenpSurfaceProjection::Unavailable;
	}, []() noexcept { return SenpSurfaceProjection::Unavailable; });
}

SenpSurfaceProjection SenpReadonlyEditorController::Apply(const bool focus) noexcept
{
	return Project(nullptr, focus);
}

SenpSurfaceProjection SenpReadonlyEditorController::Layout(const RECT bounds) noexcept
{
	return Project(&bounds, false);
}

void SenpReadonlyEditorController::SetVisible(const bool visible) noexcept
{
	if (!m_closed) m_switcher.SetVisible(visible);
}

bool SenpReadonlyEditorController::RefreshStrings() noexcept
{
	if (m_closed || m_callbackActive) return false;
	CallbackScope callbackScope(m_callbackActive);
	bool succeeded = true;
	for (auto& [inputId, surface] : m_surfaces) {
		if (surface.m_commands.refreshStrings && !CallbackBoundary::Try(surface.m_commands.refreshStrings))
			succeeded = false;
	}
	return succeeded;
}

bool SenpReadonlyEditorController::IsReadonlyActive() const noexcept
{
	return CallbackBoundary::Invoke([&] {
		const auto snapshot = m_workbench.Snapshot();
		return snapshot.group.activeInputId && m_workbench.Find(*snapshot.group.activeInputId) != nullptr;
	}, []() noexcept { return false; });
}

bool SenpReadonlyEditorController::OwnsFocus(const cxx::WindowMessage::Handle window) const noexcept
{
	if (!window) return false;
	if (m_legacySurface.Contains(window)) return true;
	for (const auto& [id, surface] : m_surfaces) {
		if (surface.m_native.Contains(window)) return true;
	}
	return false;
}

SenpReadonlyCommandStatus SenpReadonlyEditorController::Execute(const std::string_view commandId) noexcept
{
	if (m_closed) return SenpReadonlyCommandStatus::Closed;
	if (m_callbackActive) return SenpReadonlyCommandStatus::Failed;
	return CallbackBoundary::Invoke([&] {
		switch (m_workbench.Route(commandId)) {
		case SenpEditorCommandRoute::Legacy:
		case SenpEditorCommandRoute::Workbench:
		case SenpEditorCommandRoute::NoActiveInput:
			return SenpReadonlyCommandStatus::NotHandled;
		case SenpEditorCommandRoute::NotApplicable:
			return SenpReadonlyCommandStatus::NotApplicable;
		case SenpEditorCommandRoute::CloseReadonly: {
			const auto snapshot = m_workbench.Snapshot();
			return snapshot.group.activeInputId
				&& Close(*snapshot.group.activeInputId) == SenpReadonlyStatus::Succeeded
				? SenpReadonlyCommandStatus::Succeeded : SenpReadonlyCommandStatus::Failed;
		}
		case SenpEditorCommandRoute::ReadonlySurface:
			break;
		}
		const auto snapshot = m_workbench.Snapshot();
		if (!snapshot.group.activeInputId) return SenpReadonlyCommandStatus::Failed;
		const auto found = m_surfaces.find(*snapshot.group.activeInputId);
		if (found == m_surfaces.end() || !::IsWindow(found->second.m_native.Window())) return SenpReadonlyCommandStatus::Failed;
		CallbackScope callbackScope(m_callbackActive);
		auto& commands = found->second.m_commands;
		if (commandId == "editor.action.clipboardCopyAction")
			return commands.copy && commands.copy() ? SenpReadonlyCommandStatus::Succeeded : SenpReadonlyCommandStatus::Failed;
		if (commandId == "editor.action.selectAll") {
			if (!commands.selectAll) return SenpReadonlyCommandStatus::Failed;
			commands.selectAll(); return SenpReadonlyCommandStatus::Succeeded;
		}
		if (commandId == "actions.find") {
			if (!commands.showFind) return SenpReadonlyCommandStatus::Failed;
			commands.showFind(); return SenpReadonlyCommandStatus::Succeeded;
		}
		if (commandId == "editor.action.nextMatchFindAction" || commandId == "editor.action.previousMatchFindAction")
			return commands.find && commands.find(commandId == "editor.action.previousMatchFindAction")
				? SenpReadonlyCommandStatus::Succeeded : SenpReadonlyCommandStatus::Failed;
		return SenpReadonlyCommandStatus::NotApplicable;
	}, []() noexcept { return SenpReadonlyCommandStatus::Failed; });
}

SenpReadonlyStatus SenpReadonlyEditorController::Shutdown() noexcept
{
	if (m_closed) return SenpReadonlyStatus::Closed;
	if (m_callbackActive) return SenpReadonlyStatus::Conflict;
	const auto status = CallbackBoundary::Invoke([&] { return m_workbench.Shutdown(); },
		[]() noexcept { return SenpReadonlyStatus::Failed; });
	if (status != SenpReadonlyStatus::Succeeded) return status;
	bool finalized = true;
	while (!m_surfaces.empty()) {
		const auto released = ReleaseSurface(m_surfaces.begin());
		if (released == Release::Deferred) return SenpReadonlyStatus::Conflict;
		if (released == Release::Failed) finalized = false;
	}
	m_switcher.Close();
	m_closed = true;
	return finalized ? SenpReadonlyStatus::Succeeded : SenpReadonlyStatus::Failed;
}

} // namespace workbench::editor
