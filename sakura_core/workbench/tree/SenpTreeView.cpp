/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#include "StdAfx.h"
#include "workbench/tree/SenpTreeView.h"
#include "cxx/ResourceHolder.hpp"
#include "cxx/WindowMessage.hpp"
#include <sakura/foundation/CallbackBoundary.h>
#include "util/WindowTimer.h"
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
using cxx::WindowMessage;
using platform::foundation::CallbackBoundary;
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
	class Row final {
		friend struct Impl;
		const std::wstring id, parent;
		std::wstring label;
		HTREEITEM handle{};
		const std::uint64_t token;
		const RowKind kind;
	public:
		Row(std::uint64_t identity, RowKind type, std::wstring itemId, std::wstring parentId, std::wstring text)
			: id(std::move(itemId)), parent(std::move(parentId)), label(std::move(text)), token(identity), kind(type) {}
	};
private:
	friend class CSenpTreeView;
	SenpTreeViewOptions options;
	// WM_NCCREATE transfers ownership. External destruction releases the
	// root before the child subclass can report a second destruction.
	cxx::ResourceHolder<&::DestroyWindow> window;
	WindowMessage::Handle tree{};
	std::unordered_map<HTREEITEM, std::unique_ptr<Row>> rows;
	std::map<std::wstring, HTREEITEM, std::less<>> items;
	std::set<std::wstring, std::less<>> dirty;
	sakura::win32::WindowTimer deadlineTimer;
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
	enum class Lifetime { Open, Failed, Closed };
	Lifetime lifetime{ Lifetime::Open };
	bool visible{}, synchronizing{}, posted{}, invokePosted{}, observed{}, invokeExpand{};
