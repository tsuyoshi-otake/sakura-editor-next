/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <iterator>
#include <sakura/foundation/CallbackBoundary.h>
#include "remote/config/RemoteSettings.h"

#include "config/BuiltinConfigurationDescriptors.h"
#include "config/CConfigurationService.h"
#include "config/JsoncConfigurationSource.h"
#include "platform/profiles/UserDataProfileIdentity.h"
#include "remote/identity/RemoteIdentity.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>

namespace remote {
namespace {

using Scope = config::EConfigurationScope;
using Outcome = config::EConfigurationOutcome;
using Object = platform::serialization::JsoncValue::Object;
constexpr auto kMaximumBytes = config::CJsoncConfigurationSource::kMaximumInputBytes;
constexpr wchar_t kSettingsPath[] = L".vscode/settings.json";
constexpr wchar_t kReadFailure[] = L"Cannot read remote workspace settings.";
constexpr wchar_t kInvalidSettings[] = L"Invalid remote workspace settings.";
constexpr wchar_t kConflict[] = L"Remote workspace settings changed during the read.";

// Each folder override needs independent review. The Git option is
// consumed only by the explicitly confirmed Linux pull/sync actions.
const std::vector<std::string>& FolderKeys()
{
	static const std::vector<std::string> keys{
		"editor.minimap.enabled", "editor.minimap.autohide", "editor.minimap.side",
		"editor.minimap.size", "editor.minimap.showSlider", "editor.minimap.renderCharacters",
		"editor.minimap.maxColumn", "editor.minimap.scale", "editor.guides.indentation",
		"git.autoStash",
	};
	return keys;
}

bool Allowed(const std::string& key)
{
	const auto& keys = FolderKeys();
	return std::find(keys.begin(), keys.end(), key) != keys.end();
}

std::vector<config::ConfigurationDescriptor> FolderDescriptors()
{
	std::vector<config::ConfigurationDescriptor> descriptors;
	descriptors.reserve(FolderKeys().size());
	const auto& builtins = config::BuiltinConfigurationDescriptors();
	std::copy_if(builtins.begin(), builtins.end(), std::back_inserter(descriptors),
		[](const auto& descriptor) { return Allowed(descriptor.key); });
	return descriptors;
}

bool Accepted(Outcome outcome)
{
	return outcome == Outcome::Applied || outcome == Outcome::NoChange || outcome == Outcome::Replayed;
}

} // namespace

struct RemoteSettings::Binding final : std::enable_shared_from_this<Binding> {
	Binding(RemoteSession& owner, RemoteFiles& provider, std::wstring profileId, const platform::uri::Uri& folder,
		std::function<void()> callback)
		: session(owner), files(provider), epoch(owner.Snapshot().epoch), sessionId(owner.Snapshot().sessionId),
		  target{ std::move(profileId), folder, folder, {} }, changed(std::move(callback))
	{}

	enum class Phase { Idle, Stat, Read, Detached };

	RemoteSession& session;
	RemoteFiles& files;
	const std::uint64_t epoch;
	const std::wstring sessionId;
	const config::ConfigurationTarget target;
	std::function<void()> changed;
	// One private service per epoch. Generic URI comparison can fold authority
	// spelling, so even an empty remote layer must not enter the shared service.
	config::CConfigurationService model{ FolderDescriptors() };
private:
	friend class RemoteSettings;
	std::optional<std::uint64_t> inheritedRevision;
	std::uint64_t profileRevision{};
	std::uint64_t folderRevision{};
	std::uint64_t sequence{};
	std::wstring diagnostic;
	RemoteFiles::Id operation{};
	std::uint64_t submission{};
	Phase phase{ Phase::Idle };
	bool ready{};
	bool queued{};
public:

	bool Current() const noexcept
	{
		const auto& snapshot = session.Snapshot();
		return phase != Phase::Detached && session.IsConnected() && snapshot.epoch == epoch &&
			snapshot.sessionId == sessionId && snapshot.canonicalPath == target.folderUri->Path();
	}

	void Detach() noexcept
	{
		phase = Phase::Detached;
		changed = {};
		queued = false;
		if (operation) {
			// The weak callbacks are already fenced if a provider rejects
			// cancellation, including an inline terminal notification.
			(void)platform::foundation::CallbackBoundary::Try([&] { (void)files.Cancel(std::exchange(operation, 0)); });
		}
	}

	void Finish(std::wstring message, bool applied = false)
	{
		operation = 0;
		phase = Phase::Idle;
		const bool notify = diagnostic != message || applied || (!ready && message.empty());
		diagnostic = std::move(message);
		if (diagnostic.empty()) ready = true;
		if (notify && Current() && changed) {
			auto callback = changed;
			callback();
		}
	}

