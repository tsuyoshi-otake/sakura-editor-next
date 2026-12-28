/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include "remote/editor/RemoteEditor.h"

#include "charset/CCodeFactory.h"
#include "charset/CCodeMediator.h"
#include "cmd/COpeBlk.h"
#include "doc/CEditDoc.h"
#include "doc/logic/CDocLine.h"
#include "remote/editor/RemoteRecovery.h"
#include "remote/identity/RemoteIdentity.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace remote {
namespace {

using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t kMaximumLines = 250000;

RemoteFileResult Failure(const wchar_t* code, const wchar_t* message)
{
	return { 0, code, message };
}

bool Editing(const CEditDoc& doc) noexcept
{
	const auto* block = doc.m_cDocEditor.CurrentOperation();
	return doc.m_cDocLineMgr.IsMutating() || (block && (block->GetNum() || block->GetRefCount() != 1));
}

class NativeVersion final {
public:
	explicit NativeVersion(CEditDoc& doc)
		: revision(doc.m_cDocLineMgr.GetTextRevision()), file(doc.m_cDocFile.CaptureFileInfo()),
		  eol(doc.m_cDocEditor.GetNewLineCode().GetType()), dirty(doc.m_cDocEditor.IsModified()) {}

	bool Matches(CEditDoc& doc) const noexcept
	{
		return !Editing(doc) && revision == doc.m_cDocLineMgr.GetTextRevision()
			&& file.Matches(doc.m_cDocFile.CaptureFileInfo()) && eol == doc.m_cDocEditor.GetNewLineCode().GetType()
			&& dirty == doc.m_cDocEditor.IsModified();
	}

	[[nodiscard]] EEolType Eol() const noexcept { return eol; }

private:
	std::uint64_t revision;
	SFileInfo file;
	EEolType eol;
	bool dirty;
};

bool ValidText(std::wstring_view text)
{
	if (text.empty()) return true;
	return text.size() <= RemoteEditor::kMaximumBytes && text.find(L'\0') == std::wstring_view::npos
		&& ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
			static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr) > 0;
}

// Keep the same charset converters as local files. Reject a lossy conversion
// in either direction instead of silently editing replacement characters.
bool Decode(CEditDoc& doc, const Bytes& bytes, ECodeType& encoding, bool& bom, std::wstring& text,
	std::optional<ECodeType> searchEncoding)
{
	const auto raw = bytes.empty() ? std::string_view{}
		: std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	if (searchEncoding) {
		const auto signature = raw.starts_with("\xff\xfe") ? CODE_UNICODE
			: raw.starts_with("\xfe\xff") ? CODE_UNICODEBE : CODE_UTF8;
		encoding = *searchEncoding == CODE_AUTODETECT ? signature : *searchEncoding;
		if (encoding == CODE_SJIS) {
			if (signature != CODE_UTF8 || raw.starts_with("\xef\xbb\xbf")) return false;
		} else if (encoding != signature) return false;
	} else if (bytes.empty()) encoding = CODE_UTF8;
	else {
		CCodeMediator detector(doc.m_cDocType.GetDocumentAttribute().Encoding());
		encoding = detector.CheckKanjiCode(raw.data(), (std::min<std::size_t>)(raw.size(), 32768));
	}
	if (bytes.empty()) {
		bom = false;
		return true;
	}
	if (!IsValidCodeOrCPType(encoding)) return false;
	const auto decoded = CCodeFactory::LoadFromCode(encoding, raw);
	if (!decoded || !ValidText(decoded.Destination()) || decoded.Destination().empty()) return false;
	const auto encoded = CCodeFactory::ConvertToCode(encoding, decoded.Destination());
	if (!encoded || encoded.Destination() != raw) return false;
	bom = decoded.Destination().front() == 0xFEFF;
	text = decoded.Destination().substr(bom ? 1 : 0);
	return true;
}

std::optional<std::wstring> CaptureText(CEditDoc& doc, bool includeBom)
{
	std::wstring text;
	if (includeBom && doc.GetDocumentBomExist()) text.push_back(0xFEFF);
	for (auto* line = doc.m_cDocLineMgr.GetDocLineTop(); line; line = line->GetNextLine()) {
		const auto count = static_cast<std::size_t>(static_cast<int>(line->GetLengthWithEOL()));
		if (count > RemoteEditor::kMaximumBytes - text.size()) return std::nullopt;
		if (count) text.append(line->GetPtr(), count);
	}
	if (!ValidText(text)) return std::nullopt;
	return text;
}

std::optional<Bytes> Encode(CEditDoc& doc)
{
	const auto captured = CaptureText(doc, true);
	if (!captured) return std::nullopt;
	const auto& text = *captured;
	if (text.empty()) return Bytes{};
	const auto encoding = doc.GetDocumentEncoding();
	if (!IsValidCodeOrCPType(encoding)) return std::nullopt;
	const auto encoded = CCodeFactory::ConvertToCode(encoding, text);
	if (!encoded || encoded.Destination().empty() || encoded.Destination().size() > RemoteEditor::kMaximumBytes) {
		return std::nullopt;
	}
	const auto decoded = CCodeFactory::LoadFromCode(encoding, encoded.Destination());
	if (!decoded || decoded.Destination() != text) return std::nullopt;
	return Bytes(encoded.Destination().begin(), encoded.Destination().end());
}

