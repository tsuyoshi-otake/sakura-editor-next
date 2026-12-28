/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "remote/tasks/RemoteTaskCatalog.h"

#include "remote/files/RemoteFiles.h"
#include "remote/identity/RemoteIdentity.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace remote {
namespace {

namespace tasks = workbench::tasks;
namespace workspace = workbench::workspace;
using Definition = tasks::TaskConfigurationDefinition;
using SnapshotValue = tasks::TaskConfigurationCatalogSnapshot;
constexpr auto kPath = L".vscode/tasks.json";
constexpr auto kMaximumBytes = platform::serialization::CJsoncDocument::kMaximumInputBytes;

bool SameSelection(const Definition& current, const Definition& selected)
{
	return current.IsRunnable() && selected.IsRunnable() &&
		current.Generation() == selected.Generation() && current.Revision() == selected.Revision() &&
		current.SourceUri() && selected.SourceUri() && current.SourceUri()->ToString() == selected.SourceUri()->ToString() &&
		current.FolderUri() && selected.FolderUri() && current.FolderUri()->ToString() == selected.FolderUri()->ToString() &&
		current.Label() == selected.Label() && current.ExecutionKind() == selected.ExecutionKind() &&
		current.CustomType() == selected.CustomType() && current.IsBackground() == selected.IsBackground() &&
		current.Dependencies() == selected.Dependencies() && current.DependencyOrder() == selected.DependencyOrder() &&
		current.Command() == selected.Command() && current.Arguments() == selected.Arguments() &&
		current.WorkingDirectory() == selected.WorkingDirectory() && current.Environment() == selected.Environment() &&
		current.Group() == selected.Group() && current.Presentation() == selected.Presentation() &&
		current.ProblemMatchers() == selected.ProblemMatchers();
}

std::wstring ParseSource(const RemoteSessionSnapshot& session, const RemoteContent& content,
	std::uint64_t revision, SnapshotValue& accepted)
{
	const auto folder = RemoteFileUri(session.options);
	const auto source = RemoteFileUri(session.options, kPath);
	if (!folder || !source) return L"invalid_workspace";
	if (content.bytes.empty()) return L"invalid_json";

	// Use the ordinary folder artifact path for strict UTF-8, optional BOM,
	// JSONC limits and schema diagnostics, without registering a local folder.
	workspace::CWorkspaceArtifactDocumentService artifacts;
	const auto update = artifacts.Apply({
		workspace::EWorkspaceArtifactDocumentKind::Tasks, workspace::EWorkspaceArtifactDocumentSource::Folder,
		folder, *source, session.epoch, revision,
		std::string(reinterpret_cast<const char*>(content.bytes.data()), content.bytes.size())
	});
	if (!update.Succeeded()) {
		using Status = workspace::EWorkspaceArtifactDocumentStatus;
		switch (update.status) {
		case Status::InputTooLarge: return L"too_large";
		case Status::DuplicateKey:
		case Status::InvalidUtf8:
		case Status::JsoncParseFailed: return L"invalid_json";
		default: return L"invalid_schema";
		}
	}
	tasks::CTaskConfigurationCatalog catalog;
	const auto result = catalog.Apply(artifacts.Tasks(folder), tasks::ETaskExecutionPlatform::Linux);
	if (!result.Succeeded()) {
		using Status = tasks::ETaskConfigurationCatalogStatus;
		switch (result.status) {
		case Status::MaximumTasksExceeded:
		case Status::EntryTooLarge: return L"too_large";
		case Status::Unsupported: return L"unsupported";
		default: return L"invalid_schema";
		}
	}
	accepted = catalog.Snapshot();
	return {};
}

} // namespace

struct RemoteTaskCatalog::State final : std::enable_shared_from_this<State> {
	using Callback = std::function<void(std::wstring)>;
	struct Request {
		Request(Callback done, std::uint64_t generation, bool check)
			: callback(std::move(done)), epoch(generation), validating(check) {}
	private:
		friend struct State;
		friend class RemoteTaskCatalog;
		Callback callback;
		const std::uint64_t epoch;
		const bool validating;
		RemoteFiles::Id operation{};
	};
	using Pending = std::shared_ptr<Request>;

	State(RemoteSession& owner, RemoteFiles& service) : session(owner), files(service) {}

	bool Current() const
	{
		return session.IsConnected() && accepted.Generation() == session.Snapshot().epoch &&
			version.Matches(session.Snapshot(), kPath);
	}

	void Invalidate() noexcept
	{
		accepted = {};
		version = {};
		size = 0;
	}

	// Stat and Read can both reject inline. The callback may already have
	// begun another Load by the time the file service returns its operation.
	void Track(const Pending& request, RemoteFiles::Id id) noexcept
	{
		if (active == request) request->operation = id;
	}

