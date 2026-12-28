/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "terminal/tmux/TmuxRuntimeAdapter.h"
#include <sakura/foundation/CallbackBoundary.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace terminal::tmux {
namespace {

std::atomic<std::uint64_t> g_nextOperationId{ 1 };

[[nodiscard]] HarnessOperationId MakeOperationId(const std::uint64_t value) noexcept
{
	HarnessOperationId result;
	for (std::size_t index = 0; index < sizeof(value); ++index) {
		result.value[index] = static_cast<std::uint8_t>(value >> (index * 8));
	}
	return result;
}

template<typename Scalar>
void AppendUtf8(std::string& output, Scalar scalar)
{
	char32_t value = static_cast<char32_t>(scalar);
	if (value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) value = 0xfffd;
	if (value <= 0x7f) {
		output.push_back(static_cast<char>(value));
	} else if (value <= 0x7ff) {
		output.push_back(static_cast<char>(0xc0 | (value >> 6)));
		output.push_back(static_cast<char>(0x80 | (value & 0x3f)));
	} else if (value <= 0xffff) {
		output.push_back(static_cast<char>(0xe0 | (value >> 12)));
		output.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
		output.push_back(static_cast<char>(0x80 | (value & 0x3f)));
	} else {
		output.push_back(static_cast<char>(0xf0 | (value >> 18)));
		output.push_back(static_cast<char>(0x80 | ((value >> 12) & 0x3f)));
		output.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
		output.push_back(static_cast<char>(0x80 | (value & 0x3f)));
	}
}

[[nodiscard]] std::string WideToUtf8(std::wstring_view value)
{
	std::string result;
	result.reserve(value.size());
	if constexpr (sizeof(wchar_t) == sizeof(char16_t)) {
		for (std::size_t index = 0; index < value.size(); ++index) {
			const auto first = static_cast<char32_t>(value[index]);
			if (first >= 0xd800 && first <= 0xdbff && index + 1 < value.size()) {
				const auto second = static_cast<char32_t>(value[index + 1]);
				if (second >= 0xdc00 && second <= 0xdfff) {
					AppendUtf8(result, 0x10000 + ((first - 0xd800) << 10) + (second - 0xdc00));
					++index;
					continue;
				}
			}
			AppendUtf8(result, first);
		}
	} else {
		for (const auto character : value) AppendUtf8(result, character);
	}
	return result;
}

[[nodiscard]] std::string Utf16ToUtf8(std::u16string_view value)
{
	std::string result;
	result.reserve(value.size());
	for (std::size_t index = 0; index < value.size(); ++index) {
		const auto first = static_cast<char32_t>(value[index]);
		if (first >= 0xd800 && first <= 0xdbff && index + 1 < value.size()) {
			const auto second = static_cast<char32_t>(value[index + 1]);
			if (second >= 0xdc00 && second <= 0xdfff) {
				AppendUtf8(result, 0x10000 + ((first - 0xd800) << 10) + (second - 0xdc00));
				++index;
				continue;
			}
		}
		AppendUtf8(result, first);
	}
	return result;
}

[[nodiscard]] std::optional<std::u16string> Utf8ToUtf16(std::string_view value)
{
	std::u16string result;
	result.reserve(value.size());
	for (std::size_t index = 0; index < value.size();) {
		const auto first = static_cast<unsigned char>(value[index]);
		std::uint32_t codePoint{};
		std::size_t count{};
		if (first <= 0x7f) {
			codePoint = first;
			count = 1;
		} else if (first >= 0xc2 && first <= 0xdf) {
			codePoint = first & 0x1f;
			count = 2;
		} else if (first >= 0xe0 && first <= 0xef) {
			codePoint = first & 0x0f;
			count = 3;
		} else if (first >= 0xf0 && first <= 0xf4) {
			codePoint = first & 0x07;
			count = 4;
		} else {
			return std::nullopt;
		}
		if (index + count > value.size()) return std::nullopt;
		for (std::size_t offset = 1; offset < count; ++offset) {
			const auto continuation = static_cast<unsigned char>(value[index + offset]);
			if ((continuation & 0xc0) != 0x80) return std::nullopt;
			codePoint = (codePoint << 6) | (continuation & 0x3f);
		}
		const auto minimum = count == 1 ? 0U : count == 2 ? 0x80U : count == 3 ? 0x800U : 0x10000U;
		if (codePoint < minimum || codePoint > 0x10ffff
			|| (codePoint >= 0xd800 && codePoint <= 0xdfff)) return std::nullopt;
		if (codePoint <= 0xffff) {
			result.push_back(static_cast<char16_t>(codePoint));
		} else {
			codePoint -= 0x10000;
			result.push_back(static_cast<char16_t>(0xd800 + (codePoint >> 10)));
			result.push_back(static_cast<char16_t>(0xdc00 + (codePoint & 0x3ff)));
		}
		index += count;
	}
	return result;
}

[[nodiscard]] std::optional<TerminalNamedKey> ToNamedKey(std::string_view value) noexcept
{
	static constexpr std::pair<std::string_view, TerminalNamedKey> names[] = {
		std::pair<std::string_view, TerminalNamedKey>{ "Enter", TerminalNamedKey::Enter },
		{ "Escape", TerminalNamedKey::Escape }, { "Tab", TerminalNamedKey::Tab },
		{ "BSpace", TerminalNamedKey::BSpace }, { "Space", TerminalNamedKey::Space },
		{ "Up", TerminalNamedKey::Up }, { "Down", TerminalNamedKey::Down },
		{ "Left", TerminalNamedKey::Left }, { "Right", TerminalNamedKey::Right },
		{ "Home", TerminalNamedKey::Home }, { "End", TerminalNamedKey::End },
		{ "PageUp", TerminalNamedKey::PageUp }, { "PageDown", TerminalNamedKey::PageDown },
		{ "Insert", TerminalNamedKey::Insert }, { "Delete", TerminalNamedKey::Delete },
		{ "F1", TerminalNamedKey::F1 }, { "F2", TerminalNamedKey::F2 },
		{ "F3", TerminalNamedKey::F3 }, { "F4", TerminalNamedKey::F4 },
		{ "F5", TerminalNamedKey::F5 }, { "F6", TerminalNamedKey::F6 },
		{ "F7", TerminalNamedKey::F7 }, { "F8", TerminalNamedKey::F8 },
		{ "F9", TerminalNamedKey::F9 }, { "F10", TerminalNamedKey::F10 },
		{ "F11", TerminalNamedKey::F11 }, { "F12", TerminalNamedKey::F12 },
	};
	for (const auto& [name, key] : names) if (name == value) return key;
	return std::nullopt;
}

[[nodiscard]] std::optional<std::u16string> ToControlKey(std::string_view value)
{
	if (value.size() == 3 && value[0] == 'C' && value[1] == '-') {
		const auto key = static_cast<unsigned char>(value[2]);
		if (key >= 'a' && key <= 'z') return std::u16string(1, static_cast<char16_t>(key - 'a' + 1));
		if (key >= 'A' && key <= 'Z') return std::u16string(1, static_cast<char16_t>(key - 'A' + 1));
		switch (key) {
		case '@': return std::u16string(1, u'\0');
		case '[': return std::u16string(1, u'\x1b');
		case '\\': return std::u16string(1, u'\x1c');
		case ']': return std::u16string(1, u'\x1d');
		case '^': return std::u16string(1, u'\x1e');
		case '_': return std::u16string(1, u'\x1f');
		case '?': return std::u16string(1, u'\x7f');
		default: break;
		}
	}
	return std::nullopt;
}

[[nodiscard]] bool IsDead(const TerminalInstanceSnapshot& snapshot) noexcept
{
	return snapshot.activity.state == TerminalInstanceState::Terminalized
		|| snapshot.activity.state == TerminalInstanceState::Retired
		|| snapshot.activity.state == TerminalInstanceState::Closing;
}

void AppendLayout(const runtime::topology::TerminalLayoutNode& node, std::string& output)
{
	if (node.IsLeaf()) {
		output.push_back('%');
		output += std::to_string(node.PaneId().value);
		return;
	}
	output.push_back('(');
	const auto separator = node.Orientation() == TerminalPaneOrientation::Horizontal ? '|' : '-';
	for (std::size_t index = 0; index < node.Children().size(); ++index) {
		if (index != 0) output.push_back(separator);
		AppendLayout(node.Children()[index], output);
	}
	output.push_back(')');
}

[[nodiscard]] TmuxRuntimeResult Result(const TmuxRuntimeCode code,
	const TerminalTopologyRevision revision = {}) noexcept
{
	return { code, revision, {}, {}, {} };
}

[[nodiscard]] TmuxRuntimeCode MapOperationCode(const TerminalRuntimeOperationCode code) noexcept
{
	switch (code) {
	case TerminalRuntimeOperationCode::Succeeded: return TmuxRuntimeCode::Succeeded;
	case TerminalRuntimeOperationCode::InvalidRequest: return TmuxRuntimeCode::InvalidRequest;
	case TerminalRuntimeOperationCode::TargetMissing: return TmuxRuntimeCode::TargetMissing;
	case TerminalRuntimeOperationCode::TopologyChanged: return TmuxRuntimeCode::TopologyChanged;
	case TerminalRuntimeOperationCode::NotRunning: return TmuxRuntimeCode::NotRunning;
	case TerminalRuntimeOperationCode::Denied: return TmuxRuntimeCode::Denied;
	case TerminalRuntimeOperationCode::DeadlineExceeded: return TmuxRuntimeCode::DeadlineExceeded;
	case TerminalRuntimeOperationCode::Cancelled:
	case TerminalRuntimeOperationCode::ServerStopping: return TmuxRuntimeCode::Stopped;
	case TerminalRuntimeOperationCode::ResourceExhausted: return TmuxRuntimeCode::ResourceExhausted;
	case TerminalRuntimeOperationCode::Ambiguous: return TmuxRuntimeCode::Ambiguous;
	case TerminalRuntimeOperationCode::Unsupported: return TmuxRuntimeCode::Unsupported;
	case TerminalRuntimeOperationCode::OperationUnknown:
	case TerminalRuntimeOperationCode::AlreadyTerminal:
	case TerminalRuntimeOperationCode::InternalError: return TmuxRuntimeCode::Unavailable;
	}
	return TmuxRuntimeCode::Unavailable;
}

} // namespace