// Stage all allocations before touching the live line list. After Exchange
// this object owns the previous text, layout, history and file metadata until
// the workbench accepts the corresponding resource identity.
class NativeStage final {
	CDocLineMgr lines;
	CLayoutMgr layout;
	COpeBuf history;
	SFileInfo file;
	EEolType eol = EEolType::line_feed;
	bool dirty = false;

public:
	bool Prepare(CEditDoc& doc, const Bytes& bytes, const RemoteDraft* recovered,
		std::optional<ECodeType> searchEncoding)
	{
		std::wstring text;
		ECodeType encoding{};
		bool bom{};
		if (recovered) {
			encoding = static_cast<ECodeType>(recovered->encoding);
			if (!IsValidCodeOrCPType(encoding) || !ValidText(recovered->edited)
				|| recovered->eol <= static_cast<unsigned>(EEolType::none)
				|| recovered->eol >= static_cast<unsigned>(EEolType::code_max)) return false;
			text = recovered->edited;
			bom = recovered->bom;
			eol = static_cast<EEolType>(recovered->eol);
			dirty = true;
			history.InvalidateNoModified();
		} else if (!Decode(doc, bytes, encoding, bom, text, searchEncoding)) {
			return false;
		}
		file.SetCodeSet(encoding, bom);
		lines.SetMemoryResource(doc.m_cDocLineMgr.GetMemoryResource());
		if (!CDocEditAgent(&lines).AppendDecodedLines(text, kMaximumLines)) return false;
		if (const auto* line = lines.GetDocLineTop(); !recovered && line && line->GetEol().IsValid()) {
			eol = line->GetEol().GetType();
		}
		return doc.m_cDocLineMgr.PrepareRevertLines(lines)
			&& doc.m_cLayoutMgr.PrepareRevertLayout(layout, lines);
	}

	void Exchange(CEditDoc& doc) noexcept
	{
		doc.m_cDocLineMgr.SwapRevertLines(lines);
		doc.m_cLayoutMgr.SwapRevertLayout(layout);
		doc.m_cDocEditor.SwapRevertState(history, eol, dirty);
		doc.m_cDocFile.SwapRevertFileInfo(file);
	}
};

void Notify(const RemoteEditor::Completion& completion, RemoteFileResult result) noexcept
{
	if (!completion) return;
	/* The operation is already terminal. Never retry a write. */
	(void)platform::foundation::CallbackBoundary::Try([&] { completion(std::move(result)); });
}

} // namespace

struct RemoteEditor::Impl : std::enable_shared_from_this<Impl> {
	struct Binding {
		Binding(RemoteProjectIdentity identity, std::wstring relative, std::wstring resource, RemoteVersion token,
			Bytes original, std::optional<Bytes> pendingWrite, RecoveryLease owner,
			std::optional<ECodeType> requested = std::nullopt)
			: project(std::move(identity)), path(std::move(relative)), uri(std::move(resource)),
			  version(std::move(token)), baseline(std::move(original)), unconfirmed(std::move(pendingWrite)),
			  lease(std::move(owner)), searchEncoding(requested) {}
	private:
		friend struct Impl;
		friend class RemoteEditor;
		RemoteProjectIdentity project;
		std::wstring path;
		std::wstring uri;
		RemoteVersion version;
		Bytes baseline;
		std::optional<Bytes> unconfirmed;
		RecoveryLease lease;
		std::optional<ECodeType> searchEncoding;
		bool discarded = false;
		std::optional<std::wstring> saveAsPath;
	};
	struct Destination {
		explicit Destination(std::wstring relative, std::optional<RemoteVersion> current = {})
			: path(std::move(relative)), expected(std::move(current)) {}
	private:
		friend struct Impl;
		friend class RemoteEditor;
		std::wstring path;
		std::optional<RemoteVersion> expected;
		// Both strings are prepared before publication. URI installation and
		// rollback must not allocate after a successful remote commit.
		std::wstring uri;
		std::wstring documentUri;
	};
	enum class Kind { Save, Reload, Rebind, Restore, KeepOriginal };
	struct Operation {
		Operation(Kind intent, NativeVersion revision, Adopt publish)
			: kind(intent), source(std::move(revision)), adopt(std::move(publish)) {}
	private:
		friend struct Impl;
		friend class RemoteEditor;
		const Kind kind = Kind::Rebind;
		const NativeVersion source;
		Adopt adopt;
		Completion completion;
		RemoteFiles::Id id{};
		Bytes submitted;
		std::optional<Destination> destination;
	};

