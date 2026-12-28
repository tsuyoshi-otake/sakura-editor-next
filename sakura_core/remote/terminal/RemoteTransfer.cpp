/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "remote/terminal/RemoteTransfer.h"
#include "remote/session/RemoteProcess.h"

#include <bcrypt.h>
#include <wincrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <span>
#include <utility>
#include <variant>

namespace remote {
namespace {

using namespace std::chrono_literals;
using Phase = RemoteTransferPhase;
using Clock = std::chrono::steady_clock;
using Json = platform::serialization::JsoncValue;
using Payload = std::shared_ptr<const RemoteTransferRequest>;
constexpr std::size_t kChunkBytes = 384U << 10;
constexpr auto kPublishedLease = 1h;
constexpr auto kLeaseMargin = 10s;

enum class Step { Begin, Chunk, Commit, Abort, Paste };

template<class T>
const T* Field(const RemoteObject& object, std::wstring_view key)
{
	const auto it = object.find(key);
	return it == object.end() ? nullptr : std::get_if<T>(&it->second.Value());
}

std::string Hex(std::span<const std::uint8_t> bytes)
{
	constexpr char digits[] = "0123456789abcdef";
	std::string result;
	result.reserve(bytes.size() * 2);
	for (const auto byte : bytes) {
		result += digits[byte >> 4];
		result += digits[byte & 15];
	}
	return result;
}

std::string NewId()
{
	std::array<std::uint8_t, 16> bytes{};
	if (!BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
		BCRYPT_USE_SYSTEM_PREFERRED_RNG))) return {};
	return Hex(bytes);
}

std::wstring Digest(const std::vector<std::uint8_t>& bytes)
{
	BCRYPT_ALG_HANDLE algorithm{};
	if (!BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) return {};
	std::array<std::uint8_t, 32> digest{};
	// BCryptHash treats pbInput as read-only despite the legacy PUCHAR type.
	const auto status = ::BCryptHash(algorithm, nullptr, 0, const_cast<PUCHAR>(bytes.data()),
		static_cast<ULONG>(bytes.size()), digest.data(), static_cast<ULONG>(digest.size()));
	::BCryptCloseAlgorithmProvider(algorithm, 0);
	if (!BCRYPT_SUCCESS(status)) return {};
	const auto value = Hex(digest);
	return std::wstring(value.begin(), value.end());
}

std::wstring Manifest(const RemoteTransferRequest& request, std::stop_token stop)
{
	std::wstring text = L"[";
	for (const auto& file : request.files) {
		if (stop.stop_requested()) return {};
		const auto hash = Digest(file.bytes);
		if (hash.empty()) return {};
		if (text.size() > 1) text += L',';
		text += LR"({"name":")";
		// Leaf validation rejects backslashes and controls.
		for (const auto ch : file.name) {
			if (ch == L'"') text += L'\\';
			text += ch;
		}
		text += LR"(","size":)" + std::to_wstring(file.bytes.size()) + LR"(,"sha256":")" + hash + LR"("})";
	}
	return text + L"]";
}

std::wstring Base64(std::span<const std::uint8_t> bytes)
{
	const auto expected = ((bytes.size() + 2) / 3) * 4;
	std::wstring encoded(expected + 1, L'\0');
	DWORD length = static_cast<DWORD>(encoded.size());
	if (!::CryptBinaryToStringW(bytes.data(), static_cast<DWORD>(bytes.size()),
		CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, encoded.data(), &length) ||
		encoded.find(L'\0') != expected) return {};
	encoded.resize(expected);
	return encoded;
}

bool MatchesState(const RemoteObject& result, std::wstring_view state)
{
	const auto* value = Field<std::wstring>(result, L"state");
	return value && *value == state;
}

std::vector<std::wstring> PublishedPaths(const RemoteObject& result, std::wstring_view id,
	std::uint32_t uid, const RemoteTransferRequest& request)
{
	const auto* paths = Field<Json::Array>(result, L"paths");
	const auto* lease = Field<std::int64_t>(result, L"leaseSeconds");
	if (!MatchesState(result, L"PastePending") || !paths || paths->size() != request.files.size() ||
		!lease || *lease != std::chrono::duration_cast<std::chrono::seconds>(kPublishedLease).count()) return {};
	const std::wstring prefix = L"/tmp/sakura-terminal-" + std::to_wstring(uid) + L"/" + std::wstring(id) + L"/";
	std::vector<std::wstring> validated;
	for (std::size_t i = 0; i < paths->size(); ++i) {
		const auto* actual = std::get_if<std::wstring>(&paths->at(i).Value());
		if (!actual || *actual != prefix + std::to_wstring(i) + L"-" + request.files[i].name) return {};
		validated.push_back(*actual);
	}
	return validated;
}

