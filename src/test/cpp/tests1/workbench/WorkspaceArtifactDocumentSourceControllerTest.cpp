/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "pch.h"

#include "workbench/workspace/WorkspaceArtifactDocumentSourceController.h"
#include "workbench/RetiringWorker.h"

#include <sakura/serialization/JsoncDocument.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace {

using platform::filesystem::DirectoryEntry;
using platform::filesystem::EFileResultStatus;
using platform::filesystem::FileBytes;
using platform::filesystem::FileReadOptions;
using platform::filesystem::FileResult;
using platform::filesystem::FileStat;
using platform::filesystem::IFileService;
using platform::filesystem::IFileWatch;
using platform::uri::Uri;
using workbench::workspace::CWorkspaceArtifactDocumentService;
using workbench::workspace::CWorkspaceArtifactDocumentSourceController;
using workbench::workspace::EWorkspaceArtifactDocumentKind;
using workbench::workspace::EWorkspaceArtifactDocumentSourceStatus;
using workbench::workspace::EWorkspaceArtifactDocumentStatus;
using workbench::workspace::WorkspaceArtifactDocumentSourceRequest;
using workbench::workspace::WorkspaceArtifactDocumentSourceResult;

Uri Resource(const wchar_t* path)
{
	auto parsed = Uri::Parse(path);
	if (!parsed.Value()) throw std::invalid_argument("invalid workspace artifact test resource");
	return *parsed.Value();
}

FileResult<FileBytes> Bytes(const char* text)
{
	return FileResult<FileBytes>::Success(FileBytes(text, text + std::char_traits<char>::length(text)));
}

class FakeFileService final : public IFileService {
public:
	class FakeWatch final : public IFileWatch {
	public:
		explicit FakeWatch(Uri rootValue, std::shared_ptr<std::atomic<int>> cancelCountValue)
			: root(std::move(rootValue)), cancelCount(std::move(cancelCountValue)) {}
		FileResult<void> Cancel() override
		{
			std::lock_guard lock(mutex);
			if (!cancelled) {
				cancelled = true;
				++*cancelCount;
				events.push_back({ platform::filesystem::EFileWatchEventType::Disposed, root });
			}
			ready.notify_all();
			return FileResult<void>::Success();
		}
		FileResult<platform::filesystem::FileWatchEvent> Next() override
		{
			std::unique_lock lock(mutex);
			ready.wait(lock, [this] { return !events.empty(); });
			auto event = std::move(events.front());
			events.pop_front();
			return FileResult<platform::filesystem::FileWatchEvent>::Success(std::move(event));
		}
		void Push(platform::filesystem::FileWatchEvent event)
		{
			std::lock_guard lock(mutex);
			events.push_back(std::move(event));
			ready.notify_one();
		}
		const Uri& Root() const noexcept { return root; }

	private:
		Uri root;
		std::shared_ptr<std::atomic<int>> cancelCount;
		std::mutex mutex;
		std::condition_variable ready;
		std::deque<platform::filesystem::FileWatchEvent> events;
		bool cancelled = false;
	};

	// The provider hands ownership to the controller. Test event injection
	// acquires a live watch from a weak history, including after a replacement.
	class Lease final : public IFileWatch {
	public:
		explicit Lease(std::shared_ptr<FakeWatch> watch) : m_watch(std::move(watch)) {}
		FileResult<void> Cancel() override { return m_watch->Cancel(); }
		FileResult<platform::filesystem::FileWatchEvent> Next() override { return m_watch->Next(); }
	private:
		const std::shared_ptr<FakeWatch> m_watch;
	};