	Impl(CEditDoc& doc, RemoteSession& session, RemoteFiles& files)
		: document(doc), connection(session), storage(files) {}

private:
	friend class RemoteEditor;
	CEditDoc& document;
	RemoteSession& connection;
	RemoteFiles& storage;
	std::unique_ptr<Binding> binding;
	std::shared_ptr<Operation> pending;
	bool applying = false;
	bool closing = false;
	std::unique_ptr<RemoteRecovery> recovery;
	std::optional<NativeVersion> lastCheckpoint;
	std::chrono::steady_clock::time_point nextCheckpoint{};
	std::optional<RemoteFileResult> recoveryFailure;
	struct Offer {
		Offer(RemoteProjectIdentity identity, std::uint64_t generation, NativeVersion revision, bool fromDisk)
			: project(std::move(identity)), epoch(generation), source(std::move(revision)), offline(fromDisk) {}
	private:
		friend struct Impl;
		friend class RemoteEditor;
		RemoteProjectIdentity project;
		const std::uint64_t epoch{};
		const NativeVersion source;
		RecoveryResult record;
		const bool offline = false;

		// RemoteFileResult reserves zero for failure. Before the first
		// connection use a local receipt only, never a RemoteVersion.
		std::uint64_t Receipt() const noexcept { return epoch ? epoch : 1; }
	};
	std::optional<Offer> offer;
	bool probing = false;

	bool IsOpen() const noexcept
	{
		return binding && binding->uri == document.GetRemoteResourceUri()
			&& !document.m_cDocFile.GetFilePathClass().IsValidPath();
	}

	static RemoteFileResult BackupError()
	{
		return Failure(L"recovery_failed", L"Could not update the encrypted recovery copy.");
	}

