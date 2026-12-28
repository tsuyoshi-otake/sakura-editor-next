/*! @file
 * @brief HWND-free logical terminal session/window/pane topology.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#pragma once

#include "terminal/runtime/TerminalRuntimeTypes.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terminal::runtime::topology {

// Re-export the shared logical IDs here for callers that work directly with
// topology records. They are not HWND or process handles, and they are never
// reused by a model instance.
using ::terminal::TerminalSessionId;
using ::terminal::TerminalWindowId;
using ::terminal::TerminalPaneId;
using ::terminal::TerminalInstanceId;
using ::terminal::TerminalTopologyRevision;
using ::terminal::TerminalPaneOrientation;

enum class TerminalLayoutNodeKind : std::uint8_t {
	Pane,
	Split,
};

// A value tree is used deliberately: topology transactions can construct a
// replacement tree and swap it into a record without exposing parent pointers
// or UI handles. A split may have two or more same-axis children; this is the
// value equivalent of joining a split into its immediate sibling row/column.
class TerminalLayoutNode final {
public:
	[[nodiscard]] static TerminalLayoutNode Leaf(TerminalPaneId paneId, TerminalInstanceId instanceId) noexcept;
	[[nodiscard]] static TerminalLayoutNode Split(TerminalPaneOrientation orientation,
		std::vector<TerminalLayoutNode> children, std::vector<std::uint16_t> weights);
	[[nodiscard]] bool IsLeaf() const noexcept { return m_kind == TerminalLayoutNodeKind::Pane; }
	[[nodiscard]] TerminalLayoutNodeKind Kind() const noexcept { return m_kind; }
	[[nodiscard]] TerminalPaneId PaneId() const noexcept { return m_paneId; }
	[[nodiscard]] TerminalPaneOrientation Orientation() const noexcept { return m_orientation; }
	[[nodiscard]] const std::vector<std::uint16_t>& Weights() const noexcept { return m_weights; }
	[[nodiscard]] const std::vector<TerminalLayoutNode>& Children() const noexcept { return m_children; }

private:
	friend class TerminalCollectionModel;
	TerminalLayoutNode() = default;

	TerminalLayoutNodeKind m_kind{ TerminalLayoutNodeKind::Pane };
	TerminalPaneId m_paneId{};
	TerminalInstanceId m_instanceId{};
	TerminalPaneOrientation m_orientation{ TerminalPaneOrientation::Horizontal };
	std::vector<std::uint16_t> m_weights;
	std::vector<TerminalLayoutNode> m_children;
};

struct TerminalPaneSnapshot final {
	const TerminalPaneId id{};
	const TerminalInstanceId instanceId{};
	const TerminalSessionId sessionId{};
	const TerminalWindowId windowId{};
};

class TerminalWindowSnapshot final {
public:
	TerminalWindowSnapshot(TerminalWindowId id, std::string name, TerminalLayoutNode root, TerminalPaneId activePane,
		std::vector<TerminalPaneSnapshot> panes)
		: m_id(id), m_name(std::move(name)), m_root(std::move(root)), m_activePane(activePane),
		m_panes(std::move(panes)) {}

	[[nodiscard]] TerminalWindowId Id() const noexcept { return m_id; }
	[[nodiscard]] const std::string& Name() const noexcept { return m_name; }
	[[nodiscard]] const TerminalLayoutNode& Root() const noexcept { return m_root; }
	[[nodiscard]] TerminalPaneId ActivePane() const noexcept { return m_activePane; }
	[[nodiscard]] const std::vector<TerminalPaneSnapshot>& Panes() const noexcept { return m_panes; }

private:
	TerminalWindowId m_id;
	std::string m_name;
	TerminalLayoutNode m_root;
	TerminalPaneId m_activePane;
	std::vector<TerminalPaneSnapshot> m_panes;
};

class TerminalSessionSnapshot final {
public:
	TerminalSessionSnapshot(TerminalSessionId id, std::string name, std::vector<TerminalWindowId> order,
		TerminalWindowId activeWindow, std::vector<TerminalWindowSnapshot> windows)
		: m_id(id), m_name(std::move(name)), m_order(std::move(order)),
		m_activeWindow(activeWindow), m_windows(std::move(windows)) {}

	[[nodiscard]] TerminalSessionId Id() const noexcept { return m_id; }
	[[nodiscard]] const std::string& Name() const noexcept { return m_name; }
	[[nodiscard]] const std::vector<TerminalWindowId>& Order() const noexcept { return m_order; }
	[[nodiscard]] TerminalWindowId ActiveWindow() const noexcept { return m_activeWindow; }
	[[nodiscard]] const std::vector<TerminalWindowSnapshot>& Windows() const noexcept { return m_windows; }

private:
	TerminalSessionId m_id;
	std::string m_name;
	std::vector<TerminalWindowId> m_order;
	TerminalWindowId m_activeWindow;
	std::vector<TerminalWindowSnapshot> m_windows;
};

class TerminalCollectionSnapshot final {
public:
	TerminalCollectionSnapshot(TerminalTopologyRevision revision, std::optional<TerminalSessionId> activeSession,
		std::vector<TerminalSessionId> order, std::vector<TerminalSessionSnapshot> sessions)
		: m_revision(revision), m_activeSession(std::move(activeSession)),
		m_order(std::move(order)), m_sessions(std::move(sessions)) {}

	[[nodiscard]] TerminalTopologyRevision Revision() const noexcept { return m_revision; }
	[[nodiscard]] const std::optional<TerminalSessionId>& ActiveSession() const noexcept { return m_activeSession; }
	[[nodiscard]] const std::vector<TerminalSessionId>& Order() const noexcept { return m_order; }
	[[nodiscard]] const std::vector<TerminalSessionSnapshot>& Sessions() const noexcept { return m_sessions; }

private:
	TerminalTopologyRevision m_revision;
	std::optional<TerminalSessionId> m_activeSession;
	std::vector<TerminalSessionId> m_order;
	std::vector<TerminalSessionSnapshot> m_sessions;
};

struct TerminalCollectionLimits final {
	std::size_t maximumSessions{ 4096 };
	std::size_t maximumWindows{ 4096 };
	std::size_t maximumPanes{ 4096 };
	std::size_t maximumNameBytes{ 128 };
	std::uint64_t maximumSessionId{ (std::numeric_limits<std::uint64_t>::max)() };
	std::uint64_t maximumWindowId{ (std::numeric_limits<std::uint64_t>::max)() };
	std::uint64_t maximumPaneId{ (std::numeric_limits<std::uint64_t>::max)() };
	std::uint64_t maximumInstanceId{ (std::numeric_limits<std::uint64_t>::max)() };
	std::uint64_t maximumTopologyRevision{ (std::numeric_limits<std::uint64_t>::max)() };
};

enum class ETerminalCollectionResultCode : std::uint8_t {
	Succeeded,
	InvalidRequest,
	StaleRevision,
	TargetMissing,
	NameConflict,
	ResourceExhausted,
	IdentityExhausted,
	Stopped,
};

struct TerminalCollectionTopologyResult final {
	const ETerminalCollectionResultCode code{ ETerminalCollectionResultCode::InvalidRequest };
	const TerminalTopologyRevision revision{};
	const std::optional<TerminalSessionId> sessionId{};
	const std::optional<TerminalWindowId> windowId{};
	const std::optional<TerminalPaneId> paneId{};
	const std::optional<TerminalInstanceId> instanceId{};
	const bool changed{};

	[[nodiscard]] bool Succeeded() const noexcept { return code == ETerminalCollectionResultCode::Succeeded; }
};

using ETerminalTopologyResultCode = ETerminalCollectionResultCode;
using TerminalTopologyResult = TerminalCollectionTopologyResult;
using TerminalCollectionResultCode = ETerminalCollectionResultCode;
using TerminalCollectionResult = TerminalCollectionTopologyResult;

struct TerminalCollectionSessionCreateRequest final {
	const std::string name{};
	const std::string initialWindowName{};
	const std::optional<TerminalTopologyRevision> expectedRevision{};
	const bool createInitialWindow{ true };
};

struct TerminalCollectionWindowCreateRequest final {
	const TerminalSessionId sessionId{};
	const std::string name{};
	const std::optional<TerminalTopologyRevision> expectedRevision{};
	//! tmux `new-window -d`: the window is added without becoming the session's
	//! current window, and the active session does not move.
	const bool detached{};
};

struct TerminalCollectionPaneSplitRequest final {
	const TerminalSessionId sessionId{};
	const TerminalWindowId windowId{};
	const TerminalPaneId paneId{};
	const TerminalPaneOrientation orientation{ TerminalPaneOrientation::Horizontal };
	const std::optional<TerminalTopologyRevision> expectedRevision{};
	//! tmux `split-window -d`: the pane is added without becoming the active
	//! pane, and neither the current window nor the active session moves.
	const bool detached{};
};

struct TerminalCollectionSessionSelectRequest final {
	const TerminalSessionId sessionId{};
	const std::optional<TerminalTopologyRevision> expectedRevision{};
};

struct TerminalCollectionWindowSelectRequest final {
	const TerminalSessionId sessionId{};
	const TerminalWindowId windowId{};
	const std::optional<TerminalTopologyRevision> expectedRevision{};
};

struct TerminalCollectionPaneSelectRequest final {
	const TerminalPaneId paneId{};
	const std::optional<TerminalSessionId> sessionId{};
	const std::optional<TerminalWindowId> windowId{};
	const std::optional<TerminalTopologyRevision> expectedRevision{};
};

struct TerminalCollectionPaneCloseRequest final {
	const TerminalSessionId sessionId{};
	const TerminalWindowId windowId{};
	const TerminalPaneId paneId{};
	const std::optional<TerminalTopologyRevision> expectedRevision{};
};

struct TerminalCollectionWindowCloseRequest final {
	const TerminalSessionId sessionId{};
	const TerminalWindowId windowId{};
	const std::optional<TerminalTopologyRevision> expectedRevision{};
};

struct TerminalCollectionSessionCloseRequest final {
	const TerminalSessionId sessionId{};
	const std::optional<TerminalTopologyRevision> expectedRevision{};
};

// Transitional aliases keep the model pleasant to use while the runtime
// service's common request DTOs are being composed. They intentionally remain
// scoped to topology and do not redeclare the shared runtime DTOs.
using TerminalSessionCreateRequest = TerminalCollectionSessionCreateRequest;
using TerminalWindowCreateRequest = TerminalCollectionWindowCreateRequest;
using TerminalPaneSplitRequest = TerminalCollectionPaneSplitRequest;
using TerminalSessionSelectRequest = TerminalCollectionSessionSelectRequest;
using TerminalWindowSelectRequest = TerminalCollectionWindowSelectRequest;
using TerminalPaneSelectRequest = TerminalCollectionPaneSelectRequest;
using TerminalPaneCloseRequest = TerminalCollectionPaneCloseRequest;
using TerminalWindowCloseRequest = TerminalCollectionWindowCloseRequest;
using TerminalSessionCloseRequest = TerminalCollectionSessionCloseRequest;

//! The model is intended to be called from the runtime's serialized UI
//! executor. It owns only logical records; process/session/model/HWND lifetime
//! belongs to the runtime service and is not represented here.
class TerminalCollectionModel final {
public:
	TerminalCollectionModel();
	explicit TerminalCollectionModel(TerminalCollectionLimits limits);

	[[nodiscard]] TerminalCollectionSnapshot Snapshot() const;
	[[nodiscard]] TerminalTopologyRevision Revision() const noexcept { return m_revision; }
	[[nodiscard]] bool ValidateInvariants() const noexcept;
	//! Keeps the topology allocator ahead of IDs reserved by the runtime
	//! authority's standalone CreateInstance path. This does not revive an
	//! exhausted allocator (zero remains the exhausted sentinel).
	void EnsureNextInstanceId(std::uint64_t nextId) noexcept
	{
		if (nextId != 0 && m_nextInstanceId != 0 && nextId > m_nextInstanceId) {
			m_nextInstanceId = nextId;
		}
	}

	[[nodiscard]] TerminalTopologyResult CreateSession(const TerminalCollectionSessionCreateRequest& request);
	[[nodiscard]] TerminalTopologyResult CreateTerminalWindow(const TerminalCollectionWindowCreateRequest& request);
	[[nodiscard]] TerminalTopologyResult SplitPane(const TerminalCollectionPaneSplitRequest& request);

	[[nodiscard]] TerminalTopologyResult SelectSession(const TerminalCollectionSessionSelectRequest& request);
	[[nodiscard]] TerminalTopologyResult SelectWindow(const TerminalCollectionWindowSelectRequest& request);
	[[nodiscard]] TerminalTopologyResult SelectPane(const TerminalCollectionPaneSelectRequest& request);

	[[nodiscard]] TerminalTopologyResult ClosePane(const TerminalCollectionPaneCloseRequest& request);
	[[nodiscard]] TerminalTopologyResult CloseWindow(const TerminalCollectionWindowCloseRequest& request);
	[[nodiscard]] TerminalTopologyResult CloseSession(const TerminalCollectionSessionCloseRequest& request);

	[[nodiscard]] std::optional<TerminalSessionSnapshot> FindSession(TerminalSessionId id) const;
	[[nodiscard]] std::optional<TerminalWindowSnapshot> FindWindow(TerminalSessionId sessionId,
		TerminalWindowId id) const;
	[[nodiscard]] std::optional<TerminalPaneSnapshot> FindPane(TerminalPaneId id) const;

private:
	class SessionState final {
	public:
		SessionState(TerminalSessionId sessionId, std::string sessionName)
			: id(sessionId), name(std::move(sessionName)) {}
		const TerminalSessionId id;
		const std::string name;
		[[nodiscard]] const std::vector<TerminalWindowId>& Order() const noexcept { return m_order; }
		[[nodiscard]] TerminalWindowId ActiveWindow() const noexcept { return m_activeWindow; }
		void Select(TerminalWindowId window) noexcept { m_activeWindow = window; }
		void Add(TerminalWindowId window, bool detached);
		void Remove(TerminalWindowId window) noexcept;

	private:
		std::vector<TerminalWindowId> m_order;
		TerminalWindowId m_activeWindow{};
	};

	class WindowState final {
	public:
		WindowState(TerminalWindowId windowId, std::string windowName,
			TerminalLayoutNode root, TerminalPaneId activePane)
			: id(windowId), name(std::move(windowName)), m_root(std::move(root)), m_activePane(activePane) {}
		const TerminalWindowId id;
		const std::string name;
		[[nodiscard]] const TerminalLayoutNode& Root() const noexcept { return m_root; }
		[[nodiscard]] TerminalPaneId ActivePane() const noexcept { return m_activePane; }
		void Select(TerminalPaneId pane) noexcept { m_activePane = pane; }
		void CommitLayout(TerminalLayoutNode root, TerminalPaneId selected) noexcept
		{
			m_root = std::move(root);
			m_activePane = selected;
		}
		[[nodiscard]] bool RemovePane(const std::vector<std::size_t>& path,
			TerminalPaneId pane, TerminalPaneId fallback);

	private:
		TerminalLayoutNode m_root;
		TerminalPaneId m_activePane;
	};

	using PaneState = TerminalPaneSnapshot;
	class PendingCreation;
	void ErasePaneRecords(const TerminalLayoutNode& node) noexcept;

	template <typename T>
	struct IdHash final {
		std::size_t operator()(const T& id) const noexcept
		{
			return static_cast<std::size_t>(id.value ^ (id.value >> 32));
		}
	};

	[[nodiscard]] TerminalTopologyResult BaseResult(ETerminalTopologyResultCode code) const noexcept;
	[[nodiscard]] TerminalTopologyResult CheckMutation(std::optional<TerminalTopologyRevision> expected) const noexcept;
	[[nodiscard]] bool CanAdvanceRevision() const noexcept;
	void AdvanceRevision() noexcept;
	[[nodiscard]] bool IsNameAvailable(const std::string& name,
		std::optional<TerminalSessionId> except = std::nullopt) const noexcept;
	[[nodiscard]] bool IsWindowNameAvailable(const SessionState& session, const std::string& name,
		std::optional<TerminalWindowId> except = std::nullopt) const noexcept;
	[[nodiscard]] bool AllocateSessionId(TerminalSessionId& id) noexcept;
	[[nodiscard]] bool AllocateWindowId(TerminalWindowId& id) noexcept;
	[[nodiscard]] bool AllocatePaneId(TerminalPaneId& id) noexcept;
	[[nodiscard]] bool AllocateInstanceId(TerminalInstanceId& id) noexcept;
	[[nodiscard]] bool HasPane(const TerminalLayoutNode& node, TerminalPaneId id) const noexcept;
	[[nodiscard]] bool FindPanePath(const TerminalLayoutNode& node, TerminalPaneId id,
		std::vector<std::size_t>& path) const;
	[[nodiscard]] static std::vector<TerminalPaneId> Leaves(const TerminalLayoutNode& node);
	[[nodiscard]] static bool IsValidOrientation(TerminalPaneOrientation orientation) noexcept;
	[[nodiscard]] static bool IsValidName(const std::string& value, std::size_t maximumBytes) noexcept;
	[[nodiscard]] static bool RemoveAtPath(TerminalLayoutNode& node, const std::vector<std::size_t>& path,
		std::size_t depth);
	[[nodiscard]] static bool SplitAtPath(TerminalLayoutNode& node, const std::vector<std::size_t>& path,
		std::size_t depth, TerminalPaneOrientation orientation, const TerminalLayoutNode& newLeaf);
	void RemoveWindowRecords(TerminalSessionId sessionId, TerminalWindowId windowId);
	void RemoveSessionRecords(TerminalSessionId sessionId);
	[[nodiscard]] TerminalWindowSnapshot MakeWindowSnapshot(TerminalSessionId sessionId,
		const WindowState& window) const;
	[[nodiscard]] TerminalSessionSnapshot MakeSessionSnapshot(const SessionState& session) const;

	TerminalCollectionLimits m_limits;
	TerminalTopologyRevision m_revision;
	std::uint64_t m_nextSessionId{ 1 };
	std::uint64_t m_nextWindowId{ 1 };
	std::uint64_t m_nextPaneId{ 1 };
	std::uint64_t m_nextInstanceId{ 1 };
	std::vector<TerminalSessionId> m_order;
	std::optional<TerminalSessionId> m_activeSession;
	std::unordered_map<TerminalSessionId, SessionState, IdHash<TerminalSessionId>> m_sessions;
	std::unordered_map<TerminalWindowId, WindowState, IdHash<TerminalWindowId>> m_windows;
	std::unordered_map<TerminalPaneId, PaneState, IdHash<TerminalPaneId>> m_panes;
};

} // namespace terminal::runtime::topology