	FileResult<FileStat> Stat(const Uri&) override { return FileResult<FileStat>::Failure(EFileResultStatus::Unsupported); }
	FileResult<std::vector<DirectoryEntry>> Enumerate(const Uri&) override { return FileResult<std::vector<DirectoryEntry>>::Failure(EFileResultStatus::Unsupported); }
	FileResult<FileBytes> Read(const Uri& resource, const FileReadOptions& options) override
	{
		std::unique_lock readLock(readMutex);
		lastMaximumBytes = options.maximumBytes;
		if (blockNextRead) {
			blockNextRead = false;
			readBlocked = true;
			readReady.notify_all();
			readReady.wait(readLock, [this] { return releaseBlockedRead; });
		}
		if (throwNextRead) {
			throwNextRead = false;
			throw std::runtime_error("scripted file provider failure");
		}
		const auto found = files.find(resource.Path());
		return found == files.end() ? FileResult<FileBytes>::Failure(EFileResultStatus::NotFound) : found->second;
	}
	FileResult<std::unique_ptr<IFileWatch>> Watch(const Uri& root, const platform::filesystem::FileWatchOptions&) override
	{
		if (throwNextWatch.exchange(false)) throw std::runtime_error("scripted watch provider failure");
		std::lock_guard lock(watchMutex);
		if (!watchEnabled) return FileResult<std::unique_ptr<IFileWatch>>::Failure(EFileResultStatus::Unsupported);
		auto watch = std::make_shared<FakeWatch>(root, watchCancelCount);
		auto lease = std::make_unique<Lease>(watch);
		watches.emplace_back(watch);
		return FileResult<std::unique_ptr<IFileWatch>>::Success(std::move(lease));
	}
	void BlockNextRead()
	{
		std::lock_guard lock(readMutex);
		blockNextRead = true;
		readBlocked = false;
		releaseBlockedRead = false;
	}
	bool WaitForBlockedRead()
	{
		std::unique_lock lock(readMutex);
		return readReady.wait_for(lock, std::chrono::seconds(2), [this] { return readBlocked; });
	}
	void ReleaseBlockedRead()
	{
		std::lock_guard lock(readMutex);
		releaseBlockedRead = true;
		readReady.notify_all();
	}
	void ThrowNextWatch() noexcept { throwNextWatch = true; }
	void ThrowNextRead()
	{
		std::lock_guard lock(readMutex);
		throwNextRead = true;
	}

	void Supply(std::wstring path, FileResult<FileBytes> contents)
	{
		std::lock_guard lock(readMutex);
		files.insert_or_assign(std::move(path), std::move(contents));
	}
	void Remove(const std::wstring& path)
	{
		std::lock_guard lock(readMutex);
		files.erase(path);
	}
	std::size_t LastMaximumBytes()
	{
		std::lock_guard lock(readMutex);
		return lastMaximumBytes;
	}
	void EnableWatches(bool enabled)
	{
		std::lock_guard lock(watchMutex);
		watchEnabled = enabled;
	}
	std::size_t WatchCount()
	{
		std::lock_guard lock(watchMutex);
		return watches.size();
	}
	std::shared_ptr<FakeWatch> WatchAt(std::size_t index)
	{
		std::lock_guard lock(watchMutex);
		return index < watches.size() ? watches[index].lock() : nullptr;
	}
	std::shared_ptr<FakeWatch> FindWatch(const std::wstring& path)
	{
		std::lock_guard lock(watchMutex);
		for (const auto& entry : watches) {
			auto watch = entry.lock();
			if (watch && watch->Root().Path() == path) return watch;
		}
		return {};
	}
	int Cancellations() const noexcept { return watchCancelCount->load(); }

private:
	std::map<std::wstring, FileResult<FileBytes>, std::less<>> files;
	std::size_t lastMaximumBytes = 0;
	bool watchEnabled = false;
	const std::shared_ptr<std::atomic<int>> watchCancelCount = std::make_shared<std::atomic<int>>(0);
	std::mutex watchMutex;
	std::vector<std::weak_ptr<FakeWatch>> watches;

	std::mutex readMutex;
	std::condition_variable readReady;
	bool blockNextRead = false;
	bool readBlocked = false;
	bool releaseBlockedRead = false;
	bool throwNextRead = false;
	std::atomic<bool> throwNextWatch = false;
};

TEST(WorkspaceArtifactDocumentSourceController, ReadsWorkspaceMembersAndFolderArtifactsWithFolderPrecedence)
{
	auto filesOwner = std::make_shared<FakeFileService>();
	auto& files = *filesOwner;
	auto folder = Resource(L"file:///C:/Workspace");
	auto workspace = Resource(L"file:///C:/Workspace/project.code-workspace");
	files.Supply(workspace.Path(), Bytes(R"json({
  "tasks": { "version": "2.0.0", "tasks": [ { "label": "workspace" } ] },
  "launch": { "version": "0.2.0", "configurations": [ { "name": "workspace" } ] }
})json"));
	files.Supply(L"/C:/Workspace/.vscode/tasks.json", Bytes(R"json({ "version": "2.0.0", "tasks": [ { "label": "folder" } ] })json"));

	auto serviceOwner = std::make_shared<CWorkspaceArtifactDocumentService>();
	auto& service = *serviceOwner;
	CWorkspaceArtifactDocumentSourceController controller(filesOwner, serviceOwner);
	auto started = controller.Start({ .generation = 1, .workspaceFolders = { folder }, .workspaceConfiguration = workspace });
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started, started.status);
	EXPECT_EQ(platform::serialization::CJsoncDocument::kMaximumInputBytes, files.LastMaximumBytes());
	ASSERT_TRUE(service.Tasks(folder).document != nullptr);
	EXPECT_EQ(EWorkspaceArtifactDocumentKind::Tasks, service.Tasks(folder).document->kind);
	EXPECT_EQ(L"/C:/Workspace/.vscode/tasks.json", service.Tasks(folder).document->resource.Path());
	ASSERT_TRUE(service.Launch(folder).document != nullptr);
	EXPECT_EQ(workspace.Path(), service.Launch(folder).document->resource.Path());
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, controller.Stop().status);
}

