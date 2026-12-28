/*! @file */
/* Copyright (C) 2026, Sakura Editor Organization. SPDX-License-Identifier: Zlib */
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace senp {

//! Native broker authorization context, never reconstructed from a Wasm label.
//! Broker must additionally prove the grant is currently live before each call.
class TextResourceScope final {
public:
	TextResourceScope() = default;
	TextResourceScope(std::string profileId, std::string extensionId, std::string packageDigest,
		std::string grantId, std::int64_t ownerGeneration, std::int64_t workspaceRevision,
		std::int64_t accountGeneration, std::int64_t revision)
		: m_profileId(std::move(profileId)), m_extensionId(std::move(extensionId)),
		m_packageDigest(std::move(packageDigest)), m_grantId(std::move(grantId)),
		m_ownerGeneration(ownerGeneration), m_workspaceRevision(workspaceRevision),
		m_accountGeneration(accountGeneration), m_revision(revision) {}
	[[nodiscard]] const std::string& ProfileId() const noexcept { return m_profileId; }
	[[nodiscard]] const std::string& ExtensionId() const noexcept { return m_extensionId; }
	[[nodiscard]] const std::string& PackageDigest() const noexcept { return m_packageDigest; }
	[[nodiscard]] const std::string& GrantId() const noexcept { return m_grantId; }
	[[nodiscard]] std::int64_t OwnerGeneration() const noexcept { return m_ownerGeneration; }
	[[nodiscard]] std::int64_t WorkspaceRevision() const noexcept { return m_workspaceRevision; }
	[[nodiscard]] std::int64_t AccountGeneration() const noexcept { return m_accountGeneration; }
	[[nodiscard]] std::int64_t Revision() const noexcept { return m_revision; }
private:
	friend bool operator==(const TextResourceScope&, const TextResourceScope&) = default;
	std::string m_profileId, m_extensionId, m_packageDigest, m_grantId;
	std::int64_t m_ownerGeneration{}, m_workspaceRevision{}, m_accountGeneration{}, m_revision{};
};
enum class TextResourceState : std::uint8_t { Loading, Complete, Partial, Failed, Expired, Closed };
enum class TextResourceEnd : std::uint8_t { None, Complete, Failed, Cancelled, LimitExceeded, Revoked };
enum class TextResourceResult : std::uint8_t { Accepted, Invalid, NotFound, Stale, Terminal, LimitReached, Expired, Closed };
struct TextResourceCreated final {
	TextResourceCreated() = default;
	TextResourceCreated(TextResourceResult status, std::wstring handle) noexcept
		: result(status), m_handle(std::move(handle)) {}
	const TextResourceResult result{ TextResourceResult::Invalid };
	[[nodiscard]] const std::wstring& Handle() const & noexcept { return m_handle; }
	[[nodiscard]] std::wstring Handle() && noexcept { return std::move(m_handle); }
private:
	std::wstring m_handle;
};
//! A read receipt always describes the exact offset, revision and bytes
//! supplied by one store read, including refusals and expired resources.
class TextResourceChunk final {
public:
	TextResourceChunk() = default;
	TextResourceChunk(TextResourceResult result, TextResourceState state, TextResourceEnd end,
		std::wstring handle, std::int64_t revision, std::size_t offset,
		std::size_t length, std::string bytes)
		: m_result(result), m_state(state),
		m_end(end), m_handle(std::move(handle)),
		m_revision(revision), m_offset(offset),
		m_length(length), m_bytes(std::move(bytes)) {}
	[[nodiscard]] TextResourceResult Result() const noexcept { return m_result; }
	[[nodiscard]] TextResourceState State() const noexcept { return m_state; }
	[[nodiscard]] TextResourceEnd End() const noexcept { return m_end; }
	[[nodiscard]] const std::wstring& Handle() const noexcept { return m_handle; }
	[[nodiscard]] std::int64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] std::size_t Offset() const noexcept { return m_offset; }
	[[nodiscard]] std::size_t Length() const noexcept { return m_length; }
	[[nodiscard]] const std::string& Bytes() const noexcept { return m_bytes; }
	[[nodiscard]] static TextResourceChunk Refused(TextResourceResult status, std::wstring handle,
		std::size_t offset) {
		return { status, TextResourceState::Failed, TextResourceEnd::None, std::move(handle), 0, offset, 0, {} };
	}
private:
	TextResourceResult m_result{ TextResourceResult::Invalid };
	TextResourceState m_state{ TextResourceState::Failed };
	TextResourceEnd m_end{ TextResourceEnd::None };
	std::wstring m_handle;
	std::int64_t m_revision{};
	std::size_t m_offset{}, m_length{};
	std::string m_bytes;
};
struct TextResourceUsage final {
	std::size_t resources{}, bytes{}, allocatedBytes{};
	bool closed{};
};

