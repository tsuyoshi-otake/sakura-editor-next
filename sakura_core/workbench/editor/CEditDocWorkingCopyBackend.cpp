/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/

#include "StdAfx.h"
#include "workbench/editor/CEditDocWorkingCopyBackend.h"

#include "CEditApp.h"
#include "basis/CEol.h"
#include "charset/charset.h"
#include "cmd/COpeBlk.h"
#include "doc/CEditDoc.h"
#include "doc/logic/CDocLine.h"
#include "io/CFileLoad.h"
#include <sakura/uri/UriIdentity.h>
#include <limits>
#include <string_view>

namespace workbench::editor {

namespace {

bool IsRemoteResource(const EditorDocumentIdentity& identity) noexcept
{
	return identity.resource && identity.resource->Scheme() == L"vscode-remote";
}

// A legacy reopen command is dispatched inside one empty operation block.
// It remains owned by the commander, which releases it on return.
bool HasPendingEdits(const CDocEditor& editor) noexcept
{
	const auto* block = editor.m_pcOpeBlk;
	return block && (block->GetNum() != 0 || block->GetRefCount() != 1);
}

class SoundMuteGuard final {
public:
	explicit SoundMuteGuard(bool active) noexcept
		: m_active(active)
	{
		if (m_active) CEditApp::getInstance()->m_cSoundSet.MuteOn();
	}
	~SoundMuteGuard()
	{
		if (m_active) CEditApp::getInstance()->m_cSoundSet.MuteOff();
	}
	SoundMuteGuard(const SoundMuteGuard&) = delete;
	SoundMuteGuard& operator=(const SoundMuteGuard&) = delete;

private:
	bool m_active = false;
};

} // namespace

struct CEditDocWorkingCopyBackend::PreparedRevert {
	explicit PreparedRevert(CEditDoc& doc)
		: path(doc.m_cDocFile.GetFilePath())
		, originalFile(doc.m_cDocFile.m_sFileInfo)
		, revision(doc.m_cDocLineMgr.GetTextRevision())
		, generation(doc.m_cLayoutMgr.GetLayoutGeneration())
		, originalDirty(doc.m_cDocEditor.IsModified())
		, originalEol(doc.m_cDocEditor.GetNewLineCode().GetType())
		, reader(doc.m_cDocType.GetDocumentAttribute().m_encoding)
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
			originalFile.Matches(doc.m_cDocFile.m_sFileInfo) &&
			path == std::wstring_view(doc.m_cDocFile.GetFilePath());
	}

