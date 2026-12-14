/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include "workbench/tree/SenpTreeView.h"
#include "workbench/controls/COverlayScrollbar.h"
#include "workbench/viewcontainer/ViewPaneChrome.h"
#include "theme/CThemeService.h"
#include <CommCtrl.h>
#include <windowsx.h>
#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

namespace workbench::tree {
namespace {
constexpr wchar_t kClass[] = L"SakuraSenpTreeView";
constexpr UINT kSync = WM_APP + 0x5e8, kInvoke = WM_APP + 0x5e9;
constexpr UINT_PTR kDeadlineTimer = 1, kTreeSubclass = 296;
constexpr int kRowRightInsetDip = 12;
constexpr int kInlineActionGapDip = 4;
constexpr int kTreeIndentDip = 12;
constexpr int kTwistieGapDip = 4;
constexpr int kTreeContentInsetDip = 6;
constexpr int kLabelGapDip = 6;
//! English fallback per host failure reason, indexed by TreeFailureReason.
//! A view whose owner never installs a localized table still never shows a
//! raw token or an empty row.
constexpr std::wstring_view kDefaultFailureTexts[] = {
	L"", // ProviderMessage: the provider's own text is used instead.
	L"The provider is busy. Retry when it is available.",
	L"The provider is unavailable.",
	L"The provider returned an invalid request identity.",
	L"The tree request timed out. Retry to try again.",
	L"The provider returned an invalid tree page.",
	L"The provider timed out.",
	L"The request was cancelled.",
	L"The tree could not be loaded.",
	L"The tree changed while this page was loading. Refresh to continue.",
	L"The provider repeated its page cursor.",
	L"The tree contains duplicate or cyclic item identities.",
	L"An item identity belongs to another tree position.",
	L"The tree limit was reached. Narrow the result set and refresh.",
};
static_assert(std::size(kDefaultFailureTexts) == kTreeFailureReasonCount,
	"one fallback string per TreeFailureReason");
//! English fallback per token display group, indexed by TreeTokenText.
constexpr std::wstring_view kDefaultTokenTexts[] = {
	L"The GitHub request was rate limited. Retry when the limit resets.",
	L"The GitHub request was denied. Check the account connection.",
	L"The GitHub resource was not found.",
	L"The GitHub request was invalid.",
	L"The GitHub tool is unavailable. Check the account connection.",
	L"The GitHub tool answered with an unsupported version.",
	L"The GitHub request timed out.",
	L"The request was cancelled.",
	L"The result was too large to load. Narrow it and retry.",
	L"GitHub returned a response that could not be read.",
	L"The GitHub request failed.",
	L"The result page is unavailable. Retry to fetch it again.",
	L"The GitHub resource is unavailable.",
	L"The control process connection is unavailable. Retry to reconnect.",
	L"The request was refused.",
	L"The control process is busy. Retry later.",
};
static_assert(std::size(kDefaultTokenTexts) == kTreeTokenTextCount,
	"one fallback string per TreeTokenText");
//! The single authoritative token set: exact provider messages minted by the
//! executor and broker, mapped to their display group. A token added here
//! automatically localizes; an owner never lists the wire tokens.
constexpr std::pair<std::wstring_view, TreeTokenText> kTokenGroups[] = {
	{ L"rate-limited", TreeTokenText::RateLimited },
	{ L"denied", TreeTokenText::AccessDenied },
	{ L"forbidden", TreeTokenText::AccessDenied },
	{ L"unauthorized", TreeTokenText::AccessDenied },
	{ L"not-found", TreeTokenText::NotFound },
	{ L"unavailable-or-not-found", TreeTokenText::NotFound },
	{ L"invalid-request", TreeTokenText::InvalidRequest },
	{ L"tool-unavailable", TreeTokenText::ToolUnavailable },
	{ L"unsupported-version", TreeTokenText::UnsupportedVersion },
	{ L"timed-out", TreeTokenText::TimedOut },
	{ L"cancelled", TreeTokenText::Cancelled },
	{ L"output-limit-exceeded", TreeTokenText::TooLarge },
	{ L"page-too-large", TreeTokenText::TooLarge },
	{ L"resource-limit", TreeTokenText::TooLarge },
	{ L"invalid-envelope", TreeTokenText::Unreadable },
	{ L"invalid-json", TreeTokenText::Unreadable },
	{ L"page-unprojectable", TreeTokenText::Unreadable },
	{ L"invalid-encoding", TreeTokenText::Unreadable },
	{ L"failed", TreeTokenText::Failed },
	{ L"page-unavailable", TreeTokenText::PageUnavailable },
	{ L"resource-unavailable", TreeTokenText::ResourceUnavailable },
	{ L"the control endpoint is unavailable", TreeTokenText::ControlUnavailable },
	{ L"the control connection was replaced", TreeTokenText::ControlUnavailable },
	{ L"the control connection was lost", TreeTokenText::ControlUnavailable },
	{ L"the tool broker was stopped", TreeTokenText::ControlUnavailable },
	{ L"the control side refused the tool read", TreeTokenText::ReadRefused },
	{ L"the control side is saturated", TreeTokenText::ControlBusy },
};
int Dip(int value, unsigned int dpi) noexcept { return ::MulDiv(value, dpi, 96); }
SenpTreeProvider::Time Now() noexcept { return std::chrono::steady_clock::now(); }
void Fill(HDC dc, RECT rect, COLORREF color) noexcept
{
	const auto old = ::SetDCBrushColor(dc, color); ::FillRect(dc, &rect, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH))); ::SetDCBrushColor(dc, old);
}
}