TEST(WorkspaceArtifactDocumentSourceController, CorruptOrInvalidBytesPreserveLastGoodDocument)
{
	auto filesOwner = std::make_shared<FakeFileService>();
	auto& files = *filesOwner;
	auto folder = Resource(L"file:///C:/Workspace");
	const std::wstring tasks = L"/C:/Workspace/.vscode/tasks.json";
	files.Supply(tasks, Bytes(R"json({ "version": "2.0.0", "tasks": [ { "label": "good" } ] })json"));
	auto serviceOwner = std::make_shared<CWorkspaceArtifactDocumentService>();
	auto& service = *serviceOwner;
	CWorkspaceArtifactDocumentSourceController controller(filesOwner, serviceOwner);
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started, controller.Start({ .generation = 1, .workspaceFolders = { folder } }).status);
	ASSERT_TRUE(service.Tasks(folder).document != nullptr);
	files.Supply(tasks, Bytes(R"json({ "tasks": [], "tasks": [] })json"));
	auto corrupt = controller.Reload();
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Reloaded, corrupt.status);
	ASSERT_EQ(2u, corrupt.Documents().size());
	EXPECT_EQ(EWorkspaceArtifactDocumentStatus::DuplicateKey, corrupt.Documents().front().status);
	ASSERT_TRUE(service.Tasks(folder).document != nullptr);
	EXPECT_EQ(std::string::npos, service.Tasks(folder).document->rawJsonc.find("\"tasks\": [], \"tasks\": []"));
	files.Supply(tasks, FileResult<FileBytes>::Success({ 0xc3U, 0x28U }));
	auto invalidUtf8 = controller.Reload();
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Reloaded, invalidUtf8.status);
	ASSERT_EQ(2u, invalidUtf8.Documents().size());
	EXPECT_EQ(EWorkspaceArtifactDocumentStatus::InvalidUtf8, invalidUtf8.Documents().front().status);
	ASSERT_TRUE(service.Tasks(folder).document != nullptr);
	files.Supply(tasks, FileResult<FileBytes>::Failure(EFileResultStatus::PermissionDenied));
	auto unreadable = controller.Reload();
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::ReadFailed, unreadable.status);
	ASSERT_TRUE(unreadable.fileStatus.has_value());
	EXPECT_EQ(EFileResultStatus::PermissionDenied, *unreadable.fileStatus);
	ASSERT_TRUE(service.Tasks(folder).document != nullptr);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, controller.Stop().status);
}

TEST(WorkspaceArtifactDocumentSourceController, ProviderExceptionIsReportedAndDoesNotStrandTheStopFence)
{
	auto filesOwner = std::make_shared<FakeFileService>();
	auto& files = *filesOwner;
	auto documentsOwner = std::make_shared<CWorkspaceArtifactDocumentService>();
	const auto& documents = *documentsOwner;
	CWorkspaceArtifactDocumentSourceController controller(filesOwner, documentsOwner);
	const auto folder = Resource(L"file:///C:/workspace");

	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started,
		controller.Start({ .generation = 1, .workspaceFolders = { folder } }).status);
	files.ThrowNextRead();
	const auto reloaded = controller.Reload();
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::ReadFailed, reloaded.status);
	ASSERT_TRUE(reloaded.fileStatus.has_value());
	EXPECT_EQ(EFileResultStatus::Failed, *reloaded.fileStatus);
	EXPECT_EQ(0U, documents.Snapshot().acceptedDocuments);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, controller.Stop().status);
}