std::optional<HarnessOperationId> TmuxRuntimeAdapter::OperationId() noexcept
{
	for (;;) {
		auto current = g_nextOperationId.load(std::memory_order_relaxed);
		if (current == 0) return std::nullopt;
		const auto next = current == (std::numeric_limits<std::uint64_t>::max)() ? 0 : current + 1;
		if (g_nextOperationId.compare_exchange_weak(current, next,
			std::memory_order_relaxed, std::memory_order_relaxed)) return MakeOperationId(current);
	}
}

TmuxRuntimeAdapter::TmuxRuntimeAdapter(
	ITerminalRuntimeService& runtime,
	TmuxCollectionSnapshotProvider collectionSnapshot,
	TmuxInstanceSnapshotProvider instanceSnapshot,
	TmuxWaitChannelService& waitChannels,
	const TmuxRuntimeAdapterLimits& limits)
	: m_runtime(runtime)
	, m_collectionSnapshot(std::move(collectionSnapshot))
	, m_instanceSnapshot(std::move(instanceSnapshot))
	, m_waitChannels(waitChannels)
	, m_limits{ (std::max)(std::size_t{ 1 }, limits.maximumInputBytes), limits.captureLimits,
		(std::max)(std::chrono::seconds{ 1 }, limits.captureTimeout),
		(std::max)(std::chrono::seconds{ 1 }, limits.maximumWait) }
{
}

