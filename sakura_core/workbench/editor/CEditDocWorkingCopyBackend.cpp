/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include <sakura/foundation/CallbackBoundary.h>
#include <sakura/shareddata/SharedDataCapabilities.h>
#include "workbench/editor/CEditDocWorkingCopyBackend.h"

#include "basis/CEol.h"
#include "charset/charset.h"
#include "cmd/COpeBlk.h"
#include "doc/CEditDoc.h"
#include "doc/logic/CDocLine.h"
#include "io/CFileLoad.h"
#include <sakura/uri/UriIdentity.h>
#include <limits>
#include <new>
#include <stdexcept>
#include <string_view>

namespace workbench::editor {

namespace {

bool IsRemoteResource(const EditorDocumentIdentity& identity) noexcept
{
	return identity.Resource() && identity.Resource()->Scheme() == L"vscode-remote";
}

// A legacy reopen command is dispatched inside one empty operation block.
// It remains owned by the commander, which releases it on return.
bool HasPendingEdits(const CDocEditor& editor) noexcept
{
	const auto* block = editor.CurrentOperation();
	return block && (block->GetNum() != 0 || block->GetRefCount() != 1);
}

// A legacy save can dispatch UI callbacks. Restore the caller's feedback depth
// before returning either a native result or a fault to the coordinator.
template<class Save>
EditorWorkingCopyBackendResult SaveWithFeedback(IDocSaveInteraction& interaction,
	const EditorWorkingCopyBackendRequest& source, Save&& save) noexcept
{
	return platform::foundation::CallbackBoundary::Invoke([&] {
		ScopedSaveFeedback feedback(interaction, source.saveOptions.suppressFeedback);
		return save();
	}, []() noexcept { return EditorWorkingCopyBackendResult{}; });
}

EditorWorkingCopyBackendResult SavedFile(std::uint64_t version, std::optional<EditorDocumentIdentity> identity)
{
	if (!identity) return {};
	return { EEditorWorkingCopyBackendStatus::Succeeded, version, std::move(identity) };
}

} // namespace

struct CEditDocWorkingCopyBackend::PreparedRevert {
	explicit PreparedRevert(CEditDoc& doc)
		: path(doc.m_cDocFile.GetFilePath())
		, originalFile(doc.m_cDocFile.CaptureFileInfo())
		, revision(doc.m_cDocLineMgr.GetTextRevision())
		, generation(doc.m_cLayoutMgr.GetLayoutGeneration())
		, originalDirty(doc.m_cDocEditor.IsModified())
		, originalEol(doc.m_cDocEditor.GetNewLineCode().GetType())
		, reader(doc.m_cDocType.GetDocumentAttribute().Encoding())
	{
		lines.SetMemoryResource(doc.m_cDocLineMgr.GetMemoryResource());
	}

	bool Matches(CEditDoc& doc) const noexcept
	{
		return !doc.m_cDocLineMgr.IsMutating() && !HasPendingEdits(doc.m_cDocEditor) &&
			revision == doc.m_cDocLineMgr.GetTextRevision() &&
			generation == doc.m_cLayoutMgr.GetLayoutGeneration() &&
			lines.GetMemoryResource() == doc.m_cDocLineMgr.GetMemoryResource() &&
			originalDirty == doc.m_cDocEditor.IsModified() &&
			originalEol == doc.m_cDocEditor.GetNewLineCode().GetType() &&
			originalFile.Matches(doc.m_cDocFile.CaptureFileInfo()) &&
			path == std::wstring_view(doc.m_cDocFile.GetFilePath());
	}