	void Retire(RecoveryLease lease) noexcept
	{
		if (!lease || !recovery) return;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (!recovery->Remove(std::move(lease), [weak = weak_from_this()](RecoveryResult result) {
				if (const auto self = weak.lock(); self && !result.status.Succeeded()) {
					self->recoveryFailure = std::move(result.status);
				}
			})) recoveryFailure = BackupError();
		})) {
			recoveryFailure.emplace();
		}
	}

	// A save first publishes its submitted bytes as evidence. A crash at any
	// point after dispatch must be recoverable without replaying the write.
	bool Checkpoint(const std::shared_ptr<Operation>& beforeSave = {})
	{
		lastCheckpoint.emplace(document);
		nextCheckpoint = std::chrono::steady_clock::now() + std::chrono::milliseconds(750);
		if (static_cast<int>(document.m_cDocLineMgr.GetLineCount()) > static_cast<int>(kMaximumLines)) return false;
		auto text = CaptureText(document, false);
		if (!text || !lastCheckpoint->Matches(document)) return false;
		RemoteDraft draft{ binding->path, binding->baseline, {}, std::move(*text),
			static_cast<int>(document.GetDocumentEncoding()), document.GetDocumentBomExist(),
			static_cast<unsigned>(lastCheckpoint->Eol()) };
		if (pending && pending->kind == Kind::Save) {
			draft.submitted = pending->submitted;
			if (pending->destination) draft.saveAsPath = pending->destination->path;
		} else {
			draft.submitted = binding->unconfirmed;
			draft.saveAsPath = binding->saveAsPath;
		}
		return recovery->Write(binding->project, binding->lease, std::move(draft),
			[weak = weak_from_this(), beforeSave](RecoveryResult result) {
				const auto self = weak.lock();
				if (!self || self->closing) return;
				if (beforeSave) {
					if (result.status.Succeeded()) self->IssueWrite(beforeSave);
					else self->Finish(beforeSave, std::move(result.status));
				} else if (!result.status.Succeeded()) {
					self->recoveryFailure = std::move(result.status);
				}
			});
	}

	void TrackChanges(bool shutdown) noexcept
	{
		if (!recovery || applying || !IsOpen() || binding->discarded || Editing(document)) return;
		if (!shutdown && recovery->Busy()) return;
		if (!document.m_cDocEditor.IsModified() && !document.m_cDocFile.IsChgCodeSet()
			&& !binding->unconfirmed && !(pending && pending->kind == Kind::Save)) {
			Retire(std::move(binding->lease));
			lastCheckpoint.reset();
			return;
		}
		if (lastCheckpoint && (lastCheckpoint->Matches(document)
			|| (!shutdown && std::chrono::steady_clock::now() < nextCheckpoint))) return;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (!Checkpoint()) recoveryFailure = BackupError();
		})) {
			recoveryFailure.emplace();
		}
	}

	bool AvailableForRestore() const noexcept
	{
		return !closing && !applying && !Editing(document) && !document.IsRemoteDocument()
			&& document.m_cDocLineMgr.GetLineCount() == CLogicInt(0)
			&& !document.m_cDocFile.GetFilePathClass().IsValidPath() && !document.m_cDocFile.IsFileLocking()
			&& document.m_cDocFile.IsFileTimeZero() && !document.m_cDocEditor.IsEnableUndo()
			&& !document.m_cDocEditor.IsEnableRedo() && !document.m_cDocEditor.IsModified()
			&& !document.m_cDocFile.IsChgCodeSet();
	}

	bool OfflineFor(const RemoteProjectIdentity& saved) const noexcept
	{
		const auto& session = connection.Snapshot();
		if (session.state != RemoteSessionState::Disconnected && session.state != RemoteSessionState::Failed) return false;
		return session.options.target.empty() || (saved.options.kind == session.options.kind
			&& saved.options.target == session.options.target && saved.options.workspace == session.options.workspace);
	}

	bool OfferCurrent() const
	{
		return offer && AvailableForRestore() && offer->source.Matches(document)
			&& connection.Snapshot().epoch == offer->epoch
			&& (offer->offline ? OfflineFor(offer->project) : MatchesRemoteReconnect(offer->project, connection.Snapshot()));
	}

	void Probe(const RemoteProjectIdentity* saved, Completion completion)
	{
		if (!completion) return;
		if (!recovery) return Notify(completion, Failure(L"disabled", L"Remote recovery is disabled."));
		if (pending || probing || !AvailableForRestore()) {
			return Notify(completion, Failure(L"busy", L"An unused editor is required for recovery."));
		}
		bool probeDeclined = false;
		if (platform::foundation::CallbackBoundary::Try([&] {
			offer.reset();
			const auto& session = connection.Snapshot();
			if (saved && (!IsValidRemoteProjectIdentity(*saved) || !OfflineFor(*saved))) {
				return Notify(completion, Failure(L"binding_mismatch", L"Select the matching offline project."));
			}
			auto project = saved ? std::optional(*saved) : BuildRemoteProjectIdentity(session);
			if (!project) return Notify(completion, Failure(L"disconnected", L"The workspace is offline."));
			offer.emplace(std::move(*project), session.epoch, NativeVersion(document), saved != nullptr);
			probing = true;
			if (recovery->Probe(offer->project, [weak = weak_from_this(), completion](RecoveryResult result) {
				const auto self = weak.lock();
				if (!self || self->closing) return;
				self->probing = false;
				auto status = std::move(result.status);
				if (!platform::foundation::CallbackBoundary::Try([&] {
					if (!self->OfferCurrent()) {
						status = Failure(L"document_changed", L"The editor or workspace changed during recovery.");
					} else if (status.Succeeded()) {
						status.epoch = self->offer->Receipt();
						if (result.draft && !RemoteFileUri(self->offer->project.options, result.draft->path)) {
							status = BackupError();
						}
					}
				})) { status = BackupError(); }
				if (status.Succeeded() && result.draft) self->offer->record = std::move(result);
				else self->offer.reset();
				Notify(completion, std::move(status));
			})) return;
			probeDeclined = true;
		}) && !probeDeclined) return;
		offer.reset();
		probing = false;
		Notify(completion, BackupError());
	}

	RemoteFileResult Install(std::wstring path, std::wstring uri, RemoteContent content, const Adopt& adopt,
		const RecoveryResult* recovered = nullptr, std::optional<ECodeType> searchEncoding = std::nullopt)
	{
		if (!content.Succeeded()) return std::move(static_cast<RemoteFileResult&>(content));
		const auto& session = connection.Snapshot();
		auto project = BuildRemoteProjectIdentity(session);
		const auto expected = RemoteFileUri(session.options, path);
		if (!adopt || !project || !expected || !RemoteFiles::ValidPath(path) || expected->ToString() != uri
			|| content.epoch != session.epoch || !content.version.Matches(session, path)) {
			return Failure(L"stale_version", L"The file does not belong to this remote workspace.");
		}
		if (content.bytes.size() > kMaximumBytes) return Failure(L"too_large", L"The remote editor byte limit was exceeded.");
		return InstallBound(Binding{ std::move(*project), std::move(path), std::move(uri),
			std::move(content.version), std::move(content.bytes), {}, recovered ? recovered->lease : RecoveryLease{}, searchEncoding },
			content.epoch, adopt, recovered ? &*recovered->draft : nullptr);
	}

	RemoteFileResult InstallOffline(const Adopt& adopt)
	{
		const auto& draft = *offer->record.draft;
		const auto uri = RemoteFileUri(offer->project.options, draft.path);
		if (!uri || !RemoteFiles::ValidPath(draft.path)) return BackupError();
		return InstallBound(Binding{ offer->project, draft.path, uri->ToString(), {},
			draft.original, draft.submitted, offer->record.lease }, offer->Receipt(), adopt, &draft);
	}

	RemoteFileResult InstallBound(Binding candidate, std::uint64_t receipt, const Adopt& adopt,
		const RemoteDraft* recovered)
	{
		const NativeVersion source(document);
		NativeStage stage;
		if (!stage.Prepare(document, candidate.baseline, recovered, candidate.searchEncoding)) {
			return Failure(L"unsupported_content", L"The file is not losslessly editable within the native editor limits.");
		}
		if (recovered && recovered->saveAsPath) {
			if (!recovered->submitted || *recovered->saveAsPath == candidate.path ||
				!RemoteFiles::ValidPath(*recovered->saveAsPath) ||
				!RemoteFileUri(candidate.project.options, *recovered->saveAsPath)) return BackupError();
			candidate.saveAsPath = recovered->saveAsPath;
			candidate.unconfirmed = recovered->submitted;
		}
		auto next = std::make_unique<Binding>(std::move(candidate));
		auto uri = next->uri;
		const bool validBinding = next->version.Empty()
			? recovered && OfferCurrent() && offer->offline
			: next->version.Matches(connection.Snapshot(), next->path);
		if (!source.Matches(document) || document.m_cDocFile.GetFilePathClass().IsValidPath()
			|| document.m_cDocFile.IsFileLocking() || !validBinding) {
			return Failure(L"document_changed", L"The native document or remote session changed while opening.");
		}
		const bool replacingCurrent = IsOpen();
		applying = true;
		const auto exchange = [&]() noexcept {
			stage.Exchange(document);
			document.m_remoteResourceUri.swap(uri);
			binding.swap(next);
		};
		exchange();
		bool accepted = false;
		(void)platform::foundation::CallbackBoundary::Try([&] { accepted = adopt(); });
		if (!accepted) exchange();
		applying = false;
		if (!accepted) return Failure(L"adoption_failed", L"The workbench did not accept the remote document.");
		lastCheckpoint.reset();
		offer.reset();
		// If another native transaction detached the old document, only its
		// own explicit discard can authorize removal of that recovery copy.
		if (replacingCurrent) Retire(std::move(next->lease));
		return { receipt };
	}

	void Finish(const std::shared_ptr<Operation>& op, RemoteFileResult result)
	{
		if (op != pending) return;
		if (op->kind == Kind::Save) {
			document.m_remoteWritePending = false;
			if (result.errorCode != L"recovery_failed") lastCheckpoint.reset();
		}
		if (op->kind == Kind::Restore) offer.reset();
		pending.reset();
		Notify(std::exchange(op->completion, {}), std::move(result));
	}

	void KeepDirty() noexcept
	{
		document.m_cDocEditor.InvalidateSavedRevision();
	}

	bool AdoptDestination(Operation& op) noexcept
	{
		auto& target = *op.destination;
		const auto exchange = [&]() noexcept {
			binding->path.swap(target.path);
			binding->uri.swap(target.uri);
			document.m_remoteResourceUri.swap(target.documentUri);
		};
		applying = true;
		exchange();
		bool accepted = false;
		(void)platform::foundation::CallbackBoundary::Try([&] { accepted = op.adopt(); });
		if (!accepted) exchange();
		applying = false;
		return accepted;
	}

	void MarkUnconfirmed(Operation& op) noexcept
	{
		binding->unconfirmed.emplace(std::move(op.submitted));
		if (op.destination) binding->saveAsPath.emplace(std::move(op.destination->path));
		KeepDirty();
	}

	void Written(const std::shared_ptr<Operation>& op, RemoteMetadata result)
	{
		if (op != pending) return;
		if (!IsOpen()) return Finish(op, Failure(L"document_changed", L"The saved document was closed."));
		const auto& path = op->destination ? op->destination->path : binding->path;
		if (result.Succeeded() && !result.entry.version.Matches(connection.Snapshot(), path)) {
			result.errorCode = L"outcome_unknown";
			result.message = L"The write acknowledgement belongs to a different session.";
		}
		if (result.OutcomeUnknown()) {
			MarkUnconfirmed(*op);
		} else if (result.Succeeded()) {
			if (op->destination && !AdoptDestination(*op)) {
				return Finish(op, Failure(L"published_not_adopted",
					L"The destination was saved. The original document is still open."));
			}
			binding->baseline = std::move(op->submitted);
			binding->version = std::move(result.entry.version);
			if (op->source.Matches(document)) {
				document.m_cDocEditor.RecordSavedRevision();
				document.SetDocumentEncoding(document.GetDocumentEncoding(), document.GetDocumentBomExist());
				Retire(std::move(binding->lease));
			} else {
				KeepDirty();
			}
		}
		Finish(op, std::move(result));
	}

	void IssueWrite(const std::shared_ptr<Operation>& op)
	{
		if (op != pending) return;
		if (!IsOpen() || !binding->version.Matches(connection.Snapshot(), binding->path)) {
			return Finish(op, Failure(L"stale_version", L"The document or session changed before saving."));
		}
		platform::foundation::CallbackBoundary::Invoke([&] {
			const auto& path = op->destination ? op->destination->path : binding->path;
			const auto expected = op->destination ? op->destination->expected : std::optional(binding->version);
			op->id = storage.Write(path, expected, op->submitted,
				[weak = weak_from_this(), op](RemoteMetadata result) {
					if (const auto self = weak.lock()) self->Written(op, std::move(result));
				});
		}, [this, &op] {
			// The provider can deliver a terminal result inline before throwing.
			if (op != pending) return;
			MarkUnconfirmed(*op);
			Finish(op, Failure(L"outcome_unknown", L"The remote write could not be confirmed."));
		});
	}

	void StartRead(const std::shared_ptr<Operation>& op, const std::wstring& path)
	{
		// A synchronous callback may finish this operation and start another.
		// Only the request that entered Stat owns this failure.
		if (!platform::foundation::CallbackBoundary::Try([&] {
			op->id = storage.Stat(path, [weak = weak_from_this(), op](RemoteMetadata metadata) {
				if (const auto self = weak.lock()) self->Read(op, std::move(metadata));
			});
		})) {
			if (op == pending) Finish(op, Failure(L"editor_error", L"The remote read could not be started."));
		}
	}

	void Restore(bool offline, bool consent, Adopt adopt, Completion completion)
	{
		if (!completion) return;
		if (pending || probing || applying) return Notify(completion, Failure(L"busy", L"The editor is busy."));
		if (!consent) {
			offer.reset();
			return Notify(completion, Failure(L"consent_required", L"Recovery was declined."));
		}
		std::shared_ptr<Operation> op;
		bool prepared = false;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (!adopt || !OfferCurrent() || offer->offline != offline || !offer->record.draft) {
				offer.reset();
				return Notify(completion, Failure(L"document_changed", L"The recovery offer is no longer current."));
			}
			if (offline) {
				auto result = InstallOffline(adopt);
				offer.reset();
				return Notify(completion, std::move(result));
			}
			op = std::make_shared<Operation>(Kind::Restore, NativeVersion(document), std::move(adopt));
			prepared = true;
		})) {
			offer.reset();
			return Notify(completion, BackupError());
		}
		if (!prepared) return;
		op->completion = std::move(completion);
		pending = op;
		StartRead(op, offer->record.draft->path);
	}

	void ReadComplete(const std::shared_ptr<Operation>& op, RemoteContent content)
	{
		if (op != pending) return;
		if (!content.Succeeded()) return Finish(op, std::move(content));
		if (!platform::foundation::CallbackBoundary::Try([&] {
			const auto& session = connection.Snapshot();
			if (op->kind == Kind::Restore) {
				if (!OfferCurrent()) {
					return Finish(op, Failure(L"document_changed", L"The editor or workspace changed during recovery."));
				}
				const auto& draft = *offer->record.draft;
				if (draft.original != content.bytes && (draft.saveAsPath || !draft.submitted || *draft.submitted != content.bytes)) {
					return Finish(op, Failure(L"conflict", L"The remote file changed. The encrypted copy was retained."));
				}
				const auto uri = RemoteFileUri(session.options, draft.path);
				if (!uri) return Finish(op, BackupError());
				return Finish(op, Install(draft.path, uri->ToString(), std::move(content), op->adopt, &offer->record));
			}
			if (!IsOpen() || !MatchesRemoteReconnect(binding->project, session)
				|| !content.version.Matches(session, op->destination ? op->destination->path : binding->path)) {
				return Finish(op, Failure(L"stale_version", L"The document or connection changed while reading."));
			}
			if (op->kind == Kind::Rebind || op->kind == Kind::KeepOriginal) {
				const bool published = op->kind != Kind::KeepOriginal && binding->unconfirmed
					&& *binding->unconfirmed == content.bytes;
				if (!published && (op->destination || content.bytes != binding->baseline)) {
					return Finish(op, Failure(L"conflict", L"The remote file changed. Local edits were retained."));
				}
				if (op->destination && !AdoptDestination(*op)) {
					return Finish(op, Failure(L"published_not_adopted",
						L"The destination matches the submitted content. The original document is still open."));
				}
				binding->version = std::move(content.version);
				if (published) binding->baseline = std::move(content.bytes);
				binding->unconfirmed.reset();
				binding->saveAsPath.reset();
				lastCheckpoint.reset();
				return Finish(op, { content.epoch });
			}
			if (!op->source.Matches(document)) {
				return Finish(op, Failure(L"document_changed", L"The document was edited while reloading."));
			}
			Finish(op, Install(binding->path, binding->uri, std::move(content), op->adopt, nullptr, binding->searchEncoding));
		})) {
			Finish(op, Failure(L"editor_error", L"The remote contents could not be applied."));
		}
	}

	void Read(const std::shared_ptr<Operation>& op, RemoteMetadata metadata)
	{
		if (op != pending) return;
		if (!metadata.Succeeded()) return Finish(op, std::move(metadata));
		if (metadata.entry.type != L"file" || metadata.entry.size > kMaximumBytes) {
			return Finish(op, Failure(L"unsupported_content", L"Select a regular file within the editor byte limit."));
		}
		if (!platform::foundation::CallbackBoundary::Try([&] {
			op->id = storage.Read(metadata.entry.path, std::move(metadata.entry.version), kMaximumBytes,
				[weak = weak_from_this(), op](RemoteContent content) {
					if (const auto self = weak.lock()) self->ReadComplete(op, std::move(content));
				});
		})) {
			Finish(op, Failure(L"editor_error", L"The remote read could not be started."));
		}
	}

	void Begin(Kind kind, bool consent, Adopt adopt, Completion completion,
		std::optional<Destination> destination = std::nullopt)
	{
		if (!completion) return;
		const auto reject = [&](const wchar_t* code, const wchar_t* message) {
			Notify(completion, Failure(code, message));
		};
		if (pending || applying || Editing(document)) return reject(L"busy", L"The editor is busy.");
		if (!IsOpen()) return reject(L"not_open", L"No remote document is open.");
		if (kind == Kind::Save && binding->unconfirmed) {
			return reject(L"outcome_unknown", L"Reconcile the previous write before attempting another save.");
		}
		if (kind == Kind::Save && !consent) {
			return reject(L"consent_required", L"An optimistic remote write requires explicit consent.");
		}
		if (kind == Kind::KeepOriginal && (!consent || !binding->saveAsPath)) {
			return reject(L"consent_required", L"Confirm keeping the original document first.");
		}
		if (kind == Kind::Reload && binding->saveAsPath) {
			return reject(L"outcome_unknown", L"Resolve the pending Save As before reloading.");
		}
		if (kind == Kind::Reload && !consent && (document.m_cDocEditor.IsModified()
			|| document.m_cDocFile.IsChgCodeSet() || binding->unconfirmed)) {
			return reject(L"dirty", L"Reloading would discard local edits.");
		}
		std::shared_ptr<Operation> op;
		bool prepared = false;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			const auto& session = connection.Snapshot();
			if (session.state != RemoteSessionState::Ready) return reject(L"disconnected", L"The remote workspace is offline.");
			if (!MatchesRemoteReconnect(binding->project, session)) return reject(L"binding_mismatch", L"The remote workspace identity changed.");
			if ((kind == Kind::Save && !binding->version.Matches(session, binding->path))
				|| (kind == Kind::Reload && binding->version.Empty())) {
				return reject(L"stale_version", L"Reconcile the document after reconnecting.");
			}
			if (kind == Kind::Rebind && binding->saveAsPath) {
				destination = Destination{ *binding->saveAsPath };
			}
			if (destination) {
				auto& target = *destination;
				if (!RemoteFiles::ValidPath(target.path) || target.path.empty()) {
					return reject(L"invalid_path", L"Select a file in the connected workspace.");
				}
				if (target.expected && !target.expected->Matches(session, target.path)) {
					return reject(L"stale_version", L"The selected destination belongs to another file or session.");
				}
				if (target.path == binding->path) {
					// Saving to the current name must never refresh away an
					// external conflict by trusting the picker's newer version.
					if (!target.expected || *target.expected != binding->version) {
						return reject(L"conflict", L"The current file has changed.");
					}
					destination.reset();
				} else {
					auto uri = RemoteFileUri(session.options, target.path);
					if (!uri || !adopt) return reject(L"invalid_target", L"The destination cannot be adopted.");
					target.uri = uri->ToString();
					target.documentUri = target.uri;
				}
			}
			op = std::make_shared<Operation>(kind, NativeVersion(document), std::move(adopt));
			op->destination = std::move(destination);
			if (kind == Kind::Save) {
				auto bytes = Encode(document);
				if (!bytes) return reject(L"unsupported_content", L"The document cannot be encoded without loss within the byte limit.");
				op->submitted = std::move(*bytes);
			}
			prepared = true;
		})) {
			return reject(L"editor_error", L"The document could not be prepared.");
		}
		if (!prepared) return;
		op->completion = std::move(completion);
		pending = op;
		if (kind != Kind::Save) return StartRead(op, op->destination ? op->destination->path : binding->path);
		document.m_remoteWritePending = true;
		if (!platform::foundation::CallbackBoundary::Try([&] {
			if (!recovery) IssueWrite(op);
			else if (!Checkpoint(op)) Finish(op, BackupError());
		})) {
			if (op == pending) Finish(op, BackupError());
		}
	}
};