TEST(WorkspaceArtifactDocumentSourceController, MissingFolderArtifactClearsOnlyFolderContributionAndRestoresWorkspaceFallback)
{
	auto filesOwner = std::make_shared<FakeFileService>();
	auto& files = *filesOwner;
	auto folder = Resource(L"file:///C:/Workspace");
	auto workspace = Resource(L"file:///C:/Workspace/project.code-workspace");
	files.Supply(workspace.Path(), Bytes(R"json({ "tasks": { "version": "2.0.0", "tasks": [ { "label": "workspace" } ] } })json"));
	const std::wstring tasks = L"/C:/Workspace/.vscode/tasks.json";
	files.Supply(tasks, Bytes(R"json({ "version": "2.0.0", "tasks": [ { "label": "folder" } ] })json"));
	auto serviceOwner = std::make_shared<CWorkspaceArtifactDocumentService>();
	auto& service = *serviceOwner;
	CWorkspaceArtifactDocumentSourceController controller(filesOwner, serviceOwner);
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started, controller.Start({ .generation = 1, .workspaceFolders = { folder }, .workspaceConfiguration = workspace }).status);
	ASSERT_TRUE(service.Tasks(folder).document != nullptr);
	EXPECT_EQ(tasks, service.Tasks(folder).document->resource.Path());
	files.Remove(tasks);
	auto missing = controller.Reload();
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Reloaded, missing.status);
	ASSERT_TRUE(service.Tasks(folder).document != nullptr);
	EXPECT_EQ(workspace.Path(), service.Tasks(folder).document->resource.Path());
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, controller.Stop().status);
}

TEST(WorkspaceArtifactDocumentSourceController, RejectsUnboundedOrNonAdvancingTopologyUpdates)
{
	auto filesOwner = std::make_shared<FakeFileService>();
	auto& files = *filesOwner;
	auto serviceOwner = std::make_shared<CWorkspaceArtifactDocumentService>();
	auto& service = *serviceOwner;
	CWorkspaceArtifactDocumentSourceController controller(filesOwner, serviceOwner);
	auto folder = Resource(L"file:///C:/Workspace");
	const WorkspaceArtifactDocumentSourceRequest oversized {
		.generation = 1, .workspaceFolders = std::vector<Uri>(65, folder),
	};
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::CapacityExceeded, controller.Start(oversized).status);
	EXPECT_EQ(0U, files.WatchCount());
	EXPECT_EQ(0U, files.LastMaximumBytes());
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started, controller.Start({ .generation = 3, .workspaceFolders = { folder } }).status);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::InvalidRequest, controller.Update({ .generation = 3, .workspaceFolders = { folder } }).status);

	// A service already at a newer generation cannot accept this topology.
	// The controller must still allow the matching generation to be installed.
	ASSERT_TRUE(service.BeginGeneration(5).Succeeded());
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::InvalidRequest,
		controller.Update({ .generation = 4, .workspaceFolders = { folder } }).status);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Updated,
		controller.Update({ .generation = 5, .workspaceFolders = { folder } }).status);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, controller.Stop().status);
}

TEST(WorkspaceArtifactDocumentSourceController, AdmitsAWorkspaceBurstWithinTheFixedRetirementCapacity)
{
	auto filesOwner = std::make_shared<FakeFileService>();
	auto& files = *filesOwner;
	files.EnableWatches(true);
	auto serviceOwner = std::make_shared<CWorkspaceArtifactDocumentService>();
	const auto& service = *serviceOwner;
	CWorkspaceArtifactDocumentSourceController controller(filesOwner, serviceOwner);
	std::vector<Uri> folders;
	folders.reserve(64);
	for (std::size_t index = 0; index < 64; ++index) {
		const auto parsed = Uri::Parse(L"file:///C:/Workspace-" + std::to_wstring(index));
		ASSERT_TRUE(parsed.Value().has_value());
		folders.push_back(*parsed.Value());
	}

	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started,
		controller.Start({ .generation = 1, .workspaceFolders = std::move(folders) }).status);
	EXPECT_EQ(0U, service.Snapshot().acceptedDocuments);
	const auto admittedWatches = files.WatchCount();
	// One slot is reserved for the dispatcher; every watch worker must have
	// been admitted before its thread was created, so this cannot exceed the
	// process-wide fixed retirement bound even for 64-folder input.
	EXPECT_LE(admittedWatches, workbench::WorkerRetirementService::kMaximumWorkers - 1);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, controller.Stop().status);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	// Controller finalization precedes asynchronous reaper slot release. Drain
	// the shared capacity so the next test cannot inherit a full retirement pool.
	auto& retirement = workbench::WorkerRetirementService::Instance();
	while ((!controller.IsRetirementFinalized() || retirement.ReservedOrPendingCount() != 0)
		&& std::chrono::steady_clock::now() < deadline) {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	EXPECT_TRUE(controller.IsRetirementFinalized());
	ASSERT_EQ(0u, retirement.ReservedOrPendingCount());

	// A failure while copying the thread entry must release its existing
	// reservation without sending an unstarted worker to the reaper.
	struct FailingEntry final {
		FailingEntry() = default;
		FailingEntry(const FailingEntry&) { throw std::runtime_error("cannot copy worker entry"); }
		void operator()(const std::shared_ptr<FakeFileService>&) const {}
	};
	workbench::RetiringWorker worker;
	ASSERT_TRUE(worker.TryReserve());
	EXPECT_EQ(1u, retirement.ReservedOrPendingCount());
	const FailingEntry entry;
	EXPECT_FALSE(worker.TryStart(entry, filesOwner));
	EXPECT_FALSE(worker.Started());
	EXPECT_EQ(0u, retirement.ReservedOrPendingCount());

	// An exhausted pool rejects mandatory dispatch before creating any
	// optional watch. Stop remains safe after this unsuccessful Start.
	std::array<workbench::RetiringWorker, workbench::WorkerRetirementService::kMaximumWorkers> occupied;
	for (auto& owner : occupied) ASSERT_TRUE(owner.TryReserve());
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::RetirementUnavailable,
		controller.Start({ .generation = 2 }).status);
	const auto inactive = controller.Stop();
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::NotStarted, inactive.status);
	EXPECT_FALSE(inactive.RetirementPending());
	for (auto& owner : occupied) owner.Retire();
	EXPECT_EQ(0u, retirement.ReservedOrPendingCount());

	// A mandatory dependency failure occurs after the dispatcher reservation.
	// Startup must unwind it even though no worker has been launched.
	CWorkspaceArtifactDocumentSourceController missingProvider(nullptr, serviceOwner);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::StartFailed, missingProvider.Start({ .generation = 3 }).status);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::NotStarted, missingProvider.Stop().status);
	EXPECT_EQ(0u, retirement.ReservedOrPendingCount());
}

