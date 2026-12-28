/*! @file */
/*
Copyright (C) 2026, Sakura Editor Organization

SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>

#include "workbench/extensions/CExtensionsWorkbenchTool.h"

#include "CSelectLang.h"
#include "sakura_rc.h"
#include "senp/SenpManagementService.h"
#include "workbench/SenpWindowExtensions.h"
#include "workbench/extensions/BuiltInExtensionLocalization.h"
#include "workbench/icons/CCodiconFont.h"
#include "workbench/icons/CodiconGlyphTable.h"
#include "workbench/icons/LabelRunPainter.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <windowsx.h>

namespace workbench::extensions {
using cxx::WindowMessage;
namespace {

constexpr wchar_t kWindowClass[] = L"SakuraSenpExtensionsView";
constexpr std::size_t kDeveloperPackagePathLimit = 32768;
constexpr UINT kMaximumDroppedDeveloperPackages = 16;
//! VS Code's extension list delegate publishes an exact 72px row height.
constexpr int kExtensionRowHeightDip = 72;
constexpr int kRowLeftDip = 16;
constexpr int kExtensionIconDip = 36;
constexpr int kExtensionIconGapDip = 12;
constexpr int kEmptyMessageHeightDip = 44;
constexpr int kDiagnosticHeightDip = 44;
constexpr int kEmptyMessageLeftDip = 20;
constexpr int kEmptyMessageRightDip = 12;
//! Use the compact Extensions footer type size and size actions to their labels.
constexpr int kFooterPointSize = 8;
constexpr int kActionButtonLineHeightDip = 14;
constexpr int kActionButtonHorizontalPaddingDip = 5;
constexpr int kActionButtonBorderDip = 1;
constexpr int kActionButtonRightDip = 10;
constexpr int kActionButtonBottomDip = 6;
constexpr int kActionButtonGapDip = 6;
constexpr int kFooterMetadataGapDip = 6;
constexpr int kActionButtonControlBase = 0x7200;
constexpr UINT_PTR kActionButtonSubclassId = 1;

int Scale(int value, unsigned int dpi) noexcept
{
	return ::MulDiv(value, static_cast<int>(dpi == 0 ? 96 : dpi), 96);
}

void Fill(HDC dc, const RECT& bounds, COLORREF color)
{
	const HBRUSH brush = ::CreateSolidBrush(color);
	if (brush == nullptr) return;
	::FillRect(dc, &bounds, brush);
	::DeleteObject(brush);
}

void Text(HDC dc, std::wstring_view value, RECT bounds, COLORREF color, HFONT font, UINT format)
{
	const HGDIOBJ oldFont = font == nullptr ? nullptr : ::SelectObject(dc, font);
	const int oldMode = ::SetBkMode(dc, TRANSPARENT);
	const COLORREF oldColor = ::SetTextColor(dc, color);
	::DrawTextW(dc, value.data(), static_cast<int>(value.size()), &bounds, format | DT_NOPREFIX);
	::SetTextColor(dc, oldColor);
	::SetBkMode(dc, oldMode);
	if (oldFont != nullptr) ::SelectObject(dc, oldFont);
}

std::wstring Localized(UINT resourceId)
{
	return std::wstring(CSelectLang::LoadStringW(resourceId));
}

std::wstring ActionLabel(CExtensionsWorkbenchTool::ERowAction action)
{
	switch (action) {
	case CExtensionsWorkbenchTool::ERowAction::Uninstall:
		return Localized(STR_WORKBENCH_EXTENSIONS_UNINSTALL);
	case CExtensionsWorkbenchTool::ERowAction::Enable:
		return Localized(STR_WORKBENCH_EXTENSIONS_ENABLE);
	case CExtensionsWorkbenchTool::ERowAction::Disable:
		return Localized(STR_WORKBENCH_EXTENSIONS_DISABLE);
	default:
		return Localized(STR_WORKBENCH_EXTENSIONS_INSTALL);
	}
}

std::wstring DeveloperPackageFilter()
{
	std::wstring filter = Localized(STR_WORKBENCH_EXTENSIONS_SENP_FILTER);
	filter.push_back(L'\0');
	filter.append(L"*.senp");
	filter.push_back(L'\0');
	filter.append(Localized(STR_DLGOPNFL_EXTNAME3));
	filter.append(L" (*.*)");
	filter.push_back(L'\0');
	filter.append(L"*.*");
	filter.push_back(L'\0');
	return filter;
}

void ShowLocalizedMessage(CExtensionsWorkbenchTool* tool, UINT messageId, UINT titleId, UINT flags) noexcept
{
	if (!platform::foundation::CallbackBoundary::Try([&] {
		const auto message = Localized(messageId);
		const auto title = Localized(titleId);
		tool->ShowModalMessageBox(message, title, flags);
	})) {
		::OutputDebugStringW(L"Sakura Editor NEXT: localized Extensions message could not be shown.\n");
	}
}

int MeasureTextWidth(HDC dc, std::wstring_view text, HFONT font, unsigned int dpi) noexcept
{
	if (text.empty()) return 0;
	SIZE textSize{};
	if (dc != nullptr) {
		const HGDIOBJ previousFont = font == nullptr ? nullptr : ::SelectObject(dc, font);
		const BOOL measured = ::GetTextExtentPoint32W(
			dc, text.data(), static_cast<int>(text.size()), &textSize);
		if (previousFont != nullptr) ::SelectObject(dc, previousFont);
		if (measured == FALSE) textSize = {};
	}
	if (textSize.cx <= 0) {
		// The normal path always has the Chrome font, but keep the child usable if
		// font creation failed during a low-resource startup.
		textSize.cx = Scale(static_cast<int>(text.size()) * 8, dpi);
	}
	return textSize.cx;
}

int ActionButtonHeight(unsigned int dpi) noexcept
{
	return Scale(kActionButtonLineHeightDip, dpi)
		+ 2 * Scale(kActionButtonBorderDip, dpi);
}

std::wstring LocalizedBuiltInMetadata(const senp::ExtensionDescriptor& extension,
	std::wstring_view fallback, bool displayName)
{
	if (!extension.BuiltIn()) return std::wstring(fallback);
	const auto found = FindBuiltInLocalization(extension.Id());
	if (!found) return std::wstring(fallback);
	const auto localized = Localized(displayName ? found->displayName : found->description);
	return localized.empty() ? std::wstring(fallback) : localized;
}

bool HasSenpExtension(std::wstring_view path)
{
	const auto separator = path.find_last_of(L"\\/");
	const auto dot = path.find_last_of(L'.');
	if (dot == std::wstring_view::npos
		|| (separator != std::wstring_view::npos && dot <= separator)
		|| path.size() - dot != 5) {
		return false;
	}
	constexpr std::wstring_view suffix = L".senp";
	for (std::size_t index = 0; index < suffix.size(); ++index) {
		wchar_t actual = path[dot + index];
		if (actual >= L'A' && actual <= L'Z') actual = static_cast<wchar_t>(actual + (L'a' - L'A'));
		if (actual != suffix[index]) return false;
	}
	return true;
}

bool IsRegularSenpFile(std::wstring_view path)
{
	if (!HasSenpExtension(path)) return false;
	std::error_code error;
	return std::filesystem::is_regular_file(std::filesystem::path(path), error) && !error;
}

class DropFilesGuard final {
public:
	explicit DropFilesGuard(HDROP drop) noexcept : m_drop(drop) {}
	~DropFilesGuard()
	{
		if (m_drop != nullptr) ::DragFinish(m_drop);
	}
	DropFilesGuard(const DropFilesGuard&) = delete;
	DropFilesGuard& operator=(const DropFilesGuard&) = delete;

	[[nodiscard]] HDROP Get() const noexcept { return m_drop; }

private:
	HDROP m_drop = nullptr;
};

} // namespace

CExtensionsWorkbenchTool::~CExtensionsWorkbenchTool()
{
	Close();
}

bool CExtensionsWorkbenchTool::Create(WindowMessage::Handle parent)
{
	if (!::IsWindow(parent) || m_window) return false;
	WNDCLASSEXW windowClass{ sizeof(windowClass) };
	windowClass.lpfnWndProc = WindowProc;
	windowClass.hInstance = G_AppInstance();
	windowClass.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	windowClass.lpszClassName = kWindowClass;
	if (::RegisterClassExW(&windowClass) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
	// The View paints through its input-only BUTTON children in one blit.
	m_window = ::CreateWindowExW(0, kWindowClass, L"", WS_CHILD,
		0, 0, 0, 0, parent, nullptr, G_AppInstance(), this);
	if (m_window == nullptr) return false;
	::DragAcceptFiles(m_window, TRUE);
	if (!m_scrollbar.Create(m_window, m_window, [this](int pixelOffset) {
		ScrollTo(pixelOffset);
	}, controls::OverlayScrollbarSource::ExplicitModel)) {
		Close();
		::SetLastError(ERROR_NOT_ENOUGH_MEMORY);
		return false;
	}
	(void)m_font.Recreate(theme::ThemeFontKind::Chrome, m_dpi);
	RecreateDerivedFonts();
	Refresh();
	ApplyLayout();
	return true;
}

void CExtensionsWorkbenchTool::Layout(const RECT& contentRect, unsigned int dpi)
{
	m_bounds = contentRect;
	m_dpi = dpi == 0 ? 96 : dpi;
	if (m_font.Dpi() != m_dpi) {
		(void)m_font.Recreate(theme::ThemeFontKind::Chrome, m_dpi);
		RecreateDerivedFonts();
		MeasureActionButtons();
	}
	ApplyLayout();
}

void CExtensionsWorkbenchTool::ApplyLayout()
{
	if (m_window == nullptr) return;
	const int width = std::max<LONG>(0, m_bounds.right - m_bounds.left);
	const int height = std::max<LONG>(0, m_bounds.bottom - m_bounds.top);
	::SetWindowPos(m_window, nullptr, m_bounds.left, m_bounds.top, width, height,
		SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | (m_visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
	UpdateContentMetrics();
	LayoutActionButtons();
	::InvalidateRect(m_window, nullptr, FALSE);
}

void CExtensionsWorkbenchTool::Activate()
{
	m_active = true;
	Refresh();
	if (m_window == nullptr) return;
	const auto firstVisible = std::ranges::find(m_actionButtons, true, &ActionButtonState::visible);
	::SetFocus(firstVisible == m_actionButtons.end() ? m_window.get() : firstVisible->window);
}

void CExtensionsWorkbenchTool::Deactivate()
{
	m_active = false;
}

bool CExtensionsWorkbenchTool::PreTranslateMessage(MSG& message)
{
	return m_active && m_window != nullptr
		&& (message.hwnd == m_window || ::IsChild(m_window, message.hwnd))
		&& ::IsDialogMessageW(m_window, &message) != FALSE;
}

void CExtensionsWorkbenchTool::Close()
{
	m_service = nullptr;
	m_extensionsChanged = {};
	DestroyActionButtons();
	m_scrollbar.Destroy();
	if (m_window != nullptr) {
		::DragAcceptFiles(m_window, FALSE);
		m_window.reset(nullptr);
	}
	m_scrollOffset = 0;
	m_contentHeight = 0;
	m_active = false;
	m_rows.clear();
	m_diagnostic.clear();
	m_emptyMessage.clear();
	m_viewportBuffer.Reset();
	ReleaseDerivedFonts();
}

void CExtensionsWorkbenchTool::SetVisible(bool visible) noexcept
{
	m_visible = visible;
	if (m_window == nullptr) return;
	::ShowWindow(m_window, visible ? SW_SHOWNA : SW_HIDE);
	m_scrollbar.Update();
	if (!visible) m_viewportBuffer.Reset();
	else ::InvalidateRect(m_window, nullptr, FALSE);
}

bool CExtensionsWorkbenchTool::Reparent(WindowMessage::Handle parent) noexcept
{
	const auto view = m_window.get();
	if (!view || !::IsWindow(parent)) return false;
	if (::GetParent(view) != parent && ::SetParent(view, parent) == nullptr) return false;
	if (view != m_window.get() || ::GetParent(view) != parent) return false;
	ApplyLayout();
	return view == m_window.get() && ::GetParent(view) == parent;
}

void CExtensionsWorkbenchTool::SetPalette(const theme::ThemePalette& palette)
{
	m_palette = palette;
	m_scrollbar.SetColors(controls::ResolveOverlayScrollbarColors(m_palette, m_palette.Color(theme::ColorRole::SideBar)));
	if (m_window != nullptr) ::InvalidateRect(m_window, nullptr, FALSE);
}

void CExtensionsWorkbenchTool::RecreateDerivedFonts()
{
	ReleaseDerivedFonts();
	(void)m_footerFont.Recreate(theme::ThemeFontKind::Chrome, m_dpi, kFooterPointSize);
	const auto faceName = workbench::icons::CCodiconFont::Instance().FaceName();
	if (!faceName.empty()) {
		m_extensionIconFont = workbench::icons::CreateLabelRunGlyphFont(
			faceName, Scale(kExtensionIconDip, m_dpi));
	}
}

void CExtensionsWorkbenchTool::ReleaseDerivedFonts() noexcept
{
	m_footerFont.Reset();
	if (m_extensionIconFont != nullptr) ::DeleteObject(m_extensionIconFont);
	m_extensionIconFont = nullptr;
}

void CExtensionsWorkbenchTool::SetManagementService(senp::ISenpManagementService* service) noexcept
{
	m_service = service;
	Refresh();
}

void CExtensionsWorkbenchTool::SetExtensionExclusionQuery(
	std::function<std::optional<workbench::SenpWindowExtensionExclusion>(std::wstring_view)> query)
{
	m_exclusionQuery = std::move(query);
	Refresh();
}

void CExtensionsWorkbenchTool::SetRuntimeDiagnosticQuery(std::function<std::wstring()> query)
{
	m_runtimeDiagnosticQuery = std::move(query);
	Refresh();
}

void CExtensionsWorkbenchTool::SetExtensionsChangedCallback(std::function<void()> callback)
{
	m_extensionsChanged = std::move(callback);
}

std::wstring CExtensionsWorkbenchTool::ComposeDiagnosticText(const std::wstring& management) const
{
	if (!m_runtimeDiagnosticQuery) return management;
	auto runtime = m_runtimeDiagnosticQuery();
	if (runtime.empty()) return management;
	return management.empty() ? std::move(runtime) : management + L" " + runtime;
}

std::wstring CExtensionsWorkbenchTool::ComposeExtensionRowStatus(
	const senp::ExtensionDescriptor& extension,
	const workbench::SenpWindowExtensionExclusion* exclusion)
{
	// An invalid listing row gets an explicit error status; its only action is
	// Uninstall by state file name (see RowActions).
	// The code/message are untranslated tool tokens; only the label localizes.
	if (!extension.InvalidCode().empty()) {
		const std::wstring invalidLabel = Localized(STR_WORKBENCH_EXTENSIONS_STATUS_INVALID);
		return extension.InvalidMessage().empty()
			? invalidLabel + L": " + extension.InvalidCode()
			: invalidLabel + L": " + extension.InvalidCode() + L" - " + extension.InvalidMessage();
	}
	// A package this window refused to compose says why. `reason` is an
	// untranslated token, in the style of `invalidCode`.
	if (exclusion != nullptr) {
		switch (exclusion->Kind()) {
		case workbench::SenpWindowExtensionExclusionKind::Conflict:
			return Localized(STR_WORKBENCH_EXTENSIONS_STATUS_CONFLICT);
		case workbench::SenpWindowExtensionExclusionKind::Incompatible:
			return Localized(STR_WORKBENCH_EXTENSIONS_STATUS_INCOMPATIBLE);
		default:
			return exclusion->Reason().empty()
				? Localized(STR_WORKBENCH_EXTENSIONS_STATUS_UNSUPPORTED)
				: Localized(STR_WORKBENCH_EXTENSIONS_STATUS_UNSUPPORTED) + L": " + exclusion->Reason();
		}
	}
	if (!extension.Installed()) return {};
	if (!extension.Runtime().Compatible()) return Localized(STR_WORKBENCH_EXTENSIONS_STATUS_INCOMPATIBLE);
	return extension.BuiltIn() ? Localized(STR_WORKBENCH_EXTENSIONS_STATUS_BUILT_IN)
		: Localized(extension.Enabled()
			? STR_WORKBENCH_EXTENSIONS_STATUS_ENABLED : STR_WORKBENCH_EXTENSIONS_STATUS_DISABLED);
}

void CExtensionsWorkbenchTool::Refresh()
{
	if (m_window == nullptr) return;
	const auto snapshot = m_service == nullptr ? senp::ManagementSnapshot{} : m_service->Snapshot();
	m_diagnostic = ComposeDiagnosticText(snapshot.Diagnostic());
	m_emptyMessage = snapshot.Extensions().empty() ? Localized(STR_WORKBENCH_EXTENSIONS_EMPTY) : std::wstring{};
	m_rows.clear();
	m_rows.reserve(snapshot.Extensions().size());
	for (const auto& extension : snapshot.Extensions()) {
		const auto exclusion = m_exclusionQuery ? m_exclusionQuery(extension.Id()) : std::nullopt;
		std::wstring publisher = extension.Publisher();
		if (!publisher.empty() && !extension.Version().empty()) publisher += L"  ";
		publisher += extension.Version();
		m_rows.emplace_back(
			LocalizedBuiltInMetadata(extension, extension.DisplayName(), true),
			LocalizedBuiltInMetadata(extension, extension.Description(), false), std::move(publisher),
			ComposeExtensionRowStatus(extension, exclusion ? &*exclusion : nullptr),
			extension.Installed() && !extension.Enabled());
	}
	SyncActionButtons(snapshot);
	UpdateContentMetrics();
	LayoutActionButtons();
	::InvalidateRect(m_window, nullptr, FALSE);
}

void CExtensionsWorkbenchTool::RefreshStrings()
{
	Refresh();
}

void CExtensionsWorkbenchTool::ScrollTo(int offset)
{
	if (m_window == nullptr) return;
	RECT client{};
	::GetClientRect(m_window, &client);
	const int viewportHeight = static_cast<int>(std::max<LONG>(0, client.bottom));
	const int maximum = std::max(0, m_contentHeight - viewportHeight);
	const int next = std::clamp(offset, 0, maximum);
	if (next == m_scrollOffset) return;
	m_scrollOffset = next;
	UpdateScrollBar(viewportHeight);
	LayoutActionButtons();
	::InvalidateRect(m_window, nullptr, FALSE);
}

void CExtensionsWorkbenchTool::UpdateScrollBar(int viewportHeight)
{
	if (m_window == nullptr) return;
	const int maximum = std::max(0, m_contentHeight - std::max(0, viewportHeight));
	m_scrollOffset = std::clamp(m_scrollOffset, 0, maximum);
	RECT client{};
	::GetClientRect(m_window, &client);
	m_scrollbar.SetDpi(m_dpi);
	m_scrollbar.SetBounds(client);
	m_scrollbar.SetColors(controls::ResolveOverlayScrollbarColors(m_palette, m_palette.Color(theme::ColorRole::SideBar)));
	m_scrollbar.SetScrollModel(controls::OverlayScrollbarModel{
		.contentExtent = m_contentHeight,
		.viewportExtent = std::max(0, viewportHeight),
		.offset = m_scrollOffset,
	});
	m_scrollbar.Update();
}

void CExtensionsWorkbenchTool::UpdateContentMetrics()
{
	if (m_window == nullptr) return;
	RECT client{};
	::GetClientRect(m_window, &client);
	const int rowsHeight = m_rows.empty() ? Scale(kEmptyMessageHeightDip, m_dpi)
		: static_cast<int>(m_rows.size()) * Scale(kExtensionRowHeightDip, m_dpi);
	m_contentHeight = DiagnosticHeight() + rowsHeight;
	const int viewportHeight = static_cast<int>(std::max<LONG>(0, client.bottom));
	UpdateScrollBar(viewportHeight);
}

int CExtensionsWorkbenchTool::DiagnosticHeight() const noexcept
{
	return m_diagnostic.empty() ? 0 : Scale(kDiagnosticHeightDip, m_dpi);
}

void CExtensionsWorkbenchTool::SyncActionButtons(const senp::ManagementSnapshot& snapshot)
{
	std::vector<ActionButtonState> next;
	next.reserve(m_actionButtons.size());
	for (std::size_t index = 0; index < snapshot.Extensions().size(); ++index) {
		const auto& extension = snapshot.Extensions()[index];
		for (const auto& [action, target] : RowActions(extension)) {
			// Rows are keyed by (id, stateName, action): invalid rows may share
			// an empty manifest id, so the state name disambiguates them.
			auto existing = std::ranges::find_if(m_actionButtons, [&](const auto& button) {
				return button.window && ::GetParent(button.window) == m_window.get()
					&& button.extensionId == extension.Id() && button.action == action
					&& button.stateName == extension.StateName();
			});
			ActionButtonState state;
			if (existing != m_actionButtons.end()) {
				state = *existing;
			} else {
				state.extensionId = extension.Id();
				state.window = ::CreateWindowExW(0, L"BUTTON", L"",
					WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
					0, 0, 0, 0, m_window, nullptr, G_AppInstance(), nullptr);
				if (state.window == nullptr
					|| ::SetWindowSubclass(state.window, ActionButtonSubclassProc,
						kActionButtonSubclassId, reinterpret_cast<DWORD_PTR>(this)) == FALSE) {
					if (state.window != nullptr) ::DestroyWindow(state.window);
					continue;
				}
			}
			state.rowIndex = index;
			state.action = action;
			state.target = target;
			state.stateName = extension.StateName();
			auto label = ActionLabel(action);
			if (state.label != label) {
				::SetWindowTextW(state.window, label.c_str());
				state.label = std::move(label);
			}
			const int controlId = kActionButtonControlBase + static_cast<int>(next.size());
			if (::GetDlgCtrlID(state.window) != controlId) ::SetWindowLongPtrW(state.window, GWLP_ID, controlId);
			next.push_back(std::move(state));
		}
	}
	for (auto& obsolete : m_actionButtons) {
		const auto retained = std::ranges::find(next, obsolete.window, &ActionButtonState::window);
		if (retained == next.end() && obsolete.window != nullptr) ::DestroyWindow(obsolete.window);
	}
	m_actionButtons = std::move(next);
	MeasureActionButtons();
}

void CExtensionsWorkbenchTool::MeasureActionButtons()
{
	if (m_window == nullptr || m_actionButtons.empty()) return;
	HDC measureDc = ::GetDC(m_window);
	const auto font = m_footerFont.Get() == nullptr ? m_font.Get() : m_footerFont.Get();
	const int padding = 2 * (Scale(kActionButtonHorizontalPaddingDip, m_dpi)
		+ Scale(kActionButtonBorderDip, m_dpi));
	for (auto& button : m_actionButtons) {
		SetWindowFont(button.window, font, FALSE);
		button.preferredWidth = MeasureTextWidth(measureDc, button.label, font, m_dpi) + padding;
	}
	if (measureDc != nullptr) ::ReleaseDC(m_window, measureDc);
}

void CExtensionsWorkbenchTool::LayoutActionButtons()
{
	RECT client{};
	::GetClientRect(m_window, &client);
	const int rowHeight = Scale(kExtensionRowHeightDip, m_dpi);
	const int buttonHeight = ActionButtonHeight(m_dpi);
	const int firstButtonTop = DiagnosticHeight() - m_scrollOffset + rowHeight
		- Scale(kActionButtonBottomDip, m_dpi) - buttonHeight;
	const LONG right = std::max(client.left, client.right - Scale(kActionButtonRightDip, m_dpi));
	LONG edge = right;
	std::size_t row = m_rows.size();
	for (auto& button : m_actionButtons) {
		if (row != button.rowIndex) {
			row = button.rowIndex;
			edge = right;
		}
		const LONG top = firstButtonTop + static_cast<int>(row) * rowHeight;
		const LONG left = std::max(client.left, edge - button.preferredWidth);
		const RECT bounds{ left, top, edge, top + buttonHeight };
		edge = std::max(client.left, left - Scale(kActionButtonGapDip, m_dpi));
		const bool visible = bounds.left < bounds.right && bounds.top < client.bottom
			&& bounds.bottom > client.top;
		if ((visible && !::EqualRect(&button.bounds, &bounds)) || button.visible != visible) {
			::SetWindowPos(button.window, nullptr, bounds.left, bounds.top,
				bounds.right - bounds.left, bounds.bottom - bounds.top,
				SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW
					| (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
		}
		button.bounds = bounds;
		button.visible = visible;
	}
}

void CExtensionsWorkbenchTool::DestroyActionButtons() noexcept
{
	for (auto& button : m_actionButtons) {
		if (button.window != nullptr && ::IsWindow(button.window)) ::DestroyWindow(button.window);
		button.window = nullptr;
	}
	m_actionButtons.clear();
}

CExtensionsWorkbenchTool::ActionButtonState* CExtensionsWorkbenchTool::FindActionButton(
	WindowMessage::Handle window) noexcept
{
	if (!window) return nullptr;
	const auto found = std::ranges::find(m_actionButtons, window, &ActionButtonState::window);
	return found == m_actionButtons.end() ? nullptr : &*found;
}

void CExtensionsWorkbenchTool::InstallBuiltIn(std::wstring_view extensionId)
{
	if (m_service == nullptr || extensionId.empty()) return;
	const auto result = m_service->InstallBuiltInPackage(extensionId);
	if (!result.Succeeded()) {
		const std::wstring message = result.Snapshot().Diagnostic().empty()
			? Localized(STR_WORKBENCH_EXTENSIONS_BUILTIN_INSTALL_FAILED)
			: result.Snapshot().Diagnostic();
		const auto title = Localized(STR_WORKBENCH_EXTENSIONS_INSTALL_FAILED);
		ShowModalMessageBox(message, title, MB_OK | MB_ICONERROR);
	}
	else if (m_extensionsChanged) {
		m_extensionsChanged();
	}
	Refresh();
}

void CExtensionsWorkbenchTool::UninstallBuiltIn(std::wstring_view extensionId)
{
	if (m_service == nullptr || extensionId.empty()) return;
	const auto result = m_service->UninstallBuiltInPackage(extensionId);
	if (!result.Succeeded()) {
		const std::wstring message = result.Snapshot().Diagnostic().empty()
			? Localized(STR_WORKBENCH_EXTENSIONS_BUILTIN_UNINSTALL_FAILED)
			: result.Snapshot().Diagnostic();
		const auto title = Localized(STR_WORKBENCH_EXTENSIONS_UNINSTALL_FAILED);
		ShowModalMessageBox(message, title, MB_OK | MB_ICONERROR);
	}
	else if (m_extensionsChanged) {
		m_extensionsChanged();
	}
	Refresh();
}

std::vector<std::pair<CExtensionsWorkbenchTool::ERowAction, CExtensionsWorkbenchTool::ERowTarget>>
CExtensionsWorkbenchTool::RowActions(const senp::ExtensionDescriptor& extension)
{
	// An invalid state row can only be removed: never enabled or installed.
	if (!extension.InvalidCode().empty()) {
		if (extension.StateName().empty()) return {};
		return { { ERowAction::Uninstall, ERowTarget::Invalid } };
	}
	if (extension.BuiltIn()) {
		return { { extension.Installed() ? ERowAction::Uninstall : ERowAction::Install,
			ERowTarget::BuiltIn } };
	}
	if (!extension.Installed()) return {};
	// VS Code shows Enable/Disable and Uninstall on installed extensions.
	// Order is right-to-left placement: Uninstall keeps the right edge every
	// row already used for it.
	return {
		{ ERowAction::Uninstall, ERowTarget::Package },
		{ extension.Enabled() ? ERowAction::Disable : ERowAction::Enable, ERowTarget::Package },
	};
}

int CExtensionsWorkbenchTool::ShowModalMessageBox(
	const std::wstring& message, const std::wstring& title, UINT flags)
{
	return platform::foundation::CallbackBoundary::Invoke([&] {
		// The callback can replace itself or close this window during a modal.
		const auto hook = m_messageBox;
		if (hook) return hook(m_window, message, title, flags);
		return ::MessageBoxW(m_window, message.c_str(), title.c_str(), flags);
	}, []() noexcept {
		::OutputDebugStringW(L"Sakura Editor NEXT: Extensions dialog failed.\n");
		return 0; // Same failure result as MessageBoxW.
	});
}

void CExtensionsWorkbenchTool::SetPackageEnabled(std::wstring_view extensionId, bool enabled)
{
	if (!IsUsable() || extensionId.empty()) return;
	const auto result = m_service->SetExtensionEnabled(extensionId, enabled);
	if (!result.Succeeded()) {
		const std::wstring message = result.Snapshot().Diagnostic().empty()
			? Localized(STR_WORKBENCH_EXTENSIONS_SET_ENABLED_FAILED)
			: result.Snapshot().Diagnostic();
		const auto title = Localized(enabled
			? STR_WORKBENCH_EXTENSIONS_ENABLE : STR_WORKBENCH_EXTENSIONS_DISABLE);
		ShowModalMessageBox(message, title, MB_OK | MB_ICONERROR);
	}
	else if (m_extensionsChanged) {
		m_extensionsChanged();
	}
	Refresh();
}

void CExtensionsWorkbenchTool::UninstallPackage(const RowCommand& row)
{
	if (!IsUsable()) return;
	// Invalid rows uninstall by their state file name; installed packages by
	// `<id>.json`. The service/tool validates the name on its own boundary.
	const std::wstring identity = row.target == ERowTarget::Invalid
		? row.stateName : row.extensionId + L".json";
	if (identity.empty() || identity == L".json") return;
	// VS Code uninstalls on the click, without a confirmation dialog, exactly
	// like the built-in rows here. The only modal is the failure report, and
	// nothing but the null-safe Refresh runs after it.
	const auto result = m_service->UninstallPackage(identity);
	if (!result.Succeeded()) {
		const auto title = Localized(STR_WORKBENCH_EXTENSIONS_UNINSTALL_FAILED);
		const std::wstring failure = result.Snapshot().Diagnostic().empty() ? title : result.Snapshot().Diagnostic();
		ShowModalMessageBox(failure, title, MB_OK | MB_ICONERROR);
	}
	else if (m_extensionsChanged) {
		m_extensionsChanged();
	}
	Refresh();
}

void CExtensionsWorkbenchTool::InstallDeveloperPackage()
{
	if (!IsUsable()) return;
	const auto service = m_service;
	std::array<wchar_t, kDeveloperPackagePathLimit> path{};
	const auto filter = DeveloperPackageFilter();
	const auto title = Localized(STR_WORKBENCH_EXTENSIONS_INSTALL_FROM_SENP);
	OPENFILENAMEW picker{ sizeof(picker) };
	picker.hwndOwner = m_window;
	picker.lpstrFilter = filter.c_str();
	picker.lpstrTitle = title.c_str();
	picker.lpstrFile = path.data();
	picker.nMaxFile = static_cast<DWORD>(path.size());
	picker.lpstrDefExt = L"senp";
	picker.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
	if (!::GetOpenFileNameW(&picker) || !IsUsable() || picker.hwndOwner != m_window || service != m_service) return;
	(void)InstallDeveloperPackagePath(path.data());
}

CExtensionsWorkbenchTool::EDeveloperPackageInstallResult
CExtensionsWorkbenchTool::InstallDeveloperPackagePath(std::wstring_view packagePath)
{
	if (!IsUsable() || packagePath.empty()) return EDeveloperPackageInstallResult::Failed;
	const auto service = m_service;
	const auto window = m_window.get();
	const auto current = [&]() noexcept { return IsUsable() && m_service == service && m_window == window; };
	const auto confirmation = Localized(STR_WORKBENCH_EXTENSIONS_DEVELOPER_WARNING);
	const auto confirmationTitle = Localized(STR_WORKBENCH_EXTENSIONS_DEVELOPER_WARNING_TITLE);
	const int choice = ShowModalMessageBox(confirmation, confirmationTitle,
		MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON3);
	// Only explicit trust choices apply, and only to the profile whose
	// service/window pair was active when the user was prompted.
	if ((choice != IDYES && choice != IDNO) || !current()) return EDeveloperPackageInstallResult::Cancelled;
	const auto result = service->InstallDeveloperPackage(packagePath, choice == IDYES);
	if (!current()) return EDeveloperPackageInstallResult::Cancelled;
	if (!result.Succeeded()) {
		const std::wstring message = result.Snapshot().Diagnostic().empty()
			? Localized(STR_WORKBENCH_EXTENSIONS_PACKAGE_REJECTED) : result.Snapshot().Diagnostic();
		const auto failureTitle = Localized(STR_WORKBENCH_EXTENSIONS_INSTALL_FAILED);
		ShowModalMessageBox(message, failureTitle, MB_OK | MB_ICONERROR);
		Refresh();
		return EDeveloperPackageInstallResult::Failed;
	}
	const auto changed = m_extensionsChanged;
	if (changed) changed();
	if (!current()) return EDeveloperPackageInstallResult::Cancelled;
	Refresh();
	return EDeveloperPackageInstallResult::Succeeded;
}

void CExtensionsWorkbenchTool::HandleDroppedFiles(HDROP drop) noexcept
{
	if (!IsUsable() || drop == nullptr) return;
	const auto service = m_service;
	const auto window = m_window.get();
	const auto current = [&]() noexcept { return IsUsable() && m_service == service && m_window == window; };
	if (!platform::foundation::CallbackBoundary::Try([&] {
		const UINT count = ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
		if (count == 0) {
			ShowLocalizedMessage(this, STR_WORKBENCH_EXTENSIONS_DROP_UNSUPPORTED,
				STR_WORKBENCH_EXTENSIONS_DROP_UNSUPPORTED_TITLE, MB_OK | MB_ICONWARNING);
			return;
		}
		if (count > kMaximumDroppedDeveloperPackages) {
			ShowLocalizedMessage(this, STR_WORKBENCH_EXTENSIONS_DROP_TOO_MANY,
				STR_WORKBENCH_EXTENSIONS_DROP_TOO_MANY_TITLE, MB_OK | MB_ICONWARNING);
			return;
		}

		std::vector<std::wstring> paths;
		paths.reserve(count);
		for (UINT index = 0; index < count; ++index) {
			const UINT required = ::DragQueryFileW(drop, index, nullptr, 0);
			if (required == 0 || required >= kDeveloperPackagePathLimit) {
				ShowLocalizedMessage(this, STR_WORKBENCH_EXTENSIONS_DROP_UNSUPPORTED,
					STR_WORKBENCH_EXTENSIONS_DROP_UNSUPPORTED_TITLE,
					MB_OK | MB_ICONWARNING);
				return;
			}
			std::wstring path(required + 1, L'\0');
			const UINT copied = ::DragQueryFileW(drop, index, path.data(), required + 1);
			if (copied != required) {
				ShowLocalizedMessage(this, STR_WORKBENCH_EXTENSIONS_DROP_UNSUPPORTED,
					STR_WORKBENCH_EXTENSIONS_DROP_UNSUPPORTED_TITLE,
					MB_OK | MB_ICONWARNING);
				return;
			}
			path.resize(copied);
			if (!IsRegularSenpFile(path)) {
				ShowLocalizedMessage(this, STR_WORKBENCH_EXTENSIONS_DROP_UNSUPPORTED,
					STR_WORKBENCH_EXTENSIONS_DROP_UNSUPPORTED_TITLE,
					MB_OK | MB_ICONWARNING);
				return;
			}
			paths.push_back(std::move(path));
		}

		for (const auto& path : paths) {
			// InstallDeveloperPackagePath shows a modal per package and
			// re-validates after it; the view must still be alive between
			// packages before starting the next one.
			if (!current()) return;
			const auto result = InstallDeveloperPackagePath(path);
			if (result != EDeveloperPackageInstallResult::Succeeded) return;
		}
	}) && current()) {
		ShowLocalizedMessage(this, STR_WORKBENCH_EXTENSIONS_DROP_READ_FAILED,
			STR_WORKBENCH_EXTENSIONS_INSTALL_FAILED, MB_OK | MB_ICONWARNING);
	}
}

void CExtensionsWorkbenchTool::Paint(HDC dc, bool screen)
{
	RECT client{};
	::GetClientRect(m_window, &client);
	if (dc == nullptr || ::IsRectEmpty(&client)) return;
	const int saved = ::SaveDC(dc);
	if (saved != 0) {
		::IntersectClipRect(dc, client.left, client.top, client.right, client.bottom);
		// The shared overlay owns the scrollbar strip on screen. The BUTTONs
		// deliberately own no pixels and must stay inside the View's paint clip.
		if (screen && (::GetWindowLongPtrW(m_scrollbar.Get(), GWL_STYLE) & WS_VISIBLE) != 0) {
			::ExcludeClipRect(dc, client.right - controls::OverlayScrollbarThickness(m_dpi),
				client.top, client.right, client.bottom);
		}
	}
	if (m_viewportBuffer.Ensure(dc, client.right, client.bottom)) {
		const HDC buffer = m_viewportBuffer.Dc();
		const int bufferState = ::SaveDC(buffer);
		if (bufferState != 0) {
			::IntersectClipRect(buffer, client.left, client.top, client.right, client.bottom);
			ComposeViewport(buffer, client);
			::RestoreDC(buffer, bufferState);
		}
		if (bufferState == 0 || !m_viewportBuffer.Present(dc, client)) ComposeViewport(dc, client);
	} else {
		ComposeViewport(dc, client);
	}
	if (saved != 0) ::RestoreDC(dc, saved);
}

void CExtensionsWorkbenchTool::ComposeViewport(HDC dc, const RECT& client) const
{
	Fill(dc, client, m_palette.Color(theme::ColorRole::SideBar).ToColorRef());
	const int firstRowTop = DiagnosticHeight() - m_scrollOffset;
	const LONG messageLeft = client.left + Scale(kEmptyMessageLeftDip, m_dpi);
	const LONG messageRight = client.right - Scale(kEmptyMessageRightDip, m_dpi);
	if (!m_diagnostic.empty() && firstRowTop > client.top) {
		RECT diagnostic{ messageLeft, -m_scrollOffset, messageRight, firstRowTop };
		Text(dc, m_diagnostic, diagnostic, m_palette.Color(theme::ColorRole::Warning).ToColorRef(), m_font.Get(),
			DT_LEFT | DT_VCENTER | DT_WORDBREAK | DT_END_ELLIPSIS);
	}
	if (m_rows.empty()) {
		RECT empty{ messageLeft, firstRowTop, messageRight, firstRowTop + Scale(kEmptyMessageHeightDip, m_dpi) };
		Text(dc, m_emptyMessage, empty, m_palette.Color(theme::ColorRole::DescriptionText).ToColorRef(), m_font.Get(),
			DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
		return;
	}
	const int rowHeight = Scale(kExtensionRowHeightDip, m_dpi);
	const auto firstRow = static_cast<std::size_t>(std::max(0, -firstRowTop) / rowHeight);
	auto action = std::ranges::lower_bound(m_actionButtons, firstRow, {}, &ActionButtonState::rowIndex);
	int y = firstRowTop + static_cast<int>(firstRow) * rowHeight;
	for (std::size_t index = firstRow; index < m_rows.size() && y < client.bottom; ++index) {
		LONG metadataRight = client.right - Scale(kActionButtonRightDip, m_dpi);
		const auto rowActions = action;
		for (; action != m_actionButtons.end() && action->rowIndex == index; ++action) {
			if (action->visible) {
				metadataRight = std::min(metadataRight, action->bounds.left - Scale(kFooterMetadataGapDip, m_dpi));
			}
		}
		PaintExtensionRow(dc, RECT{ client.left, y, client.right, y + rowHeight }, m_rows[index], metadataRight);
		for (auto button = rowActions; button != action; ++button) {
			if (button->visible) PaintActionButton(dc, *button);
		}
		y += rowHeight;
	}
}

void CExtensionsWorkbenchTool::PaintExtensionRow(
	HDC dc, const RECT& bounds, const ExtensionRow& row, LONG metadataRight) const
{
	const COLORREF foreground = row.deEmphasized
		? m_palette.Color(theme::ColorRole::DisabledText).ToColorRef() : m_palette.Color(theme::ColorRole::PrimaryText).ToColorRef();
	const COLORREF secondary = row.deEmphasized
		? m_palette.Color(theme::ColorRole::DisabledText).ToColorRef() : m_palette.Color(theme::ColorRole::DescriptionText).ToColorRef();
	// Keep the built-in status legible beside the native action at narrow widths.
	const bool compact = bounds.right - bounds.left < Scale(240, m_dpi);
	const int rowLeft = Scale(compact ? 10 : kRowLeftDip, m_dpi);
	const int iconSide = Scale(kExtensionIconDip, m_dpi);
	RECT icon{ bounds.left + rowLeft,
		bounds.top + (bounds.bottom - bounds.top - iconSide) / 2,
		bounds.left + rowLeft + iconSide,
		bounds.top + (bounds.bottom - bounds.top + iconSide) / 2 };
	if (m_extensionIconFont != nullptr) {
		const auto glyph = workbench::icons::FindCodiconGlyph(L"extensions");
		if (glyph.has_value()) {
			const wchar_t iconText[] = { *glyph, L'\0' };
			Text(dc, iconText, icon, secondary, m_extensionIconFont,
				DT_CENTER | DT_VCENTER | DT_SINGLELINE);
		}
	}
	const LONG detailsLeft = icon.right + Scale(compact ? 6 : kExtensionIconGapDip, m_dpi);
	const LONG detailsRight = bounds.right - Scale(kActionButtonRightDip, m_dpi);
	if (detailsRight <= detailsLeft) return;
	RECT name{ detailsLeft, bounds.top + Scale(4, m_dpi), detailsRight,
		bounds.top + Scale(24, m_dpi) };
	// Keep extension names on the same Chrome font metrics and weight as the
	// Explorer and SCM rows. A derived semibold face made this one View read as
	// a larger type scale even though its nominal point size was unchanged.
	Text(dc, row.name, name, foreground, m_font.Get(),
		DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
	RECT description{ detailsLeft, bounds.top + Scale(23, m_dpi), detailsRight,
		bounds.top + Scale(45, m_dpi) };
	Text(dc, row.description, description, secondary, m_font.Get(),
		DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
	if (metadataRight <= detailsLeft) return;
	const auto font = m_footerFont.Get() == nullptr ? m_font.Get() : m_footerFont.Get();
	const LONG footerBottom = bounds.bottom - Scale(kActionButtonBottomDip, m_dpi);
	RECT footer{ detailsLeft, footerBottom - ActionButtonHeight(m_dpi), metadataRight, footerBottom };
	constexpr UINT footerFormat = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS;
	if (!row.status.empty()) {
		Text(dc, row.status, footer, secondary, font, footerFormat);
		footer.left += MeasureTextWidth(dc, row.status, font, m_dpi) + Scale(kFooterMetadataGapDip, m_dpi);
	}
	if (footer.right - footer.left >= Scale(28, m_dpi)) {
		Text(dc, row.publisher, footer, secondary, font, footerFormat);
	}
}

void CExtensionsWorkbenchTool::PaintActionButton(HDC dc, const ActionButtonState& button) const
{
	const auto& bounds = button.bounds;
	const bool enabled = ::IsWindowEnabled(button.window) != FALSE;
	const auto state = ::SendMessageW(button.window, BM_GETSTATE, 0, 0);
	const bool pressed = (state & BST_PUSHED) != 0;
	const bool focused = (state & BST_FOCUS) != 0
		&& (::SendMessageW(button.window, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS) == 0;
	const bool primary = button.action == ERowAction::Install && enabled;
	if (primary) {
		Fill(dc, bounds, (pressed || button.hovered ? m_palette.Color(theme::ColorRole::ButtonHoverBackground) : m_palette.Color(theme::ColorRole::ButtonBackground)).ToColorRef());
	} else if (enabled && (pressed || button.hovered)) {
		Fill(dc, bounds, m_palette.Color(theme::ColorRole::ListHoverBackground).ToColorRef());
	}
	const auto foreground = !enabled ? m_palette.Color(theme::ColorRole::DisabledText)
		: primary ? m_palette.Color(theme::ColorRole::ButtonForeground) : m_palette.Color(theme::ColorRole::PrimaryText);
	const auto font = m_footerFont.Get() == nullptr ? m_font.Get() : m_footerFont.Get();
	RECT label = bounds;
	if (pressed) ++label.top;
	Text(dc, button.label, label, foreground.ToColorRef(), font,
		DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
	if (!focused) return;
	const HBRUSH border = ::CreateSolidBrush(m_palette.Color(theme::ColorRole::ListFocusAndSelectionOutline).ToColorRef());
	if (border != nullptr) {
		::FrameRect(dc, &bounds, border);
		::DeleteObject(border);
	}
}

LRESULT CALLBACK CExtensionsWorkbenchTool::WindowProc(
	WindowMessage::Handle window, UINT message, WindowMessage::Word wParam, WindowMessage::Long lParam)
{
	auto* self = reinterpret_cast<CExtensionsWorkbenchTool*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
	if (message == WM_NCCREATE) {
		const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
		self = static_cast<CExtensionsWorkbenchTool*>(create->lpCreateParams);
		::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
	}
	if (!self) return ::DefWindowProcW(window, message, wParam, lParam);
	MSG event{};
	event.hwnd = window;
	event.message = message;
	event.wParam = wParam;
	event.lParam = lParam;
	return self->HandleMessage(event);
}

LRESULT CALLBACK CExtensionsWorkbenchTool::ActionButtonSubclassProc(
	WindowMessage::Handle window, UINT message, WindowMessage::Word wParam, WindowMessage::Long lParam, UINT_PTR id, DWORD_PTR data)
{
	auto* self = reinterpret_cast<CExtensionsWorkbenchTool*>(data);
	if (message == WM_NCDESTROY) {
		(void)::RemoveWindowSubclass(window, ActionButtonSubclassProc, id);
		if (self != nullptr) {
			if (auto* state = self->FindActionButton(window); state != nullptr) state->window = nullptr;
		}
		return ::DefSubclassProc(window, message, wParam, lParam);
	}
	if (self == nullptr) return ::DefSubclassProc(window, message, wParam, lParam);
	// BUTTON retains Win32 input, focus, UI state, and accessibility. Only the
	// View may draw it, including during erase, printing, and modal dispatch.
	if (message == WM_ERASEBKGND) return 1;
	if (message == WM_PAINT) {
		PAINTSTRUCT paint{};
		::BeginPaint(window, &paint);
		::EndPaint(window, &paint);
		return 0;
	}
	if (message == WM_PRINTCLIENT) return 0;
	if (message == WM_MOUSEMOVE) {
		if (auto* state = self->FindActionButton(window); state != nullptr) {
			if (!state->hovered) {
				state->hovered = true;
				::InvalidateRect(self->m_window, &state->bounds, FALSE);
			}
			if (!state->trackingMouse) {
				TRACKMOUSEEVENT track{ sizeof(track), TME_LEAVE, window, 0 };
				state->trackingMouse = ::TrackMouseEvent(&track) != FALSE;
			}
		}
	} else if (message == WM_MOUSELEAVE) {
		if (auto* state = self->FindActionButton(window); state != nullptr) {
			state->hovered = false;
			state->trackingMouse = false;
			::InvalidateRect(self->m_window, &state->bounds, FALSE);
		}
	}
	const LRESULT result = ::DefSubclassProc(window, message, wParam, lParam);
	if (message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_ENABLE
		|| message == WM_UPDATEUISTATE || message == BM_SETSTATE) {
		if (const auto* state = self->FindActionButton(window); state != nullptr && state->visible) {
			::InvalidateRect(self->m_window, &state->bounds, FALSE);
		}
	}
	return result;
}

LRESULT CExtensionsWorkbenchTool::HandleMessage(const MSG& event)
{
	const auto window = event.hwnd;
	const auto wParam = event.wParam;
	const auto lParam = event.lParam;
	switch (event.message) {
	case WM_DRAWITEM: {
		const auto* draw = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
		if (const auto* button = draw ? FindActionButton(draw->hwndItem) : nullptr;
			button && ::GetParent(button->window) == window) {
			if (button->visible) ::InvalidateRect(window, &button->bounds, FALSE);
			return TRUE;
		}
		break;
	}
	case WM_COMMAND:
		if (HIWORD(wParam) == BN_CLICKED) {
			const auto button = WindowMessage::Sender(lParam);
			if (const auto* state = FindActionButton(button); state && ::GetParent(button) == window) {
				const auto row = state->Command();
				switch (row.action) {
				case ERowAction::Install:
					InstallBuiltIn(row.extensionId);
					break;
				case ERowAction::Uninstall:
					if (row.target == ERowTarget::BuiltIn) UninstallBuiltIn(row.extensionId);
					else UninstallPackage(row);
					break;
				case ERowAction::Enable:
					SetPackageEnabled(row.extensionId, true);
					break;
				case ERowAction::Disable:
					SetPackageEnabled(row.extensionId, false);
					break;
				}
				return 0;
			}
		}
		break;
	case WM_DROPFILES: {
		DropFilesGuard dropped(reinterpret_cast<HDROP>(wParam));
		HandleDroppedFiles(dropped.Get());
		return 0;
	}
	case WM_MOUSEWHEEL: {
		const int notches = GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
		ScrollTo(m_scrollOffset - notches * Scale(48, m_dpi));
		return 0;
	}
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT paint{};
		const HDC dc = ::BeginPaint(window, &paint);
		Paint(dc, true);
		::EndPaint(window, &paint);
		return 0;
	}
	case WM_PRINTCLIENT:
		Paint(reinterpret_cast<HDC>(wParam), false);
		return 0;
	case WM_NCDESTROY:
		::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
		// Parent destruction bypasses Close. Drop our borrowed control references
		// and never issue another DestroyWindow against a recycled native handle.
		if (m_window.get() == window) {
			(void)m_window.release();
			m_active = false;
			m_actionButtons.clear();
		}
		break;
	default:
		break;
	}
	return ::DefWindowProcW(window, event.message, wParam, lParam);
}

} // namespace workbench::extensions