RemoteEditor::RemoteEditor(CEditDoc& document, RemoteSession& session, RemoteFiles& files)
	: m_impl(std::make_shared<Impl>(document, session, files)) {}

RemoteEditor::~RemoteEditor()
{
	const auto state = std::move(m_impl);
	state->closing = true;
	state->TrackChanges(true);
	if (const auto op = std::exchange(state->pending, {})) {
		if (op->kind == Impl::Kind::Save) {
			state->document.m_remoteWritePending = false;
			if (state->IsOpen()) state->KeepDirty();
		}
		op->completion = {};
		op->adopt = {};
		if (op->id) {
			/* The file service still owns any staged upload. */
			(void)platform::foundation::CallbackBoundary::Try([&] { state->storage.Cancel(op->id); });
		}
	}
}

bool RemoteEditor::IsOpen() const noexcept { return m_impl->IsOpen(); }
bool RemoteEditor::Busy() const noexcept { return m_impl->applying || m_impl->pending || m_impl->probing; }
bool RemoteEditor::OutcomeUnknown() const noexcept { return IsOpen() && m_impl->binding->unconfirmed.has_value(); }
bool RemoteEditor::CanResumeClose(std::wstring_view uri, std::uint64_t epoch, std::uint64_t revision) const noexcept
{
	const auto& state = *m_impl;
	const auto& doc = state.document;
	return IsOpen() && !Busy() && !OutcomeUnknown() && !Editing(doc)
		&& state.connection.IsConnected() && state.connection.Snapshot().epoch == epoch
		&& state.binding->uri == uri && state.binding->version.Matches(state.connection.Snapshot(), state.binding->path)
		&& doc.m_cDocLineMgr.GetTextRevision() == revision
		&& !doc.m_cDocEditor.IsModified() && !doc.m_cDocFile.IsChgCodeSet();
}