	bool Load(CEditDoc& doc, ECodeType encoding)
	{
		bool bom = false;
		FILETIME write{};
		if (encoding == CODE_AUTODETECT ||
			reader.FileOpen(path.c_str(), sizeof(void*) == 8, encoding,
				legacy::shareddata::RequireSharedDataCapabilities().Settings().AutoMimeDecode(), &bom,
				CFileLoad::OpenMode::StableSnapshot) != encoding ||
			!reader.GetFileTime(nullptr, nullptr, &write)) return false;
		file.SetCodeSet(encoding, bom);
		file.SetFileTime(write);
		CDocEditAgent append(&lines);
		CNativeW line;
		CEol end;
		for (;;) {
			const auto status = reader.ReadLine(&line, &end);
			if (status == RESULT_FAILURE) break; // StableSnapshot throws on decoding errors.
			if (status != RESULT_COMPLETE) return false;
			append.AddLineStrXMove(&line);
		}
		const auto& defaults = doc.m_cDocType.GetDocumentAttribute().Encoding();
		eol = defaults.EolFor(encoding);
		if (const auto* first = lines.GetDocLineTop(); first && first->GetEol().IsValid()) {
			eol = first->GetEol().GetType();
		}
		return doc.m_cDocLineMgr.PrepareRevertLines(lines) &&
			doc.m_cLayoutMgr.PrepareRevertLayout(layout, lines) && Matches(doc);
	}

	void Exchange(CEditDoc& doc) noexcept
	{
		doc.m_cDocLineMgr.SwapRevertLines(lines);
		doc.m_cLayoutMgr.SwapRevertLayout(layout);
		doc.m_cDocEditor.SwapRevertState(history, eol, dirty);
		doc.m_cDocFile.SwapRevertFileInfo(file);
		applied = !applied;
	}

