/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workbench::tree {

inline constexpr std::size_t kMaximumTreeItems = 2000;
inline constexpr std::size_t kMaximumTreeDepth = 16;
inline constexpr std::size_t kMaximumTreePageItems = 256;
inline constexpr std::size_t kMaximumTreeBytes = 8U * 1024U * 1024U;
inline constexpr std::size_t kMaximumTreeLoads = 8;

enum class TreeItemCollapsibleState : std::uint8_t { None, Collapsed, Expanded };
enum class TreeChildrenState : std::uint8_t { Unrequested, Loading, Complete, Partial, Empty, Failed, Stale, Stopped };
enum class TreePageState : std::uint8_t { Complete, Partial, Empty, Failed };
enum class TreeLoadKind : std::uint8_t { Initial, Refresh, NextPage };
enum class TreeResult : std::uint8_t { Applied, Accepted, Unchanged, Busy, Invalid, Stale, LimitExceeded, Unavailable };
//! WHY a load failed, recorded by the host. `ProviderMessage` means the
//! provider supplied the text; every other value names a host reason the view
//! localizes. The value count feeds SenpTreeViewOptions::failureTexts.
//! Only a Failed node's reason is meaningful: Begin resets it, and Fail records
//! `ProviderMessage` only with non-empty text (an empty, invalid or over-budget
//! message becomes `LoadFailed`).
enum class TreeFailureReason : std::uint8_t {
	ProviderMessage,
	ProviderBusy,
	ProviderUnavailable,
	InvalidRequestIdentity,
	RequestTimedOut,
	InvalidPage,
	ProviderTimedOut,
	Cancelled,
	LoadFailed,
	StaleListing,
	RepeatedCursor,
	DuplicateIdentity,
	MovedIdentity,
	LimitReached,
};

//! The provider translates one item at a time. Its payload is then read-only
//! and moves into the model only after the whole page has passed validation.
class TreeItem final {
public:
	TreeItem() = default;
	TreeItem(std::wstring id, std::wstring label, TreeItemCollapsibleState state = TreeItemCollapsibleState::None,
		std::wstring description = {}, std::wstring tooltip = {}, std::wstring icon = {},
		std::wstring commandId = {}, std::vector<std::wstring> arguments = {}, std::wstring contextValue = {}) noexcept
		: m_id(std::move(id)), m_label(std::move(label)), m_description(std::move(description)),
		  m_tooltip(std::move(tooltip)), m_icon(std::move(icon)), m_commandId(std::move(commandId)),
		  m_arguments(std::move(arguments)), m_collapsibleState(state), m_contextValue(std::move(contextValue)) {}

	[[nodiscard]] const std::wstring& Id() const noexcept { return m_id; }
	[[nodiscard]] const std::wstring& Label() const noexcept { return m_label; }
	[[nodiscard]] const std::wstring& Description() const noexcept { return m_description; }
	[[nodiscard]] const std::wstring& Tooltip() const noexcept { return m_tooltip; }
	[[nodiscard]] const std::wstring& Icon() const noexcept { return m_icon; }
	[[nodiscard]] const std::wstring& CommandId() const noexcept { return m_commandId; }
	[[nodiscard]] const auto& Arguments() const noexcept { return m_arguments; }
	[[nodiscard]] TreeItemCollapsibleState CollapsibleState() const noexcept { return m_collapsibleState; }
	//! VS Code's TreeItem.contextValue, read by inline-action conditions.
	[[nodiscard]] const std::wstring& ContextValue() const noexcept { return m_contextValue; }

private:
	std::wstring m_id, m_label, m_description, m_tooltip, m_icon, m_commandId;
	std::vector<std::wstring> m_arguments;
	TreeItemCollapsibleState m_collapsibleState{ TreeItemCollapsibleState::None };
	std::wstring m_contextValue;
};

//! A transport result can be malformed. Only Apply interprets the combination
//! of payload, state, revision and cursor and decides whether to publish it.
class TreeChildrenPage final {
public:
	TreeChildrenPage(std::wstring parent, std::vector<TreeItem> values, std::uint64_t listingRevision,
		TreePageState pageState, std::wstring cursor = {}, std::wstring detail = {}) noexcept
		: parentId(std::move(parent)), items(std::move(values)), nextCursor(std::move(cursor)),
		  revision(listingRevision), state(pageState), message(std::move(detail)) {}

private:
	friend class TreeViewModel;
	std::wstring parentId;
	std::vector<TreeItem> items;
	std::wstring nextCursor;
	std::uint64_t revision;
	TreePageState state;
	std::wstring message;
};

class TreeLoadRequest final {
public:
	TreeLoadRequest(std::uint64_t generation, std::uint64_t ticket, std::wstring parent, std::wstring cursor) noexcept
		: m_generation(generation), m_ticket(ticket), m_parentId(std::move(parent)), m_cursor(std::move(cursor)) {}
	[[nodiscard]] std::uint64_t Generation() const noexcept { return m_generation; }
	[[nodiscard]] std::uint64_t Ticket() const noexcept { return m_ticket; }
	[[nodiscard]] const std::wstring& ParentId() const noexcept { return m_parentId; }
	[[nodiscard]] const std::wstring& Cursor() const noexcept { return m_cursor; }
	friend bool operator==(const TreeLoadRequest&, const TreeLoadRequest&) noexcept = default;

private:
	std::uint64_t m_generation;
	std::uint64_t m_ticket;
	std::wstring m_parentId;
	std::wstring m_cursor;
};

struct TreeLoadAdmission final {
	const TreeResult result{ TreeResult::Invalid };
	const std::optional<TreeLoadRequest> request;
};

class TreeChange final {
public:
	TreeChange() = default;
	TreeChange(TreeResult resultValue, std::vector<std::uint64_t> cancelledValue) noexcept
		: result(resultValue), m_cancelled(std::move(cancelledValue)) {}
	const TreeResult result{ TreeResult::Invalid };
	//! Transport ownership remains with the caller, which cancels these tickets.
	[[nodiscard]] const std::vector<std::uint64_t>& Cancelled() const noexcept { return m_cancelled; }

private:
	std::vector<std::uint64_t> m_cancelled;
};

//! Only the model can change a retained node. Inspect borrows its current
//! contents; Node copies the same read-only data for longer-lived consumers.
class TreeNodeSnapshot final {
public:
	[[nodiscard]] const TreeItem& Item() const noexcept { return item; }
	[[nodiscard]] const std::wstring& ParentId() const noexcept { return parentId; }
	[[nodiscard]] const auto& Children() const noexcept { return children; }
	[[nodiscard]] TreeChildrenState State() const noexcept { return state; }
	[[nodiscard]] TreeLoadKind RetryKind() const noexcept { return retryKind; }
	[[nodiscard]] TreeFailureReason Reason() const noexcept { return reason; }
	[[nodiscard]] const std::wstring& NextCursor() const noexcept { return nextCursor; }
	[[nodiscard]] const std::wstring& Message() const noexcept { return message; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return revision; }
	[[nodiscard]] std::size_t Depth() const noexcept { return depth; }
	[[nodiscard]] bool Expanded() const noexcept { return expanded; }
	[[nodiscard]] bool HasSnapshot() const noexcept { return hasSnapshot; }

private:
	friend class TreeViewModel;
	TreeItem item;
	std::wstring parentId;
	std::vector<std::wstring> children;
	TreeChildrenState state{ TreeChildrenState::Unrequested };
	TreeLoadKind retryKind{ TreeLoadKind::Initial };
	TreeFailureReason reason{ TreeFailureReason::ProviderMessage };
	std::wstring nextCursor, message;
	std::uint64_t revision{};
	std::size_t depth{};
	bool expanded{}, hasSnapshot{};
};

//! Serialized, OS/transport-free tree state. Begin reserves at most eight loads;
//! its caller owns completion/deadline/cancellation and observes every terminal
//! through Apply, Fail, Cancel, Invalidate or Close. A rejected page changes no
//! item data. Stable IDs are unique across the whole retained View.
class TreeViewModel final {
public:
	TreeViewModel();
	~TreeViewModel();
	TreeViewModel(const TreeViewModel&) = delete;
	TreeViewModel& operator=(const TreeViewModel&) = delete;
	[[nodiscard]] TreeLoadAdmission Begin(std::wstring_view parentId, TreeLoadKind kind);
	[[nodiscard]] TreeChange Apply(const TreeLoadRequest& request, TreeChildrenPage page);
	[[nodiscard]] TreeResult Fail(const TreeLoadRequest& request, TreeFailureReason reason, std::wstring message = {});
	[[nodiscard]] TreeResult Cancel(const TreeLoadRequest& request);
	[[nodiscard]] TreeChange SetExpanded(std::wstring_view id, bool expanded);
	[[nodiscard]] bool Select(std::wstring_view id);
	[[nodiscard]] std::wstring Selection() const;
	[[nodiscard]] std::optional<TreeNodeSnapshot> Node(std::wstring_view id) const;
	//! Borrow only until the next model mutation; never retain this pointer in UI.
	[[nodiscard]] const TreeNodeSnapshot* Inspect(std::wstring_view id) const noexcept;
	//! Parent IDs currently needing first load/refresh, in visible preorder.
	//! Pending, failed, leaf, collapsed and blocked-by-parent branches are omitted.
	[[nodiscard]] std::vector<std::wstring> Demand() const;
	[[nodiscard]] std::vector<std::uint64_t> Invalidate();
	[[nodiscard]] std::vector<std::uint64_t> CancelAll();
	[[nodiscard]] std::vector<std::uint64_t> Close();
	[[nodiscard]] std::size_t ItemCount() const noexcept;
	[[nodiscard]] std::size_t PendingCount() const noexcept;
	[[nodiscard]] std::size_t RetainedBytes() const noexcept;
	[[nodiscard]] bool IsClosed() const noexcept;
	[[nodiscard]] static bool ValidId(std::wstring_view id) noexcept;
	[[nodiscard]] static bool ValidItem(const TreeItem& item) noexcept;
private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace workbench::tree