TmuxRuntimeAdapter::~TmuxRuntimeAdapter()
{
	BeginShutdown();
}

std::optional<runtime::topology::TerminalCollectionSnapshot> TmuxRuntimeAdapter::CollectionSnapshot() const
{
	if (!m_collectionSnapshot) return std::nullopt;
	return platform::foundation::CallbackBoundary::Invoke(
		[&] { return m_collectionSnapshot(); },
		[]() noexcept { return std::optional<runtime::topology::TerminalCollectionSnapshot>{}; });
}

std::optional<TerminalInstanceSnapshot> TmuxRuntimeAdapter::InstanceSnapshot(const TerminalInstanceId id) const
{
	if (!m_instanceSnapshot || !id.IsValid()) return std::nullopt;
	auto snapshot = platform::foundation::CallbackBoundary::Invoke(
		[&] { return m_instanceSnapshot(id); },
		[]() noexcept { return std::optional<TerminalInstanceSnapshot>{}; });
	// A late observation of a different pane must never donate its generation
	// or its contents to a coordinate supplied by the collection.
	if (snapshot && snapshot->Coordinate().instanceId != id) return std::nullopt;
	return snapshot;
}

TmuxRuntimeSnapshot TmuxRuntimeAdapter::Snapshot() const
{
	try {
		const auto collection = CollectionSnapshot();
		if (!collection) return {};
		std::vector<TmuxSessionView> sessions;
		sessions.reserve(collection->Sessions().size());
		for (const auto& session : collection->Sessions()) {
			std::vector<TmuxWindowView> windows;
			windows.reserve(session.Windows().size());
			for (const auto& window : session.Windows()) {
				std::vector<TmuxPaneView> panes;
				panes.reserve(window.Panes().size());
				std::size_t width{};
				std::size_t height{};
				for (const auto& pane : window.Panes()) {
					const auto instance = InstanceSnapshot(pane.instanceId);
					auto coordinate = instance ? instance->Coordinate() : TerminalTargetCoordinate{};
					coordinate.sessionId = session.Id();
					coordinate.windowId = window.Id();
					coordinate.paneId = pane.id;
					coordinate.instanceId = pane.instanceId;
					const auto exitCode = instance && instance->activity.outcome
						? instance->activity.outcome->ProcessExitCode() : std::nullopt;
					panes.emplace_back(pane.id, pane.instanceId, std::move(coordinate),
						instance ? WideToUtf8(instance->SequenceTitle()) : std::string{},
						instance ? WideToUtf8(instance->ProcessName()) : std::string{},
						exitCode, panes.size(), instance ? instance->grid.columns : 0u, instance ? instance->grid.rows : 0u,
						instance ? instance->grid.scrollbackSize : 0u, instance ? instance->grid.scrollbackLimit : 0u,
						window.ActivePane() == pane.id, instance && IsDead(*instance));
					width = (std::max)(width, panes.back().width);
					height = (std::max)(height, panes.back().height);
				}
				std::string layout;
				AppendLayout(window.Root(), layout);
				windows.emplace_back(window.Id(), window.Name(), windows.size(), width, height,
					std::move(layout), session.ActiveWindow() == window.Id(), std::move(panes));
			}
			sessions.emplace_back(session.Id(), session.Name(), sessions.size(), std::size_t{}, std::size_t{},
				collection->ActiveSession() == session.Id(), false, std::move(windows));
		}
		return { collection->Revision(), collection->ActiveSession(), std::move(sessions) };
	} catch (const std::bad_alloc&) {
		return {};
	} catch (const std::length_error&) {
		return {};
	}
}

