/*! @file */
/*
	Copyright (C) 2021-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "cxx/WindowMessage.hpp"
#include <array>
#include <cstddef>
#include <cstring>
#include <functional>
#include <future>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <Windows.h>
#include <CommCtrl.h>
#include <ShlObj.h>

#include "basis/CEol.h"
#include "mem/CNativeW.h"
#include "_os/CClipboard.h"
#include "_os/CDropTarget.h"
#include "util/os.h"
#include "config/system_constants.h"
#include "view/CEditView.h"
#include "env/ShareDataTestSuite.hpp"
#include "window/EditorTestSuite.hpp"

#include "cxx/com_pointer.hpp"

#include "testing/HResultEq.hpp"

using ::testing::_;
using ::testing::Invoke;
using ::testing::Return;

using namespace std::literals::string_literals;
using namespace std::literals::string_view_literals;

// Matching is observational. Only the mock's successful publication action
// can take ownership of the memory supplied by CClipboard.
template<class Storage>
class BorrowedClipboardData final : public Storage {
public:
	explicit BorrowedClipboardData(HGLOBAL value) : Storage(value) {}
	~BorrowedClipboardData() { (void)this->release(); }
};

// グローバルメモリに書き込まれた特定の Unicode 文字列にマッチする述語関数
MATCHER_P(WideStringInGlobalMemory, expected_string, "") {
	BorrowedClipboardData<cxx::GlobalWString> actual{ arg };
	return ::testing::ExplainMatchResult(::testing::Eq(expected_string), actual.wstring(), result_listener);
}

// グローバルメモリに書き込まれた特定の ANSI 文字列にマッチする述語関数
MATCHER_P(AnsiStringInGlobalMemory, expected_string, "") {
	BorrowedClipboardData<cxx::GlobalString> actual{ arg };
	return ::testing::ExplainMatchResult(::testing::Eq(expected_string), actual.string(), result_listener);
}

// グローバルメモリに書き込まれたサクラ独自形式データにマッチする述語関数
MATCHER_P(SakuraFormatInGlobalMemory, expected_string, "") {
	BorrowedClipboardData<cxx::GlobalSakura> actual{ arg };
	return ::testing::ExplainMatchResult(::testing::Eq(expected_string), actual.wstring(), result_listener);
}

// グローバルメモリに書き込まれた特定のバイト値にマッチする述語関数
MATCHER_P(ByteValueInGlobalMemory, value, "") {
	BorrowedClipboardData<cxx::GlobalData<BYTE>> actual{ arg };
	return ::testing::ExplainMatchResult(::testing::Eq(value), actual.value(), result_listener);
}

// グローバルメモリに書き込まれた特定のバイト列にマッチする述語関数
MATCHER_P(BytesInGlobalMemory, expected, "") {
	BorrowedClipboardData<cxx::GlobalData<BYTE>> mem{ arg };
	// GlobalSize can include alignment padding beyond the requested payload.
	const auto actual = mem.data();
	if (actual.size() < expected.size()) {
		*result_listener << "only " << actual.size() << " bytes";
		return false;
	}
	return ::testing::ExplainMatchResult(::testing::ElementsAreArray(expected),
		std::span(actual).first(expected.size()), result_listener);
}

TEST(ClipboardText, RejectsInvalidInputBeforeOpeningTheClipboard)
{
	EXPECT_FALSE(SetClipboardText(nullptr, nullptr, 1));
	EXPECT_FALSE(SetClipboardText(nullptr, L"x", -1));
}

struct MockCClipboard : public CClipboard {
	MOCK_CONST_METHOD1(OpenClipboard, BOOL (cxx::WindowMessage::Handle));
	MOCK_CONST_METHOD0(CloseClipboard, BOOL ());
	MOCK_CONST_METHOD2(SetClipboardData, HANDLE (UINT, HANDLE));
	MOCK_CONST_METHOD1(GetClipboardData, HANDLE (UINT));
	MOCK_CONST_METHOD0(EmptyClipboard, BOOL ());
	MOCK_CONST_METHOD1(IsClipboardFormatAvailable, BOOL (UINT));
	MOCK_CONST_METHOD1(EnumClipboardFormats, UINT (UINT));
	MOCK_CONST_METHOD2(GlobalAlloc, HGLOBAL (UINT, SIZE_T));
	MOCK_CONST_METHOD1(GlobalLock, LPVOID (HGLOBAL));

	explicit MockCClipboard(bool openStatus = true)
		: CClipboard(openStatus)
	{
		ON_CALL(*this, OpenClipboard(_)).WillByDefault(Return(TRUE));
		ON_CALL(*this, CloseClipboard()).WillByDefault(Return(TRUE));
		ON_CALL(*this, GlobalAlloc(_, _)).WillByDefault(&::GlobalAlloc);
		ON_CALL(*this, GlobalLock(_)).WillByDefault(&::GlobalLock);
		ON_CALL(*this, SetClipboardData(_, _)).WillByDefault([this](UINT, HANDLE data) {
			m_published.emplace_back(data);
			return data;
		});
	}

private:
	std::vector<cxx::GlobalMemory> m_published;
};

namespace {

class MediumReleaseCounter final : public IUnknown {
private:
	ULONG references = 1;
	unsigned releaseCalls = 0;
public:
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** result) override {
		if (result) *result = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
	ULONG STDMETHODCALLTYPE Release() override { ++releaseCalls; return --references; }
	ULONG References() const { return references; }
	unsigned ReleaseCalls() const { return releaseCalls; }
};

class SharedMediumDataObject final : public CDataObject {
public:
	SharedMediumDataObject(HGLOBAL memory, MediumReleaseCounter& owner)
		: CDataObject(nullptr, 0, FALSE), memory(memory), owner(owner) {}
	HRESULT STDMETHODCALLTYPE GetData(LPFORMATETC, LPSTGMEDIUM medium) override {
		medium->tymed = TYMED_HGLOBAL;
		medium->hGlobal = memory;
		medium->pUnkForRelease = &owner;
		owner.AddRef();
		return S_OK;
	}
private:
	HGLOBAL memory;
	MediumReleaseCounter& owner;
};

class OwnedMediumDataObject final : public CDataObject {
public:
	OwnedMediumDataObject(CLIPFORMAT format, HGLOBAL data)
		: CDataObject(nullptr, 0, FALSE), format(format), memory(data) {}
	HRESULT STDMETHODCALLTYPE QueryGetData(LPFORMATETC requested) override {
		return requested != nullptr && requested->cfFormat == format ? S_OK : DV_E_FORMATETC;
	}
	HRESULT STDMETHODCALLTYPE GetData(LPFORMATETC requested, LPSTGMEDIUM medium) override {
		if (QueryGetData(requested) != S_OK || medium == nullptr || !memory.Get()) return E_INVALIDARG;
		medium->tymed = TYMED_HGLOBAL;
		medium->hGlobal = memory.release();
		medium->pUnkForRelease = nullptr;
		return S_OK;
	}
private:
	CLIPFORMAT format;
	cxx::GlobalMemory memory;
};

class StreamMediumDataObject final : public CDataObject {
public:
	explicit StreamMediumDataObject(IStream* stream)
		: CDataObject(nullptr, 0, FALSE), stream(stream) {}
	HRESULT STDMETHODCALLTYPE GetData(LPFORMATETC, LPSTGMEDIUM medium) override {
		stream->AddRef();
		medium->tymed = TYMED_ISTREAM;
		medium->pstm = stream;
		medium->pUnkForRelease = nullptr;
		return S_OK;
	}
private:
	IStream* stream;
};

struct DropReceiverState {
	HGLOBAL received{};
	HGLOBAL replacement{};
};

LRESULT CALLBACK DropReceiverWindowProc(cxx::WindowMessage::Handle hwnd, UINT message, cxx::WindowMessage::Word wParam, cxx::WindowMessage::Long lParam)
{
	if (message == WM_NCCREATE) {
		const auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
		::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
	}
	if (message == WM_DROPFILES) {
		auto* state = reinterpret_cast<DropReceiverState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
		state->received = reinterpret_cast<HGLOBAL>(wParam);
		const auto size = ::GlobalSize(state->received);
		::DragFinish(static_cast<HDROP>(state->received));
		state->replacement = ::GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, size);
		return 0;
	}
	return ::DefWindowProcW(hwnd, message, wParam, lParam);
}

struct ScopedEditWindowHandle {
	explicit ScopedEditWindowHandle(CEditWnd& editor) : window(editor), previous(editor.GetHwnd()) {}
	ScopedEditWindowHandle(const ScopedEditWindowHandle&) = delete;
	ScopedEditWindowHandle& operator=(const ScopedEditWindowHandle&) = delete;
	CEditWnd& window;
	const cxx::WindowMessage::Handle previous;
	~ScopedEditWindowHandle() { window.AttachMainWindowEarly(previous); }
};

struct ClipboardDropView : ::testing::Test, window::EditorTestSuite, window::UiaTestSuite {
	static void SetUpTestSuite() { SetUpUia(); SetUpEditor(); }
	static void TearDownTestSuite() { TearDownEditor(); TearDownUia(); }
};

} // namespace

TEST_F(ClipboardDropView, NativeDragInterfacesExposeOneCallerOwnedIdentity)
{
	const auto check = [](IUnknown& object, REFIID iid) {
		EXPECT_EQ(E_POINTER, object.QueryInterface(iid, nullptr));
		void* result = nullptr;
		ASSERT_EQ(S_OK, object.QueryInterface(iid, &result));
		EXPECT_EQ(static_cast<void*>(&object), result);
		EXPECT_EQ(0UL, object.Release());
		ASSERT_EQ(S_OK, object.QueryInterface(IID_IUnknown, &result));
		EXPECT_EQ(static_cast<void*>(&object), result);
		EXPECT_EQ(0UL, object.Release());
		EXPECT_EQ(E_NOINTERFACE, object.QueryInterface(IID_IEnumFORMATETC, &result));
		EXPECT_EQ(nullptr, result);
	};

	CDropTarget target(&pcEditWnd->GetActiveView());
	CDropSource source(TRUE);
	CDataObject text(L"abc", 3, FALSE);
	check(target, IID_IDropTarget);
	check(source, IID_IDropSource);
	check(text, IID_IDataObject);

	IDropSource& drag = source;
	EXPECT_EQ(DRAGDROP_S_DROP, drag.QueryContinueDrag(FALSE, 0));
	EXPECT_EQ(DRAGDROP_S_USEDEFAULTCURSORS, drag.GiveFeedback(DROPEFFECT_COPY));
	IDataObject& data = text;
	cxx::com_pointer<IEnumFORMATETC> formats = nullptr;
	ASSERT_EQ(S_OK, data.EnumFormatEtc(DATADIR_GET, &formats));
	FORMATETC first{};
	ASSERT_EQ(S_OK, formats->Next(1, &first, nullptr));
	EXPECT_EQ(CF_UNICODETEXT, first.cfFormat);
	EXPECT_EQ(S_OK, data.QueryGetData(&first));
}

TEST_F(ClipboardDropView, TruncatedSakuraDropDoesNotModifyTheDocument)
{
	cxx::GlobalMemory memory(::GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(size_t)));
	ASSERT_NE(memory.Get(), nullptr);
	auto* header = static_cast<size_t*>(::GlobalLock(memory.Get()));
	ASSERT_NE(header, nullptr);
	*header = 1000;
	::GlobalUnlock(memory.Get());
	OwnedMediumDataObject data(CClipboard::GetSakuraFormat(), memory.release());
	const auto before = pcEditDoc->m_cDocEditor.History().GetCurrentPointer();
	DWORD effect = DROPEFFECT_COPY;
	EXPECT_EQ(E_INVALIDARG, pcEditWnd->GetActiveView().Drop(&data, 0, POINTL{}, &effect));
	EXPECT_EQ(DWORD{ DROPEFFECT_NONE }, effect);
	EXPECT_EQ(before, pcEditDoc->m_cDocEditor.History().GetCurrentPointer());
}

TEST_F(ClipboardDropView, EmptyFileDropIsRejectedAndItsMemoryReleased)
{
	const auto memory = ::GlobalAlloc(GMEM_MOVEABLE, 0);
	ASSERT_NE(memory, nullptr);
	OwnedMediumDataObject data(CF_HDROP, memory);
	DWORD effect = DROPEFFECT_LINK;
	EXPECT_EQ(E_INVALIDARG, pcEditWnd->GetActiveView().Drop(&data, 0, POINTL{}, &effect));
	EXPECT_EQ(DWORD{ DROPEFFECT_NONE }, effect);
	EXPECT_EQ(UINT{ GMEM_INVALID_HANDLE }, ::GlobalFlags(memory));
}

TEST_F(ClipboardDropView, UncreatedViewRejectsFileDropWithoutPostingThreadMessage)
{
	alignas(CEditView) std::array<std::byte, sizeof(CEditView)> storage;
	storage.fill(std::byte{0xA5});
	auto fresh = std::unique_ptr<CEditView, void(*)(CEditView*)>(
		std::construct_at(reinterpret_cast<CEditView*>(storage.data()), *pcEditWnd),
		[](CEditView* instance) { std::destroy_at(instance); });
	EXPECT_EQ(pcEditWnd, &fresh->Frame());
	ASSERT_EQ(nullptr, fresh->GetHwnd());
	EXPECT_EQ(nullptr, fresh->m_hdcCompatDC);
	EXPECT_EQ(nullptr, fresh->m_hbmpCompatBMP);
	EXPECT_EQ(nullptr, fresh->m_hbmpCompatBMPOld);
	EXPECT_EQ(-1, fresh->m_nCompatBMPWidth);
	EXPECT_EQ(-1, fresh->m_nCompatBMPHeight);
	auto& view = pcEditWnd->GetActiveView();
	ASSERT_EQ(nullptr, view.GetHwnd());
	MSG message{};
	const auto threadMessages = reinterpret_cast<cxx::WindowMessage::Handle>(INT_PTR{ -1 });
	(void)::PeekMessageW(&message, threadMessages, MYWM_DROPFILES, MYWM_DROPFILES, PM_NOREMOVE);
	const std::array files = { std::filesystem::path(L"C:\\example.txt") };
	auto original = cxx::MakeDropFiles(files);
	ASSERT_NE(original.Get(), nullptr);
	const auto source = original.Get();
	OwnedMediumDataObject data(CF_HDROP, original.release());
	EXPECT_EQ(E_FAIL, view.PostMyDropFiles(&data));
	EXPECT_EQ(UINT{ GMEM_INVALID_HANDLE }, ::GlobalFlags(source));
	const BOOL posted = ::PeekMessageW(&message, threadMessages, MYWM_DROPFILES, MYWM_DROPFILES, PM_REMOVE);
	EXPECT_FALSE(posted);
}

TEST(ClipboardDropFiles, MultiplePathsKeepOrderAndHaveADoubleTerminator)
{
	const std::array paths = { std::filesystem::path(L"C:\\first file.txt"), std::filesystem::path(L"D:\\次.txt") };
	const auto block = cxx::MakeDropFiles(paths);
	constexpr WCHAR expected[] = L"C:\\first file.txt\0D:\\次.txt\0";
	ASSERT_NE(nullptr, block.Get());
	EXPECT_TRUE(block.Lock([&](const DROPFILES* header, size_t size) {
		return header->fWide && header->pFiles == sizeof(DROPFILES)
			&& size >= sizeof(DROPFILES) + sizeof(expected)
			&& std::memcmp(header + 1, expected, sizeof(expected)) == 0;
	}));
	EXPECT_EQ(std::vector<std::filesystem::path>(paths.begin(), paths.end()), block.data());
}

TEST_F(ClipboardDropView, MenuActionTransfersDropOwnershipOnce)
{
	auto& view = pcEditWnd->GetActiveView();
	const std::array files = { std::filesystem::path(L"C:\\example.txt") };
	auto cancelled = cxx::MakeDropFiles(files);
	ASSERT_NE(cancelled.Get(), nullptr);
	const auto cancelledHandle = cancelled.Get();
	view.ExecuteFileDropMenuAction(static_cast<HDROP>(cancelled.release()), IDCANCEL);
	EXPECT_EQ(UINT{ GMEM_INVALID_HANDLE }, ::GlobalFlags(cancelledHandle));

	auto noWindow = cxx::MakeDropFiles(files);
	ASSERT_NE(noWindow.Get(), nullptr);
	const auto noWindowHandle = noWindow.Get();
	view.ExecuteFileDropMenuAction(static_cast<HDROP>(noWindow.release()), 110);
	EXPECT_EQ(UINT{ GMEM_INVALID_HANDLE }, ::GlobalFlags(noWindowHandle));

	static constexpr auto className = L"SakuraDropOwnershipTestWindow";
	WNDCLASSW windowClass{};
	windowClass.lpfnWndProc = DropReceiverWindowProc;
	windowClass.hInstance = G_AppInstance();
	windowClass.lpszClassName = className;
	const auto registered = ::RegisterClassW(&windowClass);
	ASSERT_TRUE(registered || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
	DropReceiverState state;
	using WindowHolder = cxx::ResourceHolder<&::DestroyWindow>;
	WindowHolder receiver{ ::CreateWindowExW(0, className, L"", WS_OVERLAPPED,
		0, 0, 100, 100, nullptr, nullptr, G_AppInstance(), &state) };
	ASSERT_TRUE(receiver);
	ScopedEditWindowHandle attachment{ *pcEditWnd };
	pcEditWnd->AttachMainWindowEarly(receiver.get());

	auto transferred = cxx::MakeDropFiles(files);
	ASSERT_NE(transferred.Get(), nullptr);
	const auto transferredHandle = transferred.Get();
	view.ExecuteFileDropMenuAction(static_cast<HDROP>(transferred.release()), 110);
	EXPECT_EQ(transferredHandle, state.received);
	cxx::GlobalMemory replacement(state.replacement);
	ASSERT_NE(replacement.Get(), nullptr);
	RecordProperty("drop_handle_reused", replacement.Get() == transferredHandle ? "true" : "false");
	EXPECT_NE(UINT{ GMEM_INVALID_HANDLE }, ::GlobalFlags(replacement.Get()));
}

TEST_F(ClipboardDropView, ValidFileDropPostsAnIndependentOwnedCopy)
{
	using WindowHolder = cxx::ResourceHolder<&::DestroyWindow>;
	WindowHolder parent{ ::CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED,
		0, 0, 100, 100, nullptr, nullptr, G_AppInstance(), nullptr) };
	ASSERT_TRUE(parent);
	auto& view = pcEditWnd->GetActiveView();
	ASSERT_TRUE(view.Create(parent.get(), pcEditDoc, 0, FALSE, false));
	ASSERT_NE(nullptr, view.GetHwnd());
	const std::array files = { std::filesystem::path(L"C:\\example.txt") };
	auto original = cxx::MakeDropFiles(files);
	ASSERT_NE(original.Get(), nullptr);
	const auto source = original.Get();
	OwnedMediumDataObject data(CF_HDROP, original.release());
	ASSERT_EQ(S_OK, view.PostMyDropFiles(&data));
	EXPECT_EQ(UINT{ GMEM_INVALID_HANDLE }, ::GlobalFlags(source));
	MSG message{};
	ASSERT_TRUE(::PeekMessageW(&message, view.GetHwnd(), MYWM_DROPFILES, MYWM_DROPFILES, PM_REMOVE));
	EXPECT_EQ(view.GetHwnd(), message.hwnd);
	const auto first = reinterpret_cast<HGLOBAL>(message.wParam);
	ASSERT_NE(first, nullptr);
	WCHAR path[MAX_PATH]{};
	EXPECT_EQ(1u, ::DragQueryFileW(static_cast<HDROP>(first), 0xFFFFFFFF, nullptr, 0));
	EXPECT_GT(::DragQueryFileW(static_cast<HDROP>(first), 0, path, MAX_PATH), 0u);
	EXPECT_STREQ(L"C:\\example.txt", path);

	auto another = cxx::MakeDropFiles(files);
	ASSERT_NE(another.Get(), nullptr);
	OwnedMediumDataObject pending(CF_HDROP, another.release());
	ASSERT_EQ(S_OK, view.PostMyDropFiles(&pending));
	ASSERT_TRUE(::PeekMessageW(&message, view.GetHwnd(), MYWM_DROPFILES, MYWM_DROPFILES, PM_NOREMOVE));
	const auto second = reinterpret_cast<HGLOBAL>(message.wParam);
	ASSERT_NE(first, second);
	ASSERT_NE(UINT{ GMEM_INVALID_HANDLE }, ::GlobalFlags(first));
	ASSERT_NE(UINT{ GMEM_INVALID_HANDLE }, ::GlobalFlags(second));
	ASSERT_TRUE(::DestroyWindow(view.GetHwnd()));
	EXPECT_EQ(UINT{ GMEM_INVALID_HANDLE }, ::GlobalFlags(first));
	EXPECT_EQ(UINT{ GMEM_INVALID_HANDLE }, ::GlobalFlags(second));
}

TEST(CClipboard, SharedDropMediumIsCopiedAndReleasedOnSuccessAndFailure)
{
	const wchar_t data[] = {L'A', L'\0', L'B'};
	cxx::GlobalSakura source(std::wstring_view(data, std::size(data)));
	MediumReleaseCounter owner;
	SharedMediumDataObject object(source.Get(), owner);
	cxx::GlobalMemory copy(GetGlobalData(&object, CClipboard::GetSakuraFormat()));
	ASSERT_NE(nullptr, copy.Get());
	EXPECT_TRUE(copy.Lock([&](const BYTE* bytes, size_t size) {
		std::wstring_view decoded;
		return CClipboard::DecodeSakuraFormat(bytes, size, decoded)
			&& decoded == std::wstring_view(data, std::size(data));
	}));
	EXPECT_EQ(1U, owner.ReleaseCalls());
	EXPECT_EQ(1UL, owner.References());

	SharedMediumDataObject invalid(nullptr, owner);
	EXPECT_EQ(nullptr, GetGlobalData(&invalid, CClipboard::GetSakuraFormat()));
	EXPECT_EQ(2U, owner.ReleaseCalls());
	EXPECT_EQ(1UL, owner.References());
}

TEST(CClipboard, UnexpectedStorageMediumIsReleased)
{
	IStream* stream = nullptr;
	ASSERT_EQ(S_OK, ::CreateStreamOnHGlobal(nullptr, TRUE, &stream));
	ASSERT_NE(stream, nullptr);
	StreamMediumDataObject object(stream);
	EXPECT_EQ(nullptr, GetGlobalData(&object, CClipboard::GetSakuraFormat()));
	const ULONG remaining = stream->Release();
	EXPECT_EQ(0UL, remaining);
	if (remaining != 0) stream->Release();
}

TEST(CDataObject, GetDataReportsTheFirstInvalidFormatFieldAndLeavesTheMediumUntouched)
{
	CDataObject data(L"abc", 3, FALSE);
	FORMATETC format{ CF_BITMAP, nullptr, DVASPECT_THUMBNAIL, 0, TYMED_ISTREAM };
	STGMEDIUM medium{};
	medium.tymed = TYMED_ISTORAGE;
	EXPECT_EQ(DV_E_LINDEX, data.GetData(&format, &medium));
	format.lindex = -1;
	EXPECT_EQ(DV_E_TYMED, data.GetData(&format, &medium));
	format.tymed = TYMED_HGLOBAL;
	EXPECT_EQ(DV_E_DVASPECT, data.GetData(&format, &medium));
	format.dwAspect = DVASPECT_CONTENT;
	EXPECT_EQ(DV_E_FORMATETC, data.GetData(&format, &medium));
	EXPECT_EQ(static_cast<DWORD>(TYMED_ISTORAGE), medium.tymed);
	EXPECT_EQ(nullptr, medium.pstg);
}

TEST(CEnumFORMATETC, FormatIdsOutliveTheDataObject)
{
	cxx::com_pointer<IEnumFORMATETC> formats = nullptr;
	{
		CDataObject data(L"abc", 3, FALSE);
		EXPECT_EQ(E_POINTER, data.EnumFormatEtc(DATADIR_GET, nullptr));
		ASSERT_EQ(S_OK, data.EnumFormatEtc(DATADIR_GET, &formats));
	}
	FORMATETC item{};
	ULONG count = 1;
	EXPECT_EQ(S_FALSE, formats->Next(0, &item, &count));
	EXPECT_EQ(0UL, count);
	ASSERT_EQ(S_OK, formats->Next(1, &item, &count));
	EXPECT_EQ(1UL, count);
	EXPECT_EQ(CF_UNICODETEXT, item.cfFormat);
	EXPECT_EQ(S_FALSE, formats->Skip(100));
	EXPECT_EQ(S_FALSE, formats->Next(1, &item, &count));
	EXPECT_EQ(0UL, count);
}

TEST(CEnumFORMATETC, ConcurrentReleaseReturnsEachRemainingReferenceCount)
{
	constexpr size_t count = 16;
	std::promise<void> start;
	const auto ready = start.get_future().share();
	std::array<ULONG, count> remaining{};
	std::array<std::future<ULONG>, count> workers;
	auto targetOwner = CEnumFORMATETC::to_com_pointer(std::make_unique<CEnumFORMATETC>(nullptr));
	auto* target = targetOwner.GetInterfacePtr();
	for (size_t i = 1; i < count; ++i) target->AddRef();
	size_t launched = 0;
	try {
		for (; launched < count; ++launched) {
			workers[launched] = std::async(std::launch::async, [target, ready] {
				ready.wait();
				return target->Release();
			});
		}
	} catch (const std::exception&) {
		// A failed launch owns no reference. Release those references before
		// unblocking the already launched workers, then wait for their exit.
		(void)targetOwner.Detach();
		for (size_t i = launched; i < count; ++i) target->Release();
		start.set_value();
		for (size_t i = 0; i < launched; ++i) workers[i].wait();
		throw;
	}
	(void)targetOwner.Detach();
	start.set_value();
	for (size_t i = 0; i < count; ++i) remaining[i] = workers[i].get();
	std::ranges::sort(remaining);
	for (size_t i = 0; i < count; ++i) EXPECT_EQ(i, remaining[i]);
}

// Open/Close のテスト。
// OpenClipboard が呼ばれることを確認する。
// CloseClipboard が呼ばれることを確認する。
TEST(CClipboard, OpenAndClose) {
	const auto owner = ::GetDesktopWindow();
	ASSERT_NE(nullptr, owner);
	MockCClipboard clipboard(false);

	EXPECT_CALL(clipboard, OpenClipboard(owner))
		.Times(2)
		.WillOnce(Return(FALSE))
		.WillOnce(Return(TRUE));
	EXPECT_CALL(clipboard, CloseClipboard())
		.Times(1)
		.WillOnce(Return(TRUE));

	EXPECT_THAT(clipboard, IsFalse());

	EXPECT_THAT(clipboard.Open(owner), IsTrue());

	EXPECT_THAT(clipboard, IsTrue());

	clipboard.Close();

	EXPECT_THAT(clipboard, IsFalse());
}

TEST(CClipboard, NullOwnerIsClosedExactlyOnceAfterSuccessfulOpen)
{
	MockCClipboard clipboard(false);
	EXPECT_CALL(clipboard, OpenClipboard(nullptr)).Times(1).WillOnce(Return(TRUE));
	EXPECT_CALL(clipboard, CloseClipboard()).Times(1).WillOnce(Return(TRUE));
	ASSERT_TRUE(clipboard.Open(nullptr));
	clipboard.Close();
	clipboard.Close();
	EXPECT_THAT(clipboard, IsFalse());
}

TEST(CClipboard, ClosingReentrantlyCannotReleaseTheReplacementSession)
{
	MockCClipboard clipboard(false);
	EXPECT_CALL(clipboard, OpenClipboard(nullptr)).Times(2).WillRepeatedly(Return(TRUE));
	EXPECT_CALL(clipboard, CloseClipboard())
		.WillOnce(Invoke([&] {
			EXPECT_FALSE(clipboard);
			clipboard.Close();
			EXPECT_TRUE(clipboard.Open(nullptr));
			return TRUE;
		}))
		.WillOnce(Return(TRUE));
	ASSERT_TRUE(clipboard.Open(nullptr));
	clipboard.Close();
	EXPECT_TRUE(clipboard);
	clipboard.Close();
	EXPECT_FALSE(clipboard);
}

TEST(CClipboard, BorrowedSessionDoesNotCloseUntilTheNextOwnedOpen)
{
	MockCClipboard clipboard(true);
	EXPECT_CALL(clipboard, OpenClipboard(nullptr)).Times(1).WillOnce(Return(TRUE));
	EXPECT_CALL(clipboard, CloseClipboard()).Times(1).WillOnce(Return(TRUE));
	EXPECT_TRUE(clipboard.Open(nullptr));
	clipboard.Close();
	EXPECT_FALSE(clipboard);
	ASSERT_TRUE(clipboard.Open(nullptr));
	clipboard.Close();
}

TEST(CClipboard, OpenCloseSequencesMatchTheOwnershipModel)
{
	// Exhaust all six-step sequences over open with/without a window and close.
	constexpr size_t sequenceLength = 6;
	constexpr size_t sequenceCount = 729; // 3^6
	const auto windowOwner = ::GetDesktopWindow();
	ASSERT_NE(windowOwner, nullptr);
	for (size_t sequence = 0; sequence < sequenceCount; ++sequence) {
		SCOPED_TRACE(sequence);
		std::array<int, sequenceLength> actions{};
		std::vector<bool> expectedNullOwners;
		bool expectedOpen = false;
		int expectedCloses = 0;
		auto digits = sequence;
		for (auto& action : actions) {
			action = static_cast<int>(digits % 3);
			digits /= 3;
			if (action == 2) {
				if (expectedOpen) ++expectedCloses;
				expectedOpen = false;
			} else if (!expectedOpen) {
				expectedNullOwners.push_back(action == 0);
				expectedOpen = true;
			}
		}
		if (expectedOpen) ++expectedCloses;

		MockCClipboard clipboard(false);
		std::vector<bool> actualNullOwners;
		EXPECT_CALL(clipboard, OpenClipboard(_))
			.Times(static_cast<int>(expectedNullOwners.size()))
			.WillRepeatedly(Invoke([&](auto owner) { actualNullOwners.push_back(owner == nullptr); return TRUE; }));
		EXPECT_CALL(clipboard, CloseClipboard()).Times(expectedCloses).WillRepeatedly(Return(TRUE));
		bool modelOpen = false;
		for (const int action : actions) {
			if (action == 2) {
				clipboard.Close();
				modelOpen = false;
			} else {
				EXPECT_TRUE(clipboard.Open(action == 0 ? nullptr : windowOwner));
				modelOpen = true;
			}
			EXPECT_EQ(modelOpen, static_cast<bool>(clipboard));
		}
		clipboard.Close();
		EXPECT_THAT(clipboard, IsFalse());
		EXPECT_EQ(expectedNullOwners, actualNullOwners);
	}
}

// Open/Close のテスト。
// OpenClipboard が呼ばれることを確認する。
// CloseClipboard が呼ばれることを確認する。
TEST(CClipboard, OpenRetryOver) {
	const auto owner = ::GetDesktopWindow();
	ASSERT_NE(nullptr, owner);
	MockCClipboard clipboard(false);

	EXPECT_CALL(clipboard, OpenClipboard(owner))
		.Times(10)
		.WillOnce(Return(FALSE))
		.WillOnce(Return(FALSE))
		.WillOnce(Return(FALSE))
		.WillOnce(Return(FALSE))
		.WillOnce(Return(FALSE))
		.WillOnce(Return(FALSE))
		.WillOnce(Return(FALSE))
		.WillOnce(Return(FALSE))
		.WillOnce(Return(FALSE))
		.WillOnce(Return(FALSE));
	EXPECT_CALL(clipboard, CloseClipboard())
		.Times(0);

	EXPECT_THAT(clipboard, IsFalse());

	EXPECT_THAT(clipboard.Open(owner), IsFalse());

	EXPECT_THAT(clipboard, IsFalse());

	clipboard.Close();

	EXPECT_THAT(clipboard, IsFalse());
}

// Empty のテスト。
// EmptyClipboard が呼ばれることを確認する。
TEST(CClipboard, Empty) {
	MockCClipboard clipboard;
	EXPECT_CALL(clipboard, EmptyClipboard()).WillOnce(Return(TRUE)).WillOnce(Return(FALSE));
	EXPECT_TRUE(clipboard.Empty());
	EXPECT_FALSE(clipboard.Empty());
}

// SetHtmlTextのテスト。
// SetClipboardData に渡された引数が期待される結果と一致することを確認する。
TEST(CClipboard, SetHtmlText1)
{
	constexpr const wchar_t inputData[] = L"test 109";
	constexpr const char expected[] =
		"Version:0.9\r\n"
		"StartHTML:00000097\r\n"
		"EndHTML:00000178\r\n"
		"StartFragment:00000134\r\n"
		"EndFragment:00000142\r\n"
		"<html><body>\r\n"
		"<!--StartFragment -->\r\n"
		"test 109\r\n"
		"<!--EndFragment-->\r\n"
		"</body></html>\r\n";
	const UINT uHtmlFormat = ::RegisterClipboardFormat(L"HTML Format");

	MockCClipboard clipboard;
	EXPECT_CALL(clipboard, SetClipboardData(uHtmlFormat, AnsiStringInGlobalMemory(expected)));
	EXPECT_TRUE(clipboard.SetHtmlText(CNativeW{ inputData }));
}

// クリップボードのオープンに失敗していた場合、SetHtmlText は何もせずに失敗する。
TEST(CClipboard, SetHtmlText2) {
	MockCClipboard clipboard(false);
	EXPECT_CALL(clipboard, SetClipboardData(_, _)).Times(0);
	EXPECT_FALSE(clipboard.SetHtmlText(CNativeW{ L"test" }));
}

// SetText のテスト（フォーマット指定なし・矩形選択なし・行選択なし）
TEST(CClipboard, SetText1) {
	constexpr std::wstring_view text = L"てすと";
	const CLIPFORMAT sakuraFormat = CClipboard::GetSakuraFormat();
	MockCClipboard clipboard;
	EXPECT_CALL(clipboard, SetClipboardData(CF_UNICODETEXT, WideStringInGlobalMemory(text)));
	EXPECT_CALL(clipboard, SetClipboardData(sakuraFormat, SakuraFormatInGlobalMemory(text)));
	EXPECT_TRUE(clipboard.SetText(text.data(), text.length(), false, false));
}

// SetText のテスト（CF_UNICODETEXTのみ・矩形選択あり・行選択なし）
TEST(CClipboard, SetText2) {
	constexpr std::wstring_view text = L"てすと";
	MockCClipboard clipboard;
	ON_CALL(clipboard, GlobalAlloc(_, _)).WillByDefault(::GlobalAlloc);
	EXPECT_CALL(clipboard, SetClipboardData(CF_UNICODETEXT, WideStringInGlobalMemory(text)));
	EXPECT_CALL(clipboard, SetClipboardData(::RegisterClipboardFormat(L"MSDEVColumnSelect"), ByteValueInGlobalMemory(0)));
	EXPECT_FALSE(clipboard.SetText(text.data(), text.length(), true, false, CF_UNICODETEXT));
}

// SetText のテスト（サクラ独自形式のみ・矩形選択なし・行選択あり）
TEST(CClipboard, SetText3) {
	constexpr std::wstring_view text = L"てすと";
	const CLIPFORMAT sakuraFormat = CClipboard::GetSakuraFormat();
	MockCClipboard clipboard;
	ON_CALL(clipboard, GlobalAlloc(_, _)).WillByDefault(::GlobalAlloc);
	EXPECT_CALL(clipboard, SetClipboardData(sakuraFormat, SakuraFormatInGlobalMemory(text)));
	EXPECT_CALL(clipboard, SetClipboardData(::RegisterClipboardFormat(L"MSDEVLineSelect"), ByteValueInGlobalMemory(1)));
	EXPECT_CALL(clipboard, SetClipboardData(::RegisterClipboardFormat(L"VisualStudioEditorOperationsLineCutCopyClipboardTag"), ByteValueInGlobalMemory(1)));
	EXPECT_FALSE(clipboard.SetText(text.data(), text.length(), false, true, sakuraFormat));
}

// SetText のテスト。
// クリップボードのオープンに失敗していた場合、SetText は何もせずに失敗する。
TEST(CClipboard, SetText4) {
	constexpr std::wstring_view text = L"てすと";
	MockCClipboard clipboard(false);
	EXPECT_CALL(clipboard, SetClipboardData(_, _)).Times(0);
	EXPECT_FALSE(clipboard.SetText(text.data(), text.length(), false, false));
}

// SetText のテスト。矩形選択マークの設定に失敗した場合。
TEST(CClipboard, SetText5) {
	constexpr std::wstring_view text = L"てすと";
	MockCClipboard clipboard;
	ON_CALL(clipboard, GlobalAlloc(_, 1)).WillByDefault(Return(nullptr));
	EXPECT_FALSE(clipboard.SetText(text.data(), text.length(), true, false, 0));
}

// SetText のテスト。行選択マークの設定に失敗した場合。
TEST(CClipboard, SetText6) {
	constexpr std::wstring_view text = L"てすと";
	MockCClipboard clipboard;
	ON_CALL(clipboard, GlobalAlloc(_, 1)).WillByDefault(Return(nullptr));
	EXPECT_FALSE(clipboard.SetText(text.data(), text.length(), false, true, 0));
}

TEST(CClipboard, FailedPublicationFreesOnlyTheRejectedFormat)
{
	MockCClipboard clipboard;
	HGLOBAL accepted = nullptr;
	HGLOBAL rejected = nullptr;
	EXPECT_CALL(clipboard, SetClipboardData(CF_UNICODETEXT, _))
		.WillOnce([&](UINT, HANDLE data) {
			accepted = data;
			return data;
		});
	EXPECT_CALL(clipboard, SetClipboardData(CClipboard::GetSakuraFormat(), _))
		.WillOnce([&](UINT, HANDLE data) {
			rejected = data;
			return HANDLE{};
		});
	EXPECT_FALSE(clipboard.SetText(L"first", 5, false, false));
	const cxx::GlobalWString transferred{ accepted };
	ASSERT_NE(nullptr, accepted);
	ASSERT_NE(nullptr, rejected);
	EXPECT_EQ(L"first", transferred.wstring());
	EXPECT_EQ(UINT{ GMEM_INVALID_HANDLE }, ::GlobalFlags(rejected));
}

TEST(CClipboard, LockFailureReleasesMemoryWithoutPublishing)
{
	MockCClipboard clipboard;
	HGLOBAL allocation = nullptr;
	EXPECT_CALL(clipboard, GlobalLock(_)).WillOnce([&](HGLOBAL memory) {
		allocation = memory;
		return LPVOID{};
	});
	EXPECT_CALL(clipboard, SetClipboardData(_, _)).Times(0);
	EXPECT_FALSE(clipboard.SetClipboardByFormat({L"abc", 3}, L"12345", -1, 0));
	ASSERT_NE(nullptr, allocation);
	EXPECT_EQ(UINT{ GMEM_INVALID_HANDLE }, ::GlobalFlags(allocation));
}

TEST(CClipboard, IncompleteTextFormatsStillPublishIndependentMetadata)
{
	MockCClipboard clipboard;
	EXPECT_CALL(clipboard, GlobalAlloc(_, _))
		.WillOnce(Return(nullptr))
		.WillRepeatedly(Invoke(&::GlobalAlloc));
	EXPECT_CALL(clipboard, SetClipboardData(CF_UNICODETEXT, _)).Times(0);
	EXPECT_CALL(clipboard, SetClipboardData(CClipboard::GetSakuraFormat(), SakuraFormatInGlobalMemory(L"text")));
	EXPECT_CALL(clipboard, SetClipboardData(::RegisterClipboardFormatW(L"MSDEVColumnSelect"), ByteValueInGlobalMemory(0)));
	EXPECT_FALSE(clipboard.SetText(L"text", 4, true, false));
}

TEST(CClipboard, InvalidLengthsDoNotAllocate)
{
	MockCClipboard clipboard;
	EXPECT_CALL(clipboard, GlobalAlloc(_, _)).Times(0);
	EXPECT_FALSE(clipboard.SetText(nullptr, 1, false, false));
	EXPECT_FALSE(clipboard.SetText(L"x", (std::numeric_limits<size_t>::max)(), false, false));
}

// GetText のテストで使用するダミーデータを準備するためのフィクスチャクラス
class CClipboardGetText : public testing::Test {
protected:
	MockCClipboard clipboard;
	CNativeW buffer;
	const CLIPFORMAT sakuraFormat = CClipboard::GetSakuraFormat();
	const CEol eol{ EEolType::cr_and_lf };
	static constexpr std::wstring_view unicodeText = L"CF_UNICODE";
	static constexpr std::wstring_view sakuraText = L"SAKURAClipW";
	static constexpr std::string_view oemText = "CF_OEMTEXT";
	cxx::GlobalWString unicodeMemory{ unicodeText };
	cxx::GlobalSakura sakuraMemory{ sakuraText };
	cxx::GlobalString oemMemory{ oemText };

	CClipboardGetText() = default;
};

TEST(CClipboard, SakuraFormatChecksHeaderAndPayloadBounds)
{
	alignas(wchar_t) std::array<unsigned char, 40> bytes{};
	const wchar_t payload[] = {L'A', L'\0', L'B', L'C'};
	std::memcpy(bytes.data() + sizeof(size_t), payload, sizeof(payload));
	for (size_t size = 0; size <= bytes.size(); ++size) {
		for (size_t length = 0; length <= 20; ++length) {
			SCOPED_TRACE(size);
			SCOPED_TRACE(length);
			std::memcpy(bytes.data(), &length, sizeof(length));
			std::wstring_view decoded = L"stale";
			const bool expected = size >= sizeof(size_t) &&
				length <= (size - sizeof(size_t)) / sizeof(wchar_t);
			EXPECT_EQ(expected, CClipboard::DecodeSakuraFormat(bytes.data(), size, decoded));
			if (expected) {
				EXPECT_EQ(length, decoded.size());
				if (length >= 3) {
					EXPECT_EQ(L'A', decoded[0]);
					EXPECT_EQ(L'\0', decoded[1]);
					EXPECT_EQ(L'B', decoded[2]);
				}
			} else {
				EXPECT_TRUE(decoded.empty());
			}
		}
	}
	const size_t maximum = (std::numeric_limits<size_t>::max)();
	std::memcpy(bytes.data(), &maximum, sizeof(maximum));
	std::wstring_view decoded;
	EXPECT_FALSE(CClipboard::DecodeSakuraFormat(bytes.data(), bytes.size(), decoded));
	EXPECT_FALSE(CClipboard::DecodeSakuraFormat(nullptr, bytes.size(), decoded));
	const size_t tooLargeForNativeBuffer =
		(static_cast<size_t>((std::numeric_limits<int>::max)()) - sizeof(wchar_t) - 7) / sizeof(wchar_t) + 1;
	std::memcpy(bytes.data(), &tooLargeForNativeBuffer, sizeof(tooLargeForNativeBuffer));
	EXPECT_FALSE(CClipboard::DecodeSakuraFormat(bytes.data(), maximum, decoded));
}

TEST(CClipboard, SakuraFormatShortHeadersDoNotCrossGuardPage)
{
	SYSTEM_INFO info{};
	::GetSystemInfo(&info);
	const size_t pageSize = info.dwPageSize;
	ASSERT_GT(pageSize, sizeof(size_t));
	void* allocation = ::VirtualAlloc(nullptr, pageSize * 2, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
	ASSERT_NE(nullptr, allocation);
	const auto release = [](void* block) noexcept { ::VirtualFree(block, 0, MEM_RELEASE); };
	const std::unique_ptr<void, decltype(release)> guard{ allocation, release };
	DWORD previous = 0;
	ASSERT_NE(FALSE, ::VirtualProtect(static_cast<char*>(allocation) + pageSize, pageSize, PAGE_NOACCESS, &previous));
	for (size_t size = 0; size < sizeof(size_t); ++size) {
		SCOPED_TRACE(size);
		const char* data = static_cast<char*>(allocation) + pageSize - size;
		std::wstring_view decoded;
		EXPECT_FALSE(CClipboard::DecodeSakuraFormat(data, size, decoded));
	}
}

TEST_F(CClipboardGetText, MalformedSakuraFormatFallsBackOnlyInAutomaticMode)
{
	cxx::GlobalMemory malformed(sizeof(size_t) + sizeof(wchar_t));
	ASSERT_NE(nullptr, malformed.Get());
	ASSERT_TRUE(malformed.Lock([](unsigned char* bytes, size_t size) {
		const size_t length = (std::numeric_limits<size_t>::max)();
		if (size < sizeof(length)) return false;
		std::memcpy(bytes, &length, sizeof(length));
		return true;
	}));
	ON_CALL(clipboard, IsClipboardFormatAvailable(sakuraFormat)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(sakuraFormat)).WillByDefault(Return(malformed.Get()));
	ON_CALL(clipboard, GetClipboardData(CF_UNICODETEXT)).WillByDefault(Return(unicodeMemory.Get()));
	EXPECT_FALSE(clipboard.GetText(&buffer, nullptr, nullptr, eol, sakuraFormat));
	EXPECT_EQ(0, buffer.GetStringLength());
	EXPECT_TRUE(clipboard.GetText(&buffer, nullptr, nullptr, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), unicodeText.data());
}

TEST_F(CClipboardGetText, SakuraFormatPreservesEmbeddedNull)
{
	const wchar_t data[] = {L'A', L'\0', L'B'};
	cxx::GlobalSakura memory(std::wstring_view(data, std::size(data)));
	ON_CALL(clipboard, IsClipboardFormatAvailable(sakuraFormat)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(sakuraFormat)).WillByDefault(Return(memory.Get()));
	EXPECT_TRUE(clipboard.GetText(&buffer, nullptr, nullptr, eol, sakuraFormat));
	EXPECT_EQ(std::wstring_view(data, std::size(data)),
		std::wstring_view(buffer.GetStringPtr(), buffer.GetStringLength()));
}

// CClipboard::GetText のテスト群。
//
// GetText で取得したいデータ形式が特に指定されていない場合、
// サクラ形式 -> CF_UNICODETEXT -> CF_OEMTEXT -> CF_HDROP の順で取得を試みる。

// サクラ形式を正常に取得するパス。
TEST_F(CClipboardGetText, NoSpecifiedFormat1) {
	ON_CALL(clipboard, IsClipboardFormatAvailable(sakuraFormat)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(sakuraFormat)).WillByDefault(Return(sakuraMemory.Get()));
	EXPECT_TRUE(clipboard.GetText(&buffer, nullptr, nullptr, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), sakuraText.data());
}

// クリップボードにサクラ形式がなかった場合、CF_UNICODETEXTを取得する。
TEST_F(CClipboardGetText, NoSpecifiedFormat2) {
	ON_CALL(clipboard, IsClipboardFormatAvailable(sakuraFormat)).WillByDefault(Return(FALSE));
	ON_CALL(clipboard, GetClipboardData(CF_UNICODETEXT)).WillByDefault(Return(unicodeMemory.Get()));
	EXPECT_TRUE(clipboard.GetText(&buffer, nullptr, nullptr, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), unicodeText.data());
}

// クリップボードにはサクラ形式があるはずだが、GetClipboardDataが失敗した場合、CF_UNICODETEXTを取得する。
TEST_F(CClipboardGetText, NoSpecifiedFormat3) {
	ON_CALL(clipboard, IsClipboardFormatAvailable(sakuraFormat)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(sakuraFormat)).WillByDefault(Return(nullptr));
	ON_CALL(clipboard, GetClipboardData(CF_UNICODETEXT)).WillByDefault(Return(unicodeMemory.Get()));
	EXPECT_TRUE(clipboard.GetText(&buffer, nullptr, nullptr, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), unicodeText.data());
}

// サクラ形式とCF_UNICODETEXTの取得に失敗した場合、CF_OEMTEXTを取得する。
TEST_F(CClipboardGetText, NoSpecifiedFormat4) {
	ON_CALL(clipboard, IsClipboardFormatAvailable(sakuraFormat)).WillByDefault(Return(FALSE));
	ON_CALL(clipboard, GetClipboardData(CF_UNICODETEXT)).WillByDefault(Return(nullptr));
	ON_CALL(clipboard, GetClipboardData(CF_OEMTEXT)).WillByDefault(Return(oemMemory.Get()));
	EXPECT_TRUE(clipboard.GetText(&buffer, nullptr, nullptr, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), L"CF_OEMTEXT");
}

// サクラ形式とCF_UNICODETEXTとCF_OEMTEXTが失敗した場合、CF_HDROPを取得する。
TEST_F(CClipboardGetText, NoSpecifiedFormat5) {
	const std::array files = { std::filesystem::path("CF_HDROP") };
	auto mem = cxx::MakeDropFiles(files);
	ON_CALL(clipboard, IsClipboardFormatAvailable(sakuraFormat)).WillByDefault(Return(FALSE));
	ON_CALL(clipboard, GetClipboardData(CF_UNICODETEXT)).WillByDefault(Return(nullptr));
	ON_CALL(clipboard, GetClipboardData(CF_OEMTEXT)).WillByDefault(Return(nullptr));
	ON_CALL(clipboard, IsClipboardFormatAvailable(CF_HDROP)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(CF_HDROP)).WillByDefault(Return(mem.Get()));
	EXPECT_TRUE(clipboard.GetText(&buffer, nullptr, nullptr, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), L"CF_HDROP");
}

// ここまでのすべてに失敗した場合、falseを返す。
TEST_F(CClipboardGetText, NoSpecifiedFormat6) {
	ON_CALL(clipboard, IsClipboardFormatAvailable(sakuraFormat)).WillByDefault(Return(FALSE));
	ON_CALL(clipboard, GetClipboardData(CF_UNICODETEXT)).WillByDefault(Return(nullptr));
	ON_CALL(clipboard, GetClipboardData(CF_OEMTEXT)).WillByDefault(Return(nullptr));
	ON_CALL(clipboard, IsClipboardFormatAvailable(CF_HDROP)).WillByDefault(Return(FALSE));
	EXPECT_FALSE(clipboard.GetText(&buffer, nullptr, nullptr, eol));
}

// GetText で取得したいデータ形式が指定されている場合、他のデータ形式は無視する。

// サクラ形式を指定して取得する。
TEST_F(CClipboardGetText, SakuraFormatSuccess) {
	ON_CALL(clipboard, IsClipboardFormatAvailable(sakuraFormat)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(sakuraFormat)).WillByDefault(Return(sakuraMemory.Get()));
	EXPECT_TRUE(clipboard.GetText(&buffer, nullptr, nullptr, eol, sakuraFormat));
	EXPECT_STREQ(buffer.GetStringPtr(), sakuraText.data());
}

// サクラ形式が指定されているが取得に失敗した場合。
TEST_F(CClipboardGetText, SakuraFormatFailure) {
	ON_CALL(clipboard, IsClipboardFormatAvailable(sakuraFormat)).WillByDefault(Return(FALSE));
	EXPECT_FALSE(clipboard.GetText(&buffer, nullptr, nullptr, eol, sakuraFormat));
}

// CF_UNICODETEXTを指定して取得する。
TEST_F(CClipboardGetText, UnicodeTextSucces) {
	ON_CALL(clipboard, GetClipboardData(CF_UNICODETEXT)).WillByDefault(Return(unicodeMemory.Get()));
	EXPECT_TRUE(clipboard.GetText(&buffer, nullptr, nullptr, eol, CF_UNICODETEXT));
	EXPECT_STREQ(buffer.GetStringPtr(), unicodeText.data());
}

// CF_UNICODETEXTが指定されているが取得に失敗した場合。
TEST_F(CClipboardGetText, UnicodeTextFailure) {
	ON_CALL(clipboard, GetClipboardData(CF_UNICODETEXT)).WillByDefault(Return(nullptr));
	EXPECT_FALSE(clipboard.GetText(&buffer, nullptr, nullptr, eol, CF_UNICODETEXT));
}

// CF_OEMTEXTを指定して取得する。
TEST_F(CClipboardGetText, OemTextSuccess) {
	ON_CALL(clipboard, GetClipboardData(CF_OEMTEXT)).WillByDefault(Return(oemMemory.Get()));
	EXPECT_TRUE(clipboard.GetText(&buffer, nullptr, nullptr, eol, CF_OEMTEXT));
	EXPECT_STREQ(buffer.GetStringPtr(), L"CF_OEMTEXT");
}

// CF_OEMTEXTが指定されているが取得に失敗した場合。
TEST_F(CClipboardGetText, OemTextFailure) {
	ON_CALL(clipboard, GetClipboardData(CF_OEMTEXT)).WillByDefault(Return(nullptr));
	EXPECT_FALSE(clipboard.GetText(&buffer, nullptr, nullptr, eol, CF_OEMTEXT));
}

// CF_HDROP を指定して取得する。
// 取得したファイルが1つであれば末尾に改行を付加しない。
TEST_F(CClipboardGetText, HDropSuccessSingleFile) {
	const std::array files = { std::filesystem::path("file") };
	auto mem = cxx::MakeDropFiles(files);
	ON_CALL(clipboard, IsClipboardFormatAvailable(CF_HDROP)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(CF_HDROP)).WillByDefault(Return(mem.Get()));
	EXPECT_TRUE(clipboard.GetText(&buffer, nullptr, nullptr, eol, CF_HDROP));
	EXPECT_STREQ(buffer.GetStringPtr(), L"file");
}

// CF_HDROP を指定して取得する。
// 取得したファイルが複数であればすべてのファイル名の末尾に改行を付加する。
TEST_F(CClipboardGetText, HDropSuccessMultipleFiles) {
	const std::array files = {
		std::filesystem::path("file1"),
		std::filesystem::path("file2")
	};
	auto mem = cxx::MakeDropFiles(files);
	EXPECT_THAT(mem.data(), testing::SizeIs(Eq(files.size())));
	ON_CALL(clipboard, IsClipboardFormatAvailable(CF_HDROP)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(CF_HDROP)).WillByDefault(Return(mem.Get()));
	EXPECT_TRUE(clipboard.GetText(&buffer, nullptr, nullptr, eol, CF_HDROP));
	EXPECT_STREQ(buffer.GetStringPtr(), L"file1\r\nfile2\r\n");
}

// CF_HDROP が指定されているが取得に失敗した場合。
TEST_F(CClipboardGetText, HDropFailure) {
	ON_CALL(clipboard, IsClipboardFormatAvailable(CF_HDROP)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(CF_HDROP)).WillByDefault(Return(nullptr));
	EXPECT_FALSE(clipboard.GetText(&buffer, nullptr, nullptr, eol, CF_HDROP));
}

// 矩形選択マーク取得のテスト。
TEST_F(CClipboardGetText, ColumnSelectIsFalse) {
	ON_CALL(clipboard, EnumClipboardFormats(0)).WillByDefault(Return(0));
	bool column;
	clipboard.GetText(&buffer, &column, nullptr, eol);
	EXPECT_FALSE(column);
}

TEST_F(CClipboardGetText, ColumnSelectIsTrue) {
	UINT format = RegisterClipboardFormatW(L"MSDEVColumnSelect");
	ON_CALL(clipboard, EnumClipboardFormats(0)).WillByDefault(Return(format));
	bool column;
	clipboard.GetText(&buffer, &column, nullptr, eol);
	EXPECT_TRUE(column);
}

// 行選択マーク取得のテスト。
TEST_F(CClipboardGetText, LineSelectIsFalse) {
	ON_CALL(clipboard, EnumClipboardFormats(0)).WillByDefault(Return(0));
	bool line;
	clipboard.GetText(&buffer, &line, nullptr, eol);
	EXPECT_FALSE(line);
}

TEST_F(CClipboardGetText, LineSelectIsTrue1) {
	UINT format = RegisterClipboardFormatW(L"MSDEVLineSelect");
	ON_CALL(clipboard, EnumClipboardFormats(0)).WillByDefault(Return(format));
	bool line;
	clipboard.GetText(&buffer, nullptr, &line, eol);
	EXPECT_TRUE(line);
}

TEST_F(CClipboardGetText, LineSelectIsTrue2) {
	UINT format = RegisterClipboardFormatW(L"VisualStudioEditorOperationsLineCutCopyClipboardTag");
	ON_CALL(clipboard, EnumClipboardFormats(0)).WillByDefault(Return(format));
	bool line;
	clipboard.GetText(&buffer, nullptr, &line, eol);
	EXPECT_TRUE(line);
}

// GetClipboardByFormatのモード-2のテスト。GetTextと同じ処理が行われることを期待する。
// CF_UNICODETEXTの取得に成功した場合。
TEST_F(CClipboardGetText, GetClipboardByFormatSuccess) {
	ON_CALL(clipboard, IsClipboardFormatAvailable(CF_UNICODETEXT)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(CF_UNICODETEXT)).WillByDefault(Return(unicodeMemory.Get()));
	EXPECT_TRUE(clipboard.GetClipboardByFormat(buffer, L"CF_UNICODETEXT", -2, 0, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), unicodeText.data());
}

// GetClipboardDataが失敗した場合。
TEST_F(CClipboardGetText, GetClipboardByFormatFailure1) {
	buffer.SetString(L"dummy");
	ON_CALL(clipboard, IsClipboardFormatAvailable(CF_UNICODETEXT)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(_)).WillByDefault(Return(nullptr));
	EXPECT_FALSE(clipboard.GetClipboardByFormat(buffer, L"CF_UNICODETEXT", -2, 0, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), L"");
}

// 取得できるフォーマットがクリップボード内になかった場合。
TEST_F(CClipboardGetText, GetClipboardByFormatFailure2) {
	buffer.SetString(L"dummy");
	ON_CALL(clipboard, IsClipboardFormatAvailable(CF_UNICODETEXT)).WillByDefault(Return(FALSE));
	EXPECT_FALSE(clipboard.GetClipboardByFormat(buffer, L"CF_UNICODETEXT", -2, 0, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), L"");
}

// OpenClipboard が失敗していた場合。
TEST(CClipboard, GetTextNoClipboard) {
	CNativeW buffer;
	CEol eol;
	MockCClipboard clipboard(false);
	EXPECT_FALSE(clipboard.GetText(&buffer, nullptr, nullptr, eol));
}

struct ClipboardFormatDefinition {
	const CLIPFORMAT id;
	const wchar_t* const name{};
};

const std::array<ClipboardFormatDefinition, 17> KNOWN_FORMATS = {
	{
		{CF_TEXT        ,L"CF_TEXT"},
		{CF_BITMAP      ,L"CF_BITMAP"},
		{CF_METAFILEPICT,L"CF_METAFILEPICT"},
		{CF_SYLK        ,L"CF_SYLK"},
		{CF_DIF         ,L"CF_DIF"},
		{CF_TIFF        ,L"CF_TIFF"},
		{CF_OEMTEXT     ,L"CF_OEMTEXT"},
		{CF_DIB         ,L"CF_DIB"},
		{CF_PALETTE     ,L"CF_PALETTE"},
		{CF_PENDATA     ,L"CF_PENDATA"},
		{CF_RIFF        ,L"CF_RIFF"},
		{CF_WAVE        ,L"CF_WAVE"},
		{CF_UNICODETEXT ,L"CF_UNICODETEXT"},
		{CF_ENHMETAFILE ,L"CF_ENHMETAFILE"},
		{CF_HDROP       ,L"CF_HDROP"},
		{CF_LOCALE      ,L"CF_LOCALE"},
		{CF_DIBV5       ,L"CF_DIBV5"}
	}
};

const wchar_t* const UNITTEST_FORMAT_NAME = L"123SakuraUnittest";

// 標準フォーマットを指定した場合
TEST(CClipboard, IsIncludeClipboardFormat1) {
	for (auto format : KNOWN_FORMATS) {
		MockCClipboard clipboard;
		ON_CALL(clipboard, IsClipboardFormatAvailable(format.id)).WillByDefault(Return(TRUE));
		EXPECT_TRUE(clipboard.IsIncludeClipboardFormat(format.name));
	}
}

// 数値を指定した場合
TEST(CClipboard, IsIncludeClipboardFormat2) {
	MockCClipboard clipboard;
	ON_CALL(clipboard, IsClipboardFormatAvailable(12345)).WillByDefault(Return(TRUE));
	EXPECT_TRUE(clipboard.IsIncludeClipboardFormat(L"12345"));
}

// 標準フォーマット以外の文字列を指定した場合
TEST(CClipboard, IsIncludeClipboardFormat3) {
	const UINT format = ::RegisterClipboardFormatW(UNITTEST_FORMAT_NAME);

	MockCClipboard clipboard;
	ON_CALL(clipboard, IsClipboardFormatAvailable(format)).WillByDefault(Return(TRUE));
	EXPECT_TRUE(clipboard.IsIncludeClipboardFormat(UNITTEST_FORMAT_NAME));
}

// 対象フォーマットのデータが存在しなかった場合に失敗することを確認するテスト
TEST(CClipboard, IsIncludeClipboardFormat4) {
	MockCClipboard clipboard;
	ON_CALL(clipboard, IsClipboardFormatAvailable(12345)).WillByDefault(Return(FALSE));
	EXPECT_FALSE(clipboard.IsIncludeClipboardFormat(L"12345"));
}

// フォーマット文字列が空だった場合は失敗する。
TEST(CClipboard, IsIncludeClipboardFormat5) {
	MockCClipboard clipboard;
	EXPECT_FALSE(clipboard.IsIncludeClipboardFormat(L""));
}

// 不明なモード値を指定すると失敗する。
TEST(CClipboard, SetClipboardByFormat1) {
	MockCClipboard clipboard;
	EXPECT_FALSE(clipboard.SetClipboardByFormat({L"テスト", 3}, L"12345", 99999, 1));
}

// フォーマット名が空文字列だと失敗する。
TEST(CClipboard, SetClipboardByFormat2) {
	MockCClipboard clipboard;
	EXPECT_FALSE(clipboard.SetClipboardByFormat({L"テスト", 3}, L"", 99999, 1));
}

// モード-1（バイナリデータ）のテスト。
// UTF-16 の符号単位（0x0000～0x00ff）を 0x00～0xff のバイト値にマップする。
// 終端モード0では文字列中の \0 をバイナリとして扱う（終端として認識しない）。
TEST(CClipboard, SetClipboardByFormat3) {
	MockCClipboard clipboard;
	constexpr std::array<BYTE, 4> expected{ 0x00, 0x01, 0xfe, 0xff };
	EXPECT_CALL(clipboard, GlobalAlloc(_, expected.size()));
	EXPECT_CALL(clipboard, SetClipboardData(12345, BytesInGlobalMemory(expected)));
	EXPECT_TRUE(clipboard.SetClipboardByFormat({L"\x00\x01\xfe\xff", 4}, L"12345", -1, 0));
}

// モード-1（バイナリデータ）のテスト。
// 0x100以上の値が含まれている場合は失敗する。
TEST(CClipboard, SetClipboardByFormat4) {
	MockCClipboard clipboard;
	EXPECT_CALL(clipboard, SetClipboardData(_, _)).Times(0);
	EXPECT_FALSE(clipboard.SetClipboardByFormat({L"\x100", 1}, L"12345", -1, 0));
}

// モード3（UTF-16）のテスト。コード変換を行わないパターン。
// 終端モードの自動判定を要求する。期待されるモードは2（2バイトの0値で終端する）。
TEST(CClipboard, SetClipboardByFormat5) {
	MockCClipboard clipboard;
	ON_CALL(clipboard, GlobalAlloc(_, _)).WillByDefault(::GlobalAlloc);
	EXPECT_CALL(clipboard, SetClipboardData(12345, WideStringInGlobalMemory(L"テスト")));
	EXPECT_TRUE(clipboard.SetClipboardByFormat({L"テスト", 3}, L"12345", 3, -1));
}

// 明示的な UTF-8 変換には共有設定だけが必要。実際のクリップボードには触れない。
struct ClipboardEncoding : ::testing::Test, env::ShareDataTestSuite {
	static void SetUpTestSuite() { SetUpShareData(); }
	static void TearDownTestSuite() { TearDownShareData(); }
};

TEST_F(ClipboardEncoding, SetClipboardByFormat6) {
	// 「テスト」の UTF-8 バイト列と自動選択された 1 バイトの終端。
	constexpr char expected[] = "\xe3\x83\x86\xe3\x82\xb9\xe3\x83\x88";
	MockCClipboard clipboard;
	EXPECT_CALL(clipboard, GlobalAlloc(_, sizeof(expected)));
	EXPECT_CALL(clipboard, SetClipboardData(12345, AnsiStringInGlobalMemory(expected)));
	EXPECT_TRUE(clipboard.SetClipboardByFormat({L"テスト", 3}, L"12345", CODE_UTF8, -1));
}

// モード-2のテスト。SetTextと同じ処理を行う。
TEST(CClipboard, SetClipboardByFormat7) {
	constexpr std::wstring_view text = L"テスト";
	MockCClipboard clipboard;
	EXPECT_CALL(clipboard, SetClipboardData(CF_UNICODETEXT, WideStringInGlobalMemory(text)));

	// 既存のコードに実装ミスがあり、成功してもfalseを返してしまう…。
//	EXPECT_TRUE(clipboard.SetClipboardByFormat({text.data(), text.size()}, L"CF_UNICODETEXT", -2, 0));
	EXPECT_FALSE(clipboard.SetClipboardByFormat({text.data(), text.size()}, L"CF_UNICODETEXT", -2, 0));
}

// モード-2以外でGlobalAllocが失敗した場合。
TEST(CClipboard, SetClipboardByFormat8) {
	MockCClipboard clipboard;
	ON_CALL(clipboard, GlobalAlloc(_, _)).WillByDefault(Return(nullptr));
	EXPECT_FALSE(clipboard.SetClipboardByFormat({L"テスト", 3}, L"12345", 3, -1));
}

// フォーマット名が空文字列だった場合は即失敗する。
TEST(CClipboard, GetClipboardByFormat1) {
	MockCClipboard clipboard;
	CNativeW buffer(L"dummy");
	CEol eol(EEolType::cr_and_lf);
	EXPECT_FALSE(clipboard.GetClipboardByFormat(buffer, L"", -1, 0, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), L"");
}

// 要求されたフォーマットのデータがクリップボードに存在しなければ失敗する。
TEST(CClipboard, GetClipboardByFormat2) {
	MockCClipboard clipboard;
	CNativeW buffer(L"dummy");
	CEol eol(EEolType::cr_and_lf);
	ON_CALL(clipboard, IsClipboardFormatAvailable(12345)).WillByDefault(Return(FALSE));
	EXPECT_FALSE(clipboard.GetClipboardByFormat(buffer, L"12345", -1, 0, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), L"");
}

// GetClipboardDataが失敗した場合。
TEST(CClipboard, GetClipboardByFormat3) {
	MockCClipboard clipboard;
	CNativeW buffer(L"dummy");
	CEol eol(EEolType::cr_and_lf);
	ON_CALL(clipboard, IsClipboardFormatAvailable(12345)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(12345)).WillByDefault(Return(nullptr));
	EXPECT_FALSE(clipboard.GetClipboardByFormat(buffer, L"12345", -1, 0, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), L"");
}

// GlobalLockが失敗した場合。
TEST(CClipboard, GetClipboardByFormat4) {
	MockCClipboard clipboard;
	CNativeW buffer(L"dummy");
	CEol eol(EEolType::cr_and_lf);
	ON_CALL(clipboard, IsClipboardFormatAvailable(12345)).WillByDefault(Return(TRUE));
	cxx::GlobalString memory{ std::string_view{ "data" } };
	ASSERT_NE(nullptr, memory.Get());
	ON_CALL(clipboard, GetClipboardData(12345)).WillByDefault(Return(memory.Get()));
	ON_CALL(clipboard, GlobalLock(memory.Get())).WillByDefault(Return(nullptr));
	EXPECT_FALSE(clipboard.GetClipboardByFormat(buffer, L"12345", -1, 0, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), L"");
}

// モード-1（バイナリデータ）のテスト。
// 0x00～0xff のバイト値を UTF-16 の符号単位（0x0000～0x00ff）にマップする。
// 終端モード0ではデータ中の \0 をバイナリとして扱う（終端として認識しない）。
TEST(CClipboard, GetClipboardByFormat5) {
	std::string_view ansiText{ "\x00\xff", 2 };
	cxx::GlobalString memory{ ansiText };
	MockCClipboard clipboard;
	CNativeW buffer;
	CEol eol(EEolType::cr_and_lf);
	ON_CALL(clipboard, IsClipboardFormatAvailable(12345)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(12345)).WillByDefault(Return(memory.Get()));
	ON_CALL(clipboard, GlobalLock(_)).WillByDefault(::GlobalLock);
	EXPECT_TRUE(clipboard.GetClipboardByFormat(buffer, L"12345", -1, 0, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), L"\x00\xff");
}

// モード3（UTF-16）のテスト。コード変換を行わないパターン。
// 終端モードには2を設定する（2バイトの0値で終端されていることを期待する）。
TEST(CClipboard, GetClipboardByFormat6) {
	std::wstring_view unicodeText{ L"テスト\0データ", 8 };
	cxx::GlobalWString memory{ unicodeText };
	MockCClipboard clipboard;
	CNativeW buffer;
	CEol eol(EEolType::cr_and_lf);
	ON_CALL(clipboard, IsClipboardFormatAvailable(12345)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(12345)).WillByDefault(Return(memory.Get()));
	ON_CALL(clipboard, GlobalLock(_)).WillByDefault(::GlobalLock);
	EXPECT_TRUE(clipboard.GetClipboardByFormat(buffer, L"12345", 3, 2, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), L"テスト");
}

// モード4（UTF-8）のテスト。コード変換を行う。
// 終端モードには1を設定する（1バイトの0値で終端されていることを期待する）。
TEST_F(ClipboardEncoding, GetClipboardByFormat7) {
	// 「テスト\0データ」を実行文字セットに依存せずに渡す。
	constexpr auto utf8Text = "\xe3\x83\x86\xe3\x82\xb9\xe3\x83\x88\0\xe3\x83\x87\xe3\x83\xbc\xe3\x82\xbf"sv;
	cxx::GlobalString memory{ utf8Text };
	MockCClipboard clipboard;
	CNativeW buffer;
	CEol eol(EEolType::cr_and_lf);
	ON_CALL(clipboard, IsClipboardFormatAvailable(12345)).WillByDefault(Return(TRUE));
	ON_CALL(clipboard, GetClipboardData(12345)).WillByDefault(Return(memory.Get()));
	EXPECT_TRUE(clipboard.GetClipboardByFormat(buffer, L"12345", CODE_UTF8, 1, eol));
	EXPECT_STREQ(buffer.GetStringPtr(), L"テスト");
}

// Test that clipboard retry constants are properly defined
TEST(CClipboard, ClipboardRetryConstants) {
	// Verify retry constants are sensible values
	EXPECT_GT(CClipboard::CLIPBOARD_RETRY_COUNT, 1);
	EXPECT_GE(CClipboard::CLIPBOARD_RETRY_DELAY_MS, 0);
	EXPECT_LE(CClipboard::CLIPBOARD_RETRY_COUNT, 100);  // Should not be excessive
	EXPECT_LE(CClipboard::CLIPBOARD_RETRY_DELAY_MS, 1000);  // Should not be too long
}

namespace cxx {

TEST(GlobalData, test001)
{
	cxx::GlobalData<char> memory{ 5 };
	EXPECT_THAT(memory.get(), NotNull());
	EXPECT_THAT(memory.size(), 5U);

	EXPECT_THAT(memory.value(), '\0');

	EXPECT_THAT(memory.SetValue('a'), IsTrue());
	EXPECT_THAT(memory.value(), 'a');

	EXPECT_THAT(memory.SetData("test"), IsTrue());
	EXPECT_THAT(memory.data().data(), StrEq("test"));
}

TEST(GlobalData, test101)
{
	cxx::GlobalData<char> memory{ nullptr };
	EXPECT_THAT(memory.get(), IsNull());
	EXPECT_THAT(memory.size(), 0U);

	EXPECT_THAT(memory.value(), '\0');

	memory.Lock([](LPCSTR) {
		//何もしない
	});
}

} // namespace cxx

namespace ole {

TEST(CDropSource, QueryContinueDrag001)
{
	const auto target = std::make_unique<CDropSource>(TRUE);

	EXPECT_HRESULT_EQ(target->QueryContinueDrag(TRUE, MK_LBUTTON), DRAGDROP_S_CANCEL);
	EXPECT_HRESULT_EQ(target->QueryContinueDrag(FALSE, MK_RBUTTON), DRAGDROP_S_CANCEL);

	EXPECT_HRESULT_EQ(target->QueryContinueDrag(FALSE, 0), DRAGDROP_S_DROP);

	EXPECT_HRESULT_SUCCEEDED(target->QueryContinueDrag(FALSE, MK_LBUTTON));
}

TEST(CDropSource, QueryContinueDrag002)
{
	const auto target = std::make_unique<CDropSource>(FALSE);

	EXPECT_HRESULT_EQ(target->QueryContinueDrag(FALSE, MK_LBUTTON), DRAGDROP_S_CANCEL);

	EXPECT_HRESULT_EQ(target->QueryContinueDrag(FALSE, 0), DRAGDROP_S_DROP);

	EXPECT_HRESULT_SUCCEEDED(target->QueryContinueDrag(FALSE, MK_RBUTTON));
}

TEST(CDropSource, GiveFeedback001)
{
	const auto target = std::make_unique<CDropSource>(TRUE);
	EXPECT_HRESULT_EQ(target->GiveFeedback(DROPEFFECT_MOVE), DRAGDROP_S_USEDEFAULTCURSORS);
}

/*!
 * DoDragDrop のテスト。
 */