TEST(WorkspaceArtifactDocumentSourceController, RebuildsDeduplicatedWatchTopologyAndStopsWithoutFurtherCallback)
{
	auto filesOwner = std::make_shared<FakeFileService>();
	auto& files = *filesOwner;
	files.EnableWatches(true);
	auto folder = Resource(L"file:///C:/Workspace");
	auto serviceOwner = std::make_shared<CWorkspaceArtifactDocumentService>();
	const auto& service = *serviceOwner;
	CWorkspaceArtifactDocumentSourceController controller(filesOwner, serviceOwner);
	std::mutex callbackMutex;
	std::condition_variable callbackReady;
	int callbacks = 0;
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started, controller.Start({ .generation = 1, .workspaceFolders = { folder } },
		[&](const auto&) {
			std::lock_guard lock(callbackMutex);
			++callbacks;
			callbackReady.notify_all();
		}).status);
	{
		const auto watch = files.WatchAt(0);
		ASSERT_TRUE(watch);
		watch->Push({ platform::filesystem::EFileWatchEventType::Created,
			Resource(L"file:///C:/Workspace/.vscode") });
	}
	{
		std::unique_lock lock(callbackMutex);
		ASSERT_TRUE(callbackReady.wait_for(lock, std::chrono::seconds(2), [&] { return callbacks == 1; }));
	}
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, controller.Stop().status);
	{
		std::lock_guard lock(callbackMutex);
		EXPECT_EQ(0U, service.Snapshot().acceptedDocuments);
		EXPECT_EQ(1, callbacks);
	}
}

TEST(WorkspaceArtifactDocumentSourceController, WatchAndObserverExceptionsDoNotAbandonLaterUpdates)
{
	class Observer final {
	public:
		explicit Observer(std::function<void(bool)> onCall) : m_onCall(std::move(onCall)) {}
		Observer(Observer&&) = default;
		Observer(const Observer& other) : m_onCall(other.m_onCall) { m_onCall(true); }
		void operator()(const WorkspaceArtifactDocumentSourceResult&) const { m_onCall(false); }
	private:
		std::function<void(bool)> m_onCall;
	};

	auto files = std::make_shared<FakeFileService>();
	files->EnableWatches(true);
	files->ThrowNextWatch();
	const auto folder = Resource(L"file:///C:/Workspace");
	std::mutex observerMutex;
	std::condition_variable observed;
	bool failCopy = false;
	int failedCopies = 0;
	int deliveries = 0;
	Observer observer([&](bool copying) {
		std::lock_guard lock(observerMutex);
		if (copying) {
			if (!std::exchange(failCopy, false)) return;
			++failedCopies;
			observed.notify_all();
			throw std::runtime_error("observer copy failed");
		}
		++deliveries;
		observed.notify_all();
		if (deliveries == 1) throw std::runtime_error("observer failed");
	});
	CWorkspaceArtifactDocumentSourceController controller(files, std::make_shared<CWorkspaceArtifactDocumentService>());
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started,
		controller.Start({ .generation = 1, .workspaceFolders = { folder } }, std::move(observer)).status);
	ASSERT_EQ(1u, files->WatchCount());
	{
		std::lock_guard lock(observerMutex);
		failCopy = true;
	}
	files->ThrowNextWatch();
	for (int attempt = 1; attempt <= 3; ++attempt) {
		ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Updated,
			controller.Update({ .generation = static_cast<std::uint64_t>(attempt + 1), .workspaceFolders = { folder } }).status);
		std::unique_lock lock(observerMutex);
		ASSERT_TRUE(observed.wait_for(lock, std::chrono::seconds(2), [&] { return failedCopies + deliveries >= attempt; }));
		EXPECT_EQ(1, failedCopies);
		EXPECT_EQ(attempt - 1, deliveries);
	}
	EXPECT_EQ(2u, files->WatchCount());
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, controller.Stop().status);
}

