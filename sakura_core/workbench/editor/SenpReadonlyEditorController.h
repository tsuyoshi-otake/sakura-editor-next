/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#pragma once

#include "workbench/editor/SenpEditorSurfaceSwitcher.h"
#include "cxx/WindowMessage.hpp"

#include <functional>
#include <map>
#include <utility>

class CDiffSurface;
namespace theme { struct ThemePalette; }
namespace workbench::editor {

class SenpTextResourceView;

struct SenpReadonlySurfaceCommands final {
	std::function<bool()> copy;
	std::function<void()> selectAll;
	std::function<void()> showFind;
	std::function<bool(bool previous)> find;
	std::function<void()> refreshStrings;
	//! Called after the input has left Editor Core and the HWND has been unbound.
	//! The callback may destroy the borrowed surface and must not reenter this controller.
	//! A throwing callback reports failure after unbinding and is never repeated.
	std::function<void()> closed;
};

enum class SenpReadonlyCommandStatus : std::uint8_t {
	NotHandled,
	Succeeded,
	Failed,
	NotApplicable,
	Closed,
};

//! Window composition for the existing Editor Core group and retained SENP HWNDs.
//! The controller owns input registrations, Git snapshots and native projection.
//! A SENP publisher must keep its borrowed surface alive until `closed` runs or Remove
//! succeeds. All methods are UI-thread-only and every recognized command is terminal.
class SenpReadonlyEditorController final {
public:
	SenpReadonlyEditorController(EditorCoreService& core, cxx::WindowMessage::Handle parent,
		cxx::WindowMessage::Handle legacySurface, cxx::WindowMessage::Handle legacyFocus, std::string legacyInputId);
	~SenpReadonlyEditorController();
	SenpReadonlyEditorController(const SenpReadonlyEditorController&) = delete;
	SenpReadonlyEditorController& operator=(const SenpReadonlyEditorController&) = delete;
	[[nodiscard]] SenpReadonlyOpenResult Open(SenpReadonlyScope scope,
		std::wstring resourceId, std::wstring title, cxx::WindowMessage::Handle surface, cxx::WindowMessage::Handle focus,
		SenpReadonlySurfaceCommands commands);
	//! The SCM composition owner has resolved and read this exact immutable snapshot.
	[[nodiscard]] SenpReadonlyStatus OpenGit(cxx::WindowMessage::Handle parent, std::wstring resourceUri, std::wstring title,
		std::wstring_view text, const theme::ThemePalette& palette, unsigned int dpi,
		std::function<bool(std::wstring_view)> copy = {});
	//! One retained side-by-side comparison, independent of the window's
	//! transient local staging surface. Each ordered endpoint pair has its own identity.
	//! The frame prepares the native tab before transferring it to the controller.
	[[nodiscard]] SenpReadonlyStatus OpenGitDiff(std::wstring resourceUri, std::shared_ptr<CDiffSurface> view);
	[[nodiscard]] bool HandleGitDiffKey(std::string_view inputId, std::uint32_t key, bool extend, bool control);
	[[nodiscard]] bool IsGitActive() const { return m_workbench.IsGitActive(); }
	[[nodiscard]] bool IsGitDiff(std::string_view inputId) const noexcept
	{
		const auto found = m_surfaces.find(inputId);
		return found != m_surfaces.end() && found->second.m_diff != nullptr;
	}
	void SetGitStyle(const theme::ThemePalette& palette, unsigned int dpi);
	[[nodiscard]] SenpReadonlyStatus Show(std::string_view inputId, bool focus = true);
	[[nodiscard]] SenpReadonlyStatus Close(std::string_view inputId) noexcept;
	[[nodiscard]] SenpReadonlyStatus Revoke(const SenpReadonlyScope& scope) noexcept;
	//! Removes a still-open surface without closing its Core input. This is allowed
	//! only for failure recovery; projection then fails closed until a replacement binds.
	[[nodiscard]] bool Remove(std::string_view inputId) noexcept;
	[[nodiscard]] SenpSurfaceProjection Apply(bool focus = false) noexcept;
	[[nodiscard]] SenpSurfaceProjection Layout(RECT bounds) noexcept;
	void SetVisible(bool visible) noexcept;
	[[nodiscard]] bool RefreshStrings() noexcept;
	[[nodiscard]] bool IsReadonlyActive() const noexcept;
	[[nodiscard]] bool OwnsFocus(cxx::WindowMessage::Handle window) const noexcept;
	[[nodiscard]] SenpReadonlyCommandStatus Execute(std::string_view commandId) noexcept;
	[[nodiscard]] SenpReadonlyStatus Shutdown() noexcept;
	[[nodiscard]] SenpReadonlyWorkbench& Workbench() noexcept { return m_workbench; }
	[[nodiscard]] const SenpReadonlyWorkbench& Workbench() const noexcept { return m_workbench; }
private:
	class Surface final {
	public:
		Surface(BorrowedEditorSurface native, SenpReadonlySurfaceCommands commands, std::shared_ptr<SenpTextResourceView> snapshot = {})
			: m_native(native), m_commands(std::move(commands)), m_snapshot(std::move(snapshot)) {}
	private:
		friend class SenpReadonlyEditorController;
		// Borrowed from the publisher or one of the retained Git views below.
		BorrowedEditorSurface m_native;
		SenpReadonlySurfaceCommands m_commands;
		std::shared_ptr<SenpTextResourceView> m_snapshot;
		std::shared_ptr<CDiffSurface> m_diff;
	};
	[[nodiscard]] SenpReadonlyOpenResult BindInput(SenpReadonlyOpenResult result, Surface surface);
	[[nodiscard]] SenpReadonlyStatus PresentGitInput(SenpReadonlyOpenResult registration);
	enum class Release { Released, Deferred, Failed };
	[[nodiscard]] SenpSurfaceProjection Project(const RECT* bounds, bool focus) noexcept;
	[[nodiscard]] Release ReleaseSurface(std::map<std::string, Surface, std::less<>>::iterator) noexcept;

	SenpReadonlyWorkbench m_workbench;
	SenpEditorSurfaceSwitcher m_switcher;
	BorrowedEditorSurface m_legacySurface;
	std::string m_legacyInputId;
	std::map<std::string, Surface, std::less<>> m_surfaces;
	bool m_closed{};
	bool m_callbackActive{};
};

} // namespace workbench::editor