	bool Load(CEditDoc& doc, ECodeType encoding)
	{
		bool bom = false;
		FILETIME write{};
		if (encoding == CODE_AUTODETECT ||
			reader.FileOpen(path.c_str(), sizeof(void*) == 8, encoding,
				GetDllShareData().m_Common.m_sFile.GetAutoMIMEdecode(), &bom,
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
		const auto& defaults = doc.m_cDocType.GetDocumentAttribute().m_encoding;
		eol = encoding == defaults.m_eDefaultCodetype ? defaults.m_eDefaultEoltype : EEolType::cr_and_lf;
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
		doc.m_cDocEditor.m_cOpeBuf.SwapRevertHistory(history);
		std::swap(doc.m_cDocFile.m_sFileInfo, file);
		doc.m_cDocEditor.SetNewLineCode(applied ? originalEol : eol);
		doc.m_cDocEditor.SetModified(applied && originalDirty, false);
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
	bool applied = false;
};

CEditDocWorkingCopyBackend::CEditDocWorkingCopyBackend(CEditDoc& document) noexcept
	: m_document(document)
{
}

CEditDocWorkingCopyBackend::~CEditDocWorkingCopyBackend()
{
	if (m_revert) RollbackPreparedRevert({ m_revertSequence });
}

EditorWorkingCopyBackendResult CEditDocWorkingCopyBackend::Save(const EditorWorkingCopyBackendRequest& request)
{
	if (m_document.IsRemoteDocument() || IsRemoteResource(request.identity)) {
		return { .status = EEditorWorkingCopyBackendStatus::Unsupported };
	}
	if (!request.identity.IsValid()) {
		return { .status = EEditorWorkingCopyBackendStatus::Failed };
	}

	try {
		SoundMuteGuard feedback(request.saveOptions.suppressFeedback);
		if (m_document.m_cDocFileOperation.FileSave()) {
			auto resultingIdentity = CurrentFileIdentity();
			if (!resultingIdentity) return { .status = EEditorWorkingCopyBackendStatus::Failed };
			return {
				.status = EEditorWorkingCopyBackendStatus::Succeeded,
				.successfulVersion = request.version,
				.resultingIdentity = std::move(resultingIdentity),
			};
		}
		return FromLegacyResult(m_document.m_cDocFileOperation.GetLastSaveResult(), request.version);
	}
	catch (...) {
		return { .status = EEditorWorkingCopyBackendStatus::Failed };
	}
}

EditorWorkingCopyBackendResult CEditDocWorkingCopyBackend::SaveAs(const EditorWorkingCopySaveAsBackendRequest& request)
{
	if (m_document.IsRemoteDocument() || IsRemoteResource(request.source.identity)
		|| (request.targetIdentity && IsRemoteResource(*request.targetIdentity))) {
		return { .status = EEditorWorkingCopyBackendStatus::Unsupported };
	}
	if (!request.source.identity.IsValid()) {
		return { .status = EEditorWorkingCopyBackendStatus::Failed };
	}

	try {
		const auto encoding = ToLegacyEncoding(request.source.saveOptions.encodingId);
		if (!encoding) return { .status = EEditorWorkingCopyBackendStatus::Failed };
		const auto lineEnding = ToLegacyLineEnding(request.source.saveOptions.lineEnding);
		bool saved = false;
		SoundMuteGuard feedback(request.source.saveOptions.suppressFeedback);
		if (request.targetIdentity) {
			const auto& target = *request.targetIdentity;
			if (!target.IsValid() || !target.resource || target.opaqueId) {
				return { .status = EEditorWorkingCopyBackendStatus::Failed };
			}
			auto targetPath = target.resource->ToWindowsPath();
			if (!targetPath) return { .status = EEditorWorkingCopyBackendStatus::Failed };
			saved = m_document.m_cDocFileOperation.FileSaveAs(
				targetPath.value->c_str(), *encoding, lineEnding, false);
		}
		else {
			std::wstring suggestedTarget;
			if (!request.source.saveOptions.suggestedTarget.empty()
				&& !Utf8ToWideStrict(request.source.saveOptions.suggestedTarget, suggestedTarget)) {
				return { .status = EEditorWorkingCopyBackendStatus::Failed };
			}
			saved = m_document.m_cDocFileOperation.FileSaveAs(
				suggestedTarget.empty() ? nullptr : suggestedTarget.c_str(), *encoding, lineEnding, true);
		}

		if (!saved) {
			return FromLegacyResult(m_document.m_cDocFileOperation.GetLastSaveResult(), request.source.version);
		}

		auto resultingIdentity = CurrentFileIdentity();
		if (!resultingIdentity) return { .status = EEditorWorkingCopyBackendStatus::Failed };
		return {
			.status = EEditorWorkingCopyBackendStatus::Succeeded,
			.successfulVersion = request.source.version,
			.resultingIdentity = std::move(resultingIdentity),
		};
	}
	catch (...) {
		return { .status = EEditorWorkingCopyBackendStatus::Failed };
	}
}

EditorWorkingCopyBackendRevertPrepareResult CEditDocWorkingCopyBackend::PrepareRevert(const EditorWorkingCopyBackendRequest& request)
{
	if (m_document.IsRemoteDocument() || IsRemoteResource(request.identity)
		|| !request.identity.resource || request.identity.opaqueId) {
		return { .result = { .status = EEditorWorkingCopyBackendStatus::Unsupported } };
	}
	constexpr auto maximum = (std::numeric_limits<std::uint64_t>::max)();
	if (m_revert || m_revertSequence == maximum || request.version == maximum ||
		HasPendingEdits(m_document.m_cDocEditor) || m_document.m_cDocLineMgr.IsMutating() ||
		m_document.m_cLayoutMgr.GetLayoutGeneration() == maximum) return {};
	try {
		const auto current = CurrentFileIdentity();
		if (!current || !request.identity.IsValid() ||
			!platform::uri::UriIdentityService::IsEqual(*request.identity.resource, *current->resource)) return {};
		const auto overrideEncoding = ToLegacyEncoding(request.revertEncodingId);
		if (!overrideEncoding) return {};
		const auto encoding = request.revertEncodingId ? *overrideEncoding : m_document.m_cDocFile.GetLoadedCodeSet();
		auto stage = std::make_unique<PreparedRevert>(m_document);
		if (!stage->Load(m_document, encoding)) return {};
		m_revert = std::move(stage);
		return {
			.result = { .status = EEditorWorkingCopyBackendStatus::Succeeded, .successfulVersion = request.version + 1 },
			.transaction = { ++m_revertSequence },
		};
	}
	catch (...) {
		return {};
	}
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
		return { .status = EEditorWorkingCopyBackendStatus::Failed };
	}

	try {
		if (m_document.m_cDocFileOperation.PrepareFileClose(request.suppressCloseConfirmation)) {
			return { .status = EEditorWorkingCopyBackendStatus::Succeeded, .successfulVersion = request.version };
		}
		return FromLegacyResult(m_document.m_cDocFileOperation.GetLastCloseResult(), request.version);
	}
	catch (...) {
		return { .status = EEditorWorkingCopyBackendStatus::Failed };
	}
}

void CEditDocWorkingCopyBackend::CommitClose(const EditorWorkingCopyBackendRequest& request) noexcept
{
	// CDocFileOperation contains the best-effort per-step isolation. Keep a final guard here because
	// the IEditorWorkingCopyBackend contract guarantees no exception after the core close commits.
	try {
		m_document.m_cDocFileOperation.CommitFileClose(
			request.closeDisposition == EEditorWorkingCopyCloseDisposition::InitializeEmptyDocument);
	}
	catch (...) {
	}
}

std::optional<EditorDocumentIdentity> CEditDocWorkingCopyBackend::CurrentFileIdentity() const
{
	const auto& file = m_document.m_cDocFile;
	if (!file.GetFilePathClass().IsValidPath()) return std::nullopt;
	auto uri = platform::uri::Uri::FromWindowsPath(file.GetFilePath());
	if (!uri) return std::nullopt;
	return EditorDocumentIdentity{ .resource = std::move(*uri.value) };
}

EditorWorkingCopyBackendResult CEditDocWorkingCopyBackend::FromLegacyResult(EDocFileOperationResult result,
	std::uint64_t successfulVersion) noexcept
{
	switch (result) {
	case EDocFileOperationResult::Succeeded:
		return { .status = EEditorWorkingCopyBackendStatus::Succeeded, .successfulVersion = successfulVersion };
	case EDocFileOperationResult::Cancelled:
		return { .status = EEditorWorkingCopyBackendStatus::Cancelled };
	case EDocFileOperationResult::Failed:
	default:
		return { .status = EEditorWorkingCopyBackendStatus::Failed };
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
		converted.resize(static_cast<std::size_t>(length));
	} catch (...) {
		return false;
	}
	return ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
		converted.data(), length) == length;
}

} // namespace workbench::editor