bool Busy(Phase phase)
{
	return phase == Phase::Transferring || phase == Phase::PastePending ||
		phase == Phase::Submitting || phase == Phase::Cancelling;
}

} // namespace

bool ValidTransferLeafName(std::wstring_view name) noexcept
{
	if (name.empty() || name.size() > kMaximumTransferNameBytes || name == L"." || name == L"..") return false;
	if (std::any_of(name.begin(), name.end(), [](wchar_t ch) {
		return ch < 32 || (0x7f <= ch && ch <= 0x9f) || ch == L'/' || ch == L'\\';
	})) return false;
	const auto count = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
		name.data(), static_cast<int>(name.size()), nullptr, 0, nullptr, nullptr);
	return count > 0 && static_cast<std::size_t>(count) <= kMaximumTransferNameBytes;
}

struct RemoteTransfer::Impl {
private:
	friend class RemoteTransfer;
	std::mutex mutex;
	RemoteTransferSnapshot snapshot;
	RemoteTransferStamp stamp;
	std::uint32_t uid{};
	bool writing{};
	bool pasteDispatched{};
	bool began{};
	Payload payload;
	std::size_t index{};
	std::size_t offset{};
	Clock::time_point deadline{};
	Phase afterAbort{ Phase::Cancelled };

	void Finish(Phase phase, std::wstring code = {}, bool cleanup = false)
	{
		snapshot.phase = phase;
		snapshot.errorCode = std::move(code);
		snapshot.cleanupConfirmed = cleanup;
		if (phase != Phase::InputAccepted && phase != Phase::InputOutcomeUnknown) snapshot.paths.clear();
		payload.reset();
		pasteDispatched = false;
		began = false;
	}

	void Fence() noexcept
	{
		if (stamp.inputGeneration && !++stamp.inputGeneration) stamp.receiver = 0;
		if (snapshot.phase == Phase::Submitting && !pasteDispatched) snapshot.phase = Phase::PastePending;
	}

	void RequireAbort(Phase outcome, std::wstring reason)
	{
		snapshot.phase = Phase::Cancelling;
		snapshot.errorCode = std::move(reason);
		afterAbort = outcome;
	}

	void Expire()
	{
		if (Clock::now() + kLeaseMargin < deadline || pasteDispatched) return;
		if (snapshot.phase == Phase::PastePending || snapshot.phase == Phase::Submitting) {
			Finish(Phase::Expired, L"expired");
		}
		else if (snapshot.phase == Phase::Transferring) {
			RequireAbort(Phase::Expired, L"expired");
		}
	}

	void SkipEmpty()
	{
		while (index < payload->files.size() && offset == payload->files[index].bytes.size()) {
			++index;
			offset = 0;
		}
	}

	bool Select(Step& step)
	{
		Expire();
		if (!stamp.Available()) return false;
		switch (snapshot.phase) {
		case Phase::Transferring:
			if (writing) return false; // Give an already queued key its ACK budget.
			step = !began ? Step::Begin : (index < payload->files.size() ? Step::Chunk : Step::Commit);
			return true;
		case Phase::Submitting:
			if (writing || pasteDispatched) return false;
			step = Step::Paste;
			return true;
		case Phase::Cancelling:
			if (!began) {
				Finish(afterAbort, std::move(snapshot.errorCode), true);
				return false;
			}
			step = Step::Abort;
			return true;
		default:
			return false;
		}
	}