TmuxRuntimeResult TmuxRuntimeAdapter::CheckRevision(const TerminalTopologyRevision expected) const
{
	const auto snapshot = CollectionSnapshot();
	if (!snapshot) return Result(TmuxRuntimeCode::Unavailable);
	if (!expected.IsValid()) return Result(TmuxRuntimeCode::InvalidRequest, snapshot->Revision());
	if (snapshot->Revision() != expected) return Result(TmuxRuntimeCode::TopologyChanged, snapshot->Revision());
	return Result(TmuxRuntimeCode::Succeeded, snapshot->Revision());
}

TerminalTargetCoordinate TmuxRuntimeAdapter::TargetCoordinate(const TmuxResolvedTarget& target)
{
	auto coordinate = target.Coordinate();
	coordinate.sessionId = target.sessionId;
	coordinate.windowId = target.windowId;
	if (target.paneId.IsValid()) coordinate.paneId = target.paneId;
	return coordinate;
}

TmuxRuntimeResult TmuxRuntimeAdapter::MapTopology(const TerminalTopologyResult& source)
{
	return { MapOperationCode(source.code), source.revision, source.sessionId, source.windowId, source.paneId };
}

TmuxRuntimeResult TmuxRuntimeAdapter::MapInput(const TerminalInputResult& source)
{
	switch (source.code) {
	case TerminalInputResultCode::Accepted: return Result(TmuxRuntimeCode::Succeeded);
	case TerminalInputResultCode::InvalidInput: return Result(TmuxRuntimeCode::InvalidRequest);
	case TerminalInputResultCode::UnsupportedKey: return Result(TmuxRuntimeCode::Unsupported);
	case TerminalInputResultCode::TargetMissing: return Result(TmuxRuntimeCode::TargetMissing);
	case TerminalInputResultCode::StaleGeneration: return Result(TmuxRuntimeCode::TopologyChanged);
	case TerminalInputResultCode::NotRunning: return Result(TmuxRuntimeCode::NotRunning);
	case TerminalInputResultCode::QueueFull: return Result(TmuxRuntimeCode::ResourceExhausted);
	case TerminalInputResultCode::Denied: return Result(TmuxRuntimeCode::Denied);
	case TerminalInputResultCode::DeadlineExceeded: return Result(TmuxRuntimeCode::DeadlineExceeded);
	case TerminalInputResultCode::BrokerStopping: return Result(TmuxRuntimeCode::Stopped);
	case TerminalInputResultCode::Ambiguous: return Result(TmuxRuntimeCode::Ambiguous);
	}
	return Result(TmuxRuntimeCode::Unavailable);
}