std::wstring_view RemoteEditor::Path() const noexcept { return IsOpen() ? std::wstring_view(m_impl->binding->path) : std::wstring_view{}; }
std::wstring_view RemoteEditor::Uri() const noexcept { return IsOpen() ? std::wstring_view(m_impl->binding->uri) : std::wstring_view{}; }

std::optional<std::wstring> RemoteEditor::WorkingText() const
{
	if (!IsOpen() || Busy() || Editing(m_impl->document)) return std::nullopt;
	return CaptureText(m_impl->document, true);
}

RemoteFileResult RemoteEditor::Open(std::wstring path, platform::uri::Uri uri, RemoteContent content, const Adopt& adopt,
	std::optional<ECodeType> searchEncoding)
{
	const auto state = m_impl;
	if (Busy() || Editing(state->document)) return Failure(L"busy", L"The editor is busy.");
	if (state->document.m_cDocEditor.IsModified() || state->document.m_cDocFile.IsChgCodeSet() || OutcomeUnknown()) {
		return Failure(L"dirty", L"Save or explicitly discard the current document first.");
	}
	if (state->document.m_cDocFile.GetFilePathClass().IsValidPath()) {
		return Failure(L"local_document", L"Close the local file before opening a remote file.");
	}
	return platform::foundation::CallbackBoundary::Invoke([&]() -> RemoteFileResult { return state->Install(std::move(path), uri.ToString(), std::move(content), adopt, nullptr, searchEncoding); }, [&]() -> RemoteFileResult { return Failure(L"editor_error", L"The native editor could not prepare the remote file."); });
}