	// A reload during either operation supersedes its result. The outstanding
	// RPC finishes first. Only the newest request may publish a model.
	bool Receive(Phase expected)
	{
		if (phase != expected) return false;
		operation = 0;
		if (!Current()) {
			Detach();
			return false;
		}
		if (!queued) return true;
		queued = false;
		phase = Phase::Idle;
		Reload();
		return false;
	}

	void Apply(const Object& object)
	{
		if (sequence == (std::numeric_limits<std::uint64_t>::max)()) return Finish(kReadFailure);
		// Filter before ParseObject expands language selectors or builds latent
		// entries. An untrusted setting must never acquire a source identity.
		Object allowed;
		for (const auto& key : FolderKeys()) {
			const auto it = object.find(std::wstring(key.begin(), key.end()));
			if (it != object.end()) allowed.insert(*it);
		}
		config::ConfigurationSource source{ Scope::Folder, target, "remote.folder.settings" };
		const auto applied = config::CJsoncConfigurationSource::ApplyObject(model, allowed, source,
			"remote.settings." + std::to_string(++sequence),
			config::JsoncConfigurationSourceRevisions{ folderRevision, {} });
		if (!applied.Parsed() || !Accepted(applied.result.outcome) || applied.result.revisions.size() != 1) {
			return Finish(kInvalidSettings);
		}
		folderRevision = applied.result.revisions.front().revision;
		Finish({}, applied.result.outcome == Outcome::Applied);
	}

	// A provider may reject inline. Its callback can start a successor in
	// exactly the same phase, so the phase alone cannot identify the owner
	// of a returned operation ID or of a submission / observer exception.
	bool Owns(Phase step, std::uint64_t ticket) const noexcept
	{
		return phase == step && submission == ticket;
	}

	template<class Start>
	void Submit(Phase step, Start start)
	{
		if (submission == (std::numeric_limits<std::uint64_t>::max)()) return Finish(kReadFailure);
		const auto ticket = ++submission;
		phase = step;
		platform::foundation::CallbackBoundary::Invoke([&] {
			const auto id = start(ticket);
			if (Owns(step, ticket)) operation = id;
		}, [this, step, ticket] {
			if (Owns(step, ticket)) Finish(kReadFailure);
		});
	}

	template<class ReceiveResult>
	void Deliver(Phase step, std::uint64_t ticket, ReceiveResult receive)
	{
		if (!Owns(step, ticket)) return;
		platform::foundation::CallbackBoundary::Invoke(receive, [this, step, ticket] {
			if (Owns(step, ticket)) Finish(kReadFailure);
		});
	}

	void OnRead(RemoteContent result, std::uint64_t expectedSize)
	{
		if (!Receive(Phase::Read)) return;
		if (!result.Succeeded()) {
			return Finish(result.errorCode == L"conflict" || result.errorCode == L"not_found" ? kConflict : kReadFailure);
		}
		if (result.epoch != epoch || result.bytes.size() != expectedSize ||
			!result.version.Matches(session.Snapshot(), kSettingsPath)) return Finish(kConflict);
		if (result.bytes.empty()) return Finish(kInvalidSettings);
		const auto parsed = platform::serialization::CJsoncDocument::Parse(
			std::string_view(reinterpret_cast<const char*>(result.bytes.data()), result.bytes.size()));
		if (!parsed.Succeeded()) return Finish(kInvalidSettings);
		const auto* object = std::get_if<Object>(&parsed.Document()->Value());
		if (!object) return Finish(kInvalidSettings);
		Apply(*object);
	}

	void OnStat(RemoteMetadata result)
	{
		if (!Receive(Phase::Stat)) return;
		if (result.epoch != epoch) return Finish(kReadFailure);
		// Only an initial stat can establish absence. A disappearance after
		// stat is a race with the pinned read and retains the previous model.
		if (result.errorCode == L"not_found") return Apply({});
		const auto& entry = result.entry;
		if (!result.Succeeded() || entry.type != L"file" || entry.links != 1 ||
			!entry.version.Matches(session.Snapshot(), kSettingsPath)) return Finish(kReadFailure);
		if (entry.size > kMaximumBytes) return Finish(L"Remote workspace settings exceed the size limit.");
		Submit(Phase::Read, [&](std::uint64_t ticket) {
			return files.Read(kSettingsPath, entry.version, kMaximumBytes,
				[weak = weak_from_this(), size = entry.size, ticket](RemoteContent content) {
					if (auto self = weak.lock()) {
						self->Deliver(Phase::Read, ticket, [&] { self->OnRead(std::move(content), size); });
					}
				});
		});
	}