TEST(CDropSource, DoDragDrop101)
{
	const auto target = std::make_unique<CDropSource>(true);

	LPDATAOBJECT pDataObject = nullptr;
	DWORD dwEffects = 0;
	EXPECT_HRESULT_EQ(target->DoDragDrop(pDataObject, dwEffects), DROPEFFECT_NONE);
}

/*!
 * 意図的にサポートしないメソッド のテスト。
 */
TEST(CopiedTextData, NotSupportedMethods)
{
	const auto target = std::make_unique<CDataObject>(L"abc", 3, FALSE);

	//構築後の変更はサポートしてない。
	EXPECT_HRESULT_EQ(target->SetData(nullptr, nullptr, FALSE), E_NOTIMPL);

	//固定値を返却するナゾ実装。たぶんバグ。（未実装なら、そう返すべき。）
	EXPECT_HRESULT_EQ(target->GetCanonicalFormatEtc(nullptr, nullptr), DATA_S_SAMEFORMATETC);

	//アドバイスはサポートしない。
	EXPECT_HRESULT_EQ(target->DAdvise(nullptr, 0, nullptr, nullptr), OLE_E_ADVISENOTSUPPORTED);
	EXPECT_HRESULT_EQ(target->DUnadvise(0), OLE_E_ADVISENOTSUPPORTED);
	EXPECT_HRESULT_EQ(target->EnumDAdvise(nullptr), OLE_E_ADVISENOTSUPPORTED);
}