void RemoteEditor::Save(bool allowOptimistic, Completion completion)
{
	const auto state = m_impl;
	state->Begin(Impl::Kind::Save, allowOptimistic, {}, std::move(completion));
}

void RemoteEditor::Reload(bool discardDirty, Adopt adopt, Completion completion)
{
	const auto state = m_impl;
	state->Begin(Impl::Kind::Reload, discardDirty, std::move(adopt), std::move(completion));
}

void RemoteEditor::SaveAs(std::wstring path, std::optional<RemoteVersion> expected, bool consent,
	Adopt adopt, Completion completion)
{
	const auto state = m_impl;
	state->Begin(Impl::Kind::Save, consent, std::move(adopt), std::move(completion),
		Impl::Destination{ std::move(path), std::move(expected) });
}

std::wstring_view RemoteEditor::PendingSaveAsPath() const noexcept
{
	return IsOpen() && m_impl->binding->saveAsPath
		? std::wstring_view(*m_impl->binding->saveAsPath) : std::wstring_view{};
}

void RemoteEditor::KeepOriginal(bool consent, Completion completion)
{
	const auto state = m_impl;
	state->Begin(Impl::Kind::KeepOriginal, consent, {}, std::move(completion));
}

void RemoteEditor::Rebind(Completion completion, Adopt adopt)
{
	const auto state = m_impl;
	state->Begin(Impl::Kind::Rebind, false, std::move(adopt), std::move(completion));
}

