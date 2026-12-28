/*! @file */
/*
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "CVisualProgress.h"
#include "CWaitCursor.h"
#include "window/CEditWnd.h"
#include "doc/CEditDoc.h"
#include "apiwrap/CommonControl.h"

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//               コンストラクタ・デストラクタ                  //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

CVisualProgress::CVisualProgress()
{
}

CVisualProgress::~CVisualProgress() = default;

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        ロード前後                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

void CVisualProgress::OnBeforeLoad([[maybe_unused]] SLoadInfo* sLoadInfo)
{
	Begin(m_loading);
}

void CVisualProgress::OnAfterLoad([[maybe_unused]] const SLoadInfo& sLoadInfo)
{
	End(m_loading);
}

ELoadFinalizationStatus CVisualProgress::OnFinalLoad(ELoadResult)
{
	// A thrown read or listener skips OnAfterLoad. A completed load has already
	// released its progress indication and must leave any subsequent save alone.
	End(m_loading);
	return ELoadFinalizationStatus::Succeeded;
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                        セーブ前後                           //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

void CVisualProgress::OnBeforeSave([[maybe_unused]] const SSaveInfo& sSaveInfo)
{
	Begin(m_saving);
}

void CVisualProgress::OnFinalSave([[maybe_unused]] ESaveResult eSaveResult)
{
	End(m_saving);
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //
//                      プログレス受信                         //
// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- //

void CVisualProgress::OnProgress(int nPer)
{
	const auto* const owner = FindOwner();
	if (!owner) return;
	const auto control = owner->m_cStatusBar.GetProgressHwnd();
	if (!control || (FileOperationActive() && control != m_control)) return;
	// A standalone layout may also publish progress without a file operation.
	if (control != m_control) {
		m_control = control;
		m_lastPercent = -1;
	}
	if (m_lastPercent == nPer) return;
	m_lastPercent = nPer;
	// 2013.06.10 Moca Vista/7等でプログレスバーがアニメーションで遅れる対策
	ApiWrap::Progress_SetPos(control, nPer + 1);
	if (control == m_control && StillOwnsControl(owner, control) && m_lastPercent == nPer) {
		ApiWrap::Progress_SetPos(control, nPer);
	}
}

CEditWnd* CVisualProgress::FindOwner() const noexcept
{
	const auto* const doc = GetListeningDoc();
	return doc ? doc->FindEditorWindow() : nullptr;
}

// Every synchronous update can close or replace the document window.
// Reacquire the owner before inspecting the native control.
bool CVisualProgress::StillOwnsControl(const CEditWnd* expected, cxx::WindowMessage::Handle control) const noexcept
{
	const auto* const current = FindOwner();
	return current && current == expected && current->m_cStatusBar.GetProgressHwnd() == control;
}

void CVisualProgress::Begin(bool& active)
{
	if (active) return;
	active = true;
	if (m_pcWaitCursor) return;
	const auto* const owner = FindOwner();
	if (!owner) return;
	m_lastPercent = -1;
	m_control = owner->m_cStatusBar.GetProgressHwnd();
	m_pcWaitCursor = std::make_unique<CWaitCursor>(owner->GetHwnd());
	const auto control = m_control;
	if (!control || !StillOwnsControl(owner, control)) return;
	owner->m_cStatusBar.ShowProgressBar(true);
	ApiWrap::Progress_SetRange(control, 0, 101);
	ApiWrap::Progress_SetPos(control, 0);
}

void CVisualProgress::End(bool& active)
{
	if (!active) return;
	active = false;
	if (FileOperationActive()) return;
	const auto control = m_control;
	m_control = nullptr;
	m_lastPercent = -1;
	// Release this cursor even if the window (or progress control) has gone.
	const auto cursor = std::move(m_pcWaitCursor);
	const auto* const owner = FindOwner();
	if (!control || !owner || owner->m_cStatusBar.GetProgressHwnd() != control) return;
	ApiWrap::Progress_SetPos(control, 0);
	// The synchronous control message may have started another load or save.
	if (!FileOperationActive() && StillOwnsControl(owner, control)) {
		owner->m_cStatusBar.ShowProgressBar(false);
	}
}