/*!
 * EnumFormatEtc のテスト。
 */
TEST(CopiedTextData, EnumFormatEtc001)
{
	const auto target = std::make_unique<CDataObject>(L"abc", 3, FALSE);

	cxx::com_pointer<IEnumFORMATETC> pEnumFormatEtc = nullptr;
	EXPECT_HRESULT_EQ(target->EnumFormatEtc(DATADIR_SET, &pEnumFormatEtc), S_FALSE);
	EXPECT_THAT(pEnumFormatEtc, IsNull());

	EXPECT_HRESULT_SUCCEEDED(target->EnumFormatEtc(DATADIR_GET, &pEnumFormatEtc));
	EXPECT_THAT(pEnumFormatEtc, NotNull());

	FORMATETC format = {};
	ULONG fetched = 0;
	EXPECT_HRESULT_SUCCEEDED(pEnumFormatEtc->Next(1, &format, &fetched));
	EXPECT_THAT(fetched, 1UL);
	EXPECT_THAT(format.cfFormat, testing::Eq<CLIPFORMAT>(CF_UNICODETEXT));
	EXPECT_THAT(format.tymed, TYMED_HGLOBAL);

	// 全部で3つなので2個まではスキップできる
	EXPECT_HRESULT_SUCCEEDED(pEnumFormatEtc->Skip(2));

	// 現在位置が3つ目なので、さらにスキップしようとすると失敗する
	EXPECT_HRESULT_EQ(pEnumFormatEtc->Skip(1), S_FALSE);
}