TmuxCaptureResult TmuxRuntimeAdapter::MapCapture(
	const TerminalCaptureResult& source, const TmuxRuntimeAdapterLimits& limits)
{
	auto code = TmuxRuntimeCode::Unavailable;
	bool gap = source.gap || source.resyncSnapshot;
	bool truncated = source.truncated;
	switch (source.code) {
	case TerminalCaptureResultCode::Succeeded: code = TmuxRuntimeCode::Succeeded; break;
	case TerminalCaptureResultCode::TargetMissing: code = TmuxRuntimeCode::TargetMissing; break;
	case TerminalCaptureResultCode::StaleCursor: code = TmuxRuntimeCode::TopologyChanged; gap = true; break;
	case TerminalCaptureResultCode::InvalidRequest: code = TmuxRuntimeCode::InvalidRequest; break;
	case TerminalCaptureResultCode::NotRunning: code = TmuxRuntimeCode::NotRunning; break;
	case TerminalCaptureResultCode::DeadlineExceeded: code = TmuxRuntimeCode::DeadlineExceeded; break;
	case TerminalCaptureResultCode::ResourceExhausted: code = TmuxRuntimeCode::ResourceExhausted; truncated = true; break;
	case TerminalCaptureResultCode::Denied: code = TmuxRuntimeCode::Denied; break;
	}
	std::vector<TmuxCapturedLine> lines;
	lines.reserve(source.lines.size());
	std::size_t bytes{};
	for (const auto& line : source.lines) {
		auto text = Utf16ToUtf8(line.Text());
		if (text.size() > limits.captureLimits.maximumUtf8Bytes
			|| bytes > limits.captureLimits.maximumUtf8Bytes - text.size()) {
			truncated = true;
			break;
		}
		bytes += text.size();
		lines.emplace_back(std::move(text), line.Wrapped(), line.Joined());
	}
	const bool complete = code == TmuxRuntimeCode::Succeeded && !gap && !truncated;
	return { code, std::move(lines), complete, gap, truncated };
}

TmuxRuntimeResult TmuxRuntimeAdapter::CreateSession(const TmuxCreateSessionRequest& request)
{
	if (!request.directory.empty()) return Result(TmuxRuntimeCode::Unsupported);
	const auto revision = CheckRevision(request.expectedRevision);
	if (!revision.Succeeded()) return revision;
	const auto operation = OperationId();
	if (!operation) return Result(TmuxRuntimeCode::IdentityExhausted, revision.revision);
	const TerminalSessionCreateRequest common{ .operationId = *operation, .name = request.name, .detached = request.detached };
	return MapTopology(m_runtime.CreateSession(common));
}

TmuxRuntimeResult TmuxRuntimeAdapter::CreateTerminalWindow(const TmuxCreateWindowRequest& request)
{
	if (!request.sessionId.IsValid()) return Result(TmuxRuntimeCode::InvalidRequest);
	if (!request.directory.empty()) return Result(TmuxRuntimeCode::Unsupported);
	const auto revision = CheckRevision(request.expectedRevision);
	if (!revision.Succeeded()) return revision;
	const auto operation = OperationId();
	if (!operation) return Result(TmuxRuntimeCode::IdentityExhausted, revision.revision);
	const TerminalWindowCreateRequest common{
		.operationId = *operation,
		.sessionId = request.sessionId,
		.name = request.name,
		.detached = request.detached };
	return MapTopology(m_runtime.CreateTerminalWindow(common));
}