TEST(WorkspaceArtifactDocumentSourceController, RepairsLostWatchesWithoutGrowingTheWorkerPool)
{
	using platform::filesystem::EFileWatchEventType;
	auto files = std::make_shared<FakeFileService>();
	files->EnableWatches(true);
	const auto folder = Resource(L"file:///C:/Workspace");
	const auto directory = Resource(L"file:///C:/Workspace/.vscode");
	const auto tasks = Resource(L"file:///C:/Workspace/.vscode/tasks.json");
	std::mutex callbackMutex;
	std::condition_variable callbackReady;
	int callbacks = 0;
	auto awaitReload = [&](int expected) {
		std::unique_lock lock(callbackMutex);
		return callbackReady.wait_for(lock, std::chrono::seconds(2), [&] { return callbacks >= expected; });
	};
	CWorkspaceArtifactDocumentSourceController controller(files, std::make_shared<CWorkspaceArtifactDocumentService>());
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started,
		controller.Start({ .generation = 1, .workspaceFolders = { folder } }, [&](const auto&) {
			std::lock_guard lock(callbackMutex);
			++callbacks;
			callbackReady.notify_all();
		}).status);
	auto& retirement = workbench::WorkerRetirementService::Instance();
	const auto originalCapacity = retirement.ReservedOrPendingCount();
	int expectedCallbacks = 0;
	std::size_t expectedWatches = 2;
	for (const auto lost : { EFileWatchEventType::Overflow, EFileWatchEventType::Disposed,
		EFileWatchEventType::RescanRequired }) {
		{
			ASSERT_EQ(expectedWatches, files->WatchCount());
			const auto watch = files->WatchAt(expectedWatches - 1);
			ASSERT_TRUE(watch);
			ASSERT_EQ(directory.Path(), watch->Root().Path());
			watch->Push({ lost, directory });
		}
		ASSERT_TRUE(awaitReload(++expectedCallbacks));
		{
			++expectedWatches;
			ASSERT_EQ(expectedWatches, files->WatchCount());
			const auto watch = files->WatchAt(expectedWatches - 1);
			ASSERT_TRUE(watch);
			ASSERT_EQ(directory.Path(), watch->Root().Path());
			watch->Push({ EFileWatchEventType::Changed, tasks });
		}
		ASSERT_TRUE(awaitReload(++expectedCallbacks));
		EXPECT_LE(retirement.ReservedOrPendingCount(), originalCapacity);
	}

	// A provider can decline the replacement. Stop must also release a
	// worker waiting for a new handle, without needing another file event.
	files->EnableWatches(false);
	{
		ASSERT_EQ(expectedWatches, files->WatchCount());
		const auto watch = files->WatchAt(expectedWatches - 1);
		ASSERT_TRUE(watch);
		watch->Push({ EFileWatchEventType::Disposed, directory });
	}
	ASSERT_TRUE(awaitReload(++expectedCallbacks));
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, controller.Stop().status);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	while (!controller.IsRetirementFinalized() && std::chrono::steady_clock::now() < deadline) {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	EXPECT_TRUE(controller.IsRetirementFinalized());
}

