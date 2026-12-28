/*! @file */
/*
Copyright (C) 2026, Sakura Editor Organization

SPDX-License-Identifier: Zlib
*/
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace senp {

class ISenpManagementService;

//! A validated slot is sorted and moved as a value. Consumers never edit
//! its range or depth independently after the provider reply is decoded.
class IndentDecoration final {
public:
	constexpr IndentDecoration() noexcept = default;
	constexpr IndentDecoration(std::uint32_t start, std::uint32_t length, std::uint32_t depth) noexcept
		: m_visualStart(start), m_visualLength(length), m_depth(depth) {}
	[[nodiscard]] constexpr std::uint32_t VisualStart() const noexcept { return m_visualStart; }
	[[nodiscard]] constexpr std::uint32_t VisualLength() const noexcept { return m_visualLength; }
	[[nodiscard]] constexpr std::uint32_t Depth() const noexcept { return m_depth; }
	//! Overlay order is by starting column, then depth, then covered length.
	[[nodiscard]] bool Precedes(const IndentDecoration& other) const noexcept {
		if (m_visualStart != other.m_visualStart) return m_visualStart < other.m_visualStart;
		if (m_depth != other.m_depth) return m_depth < other.m_depth;
		return m_visualLength < other.m_visualLength;
	}
private:
	[[nodiscard]] friend bool operator==(const IndentDecoration&, const IndentDecoration&) = default;
	std::uint32_t m_visualStart{};
	std::uint32_t m_visualLength{};
	std::uint32_t m_depth{};
};

enum class ERuntimeState : std::uint8_t {
	Created,
	Ready,
	ReadyWithDiagnostics,
	Stopped,
};

struct RuntimeSnapshot final {
	const ERuntimeState state = ERuntimeState::Created;
	const std::uint64_t revision = 0;
	const std::size_t activeHosts = 0;
	//! Carries the repeated-crash diagnostic ("Extension host terminated
	//! unexpectedly 3 times within the last 5 minutes: <id>") while a retired
	//! identity stays in the desired set; with several retired identities only
	//! the first (in identity order) is named.
	const std::wstring diagnostic;
};

//! Owns isolated extension host processes and an asynchronous decoration cache.
//! Paint callers can enqueue missing work but never wait for a Rust process.
class ISenpRuntimeService {
public:
	virtual ~ISenpRuntimeService() = default;
	[[nodiscard]] virtual bool Start() = 0;
	virtual void Stop() noexcept = 0;
	//! Invalidates paint-facing decoration cache state after a successful package
	//! or enablement change. This method never starts an extension host.
	virtual void NotifyExtensionsChanged() noexcept = 0;
	[[nodiscard]] virtual std::optional<std::vector<IndentDecoration>> RequestIndentDecorations(
		std::wstring_view line, std::uint32_t tabSize, std::uintptr_t repaintWindow) = 0;
	[[nodiscard]] virtual RuntimeSnapshot Snapshot() const = 0;
};

namespace detail {

//! Test seam for the v1 hello reply decode: strict JSON carrying exactly the
//! members type=="hello", protocol==1, abi=="sakura:senp/extension@1.0.0";
//! any extra, missing or mistyped member fails.
[[nodiscard]] bool AcceptExtensionHello(std::string_view response);

//! What one `decorate` exchange concluded. `Rejected` is a request-scoped
//! answer - a typed `extensionRejected` error or a `decorations` payload that
//! fails validation - so it drops this request's results while the host stays
//! live. `Failed` is the host itself: transport loss or a reply that is not
//! the protocol, which the worker's crash policy answers.
enum class EDecorateResult : std::uint8_t {
	Succeeded,
	Rejected,
	Failed,
};

//! Decodes a v1 reply into `slots`, classifying the answer so a rejected or
//! out-of-bounds result is told apart from a dead host. A `decorations` reply
//! whose slots fail validation is `Rejected`; an `error` reply is `Rejected`
//! only for the `extensionRejected` provider code. The JSON must be strict.
//! Every slot's line is an index into the request's lines array, below lineCount.
[[nodiscard]] EDecorateResult ClassifyDecorationReply(std::string_view response,
	std::uint32_t lineCount,
	std::vector<std::pair<std::uint32_t, IndentDecoration>>& slots);

//! One line inside a batched `decorate` frame; `line` is the caller-assigned
//! index the reply slots map back to. Both members are fixed at admission.
struct DecorateLine final {
	const std::uint32_t line = 0;
	const std::wstring text;
};

//! One extension host process. The production implementation is the v1 pipe
//! host; tests substitute scripted peers through `SenpRuntimeHooks`.
class ISenpExtensionHost {
public:
	virtual ~ISenpExtensionHost() = default;
	[[nodiscard]] virtual bool Open(std::wstring_view modulePath,
		std::wstring_view moduleSha256) = 0;
	//! Sends one `decorate` frame covering `lines` and appends the reply's
	//! slots, each keyed by the caller-assigned `DecorateLine::line` index.
	//! The tri-state keeps a rejected result off the host-failure path.
	[[nodiscard]] virtual EDecorateResult Decorate(std::uint32_t tabSize,
		const std::vector<DecorateLine>& lines,
		std::vector<std::pair<std::uint32_t, IndentDecoration>>& slots) = 0;
	virtual void Close() noexcept = 0;
};

//! Test seam for the OS dependencies of the v1 runtime worker: spawning
//! extension hosts, repainting the requester, and the crash clock. Hooks are
//! constructor-injected per instance, never global; an empty std::function
//! means the production path.
class SenpRuntimeHooks final {
public:
	using HostFactory = std::function<std::unique_ptr<ISenpExtensionHost>()>;
	using Repaint = std::function<void(std::uintptr_t)>;
	using Clock = std::function<std::chrono::steady_clock::time_point()>;

	SenpRuntimeHooks() = default;
	explicit SenpRuntimeHooks(std::wstring executable) noexcept : m_executable(std::move(executable)) {}
	SenpRuntimeHooks(HostFactory factory, Repaint repaint, Clock clock) noexcept
		: m_factory(std::move(factory)), m_repaint(std::move(repaint)), m_clock(std::move(clock)) {}
	[[nodiscard]] const HostFactory& Factory() const noexcept { return m_factory; }
	//! An empty path selects the sakura-senp-host.exe beside this executable.
	[[nodiscard]] const std::wstring& Executable() const noexcept { return m_executable; }
	//! Called on the worker after caching. Empty selects native invalidation.
	[[nodiscard]] const Repaint& OnRepaint() const noexcept { return m_repaint; }
	[[nodiscard]] std::chrono::steady_clock::time_point Now() const {
		return m_clock ? m_clock() : std::chrono::steady_clock::now();
	}
private:
	HostFactory m_factory;
	Repaint m_repaint;
	Clock m_clock;
	std::wstring m_executable;
};

} // namespace detail

[[nodiscard]] std::unique_ptr<ISenpRuntimeService> CreateWin32SenpRuntimeService(
	ISenpManagementService& management, detail::SenpRuntimeHooks hooks = {});

} // namespace senp