TmuxRuntimeResult TmuxRuntimeAdapter::SplitWindow(const TmuxSplitWindowRequest& request)
{
	if (!request.target.paneId.IsValid()) return Result(TmuxRuntimeCode::TargetMissing);
	if (request.directory || request.length || request.percentage) return Result(TmuxRuntimeCode::Unsupported);
	const auto revision = CheckRevision(request.expectedRevision);
	if (!revision.Succeeded()) return revision;
	const auto operation = OperationId();
	if (!operation) return Result(TmuxRuntimeCode::IdentityExhausted, revision.revision);
	const TerminalPaneSplitRequest common{
		.operationId = *operation,
		.paneId = request.target.paneId,
		.orientation = request.orientation,
		.detached = request.detached };
	return MapTopology(m_runtime.SplitPane(common));
}

TmuxRuntimeResult TmuxRuntimeAdapter::SelectWindow(const TmuxSelectRequest& request)
{
	if (!request.target.windowId.IsValid()) return Result(TmuxRuntimeCode::TargetMissing);
	const auto revision = CheckRevision(request.expectedRevision);
	if (!revision.Succeeded()) return revision;
	const auto operation = OperationId();
	if (!operation) return Result(TmuxRuntimeCode::IdentityExhausted, revision.revision);
	return MapTopology(m_runtime.SelectWindow({ *operation, request.target.windowId }));
}

TmuxRuntimeResult TmuxRuntimeAdapter::SelectPane(const TmuxSelectRequest& request)
{
	if (!request.target.paneId.IsValid()) return Result(TmuxRuntimeCode::TargetMissing);
	const auto revision = CheckRevision(request.expectedRevision);
	if (!revision.Succeeded()) return revision;
	const auto operation = OperationId();
	if (!operation) return Result(TmuxRuntimeCode::IdentityExhausted, revision.revision);
	return MapTopology(m_runtime.SelectPane({ *operation, request.target.paneId }));
}

TmuxRuntimeResult TmuxRuntimeAdapter::ClosePane(const TmuxCloseRequest& request)
{
	if (!request.target.paneId.IsValid()) return Result(TmuxRuntimeCode::TargetMissing);
	const auto revision = CheckRevision(request.expectedRevision);
	if (!revision.Succeeded()) return revision;
	const auto operation = OperationId();
	if (!operation) return Result(TmuxRuntimeCode::IdentityExhausted, revision.revision);
	return MapTopology(m_runtime.ClosePane({ *operation, request.target.paneId }));
}

TmuxRuntimeResult TmuxRuntimeAdapter::CloseWindow(const TmuxCloseRequest& request)
{
	if (!request.target.windowId.IsValid()) return Result(TmuxRuntimeCode::TargetMissing);
	const auto revision = CheckRevision(request.expectedRevision);
	if (!revision.Succeeded()) return revision;
	const auto operation = OperationId();
	if (!operation) return Result(TmuxRuntimeCode::IdentityExhausted, revision.revision);
	return MapTopology(m_runtime.CloseWindow({ *operation, request.target.windowId }));
}

TmuxRuntimeResult TmuxRuntimeAdapter::CloseSession(const TmuxCloseRequest& request)
{
	if (!request.target.sessionId.IsValid()) return Result(TmuxRuntimeCode::TargetMissing);
	const auto revision = CheckRevision(request.expectedRevision);
	if (!revision.Succeeded()) return revision;
	const auto operation = OperationId();
	if (!operation) return Result(TmuxRuntimeCode::IdentityExhausted, revision.revision);
	return MapTopology(m_runtime.CloseSession({ *operation, request.target.sessionId }));
}