	[[nodiscard]] bool IsApplied() const noexcept { return applied; }

private:
	const std::wstring path;
	const SFileInfo originalFile;
	const std::uint64_t revision;
	const std::uint64_t generation;
	const bool originalDirty;
	const EEolType originalEol;
	// Retain the read lease through the Core decision. Destroy each layout
	// before releasing the logical lines referenced by its nodes.
	CFileLoad reader;
	CDocLineMgr lines;
	CLayoutMgr layout;
	COpeBuf history;
	SFileInfo file;
	EEolType eol = EEolType::none;
	bool dirty = false;
	bool applied = false;
};

CEditDocWorkingCopyBackend::CEditDocWorkingCopyBackend(CEditDoc& document, IDocSaveInteraction& saveInteraction) noexcept
	: m_document(document), m_saveInteraction(saveInteraction)
{
}

CEditDocWorkingCopyBackend::~CEditDocWorkingCopyBackend()
{
	if (m_revert) RollbackPreparedRevert(EditorWorkingCopyRevertTransaction{ m_revertSequence });
}

EditorWorkingCopyBackendResult CEditDocWorkingCopyBackend::Save(const EditorWorkingCopyBackendRequest& request)
{
	if (m_document.IsRemoteDocument() || IsRemoteResource(request.identity)) {
		return { EEditorWorkingCopyBackendStatus::Unsupported, 0 };
	}
	if (!request.identity.IsValid()) {
		return { EEditorWorkingCopyBackendStatus::Failed, 0 };
	}

	return SaveWithFeedback(m_saveInteraction, request, [&] {
		if (!m_document.m_cDocFileOperation.FileSave(m_saveInteraction)) {
			return FromLegacyResult(m_document.m_cDocFileOperation.GetLastSaveResult(), request.version);
		}
		return SavedFile(request.version, CurrentFileIdentity());
	});
}

EditorWorkingCopyBackendResult CEditDocWorkingCopyBackend::SaveAs(const EditorWorkingCopySaveAsBackendRequest& request)
{
	if (m_document.IsRemoteDocument() || IsRemoteResource(request.source.identity)
		|| (request.targetIdentity && IsRemoteResource(*request.targetIdentity))) {
		return { EEditorWorkingCopyBackendStatus::Unsupported, 0 };
	}
	if (!request.source.identity.IsValid()) {
		return { EEditorWorkingCopyBackendStatus::Failed, 0 };
	}

	const auto& options = request.source.saveOptions;
	const auto encoding = ToLegacyEncoding(options.encodingId);
	if (!encoding) return {};
	const auto lineEnding = ToLegacyLineEnding(options.lineEnding);
	return SaveWithFeedback(m_saveInteraction, request.source, [&]() -> EditorWorkingCopyBackendResult {
		std::wstring path;
		if (request.targetIdentity) {
			const auto& target = *request.targetIdentity;
			if (!target.IsValid() || !target.Resource() || target.OpaqueId()) return {};
			auto targetPath = target.Resource()->ToWindowsPath();
			if (!targetPath) return {};
			path = std::move(targetPath).TakeValue();
		} else if (!options.suggestedTarget.empty() && !Utf8ToWideStrict(options.suggestedTarget, path)) {
			return {};
		}
		const bool selectTarget = !request.targetIdentity;
		if (!m_document.m_cDocFileOperation.FileSaveAs(m_saveInteraction,
			selectTarget && path.empty() ? nullptr : path.c_str(), *encoding, lineEnding, selectTarget)) {
			return FromLegacyResult(m_document.m_cDocFileOperation.GetLastSaveResult(), request.source.version);
		}
		return SavedFile(request.source.version, CurrentFileIdentity());
	});
}

EditorWorkingCopyBackendRevertPrepareResult CEditDocWorkingCopyBackend::PrepareRevert(const EditorWorkingCopyBackendRequest& request)
{
	if (m_document.IsRemoteDocument() || IsRemoteResource(request.identity)
		|| !request.identity.Resource() || request.identity.OpaqueId()) {
		return { { EEditorWorkingCopyBackendStatus::Unsupported, 0 }, {} };
	}
	constexpr auto maximum = (std::numeric_limits<std::uint64_t>::max)();
	if (m_revert || m_revertSequence == maximum || request.version == maximum ||
		HasPendingEdits(m_document.m_cDocEditor) || m_document.m_cDocLineMgr.IsMutating() ||
		m_document.m_cLayoutMgr.GetLayoutGeneration() == maximum) return {};
	return platform::foundation::CallbackBoundary::Invoke([&]() -> EditorWorkingCopyBackendRevertPrepareResult {
		const auto current = CurrentFileIdentity();
		if (!current || !request.identity.IsValid() ||
			!platform::uri::UriIdentityService::IsEqual(*request.identity.Resource(), *current->Resource())) return {};
		const auto overrideEncoding = ToLegacyEncoding(request.revertEncodingId);
		if (!overrideEncoding) return {};
		const auto encoding = request.revertEncodingId ? *overrideEncoding : m_document.m_cDocFile.GetLoadedCodeSet();
		auto stage = std::make_unique<PreparedRevert>(m_document);
		if (!stage->Load(m_document, encoding)) return {};
		m_revert = std::move(stage);
		return {
			{ EEditorWorkingCopyBackendStatus::Succeeded, request.version + 1 },
			EditorWorkingCopyRevertTransaction{ ++m_revertSequence },
		};
	}, [&]() -> EditorWorkingCopyBackendRevertPrepareResult {
		return {};
	});
}

EEditorWorkingCopyBackendRevertApplyStatus CEditDocWorkingCopyBackend::ApplyPreparedRevert(
	EditorWorkingCopyRevertTransaction transaction) noexcept
{
	using Status = EEditorWorkingCopyBackendRevertApplyStatus;
	if (!m_revert || transaction.value != m_revertSequence || m_revert->IsApplied()) return Status::NotPrepared;
	if (!m_revert->Matches(m_document)) return Status::TargetChanged;
	m_revert->Exchange(m_document);
	return Status::Applied;
}

void CEditDocWorkingCopyBackend::FinalizePreparedRevert(EditorWorkingCopyRevertTransaction transaction) noexcept
{
	if (m_revert && transaction.value == m_revertSequence && m_revert->IsApplied()) m_revert.reset();
}

void CEditDocWorkingCopyBackend::RollbackPreparedRevert(EditorWorkingCopyRevertTransaction transaction) noexcept
{
	if (!m_revert || transaction.value != m_revertSequence) return;
	if (m_revert->IsApplied()) m_revert->Exchange(m_document);
	m_revert.reset();
}

EditorWorkingCopyBackendResult CEditDocWorkingCopyBackend::PrepareClose(const EditorWorkingCopyBackendRequest& request)
{
	if (!request.identity.IsValid()) {
		return { EEditorWorkingCopyBackendStatus::Failed, 0 };
	}

	return platform::foundation::CallbackBoundary::Invoke([&]() -> EditorWorkingCopyBackendResult {
		if (m_document.m_cDocFileOperation.PrepareFileClose(request.suppressCloseConfirmation)) {
			return { EEditorWorkingCopyBackendStatus::Succeeded, request.version };
		}
		return FromLegacyResult(m_document.m_cDocFileOperation.GetLastCloseResult(), request.version);
	}, []() noexcept { return EditorWorkingCopyBackendResult{}; });
}

void CEditDocWorkingCopyBackend::CommitClose(const EditorWorkingCopyBackendRequest& request) noexcept
{
	// CDocFileOperation contains the best-effort per-step isolation. Keep a final guard here because
	// the IEditorWorkingCopyBackend contract guarantees no exception after the core close commits.
	(void)platform::foundation::CallbackBoundary::Try([&] {
		m_document.m_cDocFileOperation.CommitFileClose(
			request.closeDisposition == EEditorWorkingCopyCloseDisposition::InitializeEmptyDocument);
	});
}

std::optional<EditorDocumentIdentity> CEditDocWorkingCopyBackend::CurrentFileIdentity() const
{
	const auto& file = m_document.m_cDocFile;
	if (!file.GetFilePathClass().IsValidPath()) return std::nullopt;
	auto uri = platform::uri::Uri::FromWindowsPath(file.GetFilePath());
	if (!uri) return std::nullopt;
	return EditorDocumentIdentity::FromResource(std::move(uri).TakeValue());
}

EditorWorkingCopyBackendResult CEditDocWorkingCopyBackend::FromLegacyResult(EDocFileOperationResult result,
	std::uint64_t successfulVersion) noexcept
{
	switch (result) {
	case EDocFileOperationResult::Succeeded:
		return { EEditorWorkingCopyBackendStatus::Succeeded, successfulVersion };
	case EDocFileOperationResult::Cancelled:
		return { EEditorWorkingCopyBackendStatus::Cancelled, 0 };
	case EDocFileOperationResult::Failed:
	default:
		return { EEditorWorkingCopyBackendStatus::Failed, 0 };
	}
}

std::optional<ECodeType> CEditDocWorkingCopyBackend::ToLegacyEncoding(const std::optional<std::string>& encodingId) noexcept
{
	if (!encodingId) return CODE_NONE;
	if (*encodingId == "shift_jis") return CODE_SJIS;
	if (*encodingId == "iso-2022-jp") return CODE_JIS;
	if (*encodingId == "euc-jp") return CODE_EUC;
	if (*encodingId == "utf-16le") return CODE_UTF16LE;
	if (*encodingId == "utf-16be") return CODE_UTF16BE;
	if (*encodingId == "utf-8") return CODE_UTF8;
	if (*encodingId == "utf-7") return CODE_UTF7;
	if (*encodingId == "cesu-8") return CODE_CESU8;
	if (*encodingId == "windows-1252") return CODE_LATIN1;
	return std::nullopt;
}

EEolType CEditDocWorkingCopyBackend::ToLegacyLineEnding(EEditorWorkingCopyLineEnding lineEnding) noexcept
{
	switch (lineEnding) {
	case EEditorWorkingCopyLineEnding::CrLf: return EEolType::cr_and_lf;
	case EEditorWorkingCopyLineEnding::Lf: return EEolType::line_feed;
	case EEditorWorkingCopyLineEnding::Cr: return EEolType::carriage_return;
	case EEditorWorkingCopyLineEnding::Preserve:
	default: return EEolType::none;
	}
}

bool CEditDocWorkingCopyBackend::Utf8ToWideStrict(const std::string& value, std::wstring& converted) noexcept
{
	if (value.empty() || value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) return false;
	const auto length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
	if (length <= 0) return false;
	try {
		std::wstring candidate(static_cast<std::size_t>(length), L'\0');
		if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
			candidate.data(), length) != length) return false;
		converted.swap(candidate);
		return true;
	} catch (const std::bad_alloc&) {
		return false;
	} catch (const std::length_error&) {
		return false;
	}
}

} // namespace workbench::editor