struct CSenpTreeView::Impl final : ISenpTreeObserver {
	enum class RowKind { Item, Loading, Empty, Retry, More, Unrequested, Stopped };
	struct Row final {
		std::wstring id, parent, label;
		HTREEITEM handle{};
		std::uint64_t token{};
		RowKind kind{ RowKind::Item };
	};
private:
	friend class CSenpTreeView;
	SenpTreeViewOptions options;
	HWND window{}, tree{};
	std::unordered_map<HTREEITEM, std::unique_ptr<Row>> rows;
	std::map<std::wstring, HTREEITEM, std::less<>> items;
	std::set<std::wstring, std::less<>> dirty;
	controls::COverlayScrollbar scrollbar;
	theme::CThemeFont font;
	theme::ThemePalette palette{ theme::CThemeService::PaletteFor(theme::ThemeMode::Dark) };
	layout::EViewContainerLocation location{ layout::EViewContainerLocation::Sidebar };
	unsigned int dpi{ 96 };
	std::uint64_t nextToken{ 1 }, armed{}, invoking{};
	//! An inline row action armed by a press, and the one posted for Invoke.
	std::uint64_t armedActionToken{};
	std::wstring armedAction, pendingActionRow, pendingAction;
	HTREEITEM hover{};
	bool closed{}, failed{}, visible{}, synchronizing{}, posted{}, invokePosted{}, observed{}, invokeExpand{};
public:
	explicit Impl(SenpTreeViewOptions value) : options(std::move(value)) {}
	~Impl() { Close(); }
	bool Usable() const noexcept { return !closed && !failed && window && tree; }
	theme::ThemeColor Surface() const noexcept { return location == layout::EViewContainerLocation::Panel ? palette.bottomPanel : palette.sideBar; }
	Row* Find(HTREEITEM item) const noexcept { const auto it = rows.find(item); return it == rows.end() ? nullptr : it->second.get(); }
	HTREEITEM Handle(std::wstring_view id) const noexcept { const auto it = items.find(id); return it == items.end() ? nullptr : it->second; }
	void Interaction() { if (options.host.interactionChanged) options.host.interactionChanged(); }
	void Fault() noexcept
	{
		if (failed || closed) return;
		failed = true; armed = invoking = 0;
		if (observed) { options.provider->Unobserve(*this); observed = false; options.provider->Close(); }
		if (window) ::KillTimer(window, kDeadlineTimer);
		scrollbar.Destroy();
		if (window) ::DestroyWindow(window);
		if (auto report = std::exchange(options.host.projectionFailed, {})) report();
	}
	void Close() noexcept
	{
		if (closed) return;
		closed = true;
		options.host.interactionChanged = {};
		options.host.projectionFailed = {};
		if (observed) { options.provider->Unobserve(*this); observed = false; options.provider->Close(); }
		if (window) ::KillTimer(window, kDeadlineTimer);
		scrollbar.Destroy();
		if (window) ::DestroyWindow(window);
		window = tree = nullptr; rows.clear(); items.clear(); dirty.clear(); font.Reset();
	}
	bool Initialize()
	{
		if (!options.provider || options.provider->Model().IsClosed() || !::IsWindow(options.host.parent)
			|| options.title.empty() || options.title.size() > 1024) return false;
		WNDCLASSEXW cls{ sizeof(cls) }; cls.lpfnWndProc = Procedure; cls.hInstance = ::GetModuleHandleW(nullptr);
		cls.hCursor = ::LoadCursorW(nullptr, IDC_ARROW); cls.lpszClassName = kClass;
		if (!::RegisterClassExW(&cls) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
		INITCOMMONCONTROLSEX controls{ sizeof(controls), ICC_TREEVIEW_CLASSES };
		if (!::InitCommonControlsEx(&controls)) return false;
		window = ::CreateWindowExW(WS_EX_CONTROLPARENT, kClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
			0, 0, 0, 0, options.host.parent, nullptr, cls.hInstance, this);
		if (!window) return false;
		tree = ::CreateWindowExW(0, WC_TREEVIEWW, options.title.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS
			| TVS_HASBUTTONS | TVS_LINESATROOT | TVS_FULLROWSELECT | TVS_SHOWSELALWAYS | TVS_NOHSCROLL | TVS_INFOTIP | TVS_DISABLEDRAGDROP | TVS_NONEVENHEIGHT,
			0, 0, 0, 0, window, reinterpret_cast<HMENU>(1), cls.hInstance, nullptr);
		if (!tree || !::SetWindowSubclass(tree, TreeProcedure, kTreeSubclass, reinterpret_cast<DWORD_PTR>(this))) return false;
		::SendMessageW(tree, TVM_SETEXTENDEDSTYLE, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
		if (!scrollbar.Create(window, tree, [this](int position) {
			if (!Usable()) return;
			auto item = TreeView_GetRoot(tree);
			for (int row = 0; item && row < position; ++row) item = TreeView_GetNextVisible(tree, item);
			if (item) TreeView_SelectSetFirstVisible(tree, item);
			scrollbar.Update();
		})) return false;
		observed = options.provider->Observe(*this);
		if (!observed || !Metrics()) return false;
		TreeChanged(L""); return true;
	}
	bool Metrics()
	{
		if (!font.Recreate(theme::ThemeFontKind::Chrome, dpi)) return false;
		SetWindowFont(tree, font.Get(), FALSE);
		TreeView_SetItemHeight(tree, Dip(viewcontainer::kViewPaneRowDip, dpi)); TreeView_SetIndent(tree, Dip(kTreeIndentDip, dpi));
		TreeView_SetBkColor(tree, Surface().ToColorRef()); TreeView_SetTextColor(tree, palette.primaryText.ToColorRef());
		scrollbar.SetDpi(dpi); scrollbar.SetColors(controls::ResolveOverlayScrollbarColors(palette, Surface()));
		return true;
	}
	void TreeChanged(std::wstring_view parentId) noexcept override
	{
		if (!Usable()) return;
		try {
			if (parentId.empty() || dirty.size() >= kMaximumTreeLoads) { dirty.clear(); dirty.emplace(); }
			else if (!dirty.contains(L"")) dirty.emplace(parentId);
			if (!posted) { posted = ::PostMessageW(window, kSync, 0, 0) != FALSE; if (!posted) Fault(); }
		} catch (...) { Fault(); }
	}
	std::wstring Label(const TreeNodeSnapshot& node) const
	{ return node.item.description.empty() ? node.item.label : node.item.label + L" - " + node.item.description; }
	//! The text a failed Retry row appends to the Retry label: a host reason
	//! resolves through the reason table, a provider message through the exact
	//! token table, and everything else is the provider's own text.
	std::wstring_view FailureText(TreeFailureReason reason) const
	{
		const auto index = static_cast<std::size_t>(reason);
		if (index < kTreeFailureReasonCount && !options.failureTexts[index].empty()) return options.failureTexts[index];
		return index < std::size(kDefaultFailureTexts) && !kDefaultFailureTexts[index].empty()
			? kDefaultFailureTexts[index] : kDefaultFailureTexts[static_cast<std::size_t>(TreeFailureReason::LoadFailed)];
	}
	std::wstring_view TokenText(TreeTokenText group) const
	{
		const auto index = static_cast<std::size_t>(group);
		if (index < kTreeTokenTextCount && !options.tokenTexts[index].empty()) return options.tokenTexts[index];
		return kDefaultTokenTexts[index];
	}
	std::wstring_view MessageText(const TreeNodeSnapshot& node) const
	{
		if (node.reason != TreeFailureReason::ProviderMessage) return FailureText(node.reason);
		for (const auto& [token, group] : kTokenGroups) if (token == node.message) return TokenText(group);
		return node.message;
	}
	void Insert(std::unique_ptr<Row> row, HTREEITEM parent, bool hasChildren)
	{
		row->token = nextToken++;
		TVINSERTSTRUCTW insert{}; insert.hParent = parent; insert.hInsertAfter = TVI_LAST;
		insert.item.mask = TVIF_TEXT | TVIF_CHILDREN;
		insert.item.pszText = row->label.data(); insert.item.cChildren = hasChildren ? 1 : 0;
		row->handle = TreeView_InsertItem(tree, &insert);
		if (!row->handle) { Fault(); return; }
		if (row->kind == RowKind::Item) items[row->id] = row->handle;
		rows.emplace(row->handle, std::move(row));
	}
	std::vector<std::wstring> CurrentChildren(HTREEITEM parent) const
	{
		std::vector<std::wstring> result;
		for (auto item = parent == TVI_ROOT ? TreeView_GetRoot(tree) : TreeView_GetChild(tree, parent); item; item = TreeView_GetNextSibling(tree, item))
			if (const auto* row = Find(item); row && row->kind == RowKind::Item) result.push_back(row->id);
		return result;
	}
	void DeleteChildren(HTREEITEM parent)
	{
		while (const auto item = parent == TVI_ROOT ? TreeView_GetRoot(tree) : TreeView_GetChild(tree, parent))
			if (!TreeView_DeleteItem(tree, item)) { Fault(); return; }
	}
	void Status(const TreeNodeSnapshot& node, HTREEITEM parent)
	{
		for (auto item = parent == TVI_ROOT ? TreeView_GetRoot(tree) : TreeView_GetChild(tree, parent); item;) {
			const auto next = TreeView_GetNextSibling(tree, item);
			if (const auto* row = Find(item); row && row->kind != RowKind::Item) TreeView_DeleteItem(tree, item);
			item = next;
		}
		auto row = std::make_unique<Row>(); row->parent = node.item.id;
		switch (node.state) {
		case TreeChildrenState::Loading: row->kind = RowKind::Loading; row->label = options.loadingText; break;
		case TreeChildrenState::Partial: row->kind = RowKind::More; row->label = options.loadMoreText; break;
		case TreeChildrenState::Failed: row->kind = RowKind::Retry; row->label = options.retryText;
			if (const auto text = MessageText(node); !text.empty()) row->label += L" - " + std::wstring(text); break;
		case TreeChildrenState::Empty: row->kind = RowKind::Empty; row->label = options.noItemsText; break;
		case TreeChildrenState::Unrequested: case TreeChildrenState::Stale: row->kind = RowKind::Unrequested; row->label = options.notLoadedText; break;
		case TreeChildrenState::Stopped: row->kind = RowKind::Stopped; row->label = options.providerUnavailableText; break;
		default: return;
		}
		if (node.state == TreeChildrenState::Empty && parent != TVI_ROOT) return;
		Insert(std::move(row), parent, false);
	}
	void RelabelStatusRows()
	{
		for (auto& [handle, row] : rows) {
			if (row->kind == RowKind::Item) continue;
			const auto* parent = options.provider->Model().Inspect(row->parent);
			if (!parent) continue;
			std::wstring label;
			switch (row->kind) {
			case RowKind::Loading: label = options.loadingText; break;
			case RowKind::More: label = options.loadMoreText; break;
			case RowKind::Retry:
				label = options.retryText;
				if (const auto text = MessageText(*parent); !text.empty()) label += L" - " + std::wstring(text);
				break;
			case RowKind::Empty: label = options.noItemsText; break;
			case RowKind::Unrequested: label = options.notLoadedText; break;
			case RowKind::Stopped: label = options.providerUnavailableText; break;
			case RowKind::Item: continue;
			}
			row->label = std::move(label);
			TVITEMW item{}; item.mask = TVIF_TEXT; item.hItem = handle; item.pszText = row->label.data();
			if (!TreeView_SetItem(tree, &item)) { Fault(); return; }
		}
		::InvalidateRect(tree, nullptr, FALSE);
	}
	void SyncBranch(std::wstring_view id)
	{
		const auto* parent = options.provider->Model().Inspect(id);
		if (!parent) return;
		const auto parentHandle = id.empty() ? TVI_ROOT : Handle(id);
		if (!parentHandle) return;
		if (CurrentChildren(parentHandle) != parent->children) {
			DeleteChildren(parentHandle);
			for (const auto& child : parent->children) {
				const auto* node = options.provider->Model().Inspect(child); if (!node) { Fault(); return; }
				auto row = std::make_unique<Row>(); row->id = child; row->parent = std::wstring(id); row->label = Label(*node);
				Insert(std::move(row), parentHandle, node->item.collapsibleState != TreeItemCollapsibleState::None);
				if (!Usable()) return;
			}
		}
		for (const auto& child : parent->children) {
			const auto* node = options.provider->Model().Inspect(child);
			const auto item = Handle(child); auto* row = Find(item);
			if (!node || !row) { Fault(); return; }
			row->label = Label(*node);
			TVITEMW value{}; value.mask = TVIF_TEXT | TVIF_CHILDREN; value.hItem = item; value.pszText = row->label.data();
			value.cChildren = node->item.collapsibleState != TreeItemCollapsibleState::None ? 1 : 0;
			if (!TreeView_SetItem(tree, &value)) { Fault(); return; }
			if (node->item.collapsibleState == TreeItemCollapsibleState::None) DeleteChildren(item);
			else if (node->expanded) SyncBranch(child);
			TreeView_Expand(tree, item, node->expanded ? TVE_EXPAND : TVE_COLLAPSE);
		}
		Status(*parent, parentHandle);
	}
	void Deadline()
	{
		::KillTimer(window, kDeadlineTimer);
		if (const auto deadline = options.provider->NextDeadline()) {
			const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(*deadline - Now()).count();
			if (!::SetTimer(window, kDeadlineTimer, static_cast<UINT>(std::clamp<std::int64_t>(milliseconds + 1, 1, 30001)), nullptr)) Fault();
		}
	}
	void Synchronize()
	{
		posted = false;
		const auto first = TreeView_GetFirstVisible(tree); const auto* firstRow = Find(first);
		const std::wstring anchor = firstRow ? firstRow->id : L"";
		synchronizing = true;
		struct Guard final { bool& flag; ~Guard() { flag = false; } } guard{ synchronizing };
		if (dirty.contains(L"")) SyncBranch(L"");
		else for (const auto& id : dirty) {
			if (!Handle(id)) { SyncBranch(L""); break; }
			SyncBranch(id);
			if (const auto* node = options.provider->Model().Inspect(id)) TreeView_Expand(tree, Handle(id), node->expanded ? TVE_EXPAND : TVE_COLLAPSE);
		}
		dirty.clear();
		if (!Usable()) return;
		const auto selection = options.provider->Model().Selection();
		const auto selected = Handle(selection);
		if (selected != TreeView_GetSelection(tree)) TreeView_SelectItem(tree, selected);
		if (!anchor.empty()) if (auto item = Handle(anchor)) {
			// Restoring a now-hidden child with TVGN_FIRSTVISIBLE silently
			// expands its ancestors. Anchor to the collapsed parent instead.
			for (auto parent = TreeView_GetParent(tree, item); parent; parent = TreeView_GetParent(tree, parent))
				if (!(TreeView_GetItemState(tree, parent, TVIS_EXPANDED) & TVIS_EXPANDED)) item = parent;
			TreeView_SelectSetFirstVisible(tree, item);
		}
			scrollbar.Update(); ::InvalidateRect(tree, nullptr, FALSE); Deadline();
	}
	Row* Hit(POINT point, bool activationOnly) const noexcept
	{
		TVHITTESTINFO hit{}; hit.pt = point; const auto item = TreeView_HitTest(tree, &hit);
		if (activationOnly && !(hit.flags & (TVHT_ONITEMLABEL | TVHT_ONITEMICON | TVHT_ONITEMRIGHT))) return nullptr;
		return Find(item);
	}
	void QueueInvoke(Row* row, bool explicitExpand = false)
	{
		if (!row || (row->kind != RowKind::Item && row->kind != RowKind::More && row->kind != RowKind::Retry)) return;
		invoking = row->token;
		invokeExpand = explicitExpand;
		if (!invokePosted) { invokePosted = ::PostMessageW(window, kInvoke, 0, 0) != FALSE; if (!invokePosted) Fault(); }
	}
	//! Inline actions show on the hovered or selected item row, right-aligned in
	//! declaration order from the right edge, as VS Code's action bar does.
	std::vector<std::pair<RECT, SenpTreeItemAction>> Actions(HTREEITEM item) const
	{
		std::vector<std::pair<RECT, SenpTreeItemAction>> result;
		const auto* row = Find(item);
		if (!row || row->kind != RowKind::Item || (item != hover && item != TreeView_GetSelection(tree))) return result;
		RECT line{}; if (!TreeView_GetItemRect(tree, item, &line, FALSE)) return result;
		RECT client{}; ::GetClientRect(tree, &client);
		const int side = Dip(viewcontainer::kViewPaneIconDip, dpi), gap = Dip(kInlineActionGapDip, dpi), top = line.top + (line.bottom - line.top - side) / 2;
		int right = client.right - Dip(kRowRightInsetDip, dpi);
		auto actions = options.provider->ItemActions(row->id);
		for (auto it = actions.rbegin(); it != actions.rend(); ++it) {
			result.emplace_back(RECT{ right - side, top, right, top + side }, std::move(*it));
			right -= side + gap;
		}
		std::ranges::reverse(result);
		return result;
	}
	const SenpTreeItemAction* ActionAt(const std::vector<std::pair<RECT, SenpTreeItemAction>>& actions, POINT point) const noexcept
	{
		for (const auto& [rect, action] : actions) if (::PtInRect(&rect, point)) return &action;
		return nullptr;
	}
	//! The row and command under a point, or null when the point is not on a
	//! visible inline action.
	std::optional<std::pair<Row*, std::wstring>> HitAction(POINT point) const
	{
		TVHITTESTINFO hit{}; hit.pt = point; const auto item = TreeView_HitTest(tree, &hit);
		auto* row = Find(item); if (!row) return {};
		const auto actions = Actions(item);
		const auto* action = ActionAt(actions, point);
		if (!action) return {};
		return std::pair{ row, action->CommandId() };
	}
	void Invoke()
	{
		invokePosted = false;
		if (!pendingAction.empty()) {
			const auto id = std::exchange(pendingActionRow, {}), command = std::exchange(pendingAction, {});
			(void)options.provider->ExecuteItemAction(id, command);
			return;
		}
		const auto token = std::exchange(invoking, 0);
		for (const auto& [handle, row] : rows) if (row->token == token) {
			const auto id = row->id, parent = row->parent; const auto kind = row->kind;
			if (kind == RowKind::More) (void)options.provider->LoadNext(parent, Now());
			else if (kind == RowKind::Retry) (void)options.provider->Retry(parent, Now());
			else {
				const auto* node = options.provider->Model().Inspect(id);
				if (node && node->item.commandId.empty() && (invokeExpand || options.expandOnSingleClick) && node->item.collapsibleState != TreeItemCollapsibleState::None)
					(void)options.provider->SetExpanded(id, !node->expanded, Now());
				else (void)options.provider->Execute(id);
			}
			return;
		}
	}
	void Draw(NMTVCUSTOMDRAW& draw)
	{
		const auto item = reinterpret_cast<HTREEITEM>(draw.nmcd.dwItemSpec); const auto* row = Find(item); if (!row) return;
		RECT line{}; if (!TreeView_GetItemRect(tree, item, &line, FALSE)) return;
		RECT text{}; if (!TreeView_GetItemRect(tree, item, &text, TRUE)) return;
		RECT client{}; ::GetClientRect(tree, &client); line.left = client.left; line.right = client.right;
		const bool selected = (draw.nmcd.uItemState & CDIS_SELECTED) != 0, focused = ::GetFocus() == tree;
		Fill(draw.nmcd.hdc, line, (selected ? focused ? palette.accent : palette.raised : hover == item ? palette.raised : Surface()).ToColorRef());
		const auto oldFont = ::SelectObject(draw.nmcd.hdc, font.Get()); const auto oldMode = ::SetBkMode(draw.nmcd.hdc, TRANSPARENT);
		const auto main = selected && focused ? palette.highlightText : palette.primaryText;
		const auto secondary = selected && focused ? palette.highlightText : palette.descriptionText;
		std::wstring_view label = row->label, description;
		if (row->kind == RowKind::Item) {
			if (const auto* node = options.provider->Model().Inspect(row->id)) {
				label = node->item.label;
				description = node->item.description;
				if (node->item.collapsibleState != TreeItemCollapsibleState::None) {
					// Match the Explorer's optical size and keep the glyph in the native hit region.
					const int size = Dip(kTreeIndentDip, dpi);
					const LONG top = line.top + (line.bottom - line.top - size) / 2;
					const LONG right = text.left - Dip(kTwistieGapDip, dpi);
					viewcontainer::PaintViewPaneIcon(draw.nmcd.hdc, { right - size, top, right, top + size },
						node->expanded ? L"chevron-down" : L"chevron-right", main.ToColorRef());
				}
				// The native label rectangle still owns the row depth and hit testing.
				text.left += Dip(kTreeContentInsetDip, dpi);
				if (!node->item.icon.empty()) {
					const int side = Dip(viewcontainer::kViewPaneIconDip, dpi);
					const LONG top = line.top + (line.bottom - line.top - side) / 2;
					viewcontainer::PaintViewPaneIcon(draw.nmcd.hdc, { text.left, top, text.left + side, top + side }, node->item.icon, main.ToColorRef());
					text.left += side + Dip(kLabelGapDip, dpi);
				}
			}
		}
		text.top = line.top;
		text.bottom = line.bottom;
		text.right = client.right - Dip(kRowRightInsetDip, dpi);
		if (const auto actions = Actions(item); !actions.empty()) {
			for (const auto& [rect, action] : actions)
				viewcontainer::PaintViewPaneIcon(draw.nmcd.hdc, rect, action.Icon(), main.ToColorRef());
			text.right = actions.front().first.left - Dip(kInlineActionGapDip, dpi);
		}
		const auto oldColor = ::SetTextColor(draw.nmcd.hdc, main.ToColorRef());
		constexpr UINT textFlags = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX;
		if (text.right > text.left) {
			::DrawTextW(draw.nmcd.hdc, label.data(), static_cast<int>(label.size()), &text, textFlags);
		}
		if (!description.empty() && text.right > text.left) {
			// A secondary description uses the width left after the complete title.
			SIZE labelSize{};
			::GetTextExtentPoint32W(draw.nmcd.hdc, label.data(), static_cast<int>(label.size()), &labelSize);
			text.left += labelSize.cx + Dip(kLabelGapDip, dpi);
			if (text.right > text.left) {
				::SetTextColor(draw.nmcd.hdc, secondary.ToColorRef());
				::DrawTextW(draw.nmcd.hdc, description.data(), static_cast<int>(description.size()), &text, textFlags);
			}
		}
		::SetTextColor(draw.nmcd.hdc, oldColor); ::SetBkMode(draw.nmcd.hdc, oldMode); ::SelectObject(draw.nmcd.hdc, oldFont);
	}
	LRESULT Message(UINT message, WPARAM wParam, LPARAM lParam)
	{
		if (message == WM_PAINT || message == WM_PRINTCLIENT) {
			PAINTSTRUCT paint{}; const auto dc = message == WM_PAINT ? ::BeginPaint(window, &paint) : reinterpret_cast<HDC>(wParam);
			RECT client{}; ::GetClientRect(window, &client); Fill(dc, client, Surface().ToColorRef());
			if (message == WM_PAINT) ::EndPaint(window, &paint); return 0;
		}
		if (!Usable()) return ::DefWindowProcW(window, message, wParam, lParam);
		if (message == kSync) { Synchronize(); return 0; }
		if (message == kInvoke) { Invoke(); return 0; }
		if (message == WM_TIMER && wParam == kDeadlineTimer) { ::KillTimer(window, kDeadlineTimer); options.provider->Pump(Now()); Deadline(); return 0; }
		if (message == WM_NOTIFY) {
			const auto* notice = reinterpret_cast<const NMHDR*>(lParam); if (!notice || notice->hwndFrom != tree) return 0;
			if (notice->code == TVN_DELETEITEMW) {
				const auto handle = reinterpret_cast<const NMTREEVIEWW*>(notice)->itemOld.hItem;
				if (const auto* row = Find(handle); row && row->kind == RowKind::Item) items.erase(row->id);
				if (hover == handle) hover = nullptr;
				rows.erase(handle); return 0;
			}
			if (notice->code == NM_CUSTOMDRAW) {
				auto* draw = reinterpret_cast<NMTVCUSTOMDRAW*>(lParam);
				if (draw->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
				if (draw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) { Draw(*draw); return CDRF_SKIPDEFAULT; }
			}
			if (notice->code == TVN_GETINFOTIPW) {
				auto* tip = reinterpret_cast<NMTVGETINFOTIPW*>(lParam);
				const auto* row = Find(tip->hItem);
				if (row && tip->cchTextMax > 0) {
					const auto* node = row->kind == RowKind::Item ? options.provider->Model().Inspect(row->id) : nullptr;
					const auto& text = node && !node->item.tooltip.empty() ? node->item.tooltip : row->label;
					::wcsncpy_s(tip->pszText, static_cast<std::size_t>(tip->cchTextMax), text.c_str(), _TRUNCATE);
				}
				return 0;
			}
			if (synchronizing) return 0;
			if (notice->code == TVN_ITEMEXPANDINGW) {
				const auto* change = reinterpret_cast<const NMTREEVIEWW*>(notice);
				const auto* row = Find(change->itemNew.hItem);
				if (row && row->kind == RowKind::Item) (void)options.provider->SetExpanded(row->id, (change->action & TVE_EXPAND) != 0, Now());
				return TRUE; // The coalesced projection applies the admitted model state.
			}
			if (notice->code == TVN_SELCHANGEDW) {
				const auto* row = Find(reinterpret_cast<const NMTREEVIEWW*>(notice)->itemNew.hItem);
				if (row && row->kind == RowKind::Item) (void)options.provider->Select(row->id);
				Interaction(); return 0;
			}
		}
		return ::DefWindowProcW(window, message, wParam, lParam);
	}
	static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept
	{
		auto* state = reinterpret_cast<Impl*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
		if (message == WM_NCCREATE) { state = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams); state->window = window; ::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state)); }
		if (!state) return ::DefWindowProcW(window, message, wParam, lParam);
		if (message == WM_NCDESTROY) { state->window = nullptr; ::SetWindowLongPtrW(window, GWLP_USERDATA, 0); if (!state->closed) state->Fault(); return ::DefWindowProcW(window, message, wParam, lParam); }
		try { return state->Message(message, wParam, lParam); } catch (...) { state->Fault(); return 0; }
	}
	static LRESULT CALLBACK TreeProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR data) noexcept
	{
		auto& state = *reinterpret_cast<Impl*>(data);
		if (message == WM_NCDESTROY) { ::RemoveWindowSubclass(window, TreeProcedure, kTreeSubclass); state.tree = nullptr; if (!state.closed) state.Fault(); return ::DefSubclassProc(window, message, wParam, lParam); }
		if (!state.Usable()) return ::DefSubclassProc(window, message, wParam, lParam);
		try {
			// TVM_EXPAND stops notifying after TVIS_EXPANDEDONCE. Intercept
			// external/native-accessibility requests before that silent path so
			// every repetition still updates the authoritative model.
			if (message == TVM_EXPAND && !state.synchronizing) {
				const auto* row = state.Find(reinterpret_cast<HTREEITEM>(lParam));
				if (!row || row->kind != RowKind::Item || (wParam != TVE_EXPAND && wParam != TVE_COLLAPSE && wParam != TVE_TOGGLE)) return FALSE;
				const auto* node = state.options.provider->Model().Inspect(row->id); if (!node) return FALSE;
				const bool expand = wParam == TVE_TOGGLE ? !node->expanded : wParam == TVE_EXPAND;
				const auto result = state.options.provider->SetExpanded(row->id, expand, Now());
				return result == TreeResult::Applied || result == TreeResult::Unchanged;
			}
			// An inline row action is its own button: a press on it neither
			// selects nor arms the row, and it runs on a matched release.
			if (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK) {
				if (const auto action = state.HitAction({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) })) {
					state.armed = 0; state.armedActionToken = action->first->token; state.armedAction = action->second;
					return 0;
				}
				state.armedActionToken = 0; state.armedAction.clear();
			}
			if (message == WM_LBUTTONUP && !state.armedAction.empty()) {
				const auto action = state.HitAction({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) });
				const auto command = std::exchange(state.armedAction, {});
				const auto token = std::exchange(state.armedActionToken, 0);
				if (action && action->first->token == token && action->second == command && !state.invokePosted) {
					state.pendingActionRow = action->first->id; state.pendingAction = command;
					state.invokePosted = ::PostMessageW(state.window, kInvoke, 0, 0) != FALSE;
					if (!state.invokePosted) state.Fault();
				}
				return 0;
			}
			if (message == WM_LBUTTONDOWN) { const auto* row = state.Hit({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) }, true); state.armed = row ? row->token : 0; }
			if (message == WM_LBUTTONUP) {
				auto* row = state.Hit({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) }, true);
				if (row && row->token == state.armed) state.QueueInvoke(row);
				state.armed = 0;
			}
			if (message == WM_CANCELMODE || message == WM_CAPTURECHANGED) { state.armed = state.armedActionToken = 0; state.armedAction.clear(); }
			if (message == WM_LBUTTONDBLCLK) {
				if (!state.options.expandOnSingleClick) state.QueueInvoke(state.Hit({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) }, true), true);
				return 0; // Native double-click expansion must not bypass the command/twistie rule.
			}
			if (message == WM_KEYDOWN && wParam == VK_RETURN) { state.QueueInvoke(state.Find(TreeView_GetSelection(window)), true); return 0; }
			if (message == WM_GETDLGCODE) {
				const auto* key = reinterpret_cast<const MSG*>(lParam);
				if (key && key->message == WM_KEYDOWN && key->wParam == VK_RETURN) return DLGC_WANTMESSAGE;
			}
			if (message == WM_MOUSEMOVE || message == WM_MOUSELEAVE) {
				const auto* row = message == WM_MOUSEMOVE ? state.Hit({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) }, false) : nullptr;
				const auto hovered = row ? row->handle : nullptr;
				if (hovered != state.hover) { state.hover = hovered; ::InvalidateRect(window, nullptr, FALSE); }
				if (message == WM_MOUSEMOVE) { TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE, window, 0 }; ::TrackMouseEvent(&tracking); }
				state.Interaction();
			}
			if (message == WM_SETFOCUS || message == WM_KILLFOCUS) { ::InvalidateRect(window, nullptr, FALSE); state.Interaction(); }
			const auto result = ::DefSubclassProc(window, message, wParam, lParam);
			if (message == WM_MOUSEWHEEL || message == WM_VSCROLL || message == WM_KEYDOWN || message == WM_SIZE) state.scrollbar.Update();
			return result;
		} catch (...) { state.Fault(); return 0; }
	}
};