	void Finish(const Pending& request, std::wstring error)
	{
		if (active != request) return;
		active.reset();
		if (!error.empty()) Invalidate();
		auto callback = std::move(request->callback);
		callback(std::move(error));
	}

	void Read(const Pending& request, RemoteContent content)
	{
		if (active != request) return;
		if (!content.Succeeded()) return Finish(request, std::move(content.errorCode));
		if (content.epoch != request->epoch || !session.IsConnected() || content.bytes.size() != size ||
			!content.version.Matches(session.Snapshot(), kPath) || content.version != version)
			return Finish(request, L"conflict");
		if (revision == (std::numeric_limits<std::uint64_t>::max)()) return Finish(request, L"too_large");
		auto error = ParseSource(session.Snapshot(), content, revision + 1, accepted);
		if (error.empty()) ++revision;
		Finish(request, std::move(error));
	}

	void Stat(const Pending& request, RemoteMetadata metadata)
	{
		if (active != request) return;
		if (!metadata.Succeeded()) return Finish(request, std::move(metadata.errorCode));
		const auto& entry = metadata.entry;
		if (metadata.epoch != request->epoch || !session.IsConnected() ||
			!entry.version.Matches(session.Snapshot(), kPath)) return Finish(request, L"conflict");
		if (entry.type != L"file" || entry.links != 1) return Finish(request, L"unsupported");
		if (entry.size > kMaximumBytes) return Finish(request, L"too_large");
		if (request->validating) {
			if (!Current() || entry.version != version || entry.size != size) return Finish(request, L"conflict");
			return Finish(request, {});
		}
		version = entry.version;
		size = entry.size;
		const auto id = files.Read(kPath, version, kMaximumBytes,
			[weak = weak_from_this(), request](RemoteContent content) {
				if (auto self = weak.lock()) {
					if (!platform::foundation::CallbackBoundary::Try([&] { self->Read(request, std::move(content)); })) { self->Finish(request, L"io_error"); }
				}
			});
		Track(request, id);
	}

	void Begin(bool validating, Callback callback)
	{
		if (resetting) return callback(L"cancelled");
		if (active) return callback(L"busy");
		if (!validating) Invalidate();
		if (!session.IsConnected()) return callback(L"disconnected");
		if (!BuildRemoteProjectIdentity(session.Snapshot())) return callback(L"invalid_workspace");
		const auto request = std::make_shared<Request>(std::move(callback), session.Snapshot().epoch, validating);
		active = request;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			const auto id = files.Stat(kPath, [weak = weak_from_this(), request](RemoteMetadata metadata) {
				if (auto self = weak.lock()) {
					if (!platform::foundation::CallbackBoundary::Try([&] { self->Stat(request, std::move(metadata)); })) { self->Finish(request, L"io_error"); }
				}
			});
			Track(request, id);
		})) { Finish(request, L"io_error"); }
	}

	void Reset() noexcept
	{
		if (resetting) return;
		resetting = true;
		Invalidate();
		auto request = std::exchange(active, {});
		if (request) {
			(void)platform::foundation::CallbackBoundary::Try([&] { (void)files.Cancel(request->operation); });
			(void)platform::foundation::CallbackBoundary::Try([&] { request->callback(L"cancelled"); });
		}
		resetting = false;
	}

	RemoteSession& session;
	RemoteFiles& files;
private:
	friend class RemoteTaskCatalog;
	SnapshotValue accepted;
	RemoteVersion version;
	std::uint64_t revision = 0;
	std::uint64_t size = 0;
	Pending active;
	bool resetting = false;
};

RemoteTaskCatalog::RemoteTaskCatalog(RemoteSession& session, RemoteFiles& files)
	: m_state(std::make_shared<State>(session, files)) {}

RemoteTaskCatalog::~RemoteTaskCatalog() { Reset(); }

void RemoteTaskCatalog::Load(std::function<void(std::wstring)> callback)
{
	const auto state = m_state;
	if (callback) state->Begin(false, std::move(callback));
}

void RemoteTaskCatalog::Validate(const Definition& selected, std::function<void(bool)> callback)
{
	if (!callback) return;
	const auto state = m_state;
	if (state->active || !state->Current() || !std::ranges::any_of(state->accepted.Definitions(),
		[&](const Definition& current) { return SameSelection(current, selected); })) return callback(false);
	state->Begin(true, [callback = std::move(callback)](const std::wstring& error) { callback(error.empty()); });
}

SnapshotValue RemoteTaskCatalog::Snapshot() const
{
	return m_state->Current() ? m_state->accepted : SnapshotValue{};
}

bool RemoteTaskCatalog::Busy() const noexcept { return m_state->active != nullptr; }

void RemoteTaskCatalog::Reset() noexcept
{
	const auto state = m_state;
	state->Reset();
}

} // namespace remote