TEST(WorkspaceArtifactDocumentSourceController, StopWaitsForAnInProgressStartBeforeItReturns)
{
	auto filesOwner = std::make_shared<FakeFileService>();
	auto& files = *filesOwner;
	files.EnableWatches(true);
	files.BlockNextRead();
	auto serviceOwner = std::make_shared<CWorkspaceArtifactDocumentService>();
	const auto& service = *serviceOwner;
	auto controller = std::make_unique<CWorkspaceArtifactDocumentSourceController>(filesOwner, serviceOwner);
	std::mutex completionMutex;
	std::condition_variable completionReady;
	bool startFinished = false;
	bool stopEntered = false;
	bool stopFinished = false;
	EWorkspaceArtifactDocumentSourceStatus startStatus{};
	EWorkspaceArtifactDocumentSourceStatus stopStatus{};
	auto folder = Resource(L"file:///C:/Workspace");

	std::thread starter([&] {
		startStatus = controller->Start({ .generation = 1, .workspaceFolders = { folder } }).status;
		std::lock_guard lock(completionMutex);
		startFinished = true;
		completionReady.notify_all();
	});
	const bool readBlocked = files.WaitForBlockedRead();
	if (!readBlocked) {
		files.ReleaseBlockedRead();
		starter.join();
		FAIL() << "initial workspace artifact read did not enter the deterministic test gate";
		return;
	}
	std::thread stopper([&] {
		{
			std::lock_guard lock(completionMutex);
			stopEntered = true;
			completionReady.notify_all();
		}
		stopStatus = controller->Stop().status;
		std::lock_guard lock(completionMutex);
		stopFinished = true;
		completionReady.notify_all();
	});
	bool stopWasObserved = false;
	{
		std::unique_lock lock(completionMutex);
		stopWasObserved = completionReady.wait_for(lock, std::chrono::seconds(2), [&] { return stopEntered; });
		// The old implementation completed Stop here, then Start resumed and
		// published a dispatcher after the terminal lifecycle had returned.
		if (stopWasObserved) {
			EXPECT_FALSE(completionReady.wait_for(lock, std::chrono::milliseconds(100), [&] { return stopFinished; }));
		}
	}
	files.ReleaseBlockedRead();
	bool bothFinished = false;
	{
		std::unique_lock lock(completionMutex);
		bothFinished = completionReady.wait_for(lock, std::chrono::seconds(2), [&] { return startFinished && stopFinished; });
	}
	starter.join();
	stopper.join();
	EXPECT_TRUE(stopWasObserved);
	EXPECT_TRUE(bothFinished);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started, startStatus);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, stopStatus);
	EXPECT_EQ(0U, service.Snapshot().acceptedDocuments);
	EXPECT_EQ(2, files.Cancellations());
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::NotStarted, controller->Reload().status);
	controller.reset();
}

TEST(WorkspaceArtifactDocumentSourceController, StopPreventsAReadThatCompletesLaterFromApplying)
{
	auto filesOwner = std::make_shared<FakeFileService>();
	auto& files = *filesOwner;
	auto folder = Resource(L"file:///C:/Workspace");
	const std::wstring tasks = L"/C:/Workspace/.vscode/tasks.json";
	files.Supply(tasks, Bytes(R"json({ "version": "2.0.0", "tasks": [ { "label": "before" } ] })json"));
	auto serviceOwner = std::make_shared<CWorkspaceArtifactDocumentService>();
	auto& service = *serviceOwner;
	CWorkspaceArtifactDocumentSourceController controller(filesOwner, serviceOwner);
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started,
		controller.Start({ .generation = 1, .workspaceFolders = { folder } }).status);
	ASSERT_TRUE(service.Tasks(folder).document != nullptr);
	files.Supply(tasks, Bytes(R"json({ "version": "2.0.0", "tasks": [ { "label": "after" } ] })json"));
	files.BlockNextRead();
	std::thread reloader([&] { (void)controller.Reload(); });
	const bool readBlocked = files.WaitForBlockedRead();
	if (!readBlocked) {
		files.ReleaseBlockedRead();
		(void)controller.Stop();
		reloader.join();
		FAIL() << "reload did not enter the deterministic test gate";
		return;
	}
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, controller.Stop().status);
	files.ReleaseBlockedRead();
	reloader.join();
	ASSERT_TRUE(service.Tasks(folder).document != nullptr);
	EXPECT_NE(std::string::npos, service.Tasks(folder).document->rawJsonc.find("before"));
	EXPECT_EQ(std::string::npos, service.Tasks(folder).document->rawJsonc.find("after"));
}