	void Acknowledge(Step step, std::wstring_view id, const RemoteReply& reply, std::size_t supplied,
		Clock::time_point sent)
	{
		const auto& result = reply.result;
		const auto* echoed = Field<std::wstring>(result, L"transferId");
		const bool correlated = reply.Succeeded() && echoed && *echoed == id;
		if (step == Step::Paste) {
			if (correlated && MatchesState(result, L"InputAccepted")) return Finish(Phase::InputAccepted);
			if (correlated && MatchesState(result, L"PastePending")) {
				pasteDispatched = false;
				snapshot.phase = Phase::PastePending;
				const auto* reason = Field<std::wstring>(result, L"reason");
				snapshot.errorCode = reason && (*reason == L"receiver_changed" || *reason == L"input_changed" ||
					*reason == L"path_too_long" || *reason == L"would_block") ? *reason : L"receiver_unverified";
				return;
			}
			if (reply.errorCode == L"expired") return Finish(Phase::Expired, L"expired");
			if (reply.errorCode == L"invalid_transfer") return Finish(Phase::TransferFailed, L"invalid_transfer");
			// A malformed ACK, partial input or unclassified failure can
			// never be interpreted as permission to submit the same bytes.
			return Finish(Phase::InputOutcomeUnknown, L"input_outcome_unknown");
		}
		if (step == Step::Abort) {
			if (correlated && MatchesState(result, L"Cancelled")) {
				return Finish(afterAbort, std::move(snapshot.errorCode), true);
			}
			if (correlated && MatchesState(result, L"InputAccepted")) return Finish(Phase::InputAccepted);
			if (correlated && MatchesState(result, L"InputOutcomeUnknown")) {
				return Finish(Phase::InputOutcomeUnknown, L"input_outcome_unknown");
			}
			return Finish(Phase::TransferFailed, L"cleanup_unconfirmed");
		}
		if (step == Step::Begin && !reply.Succeeded()) return Finish(Phase::TransferFailed, reply.errorCode);
		began = true;
		if (snapshot.phase == Phase::Cancelling) return;
		if (!correlated) return RequireAbort(Phase::TransferFailed,
			reply.Succeeded() ? L"invalid_response" : reply.errorCode);
		if (step == Step::Begin) {
			if (!MatchesState(result, L"Transferring")) return RequireAbort(Phase::TransferFailed, L"invalid_response");
			SkipEmpty();
			return;
		}
		if (step == Step::Chunk) {
			const auto* next = Field<std::int64_t>(result, L"offset");
			if (!next || *next != static_cast<std::int64_t>(offset + supplied)) {
				return RequireAbort(Phase::TransferFailed, L"invalid_response");
			}
			offset += supplied;
			snapshot.completedBytes += supplied;
			SkipEmpty();
			return;
		}
		auto paths = PublishedPaths(result, id, uid, *payload);
		if (paths.empty() || snapshot.completedBytes != snapshot.totalBytes) {
			return RequireAbort(Phase::TransferFailed, L"invalid_publication");
		}
		snapshot.paths = std::move(paths);
		snapshot.phase = Phase::PastePending;
		deadline = sent + kPublishedLease;
		payload.reset();
	}
};

RemoteTransfer::RemoteTransfer() : m_impl(std::make_unique<Impl>()) {}
RemoteTransfer::~RemoteTransfer() = default;

void RemoteTransfer::Bind(std::uint64_t epoch, std::uint32_t uid) noexcept
{
	static std::atomic_uint64_t sequence{};
	const std::lock_guard lock(m_impl->mutex);
	m_impl->stamp = { epoch, 1, ++sequence };
	m_impl->uid = uid;
}

void RemoteTransfer::Disconnect() noexcept
{
	auto& state = *m_impl;
	const std::lock_guard lock(state.mutex);
	state.stamp = {};
	if (!Busy(state.snapshot.phase)) return;
	state.Finish(state.pasteDispatched ? Phase::InputOutcomeUnknown : Phase::TransferFailed);
}

void RemoteTransfer::FenceInput() noexcept
{
	const std::lock_guard lock(m_impl->mutex);
	m_impl->Fence();
}

void RemoteTransfer::Writing(bool active) noexcept
{
	const std::lock_guard lock(m_impl->mutex);
	m_impl->writing = active;
	if (active) m_impl->Fence();
}

bool RemoteTransfer::Active() const noexcept
{
	const std::lock_guard lock(m_impl->mutex);
	const auto phase = m_impl->snapshot.phase;
	return phase == Phase::Cancelling || phase == Phase::Submitting || (phase == Phase::Transferring && !m_impl->writing);
}

RemoteTransferStamp RemoteTransfer::Capture() const noexcept
{
	const std::lock_guard lock(m_impl->mutex);
	return m_impl->writing ? RemoteTransferStamp{} : m_impl->stamp;
}

RemoteTransferSnapshot RemoteTransfer::Snapshot() const
{
	const std::lock_guard lock(m_impl->mutex);
	m_impl->Expire();
	return m_impl->snapshot;
}

bool RemoteTransfer::Begin(RemoteTransferStamp stamp, RemoteTransferRequest request)
{
	if (!stamp.Available() || request.files.empty() || request.files.size() > kMaximumTransferFiles) return false;
	std::size_t total = 0;
	for (const auto& file : request.files) {
		if (!ValidTransferLeafName(file.name) || file.bytes.size() > kMaximumTransferBytes - total) return false;
		total += file.bytes.size();
	}
	auto payload = std::make_shared<const RemoteTransferRequest>(std::move(request));
	auto id = NewId();
	if (id.empty()) return false;
	auto& state = *m_impl;
	const std::lock_guard lock(state.mutex);
	state.Expire();
	if (state.writing || stamp != state.stamp || Busy(state.snapshot.phase)) return false;
	state.Fence(); // The same captured request cannot be admitted twice.
	state.snapshot = {};
	state.snapshot.phase = Phase::Transferring;
	state.snapshot.epoch = stamp.epoch;
	state.snapshot.inputGeneration = stamp.inputGeneration;
	state.snapshot.transferId = std::move(id);
	state.snapshot.totalBytes = total;
	state.payload = std::move(payload);
	state.index = state.offset = 0;
	state.deadline = Clock::now() + 5min;
	return true;
}