/*!
 * QueryGetData のテスト。
 */
TEST(CopiedTextData, QueryGetData101)
{
	const auto target = std::make_unique<CDataObject>(L"abc", 3, FALSE);

	EXPECT_HRESULT_EQ(target->QueryGetData(nullptr), E_INVALIDARG);

	FORMATETC unknownFormat = { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	EXPECT_HRESULT_EQ(target->QueryGetData(&unknownFormat), DATA_E_FORMATETC);

	DVTARGETDEVICE targetDevice = {};
	FORMATETC withPtd = { CF_UNICODETEXT, &targetDevice, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	EXPECT_HRESULT_EQ(target->QueryGetData(&withPtd), DATA_E_FORMATETC);

	FORMATETC badAspect = { CF_UNICODETEXT, nullptr, DVASPECT_THUMBNAIL, -1, TYMED_HGLOBAL };
	EXPECT_HRESULT_EQ(target->QueryGetData(&badAspect), DATA_E_FORMATETC);

	FORMATETC badIndex = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, 0, TYMED_HGLOBAL };
	EXPECT_HRESULT_EQ(target->QueryGetData(&badIndex), DATA_E_FORMATETC);

	FORMATETC badTymed = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM };
	EXPECT_HRESULT_EQ(target->QueryGetData(&badTymed), DATA_E_FORMATETC);

	FORMATETC ok = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	EXPECT_HRESULT_SUCCEEDED(target->QueryGetData(&ok));
}

