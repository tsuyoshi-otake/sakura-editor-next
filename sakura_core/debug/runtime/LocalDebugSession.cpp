/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "debug/runtime/LocalDebugSession.h"

#include "util/string_ex.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <utility>
#include <variant>

namespace debug::runtime {
namespace {

using State = LocalDebugState;
using Category = console::EDebugConsoleOutputCategory;
using Value = platform::serialization::JsoncValue;
using Object = Value::Object;
using Array = Value::Array;

std::uint64_t Now()
{
	return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

template<class T>
const T* Field(const Object& object, const wchar_t* key)
{
	const auto it = object.find(key);
	return it == object.end() ? nullptr : std::get_if<T>(&it->second.Value());
}

std::wstring Text(const Object& object, const wchar_t* key)
{
	const auto* value = Field<std::wstring>(object, key);
	return value ? *value : L"";
}

std::int64_t Number(const Object& object, const wchar_t* key)
{
	const auto* number = Field<std::int64_t>(object, key);
	return number ? *number : -1;
}

bool Flag(const Object& object, const wchar_t* key)
{
	const auto* value = Field<bool>(object, key);
	return value && *value;
}

std::optional<Object> DecodeBody(const std::optional<std::string>& json)
{
	if (!json) return Object{};
	const auto parsed = platform::serialization::CJsoncDocument::ParseStrict(*json);
	if (!parsed.Succeeded()) return std::nullopt;
	const auto* object = std::get_if<Object>(&parsed.Document()->Value());
	return object ? std::optional<Object>(*object) : std::nullopt;
}

// State notifications and transcript chunks are bounded separately. Never
// split a UTF-8 code point at the edge of a chunk.
std::size_t Prefix(std::string_view text, std::size_t maximum)
{
	auto length = (std::min)(text.size(), maximum);
	while (length && length < text.size() && (static_cast<unsigned char>(text[length]) & 0xc0) == 0x80) --length;
	return length;
}

} // namespace

LocalDebugSession::LocalDebugSession(std::uint64_t id, LocalDebugLaunch launch,
	std::unique_ptr<dap::ILocalDebugAdapter> adapter, const DebugBreakpoints& breakpoints)
	: m_info{ id, launch.name, State::Starting }
	, m_launch(std::move(launch))
	, m_breakpoints(breakpoints)
	, m_adapter(std::move(adapter))
	, m_protocol(*m_adapter, { .maximumRecentEvents = 4 })
	, m_console({ .maximumTranscriptEntries = 256, .maximumHistoryEntries = 128,
		.maximumPendingEvaluations = 16, .maximumCompletedEvaluations = 64 })
{
}

LocalDebugSession::~LocalDebugSession()
{
	Shutdown();
}

bool LocalDebugSession::Terminal() const noexcept
{
	return m_info.state == State::Failed || m_info.state == State::Ended;
}

void LocalDebugSession::Shutdown() noexcept
{
	if (Terminal()) return;
	if (!platform::foundation::CallbackBoundary::Try([&] {
		Finish(State::Ended, L"Debug session stopped.");
	})) {
		m_info.state = State::Failed;
		m_adapter->Close();
	}
}

void LocalDebugSession::Output(std::string_view text, Category category)
{
	while (!text.empty()) {
		const auto size = Prefix(text, 4096);
		if (!size || !m_console.AppendOutput(m_info.id, category, std::string(text.substr(0, size))).Succeeded()) {
			m_diagnostic = L"Unable to retain debug output.";
			break;
		}
		text.remove_prefix(size);
	}
	m_changed = true;
}

void LocalDebugSession::Report(std::wstring message)
{
	m_diagnostic = std::move(message);
	Output(wcstou8s(m_diagnostic) + "\n", Category::Stderr);
}

void LocalDebugSession::ResetFrames()
{
	++m_frameEpoch;
	m_thread = 0;
	m_frame = -1;
	m_frames.clear();
	m_variables.clear();
	m_continuing = false;
	m_changed = true;
}

void LocalDebugSession::Finish(State state, std::wstring reason)
{
	if (Terminal()) return;
	m_info.state = state;
	// Set the terminal state before Stop drains rejected-request callbacks.
	m_notices.reset();
	(void)m_protocol.Stop();
	m_requests.clear();
	m_verified.clear();
	m_pendingBreakpoints.clear();
	ResetFrames();
	if (!m_console.Snapshot().pendingEvaluations.empty()) {
		Output("Evaluation cancelled because the debug session ended.\n", Category::Stderr);
	}
	m_diagnostic = std::move(reason);
	Output(wcstou8s(m_diagnostic) + "\n", state == State::Failed ? Category::Stderr : Category::Console);
	(void)m_console.DisposeSession(m_info.id);
	(void)m_console.Stop();
}

bool LocalDebugSession::Start()
{
	m_changed = true;
	if (!m_console.StartSession(m_info.id).Succeeded() || !m_adapter->Start()) {
		const auto error = m_adapter->Error();
		Finish(State::Failed, error.empty() ? L"Cannot start the Python debug adapter." : error);
		return false;
	}
	const auto deliver = [this](const auto& notice) {
		if (!platform::foundation::CallbackBoundary::Try([&] {
			Notice(notice);
		})) {
			Finish(State::Failed, L"Unable to process the debug adapter response.");
		}
	};
	// Registration can fail while constructing the callback or its handle.
	// The protocol already owns a live adapter, so Finish must close it.
	if (!m_protocol.Start().Succeeded() || !platform::foundation::CallbackBoundary::Try([&] {
		m_notices = m_protocol.Observe(deliver);
	}) || !m_notices) {
		Finish(State::Failed, L"Cannot initialize the debug session.");
		return false;
	}
	m_startDeadline = Now() + 45'000;
	return Request("initialize", R"({"clientID":"sakura-editor-next","adapterID":"debugpy","pathFormat":"path","linesStartAt1":true,"columnsStartAt1":true,"supportsRunInTerminalRequest":false,"supportsVariableType":true})", {}, 20'000);
}

bool LocalDebugSession::Request(std::string command, std::string arguments, RequestContext context, std::uint64_t timeoutMs)
{
	if (Terminal()) return false;
	const auto result = m_protocol.SendRequest({ std::move(command), std::move(arguments), Now() + timeoutMs });
	if (!result.Succeeded() || !result.RequestSequence()) {
		Finish(State::Failed, L"Could not send a request to the debug adapter.");
		return false;
	}
	m_requests.emplace(*result.RequestSequence(), std::move(context));
	return true;
}

bool LocalDebugSession::Poll()
{
	if (!Terminal()) {
		if (!platform::foundation::CallbackBoundary::Try([&] {
			// One bounded transport turn per session. Slice into small batches so
			// many complete stdout events cannot saturate a single codec Feed.
			std::string bytes;
			if (!m_adapter->Poll(bytes)) {
				const auto error = m_adapter->Error();
				if (m_info.state == State::Stopping || m_exitDeadline) Finish(State::Ended, L"Debug session ended.");
				else Finish(State::Failed, error.empty() ? L"Connection to the debug adapter was lost." : error);
			}
			std::string_view input(bytes);
			while (!Terminal() && !input.empty()) {
				const auto count = (std::min)(input.size(), std::size_t{2048});
				if (!m_protocol.Feed(input.substr(0, count)).Succeeded()) {
					Finish(State::Failed, L"Invalid debug adapter response.");
					break;
				}
				input.remove_prefix(count);
			}
			const auto now = Now();
			if (!Terminal()) (void)m_protocol.Expire(now);
			if (m_exitDeadline && now >= m_exitDeadline) Finish(State::Ended, L"Debug session ended.");
			if (m_startDeadline && now >= m_startDeadline) Finish(State::Failed, L"Debug adapter startup timed out.");
		})) {
			Finish(State::Failed, L"Debug adapter processing failed.");
		}
	}
	return std::exchange(m_changed, false);
}

void LocalDebugSession::Notice(const dap::DapSessionNotification& notice)
{
	using Kind = dap::EDapSessionNotificationKind;
	if (Terminal()) return;
	if (notice.Kind() == Kind::ResponseReceived) {
		if (const auto* response = notice.Response()) {
			auto node = m_requests.extract(response->RequestSequence());
			if (!node.empty()) Response(*response, std::move(node.mapped()));
		}
	}
	else if (const auto* event = notice.Event()) Event(*event);
	else if (notice.Kind() == Kind::RequestTimedOut && notice.RequestSequence()) Expire(*notice.RequestSequence());
	else if (notice.ServerRequest()) Finish(State::Failed, L"Unsupported reverse debug adapter request.");
	else if (notice.Kind() == Kind::Failed) Finish(State::Failed, L"Debug adapter communication failed.");
}

void LocalDebugSession::Expire(std::uint64_t sequence)
{
	auto node = m_requests.extract(sequence);
	if (node.empty()) return;
	if (!node.mapped().source.empty()) {
		const auto current = m_pendingBreakpoints.find(node.mapped().source);
		if (current == m_pendingBreakpoints.end() || current->second != node.mapped().epoch) return;
	}
	if (node.mapped().evaluation) {
		(void)m_console.ExpireEvaluations(m_info.id, Now());
		Report(L"Evaluation timed out.");
	}
	else if (m_info.state == State::Stopping) Finish(State::Ended, L"Debug adapter stopped after timeout.");
	else if (!node.mapped().epoch || node.mapped().epoch == m_frameEpoch || !node.mapped().source.empty()) {
		Finish(State::Failed, L"Debug adapter request timed out.");
	}
}

void LocalDebugSession::UpdateBreakpoints(const std::wstring& path)
{
	if (!m_initialized || Terminal() || m_info.state == State::Stopping) return;
	m_verified.erase(path);
	std::string arguments = R"({"source":{"path":)" + QuoteDapString(path) + R"(},"breakpoints":[)";
	if (const auto it = m_breakpoints.find(path); it != m_breakpoints.end()) {
		bool first = true;
		for (const auto line : it->second) {
			if (!first) arguments += ',';
			first = false;
			arguments += R"({"line":)" + std::to_string(line) + "}";
		}
	}
	arguments += "]}";
	auto& version = m_pendingBreakpoints[path];
	version = ++m_nextBreakpointUpdate;
	Request("setBreakpoints", std::move(arguments), { .epoch = version, .source = path });
}

void LocalDebugSession::ConfigureIfReady()
{
	if (!m_initialized || m_configureSent || !m_pendingBreakpoints.empty() || Terminal()) return;
	m_configureSent = true;
	Request("configurationDone", "{}", {});
}

bool LocalDebugSession::SelectFrame(std::int64_t frame)
{
	if (m_info.state != State::Paused || m_continuing ||
		std::ranges::find(m_frames, frame, &LocalDebugFrame::id) == m_frames.end()) return false;
	m_frame = frame;
	m_variables.clear();
	m_changed = true;
	return Request("scopes", R"({"frameId":)" + std::to_string(frame) + "}", { .epoch = ++m_frameEpoch });
}

bool LocalDebugSession::Continue()
{
	if (m_info.state != State::Paused || m_thread <= 0 || m_continuing) return false;
	m_continuing = true;
	return Request("continue", R"({"threadId":)" + std::to_string(m_thread) + "}", { .epoch = m_frameEpoch });
}

bool LocalDebugSession::Stop()
{
	if (Terminal() || m_info.state == State::Stopping) return false;
	if (m_info.state == State::Starting) {
		Finish(State::Ended, L"Debug startup cancelled.");
		return true;
	}
	m_info.state = State::Stopping;
	m_changed = true;
	return Request("disconnect", R"({"terminateDebuggee":true})", {}, 2'000);
}

bool LocalDebugSession::Evaluate(std::wstring expression)
{
	if (m_info.state != State::Paused || m_continuing || m_frame < 0 || expression.empty()) return false;
	const auto utf8 = wcstou8s(expression);
	const auto evaluation = m_console.SubmitReplInput(m_info.id, std::to_string(++m_nextEvaluation), utf8, Now() + 15'000);
	if (!evaluation.RequestId()) {
		Report(L"Cannot submit the evaluation. Check its length and the number of pending requests.");
		return false;
	}
	Output("> " + utf8 + "\n", Category::Console);
	return Request("evaluate", R"({"context":"repl","frameId":)" + std::to_string(m_frame)
		+ R"(,"expression":)" + QuoteDapString(expression) + "}", { .evaluation = *evaluation.RequestId() });
}

void LocalDebugSession::CompleteEvaluation(std::uint64_t id, bool success, std::wstring result)
{
	auto detail = wcstou8s(result);
	detail.resize(Prefix(detail, 16'384));
	const auto completed = success ? m_console.CompleteEvaluation(m_info.id, id, detail)
		: m_console.FailEvaluation(m_info.id, id, detail);
	if (completed.Succeeded()) Output(detail + "\n", success ? Category::Console : Category::Stderr);
}

void LocalDebugSession::Event(const dap::DapEvent& event)
{
	const auto body = DecodeBody(event.BodyJson());
	if (!body) {
		Finish(State::Failed, L"Invalid debug event.");
		return;
	}
	if (event.Name() == "output") {
		const auto category = Text(*body, L"category");
		if (category == L"telemetry") return;
		Output(wcstou8s(Text(*body, L"output")), category == L"stdout" ? Category::Stdout
			: category == L"stderr" ? Category::Stderr : category == L"important" ? Category::Important : Category::Console);
		return;
	}
	if (event.Name() == "terminated") {
		if (!m_launchSent) Finish(State::Failed, L"Debug adapter terminated during initialization.");
		else Finish(State::Ended, L"Debug session ended.");
		return;
	}
	if (event.Name() == "exited") {
		m_info.state = State::Stopping;
		m_exitDeadline = Now() + 2'000;
		Output("Process exited with code " + std::to_string(Number(*body, L"exitCode")) + ".\n", Category::Console);
		return;
	}
	if (m_info.state == State::Stopping) return;
	if ((!m_launchSent && event.Name() == "initialized") ||
		(!m_configureSent && (event.Name() == "continued" || event.Name() == "stopped"))) {
		Finish(State::Failed, L"Unexpected debugger state during startup.");
		return;
	}
	if (event.Name() == "initialized") {
		if (m_initialized) return;
		m_initialized = true;
		for (const auto& point : m_breakpoints) UpdateBreakpoints(point.first);
		ConfigureIfReady();
	}
	else if (event.Name() == "continued") {
		ResetFrames();
		m_info.state = State::Running;
		m_diagnostic.clear();
	}
	else if (event.Name() == "stopped") {
		ResetFrames();
		m_info.state = State::Paused;
		m_diagnostic = Text(*body, L"reason");
		m_thread = Number(*body, L"threadId");
		if (m_thread <= 0) Request("threads", "{}", { .epoch = m_frameEpoch });
		else Request("stackTrace", R"({"threadId":)" + std::to_string(m_thread) + R"(,"levels":100})", { .epoch = m_frameEpoch });
	}
}

void LocalDebugSession::Response(const dap::DapResponse& response, RequestContext context)
{
	const auto& command = response.Command();
	if (!context.source.empty()) {
		const auto latest = m_pendingBreakpoints.find(context.source);
		if (latest == m_pendingBreakpoints.end() || latest->second != context.epoch) return;
		m_pendingBreakpoints.erase(latest);
	}
	else if (context.epoch && context.epoch != m_frameEpoch) return;
	if (m_info.state == State::Stopping && command != "disconnect" && !context.evaluation) return;
	if (!response.Success()) {
		const auto message = u8stowcs(response.Message().value_or(command + " failed"));
		if (context.evaluation) CompleteEvaluation(context.evaluation, false, message);
		else if (command == "initialize" || command == "launch" || command == "configurationDone" || command == "disconnect") {
			Finish(State::Failed, message);
		}
		else {
			if (command == "continue") m_continuing = false;
			Report(message);
			if (command == "setBreakpoints") ConfigureIfReady();
		}
		return;
	}
	const auto body = DecodeBody(response.BodyJson());
	if (!body) {
		Finish(State::Failed, L"Invalid debug adapter response body.");
		return;
	}
	m_changed = true;
	if (command == "initialize") {
		if (!Flag(*body, L"supportsConfigurationDoneRequest")) {
			Finish(State::Failed, L"Python adapter does not support configurationDone.");
			return;
		}
		m_launchSent = Request("launch", m_launch.arguments, {}, 40'000);
	}
	else if (command == "launch" || command == "configurationDone") {
		if (command == "launch") m_launched = true;
		else m_configured = true;
		if (m_launched && m_configured) {
			m_startDeadline = 0;
			if (m_info.state == State::Starting) m_info.state = State::Running;
		}
	}
	else if (command == "setBreakpoints") {
		// DAP returns one acknowledgement per requested source breakpoint,
		// in request order. A debugger may relocate a line to executable code.
		const auto* results = Field<Array>(*body, L"breakpoints");
		const auto source = m_breakpoints.find(context.source);
		if (source != m_breakpoints.end() && results) {
			auto line = source->second.begin();
			for (const auto& item : *results) {
				if (line == source->second.end()) break;
				const auto* point = std::get_if<Object>(&item.Value());
				if (point && Flag(*point, L"verified")) m_verified[context.source].insert(*line);
				++line;
			}
		}
		ConfigureIfReady();
	}
	else if (command == "threads") {
		const auto* threads = Field<Array>(*body, L"threads");
		if (threads && !threads->empty()) {
			if (const auto* first = std::get_if<Object>(&threads->front().Value())) m_thread = Number(*first, L"id");
		}
		if (m_thread <= 0) Report(L"No thread is available at the stop.");
		else Request("stackTrace", R"({"threadId":)" + std::to_string(m_thread) + R"(,"levels":100})", { .epoch = m_frameEpoch });
	}
	else if (command == "stackTrace") {
		const auto* frames = Field<Array>(*body, L"stackFrames");
		if (frames) for (const auto& item : *frames) {
			const auto* frame = std::get_if<Object>(&item.Value());
			if (!frame || Number(*frame, L"id") < 0) continue;
			auto line = Number(*frame, L"line");
			const auto* source = Field<Object>(*frame, L"source");
			auto path = source ? Text(*source, L"path") : std::wstring{};
			if (!IsLocalSourcePath(path)) path.clear();
			if (line < 1 || line > (std::numeric_limits<int>::max)() || path.empty()) line = 0;
			m_frames.push_back({ Number(*frame, L"id"), Text(*frame, L"name"), std::move(path), static_cast<int>(line) });
			if (m_frames.size() == 100) break;
		}
		if (m_frames.empty()) Report(L"No stack frame is available.");
		else SelectFrame(m_frames.front().id);
	}
	else if (command == "scopes") {
		const auto* scopes = Field<Array>(*body, L"scopes");
		if (scopes) for (unsigned requested = 0; const auto& item : *scopes) {
			const auto* scope = std::get_if<Object>(&item.Value());
			if (!scope || Flag(*scope, L"expensive")) continue;
			const auto reference = Number(*scope, L"variablesReference");
			if (reference <= 0) continue;
			if (!Request("variables", R"({"variablesReference":)" + std::to_string(reference) + "}",
				{ .epoch = m_frameEpoch, .scope = Text(*scope, L"name") })) break;
			if (++requested == 8) break;
		}
	}
	else if (command == "variables") {
		const auto* variables = Field<Array>(*body, L"variables");
		if (variables) for (const auto& item : *variables) {
			if (m_variables.size() >= 512) break;
			const auto* variable = std::get_if<Object>(&item.Value());
			if (variable) m_variables.push_back({ context.scope, Text(*variable, L"name"), Text(*variable, L"value") });
		}
	}
	else if (command == "evaluate") {
		const auto* result = Field<std::wstring>(*body, L"result");
		CompleteEvaluation(context.evaluation, result != nullptr, result ? *result : L"Missing evaluation result.");
	}
	else if (command == "continue") {
		ResetFrames();
		m_info.state = State::Running;
		m_diagnostic.clear();
	}
	else if (command == "disconnect") Finish(State::Ended, L"Debug session stopped.");
}

void LocalDebugSession::Project(LocalDebugSnapshot& target) const
{
	target.activeSessionId = m_info.id;
	target.state = m_info.state;
	target.diagnostic = m_diagnostic;
	for (auto& point : target.breakpoints) {
		const auto verified = m_verified.find(point.path);
		point.verified = verified != m_verified.end() && verified->second.contains(point.line);
	}
	target.frames = m_frames;
	target.activeFrameId = m_frame;
	target.variables = m_variables;
	const auto console = m_console.Snapshot();
	target.pendingEvaluations = console.pendingEvaluations.size();
	for (const auto& output : console.transcript) target.transcript += u8stowcs(output.text);
	for (const auto& entry : console.history) target.history.push_back(u8stowcs(entry.expression));
}

} // namespace debug::runtime
