/*!	@file
	@brief マクロエンジン

	@author genta
	@date 2002.4.29
*/
/*
	Copyright (C) 2002, genta
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "StdAfx.h"
#include "CMacroManagerBase.h"
#include "view/CEditView.h"
#include "cmd/CViewCommander_inline.h"
#include "cmd/COpeBlk.h"

#include "window/CEditWnd.h"
#include <sakura/foundation/CallbackBoundary.h>
#include <exception>

bool CMacroManagerBase::InvokeInView(CEditView& view, const std::function<bool()>& invoke)
{
	// The frame owns all of its split views for the lifetime of this synchronous
	// command. A callback can activate a different pane or re-enter this manager.
	class RestoreDrawing final {
	public:
		explicit RestoreDrawing(CEditView& active)
			: m_frame(active.Frame()), m_enabled(active.GetDrawSwitch()) {}
		RestoreDrawing(const RestoreDrawing&) = delete;
		RestoreDrawing& operator=(const RestoreDrawing&) = delete;
		~RestoreDrawing() { m_frame.SetDrawSwitchOfAllViews(m_enabled); }

	private:
		CEditWnd& m_frame;
		const bool m_enabled;
	};
	const RestoreDrawing drawing(view);

	auto& commander = view.GetCommander();
	const auto* const before = commander.GetOpeBlk();
	const int depth = before ? before->GetRefCount() : 0;

	// Finishing an operation may allocate. Do it outside a destructor, after
	// unwinding the callback, then propagate the callback's original exception.
	bool result = false;
	const auto failure = platform::foundation::CallbackBoundary::Invoke([&] {
		result = invoke();
		return std::exception_ptr{};
	}, []() noexcept { return std::current_exception(); });

	if (depth > 0) {
		commander.EnsureOpeBlk().SetRefCount(depth);
	} else if (auto* const current = commander.GetOpeBlk()) {
		current->SetRefCount(1);
		view.SetUndoBuffer();
	}
	if (failure) std::rethrow_exception(failure);
	return result;
}

// CMacroManagerBase
//	デフォルトのコンストラクタ・デストラクタ

CMacroManagerBase::CMacroManagerBase()
 : m_nReady( false )
{}

CMacroManagerBase::~CMacroManagerBase()
{}

void CMacroManagerBase::ExecKeyMacro2( class CEditView* pcEditView, int flags )
{
	if (!pcEditView) return;
	InvokeInView(*pcEditView, [&] { return ExecKeyMacro(pcEditView, flags); });
}