/*!
 * QueryGetData のテスト。
 *
 * このパターンはあり得ないのでそのうち削除する
 */
TEST(CopiedTextData, QueryGetData102)
{
	const auto target = std::make_unique<CDataObject>(L"abc", 3, FALSE);

	//データを空にする
	target->SetText(nullptr, 0, FALSE);

	FORMATETC format = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	EXPECT_THAT(target->QueryGetData(&format), OLE_E_NOTRUNNING);	// 👈バグです。サクラエディタは起動時にOLEを初期化するため、「OLE未実行」にはならない。
}

/*!
 * GetData のテスト。
 */
TEST(CopiedTextData, GetData001)
{
	const auto text = L"abc"s;
	const auto target = std::make_unique<CDataObject>(text.data(), text.size(), FALSE);

	FORMATETC format = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	STGMEDIUM medium = {};
	EXPECT_HRESULT_SUCCEEDED(target->GetData(&format, &medium));
	EXPECT_THAT(medium.tymed, TYMED_HGLOBAL);

	cxx::GlobalWString buffer(medium.hGlobal);
	EXPECT_THAT(buffer.wstring(), StrEq(text));
}

/*!
 * GetData のテスト。
 */
TEST(CopiedTextData, GetData101)
{
	const auto target = std::make_unique<CDataObject>(L"abc", 3, FALSE);

	STGMEDIUM emptyMedium = {};
	EXPECT_HRESULT_EQ(target->GetData(nullptr, &emptyMedium), E_INVALIDARG);

	FORMATETC format = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	EXPECT_HRESULT_EQ(target->GetData(&format, nullptr), E_INVALIDARG);

	FORMATETC unknownFormat = { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	EXPECT_HRESULT_EQ(target->GetData(&unknownFormat, &emptyMedium), DV_E_FORMATETC);

	FORMATETC badAspect = { CF_UNICODETEXT, nullptr, DVASPECT_THUMBNAIL, -1, TYMED_HGLOBAL };
	EXPECT_HRESULT_EQ(target->GetData(&badAspect, &emptyMedium), DV_E_DVASPECT);

	FORMATETC badIndex = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, 0, TYMED_HGLOBAL };
	EXPECT_HRESULT_EQ(target->GetData(&badIndex, &emptyMedium), DV_E_LINDEX);

	FORMATETC badTymed = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM };
	EXPECT_HRESULT_EQ(target->GetData(&badTymed, &emptyMedium), DV_E_TYMED);
}