TmuxRuntimeResult TmuxRuntimeAdapter::SendKeys(const TmuxInputBatch& request)
{
	if (!request.target.paneId.IsValid() || !request.target.Coordinate().instanceId.IsValid()) {
		return Result(TmuxRuntimeCode::TargetMissing);
	}
	const auto revision = CheckRevision(request.expectedRevision);
	if (!revision.Succeeded()) return revision;
	if (request.repeatCount == 0 || request.repeatCount > 1000) return Result(TmuxRuntimeCode::InvalidRequest, revision.revision);
	const auto operation = OperationId();
	if (!operation) return Result(TmuxRuntimeCode::IdentityExhausted, revision.revision);
	std::vector<TerminalInputAction> actions;
	actions.reserve(request.tokens.size());
	std::size_t inputBytes{};
	if (request.tokens.empty()) actions.push_back({ TerminalInputActionKind::LiteralText, {}, TerminalNamedKey::Enter });
	for (const auto& token : request.tokens) {
		if (token.text.size() > m_limits.maximumInputBytes
			|| inputBytes > m_limits.maximumInputBytes - token.text.size()) return Result(TmuxRuntimeCode::ResourceExhausted, revision.revision);
		inputBytes += token.text.size();
		if (token.kind == TmuxInputTokenKind::LiteralText) {
			const auto text = Utf8ToUtf16(token.text);
			if (!text) return Result(TmuxRuntimeCode::InvalidRequest, revision.revision);
			actions.push_back({ TerminalInputActionKind::LiteralText, *text, TerminalNamedKey::Enter });
		} else {
			if (const auto named = ToNamedKey(token.text)) {
				actions.push_back({ TerminalInputActionKind::NamedKey, {}, *named });
			} else if (const auto control = ToControlKey(token.text)) {
				// The common DTO has no modifier-bearing NamedKey variant. A
				// control byte is the existing TerminalInputAdapter key-path's
				// wire result, not a printable "^C" string.
				actions.push_back({ TerminalInputActionKind::LiteralText, *control, TerminalNamedKey::Enter });
			} else {
				return Result(TmuxRuntimeCode::Unsupported, revision.revision);
			}
		}
	}
	if (inputBytes > m_limits.maximumInputBytes / request.repeatCount) return Result(TmuxRuntimeCode::ResourceExhausted, revision.revision);
	return MapInput(m_runtime.QueueInputBatch(
		{ *operation, TargetCoordinate(request.target), std::move(actions), request.repeatCount, {} }));
}

TmuxCaptureResult TmuxRuntimeAdapter::CapturePane(const TmuxCaptureRequest& request)
{
	if (!request.target.paneId.IsValid() || !request.target.Coordinate().instanceId.IsValid()) {
		return { TmuxRuntimeCode::TargetMissing, {}, false, false, false };
	}
	const auto revision = CheckRevision(request.expectedRevision);
	if (!revision.Succeeded()) {
		return { revision.code, {}, false, false, false };
	}
	const auto operation = OperationId();
	if (!operation) {
		return { TmuxRuntimeCode::IdentityExhausted, {}, false, false, false };
	}
	const auto start = request.startAtHistoryBeginning
		? std::optional<std::int64_t>((std::numeric_limits<std::int64_t>::min)()) : request.startLine;
	const TerminalCaptureRequest common{ *operation, TargetCoordinate(request.target), start,
		request.endAtScreenEnd ? std::nullopt : request.endLine, request.joinWrapped,
		{}, m_limits.captureLimits, std::chrono::steady_clock::now() + m_limits.captureTimeout };
	return MapCapture(m_runtime.Capture(common), m_limits);
}

TmuxRuntimeResult TmuxRuntimeAdapter::WaitFor(const TmuxWaitRequest& request)
{
	if (request.expectedRevision.IsValid()) {
		const auto revision = CheckRevision(request.expectedRevision);
		if (!revision.Succeeded()) return revision;
	}
	const auto now = std::chrono::steady_clock::now();
	const auto cap = now + m_limits.maximumWait;
	const auto deadline = request.deadline == std::chrono::steady_clock::time_point{}
		? cap : (request.deadline < cap ? request.deadline : cap);
	TmuxWaitResult result;
	switch (request.operation) {
	case TmuxWaitOperation::Wait: result = m_waitChannels.Wait(request.channel, deadline); break;
	case TmuxWaitOperation::Signal: result = m_waitChannels.Signal(request.channel); break;
	case TmuxWaitOperation::Lock: result = m_waitChannels.Lock(request.channel, deadline); break;
	case TmuxWaitOperation::Unlock: result = m_waitChannels.Unlock(request.channel); break;
	}
	switch (result.code) {
	case TmuxWaitCode::Succeeded: return Result(TmuxRuntimeCode::Succeeded);
	case TmuxWaitCode::InvalidRequest: return Result(TmuxRuntimeCode::InvalidRequest);
	case TmuxWaitCode::ResourceExhausted: return Result(TmuxRuntimeCode::ResourceExhausted);
	case TmuxWaitCode::DeadlineExceeded: return Result(TmuxRuntimeCode::DeadlineExceeded);
	case TmuxWaitCode::Stopped: return Result(TmuxRuntimeCode::Stopped);
	}
	return Result(TmuxRuntimeCode::Unavailable);
}

void TmuxRuntimeAdapter::BeginShutdown() noexcept
{
	m_waitChannels.BeginShutdown();
}

} // namespace terminal::tmux