TEST(WorkspaceArtifactDocumentSourceController, StopTransfersAStalledDispatcherWithoutWaitingForItsRead)
{
	auto filesOwner = std::make_shared<FakeFileService>();
	auto& files = *filesOwner;
	const std::weak_ptr<FakeFileService> filesLifetime = filesOwner;
	files.EnableWatches(true);
	const auto folder = Resource(L"file:///C:/Workspace");
	const auto tasks = Resource(L"file:///C:/Workspace/.vscode/tasks.json");
	files.Supply(tasks.Path(), Bytes(R"json({ "version": "2.0.0", "tasks": [] })json"));
	auto serviceOwner = std::make_shared<CWorkspaceArtifactDocumentService>();
	const std::weak_ptr<CWorkspaceArtifactDocumentService> serviceLifetime = serviceOwner;
	auto controller = std::make_unique<CWorkspaceArtifactDocumentSourceController>(filesOwner, serviceOwner);
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started,
		controller->Start({ .generation = 1, .workspaceFolders = { folder } }).status);

	const auto artifactWatch = files.FindWatch(L"/C:/Workspace/.vscode");
	ASSERT_NE(nullptr, artifactWatch);

	files.BlockNextRead();
	artifactWatch->Push({ platform::filesystem::EFileWatchEventType::Changed, tasks });
	if (!files.WaitForBlockedRead()) {
		files.ReleaseBlockedRead();
		(void)controller->Stop();
		FAIL() << "dispatcher did not enter the deterministic test gate";
	}

	std::mutex stopMutex;
	std::condition_variable stopReady;
	bool stopFinished = false;
	std::optional<WorkspaceArtifactDocumentSourceResult> stopResult;
	std::thread stopper([&] {
		auto result = controller->Stop();
		{
			std::lock_guard lock(stopMutex);
			stopResult.emplace(std::move(result));
			stopFinished = true;
		}
		stopReady.notify_all();
	});
	bool completedBeforeRelease = false;
	{
		std::unique_lock lock(stopMutex);
		completedBeforeRelease = stopReady.wait_for(lock, std::chrono::milliseconds(250), [&] { return stopFinished; });
	}
	EXPECT_TRUE(completedBeforeRelease);
	if (!completedBeforeRelease) files.ReleaseBlockedRead();
	stopper.join();
	filesOwner.reset();
	serviceOwner.reset();
	auto retainedFiles = filesLifetime.lock();
	EXPECT_NE(nullptr, retainedFiles);
	if (retainedFiles) retainedFiles->ReleaseBlockedRead();

	ASSERT_TRUE(stopResult);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, stopResult->status);
	EXPECT_NE(stopResult->RetirementPending(), stopResult->retirementFinalized);
	if (completedBeforeRelease) EXPECT_TRUE(stopResult->RetirementPending());
	// Controller finalization precedes asynchronous reaper slot release, and the
	// reaper holds the shared state (and with it both services) until it has
	// joined the dispatcher. Drain the shared capacity before checking release.
	auto& retirement = workbench::WorkerRetirementService::Instance();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	while ((!controller->IsRetirementFinalized() || retirement.ReservedOrPendingCount() != 0)
		&& std::chrono::steady_clock::now() < deadline) {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	EXPECT_TRUE(controller->IsRetirementFinalized());
	EXPECT_EQ(0u, retirement.ReservedOrPendingCount());
	retainedFiles.reset();
	controller.reset();
	EXPECT_TRUE(filesLifetime.expired());
	EXPECT_TRUE(serviceLifetime.expired());
}

TEST(WorkspaceArtifactDocumentSourceController, CallbackSelfStopRemainsExplicitlyDenied)
{
	auto filesOwner = std::make_shared<FakeFileService>();
	auto& files = *filesOwner;
	files.EnableWatches(true);
	auto folder = Resource(L"file:///C:/Workspace");
	auto serviceOwner = std::make_shared<CWorkspaceArtifactDocumentService>();
	const auto& service = *serviceOwner;
	CWorkspaceArtifactDocumentSourceController controller(filesOwner, serviceOwner);
	std::mutex callbackMutex;
	std::condition_variable callbackReady;
	bool callbackFinished = false;
	EWorkspaceArtifactDocumentSourceStatus callbackStopStatus = EWorkspaceArtifactDocumentSourceStatus::ReadFailed;
	ASSERT_EQ(EWorkspaceArtifactDocumentSourceStatus::Started,
		controller.Start({ .generation = 1, .workspaceFolders = { folder } }, [&](const auto&) {
			callbackStopStatus = controller.Stop().status;
			std::lock_guard lock(callbackMutex);
			callbackFinished = true;
			callbackReady.notify_all();
		}).status);
	{
		const auto watch = files.WatchAt(0);
		ASSERT_TRUE(watch);
		watch->Push({ platform::filesystem::EFileWatchEventType::Created,
			Resource(L"file:///C:/Workspace/.vscode") });
	}
	{
		std::unique_lock lock(callbackMutex);
		ASSERT_TRUE(callbackReady.wait_for(lock, std::chrono::seconds(2), [&] { return callbackFinished; }));
	}
	EXPECT_EQ(0U, service.Snapshot().acceptedDocuments);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::ReentrantStopDenied, callbackStopStatus);
	EXPECT_EQ(EWorkspaceArtifactDocumentSourceStatus::Stopped, controller.Stop().status);
}

} // namespace