//! Single broker-thread store. Calls never perform I/O or invoke callbacks.
//! Physical producers belong to the broker: every limit/failure/cancel/expiry
//! must stop their work there. Handles are opaque identities, not bearer tokens.
class SenpTextResourceStore final {
public:
	static constexpr std::size_t kChunkBytes = 64 * 1024;
	static constexpr std::size_t kResourceBytes = 32 * 1024 * 1024;
	static constexpr std::size_t kTotalBytes = 64 * 1024 * 1024;
	static constexpr std::size_t kResources = 64;
	static constexpr std::size_t kOwnerResources = 16;
	static constexpr std::size_t kOwnerBytes = 32 * 1024 * 1024;
	SenpTextResourceStore();
	~SenpTextResourceStore();
	SenpTextResourceStore(const SenpTextResourceStore&) = delete;
	SenpTextResourceStore& operator=(const SenpTextResourceStore&) = delete;
	[[nodiscard]] TextResourceCreated Create(TextResourceScope scope);
	[[nodiscard]] TextResourceResult Append(const TextResourceScope& scope, std::wstring_view handle,
		std::size_t offset, std::string_view bytes);
	[[nodiscard]] TextResourceResult Finish(const TextResourceScope& scope, std::wstring_view handle, TextResourceEnd end);
	[[nodiscard]] TextResourceChunk Read(const TextResourceScope& scope, std::wstring_view handle,
		std::size_t offset, std::size_t count) const;
	[[nodiscard]] TextResourceResult Expire(const TextResourceScope& scope, std::wstring_view handle) noexcept;
	[[nodiscard]] TextResourceResult Release(const TextResourceScope& scope, std::wstring_view handle) noexcept;
	void Close() noexcept;
	[[nodiscard]] TextResourceUsage Usage() const noexcept;
private:
	class Impl;
	std::unique_ptr<Impl> m_impl;
};

enum class TextDecodeResult : std::uint8_t { Accepted, Invalid, Stale, InvalidUtf8, LimitReached, Closed };
struct TextDecodedChunk final {
	const TextDecodeResult result{ TextDecodeResult::Invalid };
	const std::wstring text;
};
//! Incremental strict UTF-8 decoder. Output uses LF, visible control pictures
//! and no ANSI/OSC actions. The consumer owns indexed text; this retains only
//! up to three UTF-8 bytes, never a duplicate of the document or a line index.
class SenpTextResourceDecoder final {
public:
	[[nodiscard]] TextDecodedChunk Decode(std::size_t offset, std::string_view bytes, bool endOfInput);
	void Close() noexcept;
	[[nodiscard]] std::size_t Offset() const noexcept { return m_offset; }
	[[nodiscard]] std::size_t PendingBytes() const noexcept { return m_pending.size(); }
	[[nodiscard]] bool IsClosed() const noexcept { return m_closed; }
private:
	std::string m_pending;
	std::size_t m_offset{};
	bool m_previousCr{}, m_closed{};
};

} // namespace senp