/*!
 * GetData のテスト。
 *
 * このパターンはあり得ないのでそのうち削除する
 */
TEST(CopiedTextData, GetData102)
{
	const auto target = std::make_unique<CDataObject>(L"abc", 3, FALSE);

	//データを空にする
	target->SetText(nullptr, 0, FALSE);

	FORMATETC format = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	STGMEDIUM emptyMedium = {};
	EXPECT_HRESULT_EQ(target->GetData(&format, &emptyMedium), OLE_E_NOTRUNNING);	// 👈バグです。サクラエディタは起動時にOLEを初期化するため、「OLE未実行」にはならない。
}

/*!
 * GetDataHere のテスト。
 */
TEST(CopiedTextData, GetDataHere001)
{
	const auto text = L"abcdef"s;

	const auto target = std::make_unique<CDataObject>(text.data(), text.size(), FALSE);

	FORMATETC format = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };

	STGMEDIUM medium = {};
	medium.tymed = TYMED_HGLOBAL;

	cxx::GlobalWString buffer(text.size());
	medium.hGlobal = buffer;

	EXPECT_HRESULT_SUCCEEDED(target->GetDataHere(&format, &medium));
	EXPECT_THAT(buffer.wstring(), StrEq(text));
}

/*!
 * GetDataHere のテスト。
 */