bool RemoteTransfer::ConfirmPaste(RemoteTransferStamp stamp, std::string_view transferId)
{
	auto& state = *m_impl;
	const std::lock_guard lock(state.mutex);
	state.Expire();
	if (!stamp.Available() || stamp != state.stamp || state.writing || state.snapshot.phase != Phase::PastePending ||
		state.snapshot.transferId != transferId || state.snapshot.paths.empty()) return false;
	state.Fence(); // A refused receiver requires a fresh explicit confirmation.
	state.snapshot.phase = Phase::Submitting;
	state.snapshot.inputGeneration = stamp.inputGeneration;
	state.snapshot.errorCode.clear();
	return true;
}

bool RemoteTransfer::Cancel(std::string_view transferId)
{
	auto& state = *m_impl;
	const std::lock_guard lock(state.mutex);
	state.Expire();
	if (state.snapshot.transferId != transferId || !Busy(state.snapshot.phase) ||
		state.pasteDispatched || state.snapshot.phase == Phase::Cancelling) return false;
	state.RequireAbort(Phase::Cancelled, {});
	return true;
}

bool RemoteTransfer::Advance(IRemoteTransport& transport, std::stop_token stop, std::uint64_t& nextId)
{
	// The terminal worker is the sole RPC producer. Never hold the UI
	// state lock across hashing, encoding, a pipe operation or agent work.
	auto& state = *m_impl;
	Step step{};
	Payload payload;
	std::wstring id;
	std::size_t index{}, offset{};
	{
		const std::lock_guard lock(state.mutex);
		if (!state.Select(step)) return true;
		const auto& name = state.snapshot.transferId;
		id.assign(name.begin(), name.end());
		payload = state.payload;
		index = state.index;
		offset = state.offset;
	}

	RemoteObject params{ { L"transferId", Json(id) } };
	std::wstring_view method;
	std::size_t supplied{};
	switch (step) {
	case Step::Begin: {
		auto manifest = Manifest(*payload, stop);
		if (manifest.empty()) {
			const std::lock_guard lock(state.mutex);
			if (state.stamp.Available()) state.Finish(Phase::TransferFailed, L"hash_failed", true);
			return true;
		}
		method = L"terminalTransferBegin";
		params.emplace(L"manifest", Json(std::move(manifest)));
		break;
	}
	case Step::Chunk: {
		method = L"terminalTransferChunk";
		const auto& bytes = payload->files[index].bytes;
		supplied = (std::min)(kChunkBytes, bytes.size() - offset);
		auto data = Base64(std::span<const std::uint8_t>(bytes).subspan(offset, supplied));
		if (data.empty()) {
			const std::lock_guard lock(state.mutex);
			if (state.stamp.Available()) state.RequireAbort(Phase::TransferFailed, L"encode_failed");
			return true;
		}
		params.emplace(L"index", Json(static_cast<std::int64_t>(index)));
		params.emplace(L"offset", Json(static_cast<std::int64_t>(offset)));
		params.emplace(L"data", Json(std::move(data)));
		break;
	}
	case Step::Commit: method = L"terminalTransferCommit"; break;
	case Step::Abort: method = L"terminalTransferAbort"; break;
	case Step::Paste: method = L"terminalTransferPaste"; break;
	}

	{
		const std::lock_guard lock(state.mutex);
		Step current{};
		if (!state.Select(current) || current != step || stop.stop_requested()) return true;
		// Linearization point shared with WriteInput and all UI fences.
		// A later cancellation or missing ACK must retain the lease.
		if (step == Step::Paste) state.pasteDispatched = true;
	}
	const auto sent = Clock::now();
	RemoteReply reply;
	reply.id = nextId++;
	const auto outcome = RemoteExchange(transport, stop, sent + 10s, method, params, reply);
	if (!outcome.errorCode.empty()) return false;
	const std::lock_guard lock(state.mutex);
	if (state.stamp.Available()) state.Acknowledge(step, id, reply, supplied, sent);
	return true;
}

} // namespace remote
