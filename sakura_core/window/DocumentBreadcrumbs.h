/*! @file
	@brief Pure filesystem breadcrumb projection for an editor input.
*/
/*
	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_DOCUMENTBREADCRUMBS_H_
#define SAKURA_DOCUMENTBREADCRUMBS_H_
#pragma once

#include <cwctype>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace breadcrumbs {

class DocumentBreadcrumbs final {
public:
	DocumentBreadcrumbs() = default;
	explicit DocumentBreadcrumbs(std::wstring name) : m_segments{ std::move(name) } {}
	explicit DocumentBreadcrumbs(std::vector<std::wstring> relative)
		: m_segments(std::move(relative)), m_workspaceRelative(!m_segments.empty()) {}

	[[nodiscard]] bool IsWorkspaceRelative() const noexcept { return m_workspaceRelative; }
	[[nodiscard]] const std::vector<std::wstring>& Segments() const & noexcept { return m_segments; }
	[[nodiscard]] std::vector<std::wstring> Segments() && noexcept { return std::move(m_segments); }

private:
	std::vector<std::wstring> m_segments;
	bool m_workspaceRelative = false;
};

namespace detail {

[[nodiscard]] inline bool EqualWindowsPathComponent(
	std::wstring_view left, std::wstring_view right) noexcept
{
	if (left.size() != right.size()) return false;
	for (size_t index = 0; index < left.size(); ++index) {
		if (std::towlower(left[index]) != std::towlower(right[index])) return false;
	}
	return true;
}

[[nodiscard]] inline std::vector<std::wstring> RelativeWindowsPathSegments(
	const std::filesystem::path& document, const std::filesystem::path& workspaceRoot)
{
	auto documentPart = document.begin();
	auto rootPart = workspaceRoot.begin();
	for (; rootPart != workspaceRoot.end(); ++rootPart, ++documentPart) {
		if (documentPart == document.end()
			|| !EqualWindowsPathComponent(documentPart->wstring(), rootPart->wstring())) {
			return {};
		}
	}

	std::vector<std::wstring> segments;
	for (; documentPart != document.end(); ++documentPart) {
		auto segment = documentPart->wstring();
		if (!segment.empty() && segment != L"." && segment != L"\\" && segment != L"/") {
			segments.push_back(std::move(segment));
		}
	}
	return segments;
}

} // namespace detail

//! VS Code breadcrumbs are workspace-relative. The longest containing root wins
//! in a multi-root workspace; resources outside every root reveal only the file
//! name rather than leaking an absolute path into workbench chrome.
[[nodiscard]] inline DocumentBreadcrumbs BuildDocumentBreadcrumbs(
	std::wstring_view documentPath, const std::vector<std::wstring>& workspaceRoots)
{
	if (documentPath.empty()) return {};
	const auto document = std::filesystem::path(documentPath).lexically_normal();
	auto fileName = document.filename().wstring();
	if (fileName.empty()) return {};

	std::vector<std::wstring> best;
	size_t bestRootLength = 0;
	for (const auto& workspaceRootText : workspaceRoots) {
		if (workspaceRootText.empty()) continue;
		const auto workspaceRoot = std::filesystem::path(workspaceRootText).lexically_normal();
		const size_t rootLength = workspaceRoot.native().size();
		if (rootLength < bestRootLength) continue;
		auto candidate = detail::RelativeWindowsPathSegments(document, workspaceRoot);
		if (candidate.empty()) continue;
		bestRootLength = rootLength;
		best = std::move(candidate);
	}
	if (best.empty()) return DocumentBreadcrumbs(std::move(fileName));
	return DocumentBreadcrumbs(std::move(best));
}

} // namespace breadcrumbs

#endif // SAKURA_DOCUMENTBREADCRUMBS_H_