CSenpTreeView::CSenpTreeView(SenpTreeViewOptions options) : m_impl(std::make_unique<Impl>(std::move(options))) {}
CSenpTreeView::~CSenpTreeView() = default;
std::unique_ptr<CSenpTreeView> CSenpTreeView::Create(SenpTreeViewOptions options) noexcept
{
	try { auto result = std::unique_ptr<CSenpTreeView>(new CSenpTreeView(std::move(options))); return result->m_impl->Initialize() ? std::move(result) : nullptr; }
	catch (...) { return {}; }
}
HWND CSenpTreeView::Window() const noexcept { return m_impl->window; }
HWND CSenpTreeView::TreeWindow() const noexcept { return m_impl->tree; }
bool CSenpTreeView::IsUsable() const noexcept { return m_impl->Usable(); }
void CSenpTreeView::SetLocalizedStatusText(std::wstring loading, std::wstring loadMore,
	std::wstring retry, std::wstring noItems, std::wstring notLoaded,
	std::wstring providerUnavailable) noexcept
{
	if (!m_impl->Usable()) return;
	try {
		auto& options = m_impl->options;
		options.loadingText = std::move(loading); options.loadMoreText = std::move(loadMore);
		options.retryText = std::move(retry); options.noItemsText = std::move(noItems);
		options.notLoadedText = std::move(notLoaded); options.providerUnavailableText = std::move(providerUnavailable);
		m_impl->RelabelStatusRows();
	} catch (...) { m_impl->Fault(); }
}
void CSenpTreeView::SetLocalizedFailureText(std::array<std::wstring, kTreeFailureReasonCount> reasons,
	std::array<std::wstring, kTreeTokenTextCount> tokens) noexcept
{
	if (!m_impl->Usable()) return;
	try {
		m_impl->options.failureTexts = std::move(reasons);
		m_impl->options.tokenTexts = std::move(tokens);
		m_impl->RelabelStatusRows();
	} catch (...) { m_impl->Fault(); }
}
void CSenpTreeView::Layout(const RECT& bounds, unsigned int dpi) noexcept
{
	auto& state = *m_impl; if (!state.Usable()) return;
	if (dpi > 768 || bounds.right < bounds.left || bounds.bottom < bounds.top
		|| bounds.right - static_cast<std::int64_t>(bounds.left) > 1000000 || bounds.bottom - static_cast<std::int64_t>(bounds.top) > 1000000) { state.Fault(); return; }
	try {
		const auto next = dpi ? dpi : 96;
		if (state.dpi != next) { state.dpi = next; if (!state.Metrics()) { state.Fault(); return; } }
		const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
		if (!::SetWindowPos(state.window, nullptr, bounds.left, bounds.top, width, height, SWP_NOZORDER | SWP_NOACTIVATE)
			|| !::SetWindowPos(state.tree, nullptr, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE)) { state.Fault(); return; }
		state.scrollbar.Update(); ::InvalidateRect(state.tree, nullptr, FALSE);
	} catch (...) { state.Fault(); }
}
void CSenpTreeView::SetVisible(bool visible) noexcept
{
	auto& state = *m_impl; if (!state.Usable()) return;
	try { state.visible = visible; state.options.provider->SetVisible(visible, Now()); ::ShowWindow(state.window, visible ? SW_SHOWNOACTIVATE : SW_HIDE); state.Deadline(); }
	catch (...) { state.Fault(); }
}
void CSenpTreeView::SetPalette(const theme::ThemePalette& palette, layout::EViewContainerLocation location) noexcept
{
	auto& state = *m_impl; if (!state.Usable()) return;
	state.palette = palette; state.location = location;
	try { if (!state.Metrics()) { state.Fault(); return; } state.scrollbar.Update(); ::InvalidateRect(state.tree, nullptr, FALSE); ::InvalidateRect(state.window, nullptr, FALSE); }
	catch (...) { state.Fault(); }
}
bool CSenpTreeView::Focus() noexcept
{
	if (!m_impl->Usable() || !m_impl->visible || !::IsWindowVisible(m_impl->tree)) return false;
	::SetFocus(m_impl->tree); return ::GetFocus() == m_impl->tree;
}
bool CSenpTreeView::PreTranslate(MSG&) noexcept { return false; }
void CSenpTreeView::Close() noexcept { m_impl->Close(); }

} // namespace workbench::tree