bool RemoteEditor::EnableRecovery(std::filesystem::path profileDirectory)
{
	const auto state = m_impl;
	if (state->recovery || Busy()) return false;
	return platform::foundation::CallbackBoundary::Invoke([&]() -> bool {
		state->recovery = std::make_unique<RemoteRecovery>(std::move(profileDirectory));
		return true;
	}, [&]() -> bool { return false; });
}

std::optional<RemoteFileResult> RemoteEditor::PollRecovery()
{
	const auto state = m_impl;
	if (!state->recovery) return std::nullopt;
	state->recovery->Poll();
	if (!state->closing) state->TrackChanges(false);
	return std::exchange(state->recoveryFailure, std::nullopt);
}

void RemoteEditor::ProbeRecovery(Completion completion)
{
	const auto state = m_impl;
	state->Probe(nullptr, std::move(completion));
}

std::wstring_view RemoteEditor::RecoveryPath() const noexcept
{
	const auto& offer = m_impl->offer;
	return offer && offer->record.draft ? std::wstring_view(offer->record.draft->path) : std::wstring_view{};
}

void RemoteEditor::RestoreRecovery(bool consent, Adopt adopt, Completion completion)
{
	const auto state = m_impl;
	state->Restore(false, consent, std::move(adopt), std::move(completion));
}

void RemoteEditor::ProbeOfflineRecovery(const RemoteProjectIdentity& saved, Completion completion)
{
	const auto state = m_impl;
	state->Probe(&saved, std::move(completion));
}

void RemoteEditor::RestoreOfflineRecovery(bool consent, Adopt adopt, Completion completion)
{
	const auto state = m_impl;
	state->Restore(true, consent, std::move(adopt), std::move(completion));
}

void RemoteEditor::DiscardRecovery() noexcept
{
	const auto state = m_impl;
	if (!state->binding || (state->pending && state->pending->kind == Impl::Kind::Save)) return;
	state->binding->discarded = true;
	state->Retire(std::move(state->binding->lease));
	state->lastCheckpoint.reset();
}

} // namespace remote