TEST(CopiedTextData, GetDataHere101)
{
	const auto target = std::make_unique<CDataObject>(L"abc", 3, FALSE);

	FORMATETC format = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	EXPECT_HRESULT_EQ(target->GetDataHere(&format, nullptr), E_INVALIDARG);

	STGMEDIUM emptyMedium = {};
	EXPECT_HRESULT_EQ(target->GetDataHere(nullptr, &emptyMedium), E_INVALIDARG);

	STGMEDIUM nullMedium = {};
	nullMedium.tymed = TYMED_HGLOBAL;
	nullMedium.hGlobal = nullptr;
	EXPECT_HRESULT_EQ(target->GetDataHere(&format, &nullMedium), E_INVALIDARG);

	cxx::GlobalWString buffer(64);

	STGMEDIUM medium = {};
	medium.tymed = TYMED_HGLOBAL;
	medium.hGlobal = buffer;

	FORMATETC unknownFormat = { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
	EXPECT_HRESULT_EQ(target->GetDataHere(&unknownFormat, &medium), DV_E_FORMATETC);

	FORMATETC badAspect = { CF_UNICODETEXT, nullptr, DVASPECT_THUMBNAIL, -1, TYMED_HGLOBAL };
	EXPECT_HRESULT_EQ(target->GetDataHere(&badAspect, &medium), DV_E_DVASPECT);

	FORMATETC badIndex = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, 0, TYMED_HGLOBAL };
	EXPECT_HRESULT_EQ(target->GetDataHere(&badIndex, &medium), DV_E_LINDEX);

	FORMATETC badTymed = { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM };
	EXPECT_HRESULT_EQ(target->GetDataHere(&badTymed, &medium), DV_E_TYMED);

	cxx::GlobalWString smallBuffer(2);

	STGMEDIUM smallMedium = {};
	smallMedium.tymed = TYMED_HGLOBAL;
	smallMedium.hGlobal = smallBuffer;

	EXPECT_HRESULT_EQ(target->GetDataHere(&format, &smallMedium), STG_E_MEDIUMFULL);
}

/*!
 * CEnumFORMATETC のテスト。
 */
TEST(CEnumFORMATETC, test001)
{
	auto targetOwner = CEnumFORMATETC::to_com_pointer(std::make_unique<CEnumFORMATETC>(nullptr));
	auto* target = targetOwner.GetInterfacePtr();

	//AddRefする。内部カウンタが増えて2になる
	EXPECT_THAT(target->AddRef(), 2UL);

	//Cloneは未実装。
	EXPECT_THAT(target->Clone(nullptr), E_NOTIMPL);

	//Resetする。
	EXPECT_HRESULT_SUCCEEDED(target->Reset());

	//Releaseする。内部カウンタが減って1になる
	EXPECT_THAT(target->Release(), 1UL);

	//生ポインタなのでReleaseして解放する
	(void)targetOwner.Detach();
	EXPECT_THAT(target->Release(), 0UL);
}

} //namespace ole