public:
	explicit Impl(SenpTreeViewOptions value) : options(std::move(value)) {}
	~Impl() { Close(); }
	bool Usable() const noexcept { return lifetime == Lifetime::Open && window && tree; }
	theme::ThemeColor Surface() const noexcept { return location == layout::EViewContainerLocation::Panel ? palette.Color(theme::ColorRole::BottomPanel) : palette.Color(theme::ColorRole::SideBar); }
	Row* Find(HTREEITEM item) const noexcept { const auto it = rows.find(item); return it == rows.end() ? nullptr : it->second.get(); }
	HTREEITEM Handle(std::wstring_view id) const noexcept { const auto it = items.find(id); return it == items.end() ? nullptr : it->second; }
	void Interaction() { options.host.NotifyInteraction(); }
	void Finish(Lifetime terminal) noexcept
	{
		if (lifetime != Lifetime::Open) return;
		lifetime = terminal;
		auto report = options.host.DetachNotifications();
		armed = invoking = armedActionToken = 0;
		posted = invokePosted = visible = false;
		deadlineTimer.Stop();
		if (std::exchange(observed, false)) {
			options.provider->Unobserve(*this);
			options.provider->Close();
		}
		scrollbar.Destroy();
		window.reset(nullptr);
		tree = nullptr;
		rows.clear(); items.clear(); dirty.clear(); font.Reset();
		if (terminal == Lifetime::Failed && report) report();
	}
	void Fault() noexcept { Finish(Lifetime::Failed); }
	void Close() noexcept { Finish(Lifetime::Closed); }
	template<class Action>
	void Project(Action&& update) noexcept
	{
		if (Usable() && !CallbackBoundary::Try(update)) Fault();
	}
	template<class Action>
	LRESULT Dispatch(Action&& handle) noexcept
	{
		return CallbackBoundary::Invoke(handle, [this]() noexcept -> LRESULT { Fault(); return 0; });
	}
	bool Initialize()
	{
		if (!options.provider || options.provider->Model().IsClosed() || !::IsWindow(options.host.Parent())
			|| options.title.empty() || options.title.size() > 1024) return false;
		WNDCLASSEXW cls{ sizeof(cls) }; cls.lpfnWndProc = Procedure; cls.hInstance = ::GetModuleHandleW(nullptr);
		cls.hCursor = ::LoadCursorW(nullptr, IDC_ARROW); cls.lpszClassName = kClass;
		if (!::RegisterClassExW(&cls) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
		INITCOMMONCONTROLSEX controls{ sizeof(controls), ICC_TREEVIEW_CLASSES };
		if (!::InitCommonControlsEx(&controls)) return false;
		if (!::CreateWindowExW(WS_EX_CONTROLPARENT, kClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
			0, 0, 0, 0, options.host.Parent(), nullptr, cls.hInstance, this) || !window) return false;
		tree = ::CreateWindowExW(0, WC_TREEVIEWW, options.title.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS
			| TVS_HASBUTTONS | TVS_LINESATROOT | TVS_FULLROWSELECT | TVS_SHOWSELALWAYS | TVS_NOHSCROLL | TVS_INFOTIP | TVS_DISABLEDRAGDROP | TVS_NONEVENHEIGHT,
			0, 0, 0, 0, window, WindowMessage::ChildId(1), cls.hInstance, nullptr);
		if (!tree || !::SetWindowSubclass(tree, TreeProcedure, kTreeSubclass, reinterpret_cast<DWORD_PTR>(this))) return false;
		::SendMessageW(tree, TVM_SETEXTENDEDSTYLE, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
		if (!scrollbar.Create(window, tree, [this](int position) {
			if (!Usable()) return;
			auto item = TreeView_GetRoot(tree);
			for (int row = 0; item && row < position; ++row) item = TreeView_GetNextVisible(tree, item);
			if (item) TreeView_SelectSetFirstVisible(tree, item);
			if (Usable()) scrollbar.Update();
		}, controls::OverlayScrollbarSource::TargetWindowBar)) return false;
		observed = options.provider->Observe(*this);
		if (!observed || !Metrics()) return false;
		TreeChanged(L""); return Usable();
	}
	bool Metrics()
	{
		if (!font.Recreate(theme::ThemeFontKind::Chrome, dpi)) return false;
		SetWindowFont(tree, font.Get(), FALSE);
		TreeView_SetItemHeight(tree, Dip(viewcontainer::kViewPaneRowDip, dpi)); TreeView_SetIndent(tree, Dip(kTreeIndentDip, dpi));
		TreeView_SetBkColor(tree, Surface().ToColorRef()); TreeView_SetTextColor(tree, palette.Color(theme::ColorRole::PrimaryText).ToColorRef());
		scrollbar.SetDpi(dpi); scrollbar.SetColors(controls::ResolveOverlayScrollbarColors(palette, Surface()));
		return Usable();
	}
	void ScheduleSync() noexcept
	{
		if (posted || synchronizing || dirty.empty() || !Usable()) return;
		posted = ::PostMessageW(window, kSync, 0, 0) != FALSE;
		if (!posted) Fault();
	}
	void TreeChanged(std::wstring_view parentId) noexcept override
	{
		Project([&] {
			// A nested native notification invalidates any borrowed snapshot.
			// Finish this dispatch before posting its replacement projection.
			if (synchronizing || parentId.empty() || dirty.size() >= kMaximumTreeLoads) {
				dirty.clear();
				dirty.emplace();
			}
			else if (!dirty.contains(L"")) dirty.emplace(parentId);
			ScheduleSync();
		});
	}
	std::wstring Label(const TreeNodeSnapshot& node) const
	{ return node.Item().Description().empty() ? node.Item().Label() : node.Item().Label() + L" - " + node.Item().Description(); }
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
		if (node.Reason() != TreeFailureReason::ProviderMessage) return FailureText(node.Reason());
		for (const auto& [token, group] : kTokenGroups) if (token == node.Message()) return TokenText(group);
		return node.Message();
	}
	void Insert(std::unique_ptr<Row> row, HTREEITEM parent, bool hasChildren)
	{
		TVINSERTSTRUCTW insert{}; insert.hParent = parent; insert.hInsertAfter = TVI_LAST;
		insert.item.mask = TVIF_TEXT | TVIF_CHILDREN;
		insert.item.pszText = row->label.data(); insert.item.cChildren = hasChildren ? 1 : 0;
		row->handle = TreeView_InsertItem(tree, &insert);
		if (!row->handle) { Fault(); return; }
		if (!Usable()) return;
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
	bool CurrentProjection() const noexcept { return Usable() && dirty.empty(); }
	void DeleteChildren(HTREEITEM parent)
	{
		while (CurrentProjection()) {
			const auto item = parent == TVI_ROOT ? TreeView_GetRoot(tree) : TreeView_GetChild(tree, parent);
			if (!item) return;
			if (!TreeView_DeleteItem(tree, item)) { Fault(); return; }
		}
	}
	std::wstring StatusLabel(RowKind kind, const TreeNodeSnapshot& node) const
	{
		switch (kind) {
		case RowKind::Loading: return options.loadingText;
		case RowKind::More: return options.loadMoreText;
		case RowKind::Retry: {
			auto label = options.retryText;
			if (const auto text = MessageText(node); !text.empty()) label += L" - " + std::wstring(text);
			return label;
		}
		case RowKind::Empty: return options.noItemsText;
		case RowKind::Unrequested: return options.notLoadedText;
		case RowKind::Stopped: return options.providerUnavailableText;
		case RowKind::Item: return Label(node);
		}
		return {};
	}
	void Status(const TreeNodeSnapshot& node, HTREEITEM parent)
	{
		for (auto item = parent == TVI_ROOT ? TreeView_GetRoot(tree) : TreeView_GetChild(tree, parent); item;) {
			const auto next = TreeView_GetNextSibling(tree, item);
			if (const auto* row = Find(item); row && row->kind != RowKind::Item && !TreeView_DeleteItem(tree, item)) {
				Fault();
				return;
			}
			if (!CurrentProjection()) return;
			item = next;
		}
		if (!CurrentProjection()) return;
		RowKind kind;
		switch (node.State()) {
		case TreeChildrenState::Loading: kind = RowKind::Loading; break;
		case TreeChildrenState::Partial: kind = RowKind::More; break;
		case TreeChildrenState::Failed: kind = RowKind::Retry; break;
		case TreeChildrenState::Empty:
			if (parent != TVI_ROOT) return;
			kind = RowKind::Empty; break;
		case TreeChildrenState::Unrequested: case TreeChildrenState::Stale: kind = RowKind::Unrequested; break;
		case TreeChildrenState::Stopped: kind = RowKind::Stopped; break;
		default: return;
		}
		Insert(std::make_unique<Row>(nextToken++, kind, L"", node.Item().Id(), StatusLabel(kind, node)), parent, false);
	}
	void RelabelStatusRows()
	{
		for (auto& [handle, row] : rows) {
			if (row->kind == RowKind::Item) continue;
			const auto* parent = options.provider->Model().Inspect(row->parent);
			if (!parent) continue;
			row->label = StatusLabel(row->kind, *parent);
			TVITEMW item{}; item.mask = TVIF_TEXT; item.hItem = handle; item.pszText = row->label.data();
			if (!TreeView_SetItem(tree, &item)) { Fault(); return; }
			if (!Usable()) return;
		}
		::InvalidateRect(tree, nullptr, FALSE);
	}
	void SyncBranch(std::wstring_view id)
	{
		const auto* parent = options.provider->Model().Inspect(id);
		if (!parent) return;
		const auto parentHandle = id.empty() ? TVI_ROOT : Handle(id);
		if (!parentHandle) return;
		const auto current = CurrentChildren(parentHandle);
		if (!CurrentProjection()) return;
		if (current != parent->Children()) {
			DeleteChildren(parentHandle);
			if (!CurrentProjection()) return;
			for (const auto& child : parent->Children()) {
				const auto* node = options.provider->Model().Inspect(child); if (!node) { Fault(); return; }
				auto row = std::make_unique<Row>(nextToken++, RowKind::Item, child, std::wstring(id), Label(*node));
				Insert(std::move(row), parentHandle, node->Item().CollapsibleState() != TreeItemCollapsibleState::None);
				if (!CurrentProjection()) return;
			}
		}
		for (const auto& child : parent->Children()) {
			const auto* node = options.provider->Model().Inspect(child);
			const auto item = Handle(child); auto* row = Find(item);
			if (!node || !row) { Fault(); return; }
			row->label = Label(*node);
			TVITEMW value{}; value.mask = TVIF_TEXT | TVIF_CHILDREN; value.hItem = item; value.pszText = row->label.data();
			value.cChildren = node->Item().CollapsibleState() != TreeItemCollapsibleState::None ? 1 : 0;
			if (!TreeView_SetItem(tree, &value)) { Fault(); return; }
			if (!CurrentProjection()) return;
			if (node->Item().CollapsibleState() == TreeItemCollapsibleState::None) DeleteChildren(item);
			else if (node->Expanded()) SyncBranch(child);
			if (!CurrentProjection()) return;
			TreeView_Expand(tree, item, node->Expanded() ? TVE_EXPAND : TVE_COLLAPSE);
			if (!CurrentProjection()) return;
		}
		Status(*parent, parentHandle);
	}
	void Deadline()
	{
		deadlineTimer.Stop();
		if (!Usable()) return;
		if (const auto deadline = options.provider->NextDeadline()) {
			const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(*deadline - Now()).count();
			if (!deadlineTimer.Arm(window, kDeadlineTimer, static_cast<UINT>(std::clamp<std::int64_t>(milliseconds + 1, 1, 30001)), nullptr)) Fault();
		}
	}
	void Synchronize()
	{
		if (synchronizing) return;
		posted = false;
		const auto batch = std::exchange(dirty, {});
		synchronizing = true;
		struct Guard final {
			Impl& owner;
			~Guard() { owner.synchronizing = false; owner.ScheduleSync(); }
		} guard{ *this };
		const auto first = TreeView_GetFirstVisible(tree); const auto* firstRow = Find(first);
		const std::wstring anchor = firstRow ? firstRow->id : L"";
		if (!CurrentProjection()) return;
		if (batch.contains(L"")) SyncBranch(L"");
		else for (const auto& id : batch) {
			if (!Handle(id)) { SyncBranch(L""); break; }
			SyncBranch(id);
			if (!CurrentProjection()) return;
			if (const auto* node = options.provider->Model().Inspect(id)) TreeView_Expand(tree, Handle(id), node->Expanded() ? TVE_EXPAND : TVE_COLLAPSE);
			if (!CurrentProjection()) return;
		}
		if (!CurrentProjection()) return;
		const auto selection = options.provider->Model().Selection();
		const auto selected = Handle(selection);
		if (selected != TreeView_GetSelection(tree)) TreeView_SelectItem(tree, selected);
		if (!CurrentProjection()) return;
		if (!anchor.empty()) if (auto item = Handle(anchor)) {
			// Restoring a now-hidden child with TVGN_FIRSTVISIBLE silently
			// expands its ancestors. Anchor to the collapsed parent instead.
			for (auto parent = TreeView_GetParent(tree, item); parent; parent = TreeView_GetParent(tree, parent))
				if (!(TreeView_GetItemState(tree, parent, TVIS_EXPANDED) & TVIS_EXPANDED)) item = parent;
			TreeView_SelectSetFirstVisible(tree, item);
		}
		if (!CurrentProjection()) return;
		scrollbar.Update();
		if (Usable()) ::InvalidateRect(tree, nullptr, FALSE);
		Deadline();
	}
	Row* Hit(POINT point, bool activationOnly) const noexcept
	{
		TVHITTESTINFO hit{}; hit.pt = point; const auto item = TreeView_HitTest(tree, &hit);
		if (activationOnly && !(hit.flags & (TVHT_ONITEMLABEL | TVHT_ONITEMICON | TVHT_ONITEMRIGHT))) return nullptr;
		return Find(item);
	}
	void QueueInvoke(const Row* row, bool explicitExpand = false)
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
				if (node && node->Item().CommandId().empty() && (invokeExpand || options.expandOnSingleClick) && node->Item().CollapsibleState() != TreeItemCollapsibleState::None)
					(void)options.provider->SetExpanded(id, !node->Expanded(), Now());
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
		// Resolve allocating action data before selecting owned resources into the caller's DC.
		const auto actions = Actions(item);
		if (!Usable()) return;
		const bool selected = (draw.nmcd.uItemState & CDIS_SELECTED) != 0, focused = ::GetFocus() == tree;
		Fill(draw.nmcd.hdc, line, (selected ? focused ? palette.Color(theme::ColorRole::Accent) : palette.Color(theme::ColorRole::Raised) : hover == item ? palette.Color(theme::ColorRole::Raised) : Surface()).ToColorRef());
		const auto oldFont = ::SelectObject(draw.nmcd.hdc, font.Get()); const auto oldMode = ::SetBkMode(draw.nmcd.hdc, TRANSPARENT);
		const auto main = selected && focused ? palette.Color(theme::ColorRole::HighlightText) : palette.Color(theme::ColorRole::PrimaryText);
		const auto secondary = selected && focused ? palette.Color(theme::ColorRole::HighlightText) : palette.Color(theme::ColorRole::DescriptionText);
		std::wstring_view label = row->label, description;
		if (row->kind == RowKind::Item) {
			if (const auto* node = options.provider->Model().Inspect(row->id)) {
				label = node->Item().Label();
				description = node->Item().Description();
				if (node->Item().CollapsibleState() != TreeItemCollapsibleState::None) {
					// Match the Explorer's optical size and keep the glyph in the native hit region.
					const int size = Dip(kTreeIndentDip, dpi);
					const LONG top = line.top + (line.bottom - line.top - size) / 2;
					const LONG right = text.left - Dip(kTwistieGapDip, dpi);
					viewcontainer::PaintViewPaneIcon(draw.nmcd.hdc, { right - size, top, right, top + size },
						node->Expanded() ? L"chevron-down" : L"chevron-right", main.ToColorRef());
				}
				// The native label rectangle still owns the row depth and hit testing.
				text.left += Dip(kTreeContentInsetDip, dpi);
				if (!node->Item().Icon().empty()) {
					const int side = Dip(viewcontainer::kViewPaneIconDip, dpi);
					const LONG top = line.top + (line.bottom - line.top - side) / 2;
					viewcontainer::PaintViewPaneIcon(draw.nmcd.hdc, { text.left, top, text.left + side, top + side }, node->Item().Icon(), main.ToColorRef());
					text.left += side + Dip(kLabelGapDip, dpi);
				}
			}
		}
		text.top = line.top;
		text.bottom = line.bottom;
		text.right = client.right - Dip(kRowRightInsetDip, dpi);
		if (!actions.empty()) {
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
	LRESULT Message(UINT message, WindowMessage::Word wParam, WindowMessage::Long lParam)
	{
		if (message == WM_PAINT || message == WM_PRINTCLIENT) {
			PAINTSTRUCT paint{}; const auto dc = message == WM_PAINT ? ::BeginPaint(window, &paint) : reinterpret_cast<HDC>(wParam);
			RECT client{}; ::GetClientRect(window, &client); Fill(dc, client, Surface().ToColorRef());
			if (message == WM_PAINT) ::EndPaint(window, &paint); return 0;
		}
		if (!Usable()) return ::DefWindowProcW(window, message, wParam, lParam);
		if (message == kSync) { Synchronize(); return 0; }
		if (message == kInvoke) { Invoke(); return 0; }
		if (message == WM_TIMER && deadlineTimer.Matches(wParam)) { deadlineTimer.Stop(); options.provider->Pump(Now()); Deadline(); return 0; }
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
					const auto& text = node && !node->Item().Tooltip().empty() ? node->Item().Tooltip() : row->label;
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
	static LRESULT CALLBACK Procedure(WindowMessage::Handle window, UINT message, WindowMessage::Word wParam, WindowMessage::Long lParam) noexcept
	{
		auto* state = reinterpret_cast<Impl*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
		if (message == WM_NCCREATE) {
			state = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
			if (!state) return FALSE;
			::SetLastError(ERROR_SUCCESS);
			if (!::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state))
				&& ::GetLastError() != ERROR_SUCCESS) return FALSE;
			state->window = window;
		}
		if (!state) return ::DefWindowProcW(window, message, wParam, lParam);
		if (message == WM_DESTROY || message == WM_NCDESTROY) {
			(void)state->window.release();
			if (message == WM_NCDESTROY) {
				::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
				state->Fault();
			}
			return ::DefWindowProcW(window, message, wParam, lParam);
		}
		if (!state->window) return ::DefWindowProcW(window, message, wParam, lParam);
		return state->Dispatch([&] { return state->Message(message, wParam, lParam); });
	}
	static LRESULT CALLBACK TreeProcedure(WindowMessage::Handle window, UINT message, WindowMessage::Word wParam,
		WindowMessage::Long lParam, UINT_PTR, DWORD_PTR data) noexcept
	{
		auto& state = *reinterpret_cast<Impl*>(data);
		if (message == WM_NCDESTROY) {
			::RemoveWindowSubclass(window, TreeProcedure, kTreeSubclass);
			state.tree = nullptr;
			state.Fault();
			return ::DefSubclassProc(window, message, wParam, lParam);
		}
		if (!state.Usable()) return ::DefSubclassProc(window, message, wParam, lParam);
		return state.Dispatch([&]() -> LRESULT {
			// TVM_EXPAND stops notifying after TVIS_EXPANDEDONCE. Intercept
			// external/native-accessibility requests before that silent path so
			// every repetition still updates the authoritative model.
			if (message == TVM_EXPAND && !state.synchronizing) {
				const auto* row = state.Find(reinterpret_cast<HTREEITEM>(lParam));
				if (!row || row->kind != RowKind::Item || (wParam != TVE_EXPAND && wParam != TVE_COLLAPSE && wParam != TVE_TOGGLE)) return FALSE;
				const auto* node = state.options.provider->Model().Inspect(row->id); if (!node) return FALSE;
				const bool expand = wParam == TVE_TOGGLE ? !node->Expanded() : wParam == TVE_EXPAND;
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
			if (!state.Usable()) return 0;
			const auto result = ::DefSubclassProc(window, message, wParam, lParam);
			if (state.Usable() && (message == WM_MOUSEWHEEL || message == WM_VSCROLL || message == WM_KEYDOWN || message == WM_SIZE)) state.scrollbar.Update();
			return result;
		});
	}
};

CSenpTreeView::CSenpTreeView(SenpTreeViewOptions options) : m_impl(std::make_unique<Impl>(std::move(options))) {}
CSenpTreeView::~CSenpTreeView() = default;
std::unique_ptr<CSenpTreeView> CSenpTreeView::Create(SenpTreeViewOptions options) noexcept
{
	// The local conversion has private constructor access. Copy elision builds
	// the non-movable view directly in its unique owner's storage.
	struct Construct final {
		SenpTreeViewOptions& options;
		operator CSenpTreeView() && { return CSenpTreeView(std::move(options)); }
	};
	return CallbackBoundary::Invoke([&]() -> std::unique_ptr<CSenpTreeView> {
		auto result = std::make_unique<CSenpTreeView>(Construct{ options });
		if (!result->m_impl->Initialize()) return {};
		return result;
	}, []() noexcept { return std::unique_ptr<CSenpTreeView>{}; });
}
WindowMessage::Handle CSenpTreeView::Window() const noexcept { return m_impl->window.get(); }
WindowMessage::Handle CSenpTreeView::TreeWindow() const noexcept { return m_impl->tree; }
bool CSenpTreeView::IsUsable() const noexcept { return m_impl->Usable(); }
void CSenpTreeView::SetLocalizedStatusText(std::wstring loading, std::wstring loadMore,
	std::wstring retry, std::wstring noItems, std::wstring notLoaded,
	std::wstring providerUnavailable) noexcept
{
	m_impl->Project([&] {
		m_impl->options.SetLocalizedStatusText(std::move(loading), std::move(loadMore), std::move(retry),
			std::move(noItems), std::move(notLoaded), std::move(providerUnavailable));
		m_impl->RelabelStatusRows();
	});
}
void CSenpTreeView::SetLocalizedFailureText(std::array<std::wstring, kTreeFailureReasonCount> reasons,
	std::array<std::wstring, kTreeTokenTextCount> tokens) noexcept
{
	m_impl->Project([&] {
		m_impl->options.SetLocalizedFailureText(std::move(reasons), std::move(tokens));
		m_impl->RelabelStatusRows();
	});
}
void CSenpTreeView::Layout(const RECT& bounds, unsigned int dpi) noexcept
{
	auto& state = *m_impl;
	state.Project([&] {
		if (dpi > 768 || bounds.right < bounds.left || bounds.bottom < bounds.top
			|| bounds.right - static_cast<std::int64_t>(bounds.left) > 1000000
			|| bounds.bottom - static_cast<std::int64_t>(bounds.top) > 1000000) { state.Fault(); return; }
		const auto next = dpi ? dpi : 96;
		if (state.dpi != next) { state.dpi = next; if (!state.Metrics()) { state.Fault(); return; } }
		const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
		if (!::SetWindowPos(state.window, nullptr, bounds.left, bounds.top, width, height, SWP_NOZORDER | SWP_NOACTIVATE)
			|| !state.Usable() || !::SetWindowPos(state.tree, nullptr, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE)) {
			state.Fault();
			return;
		}
		if (state.Usable()) state.scrollbar.Update();
		if (state.Usable()) ::InvalidateRect(state.tree, nullptr, FALSE);
	});
}
void CSenpTreeView::SetVisible(bool visible) noexcept
{
	auto& state = *m_impl;
	state.Project([&] {
		state.visible = visible;
		state.options.provider->SetVisible(visible, Now());
		if (state.Usable()) ::ShowWindow(state.window, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
		state.Deadline();
	});
}
void CSenpTreeView::SetPalette(const theme::ThemePalette& palette, layout::EViewContainerLocation location) noexcept
{
	auto& state = *m_impl;
	state.Project([&] {
		state.palette = palette; state.location = location;
		if (!state.Metrics()) { state.Fault(); return; }
		state.scrollbar.Update();
		if (!state.Usable()) return;
		::InvalidateRect(state.tree, nullptr, FALSE); ::InvalidateRect(state.window, nullptr, FALSE);
	});
}
bool CSenpTreeView::Focus() noexcept
{
	if (!m_impl->Usable() || !m_impl->visible || !::IsWindowVisible(m_impl->tree)) return false;
	::SetFocus(m_impl->tree); return m_impl->Usable() && ::GetFocus() == m_impl->tree;
}
bool CSenpTreeView::PreTranslate(MSG&) noexcept { return false; }
void CSenpTreeView::Close() noexcept { m_impl->Close(); }

} // namespace workbench::tree