	void Reload()
	{
		if (!Current()) return;
		if (phase != Phase::Idle) {
			queued = true;
			return;
		}
		Submit(Phase::Stat, [&](std::uint64_t ticket) {
			return files.Stat(kSettingsPath, [weak = weak_from_this(), ticket](RemoteMetadata result) {
				if (auto self = weak.lock()) {
					self->Deliver(Phase::Stat, ticket, [&] { self->OnStat(std::move(result)); });
				}
			});
		});
	}

	bool Inherit(const config::IConfigurationService& profiles)
	{
		// Resolve the application/profile base coherently. Do not copy the
		// local workspace, language overrides or unreviewed profile keys.
		const config::ConfigurationTarget profile{ target.profileId };
		const auto& keys = FolderKeys();
		auto read = profiles.ReadSnapshot(keys, profile);
		if (!read.snapshot || read.snapshot->values.size() != keys.size()) return false;
		if (inheritedRevision == read.snapshot->revision) return true;
		std::vector<config::ConfigurationEntry> entries;
		entries.reserve(keys.size());
		for (std::size_t i = 0; i < keys.size(); ++i) {
			entries.emplace_back(keys[i], read.snapshot->values[i]);
		}
		const auto result = model.ReplaceSource({
			{ Scope::Profile, profile, "remote.profile.base" }, std::move(entries),
			"remote.profile." + std::to_string(read.snapshot->revision), profileRevision });
		if (!Accepted(result.outcome)) return false;
		profileRevision = result.revision;
		inheritedRevision = read.snapshot->revision;
		return true;
	}
};

RemoteSettings::RemoteSettings(RemoteSession& session, RemoteFiles& files, const config::IConfigurationService& profiles)
	: m_session(session), m_files(files), m_profiles(profiles)
{}

RemoteSettings::~RemoteSettings() { Reset(); }

bool RemoteSettings::Bind(std::wstring profileId, std::function<void()> changed)
{
	if (!platform::profiles::IsOpaqueUserDataProfileId(profileId)) {
		Reset();
		m_profileId.clear();
		return false;
	}
	if (m_binding && m_binding->Current() && profileId == m_profileId) {
		m_binding->changed = std::move(changed);
		Reload();
		return true;
	}
	Reset();
	m_profileId = std::move(profileId);
	const auto& snapshot = m_session.Snapshot();
	if (!m_session.IsConnected() || !BuildRemoteProjectIdentity(snapshot)) return false;
	auto folder = RemoteFileUri(snapshot.options);
	if (!folder) return false;
	m_binding = std::make_shared<Binding>(m_session, m_files, m_profileId, *folder, std::move(changed));
	Reload();
	return true;
}

void RemoteSettings::Reload()
{
	if (auto current = m_binding) current->Reload();
}

void RemoteSettings::Reset() noexcept
{
	if (auto old = std::exchange(m_binding, {})) old->Detach();
}

const config::ConfigurationTarget* RemoteSettings::Target() const noexcept
{
	return m_binding && m_binding->Current() && m_binding->ready ? &m_binding->target : nullptr;
}

const std::wstring& RemoteSettings::Diagnostic() const noexcept
{
	static const std::wstring empty;
	return m_binding && m_binding->Current() ? m_binding->diagnostic : empty;
}

std::optional<bool> RemoteSettings::GitAutoStash() const
{
	const auto current = m_binding;
	if (!current || !current->Current() || current->phase != Binding::Phase::Idle ||
		!current->ready || !current->diagnostic.empty()) return {};
	const auto result = ReadSnapshot({ "git.autoStash" });
	if (!result.snapshot || result.snapshot->values.size() != 1) return {};
	const auto* flag = std::get_if<bool>(&result.snapshot->values.front().Value());
	return flag ? std::optional<bool>(*flag) : std::nullopt;
}

config::ConfigurationReadSnapshotResult RemoteSettings::ReadSnapshot(const std::vector<std::string>& keys) const
{
	if (keys.size() > FolderKeys().size() || !std::all_of(keys.begin(), keys.end(), Allowed)) {
		return { Outcome::InvalidKey, {}, "Only reviewed Linux folder settings are available." };
	}
	if (m_profileId.empty()) return { Outcome::InvalidScope, {}, "A valid profile is required." };
	if (auto current = m_binding; current && current->ready && current->Current()) {
		if (!current->Inherit(m_profiles) || !current->Current()) {
			return { Outcome::InvalidSource, {}, "Profile settings unavailable." };
		}
		return current->model.ReadSnapshot(keys, current->target);
	}
	const config::ConfigurationTarget profile{ m_profileId };
	return m_profiles.ReadSnapshot(keys, profile);
}

} // namespace remote
