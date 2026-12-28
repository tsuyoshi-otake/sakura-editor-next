/*! @file
 * Copyright (C) 2026, Sakura Editor Organization
 * SPDX-License-Identifier: Zlib
 */
#include "StdAfx.h"
#include "tex/TexDocument.h"

#include "platform/process/BoundedProcessRunner.h"
#include "platform/process/WindowsExecutableResolver.h"

#include <filesystem>
#include <memory>

namespace tex {
namespace {
namespace fs = std::filesystem;

Pdf ReadPdf(const fs::path& path)
{
	const auto file = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (file == INVALID_HANDLE_VALUE) return {};
	const std::unique_ptr<void, decltype(&::CloseHandle)> handle(file, ::CloseHandle);
	BY_HANDLE_FILE_INFORMATION info{};
	if (::GetFileType(file) != FILE_TYPE_DISK || !::GetFileInformationByHandle(file, &info)
		|| (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
		|| info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow > kMaximumPdfBytes) return {};
	Pdf result;
	result.bytes.resize(info.nFileSizeLow);
	DWORD size{};
	if (!::ReadFile(file, result.bytes.data(), info.nFileSizeLow, &size, nullptr) || size != info.nFileSizeLow)
		return {};
	result.status = Status::Ready;
	return result;
}

// Own just the directory created here and the expected PDF. Do not recurse
// through a directory that could have acquired unrelated entries or links.
struct Output {
	fs::path folder{};
	fs::path pdf{};
	bool created{};
	~Output()
	{
		if (!created) return;
		::DeleteFileW(pdf.c_str());
		::RemoveDirectoryW(folder.c_str());
	}
};

std::wstring Diagnostic(const std::vector<std::uint8_t>& bytes)
{
	const int length = static_cast<int>(bytes.size());
	if (!length) return {};
	std::wstring text(length, L'\0');
	const auto count = ::MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(bytes.data()), length,
		text.data(), length);
	text.resize(count);
	if (text.size() > 1200) text.erase(0, text.size() - 1200);
	return text;
}

} // namespace

std::wstring PdfName(std::wstring_view source)
{
	const auto dot = source.rfind(L'.');
	if (dot == source.npos || !dot || source[dot - 1] == L'/' || source[dot - 1] == L'\\') return {};
	const std::wstring extension(source.substr(dot));
	if (_wcsicmp(extension.c_str(), L".tex") && _wcsicmp(extension.c_str(), L".ltx")
		&& _wcsicmp(extension.c_str(), L".latex")) return {};
	return std::wstring(source.substr(0, dot)) + L".pdf";
}

Pdf LoadLocal(std::wstring_view source, bool build, HANDLE cancel)
{
	const auto pdf = PdfName(source);
	if (pdf.empty() || source.find(L'\0') != source.npos || !platform::IsAbsoluteWindowsPath(source))
		return { Status::InvalidSource };
	if (cancel && ::WaitForSingleObject(cancel, 0) != WAIT_TIMEOUT) return { Status::Cancelled };
	if (!build) return ReadPdf(pdf);
	const auto executable = platform::ResolveWindowsExecutable(L"tectonic.exe");
	if (!executable) return { Status::EngineMissing };
	const fs::path input(source);
	GUID id{};
	wchar_t uuid[40]{};
	if (FAILED(::CoCreateGuid(&id)) || !::StringFromGUID2(id, uuid, 40)) return { Status::BuildFailed };
	Output output;
	output.folder = fs::temp_directory_path() / (std::wstring(L"sakura-tex-") + uuid);
	output.pdf = output.folder / fs::path(pdf).filename();
	output.created = ::CreateDirectoryW(output.folder.c_str(), nullptr) != FALSE;
	if (!output.created) return { Status::BuildFailed };
	using namespace platform::process;
	// No shell, magic comments, user recipes or automatic package downloads.
	BoundedProcessRequest request(*executable, input.parent_path().wstring(),
		{ L"--untrusted", L"--only-cached", L"--color", L"never", L"--outdir",
			output.folder.wstring(), input.wstring() });
	request.SetTimeoutMilliseconds(60000);
	request.SetMaximumStandardErrorBytes(256U << 10);
	request.SetMaximumStandardOutputBytes(256U << 10);
	const auto completed = RunBoundedProcess(request, cancel);
	if (completed.Status() == EBoundedProcessStatus::Cancelled) return { Status::Cancelled };
	if (completed.Status() == EBoundedProcessStatus::TimedOut) return { Status::TimedOut };
	if (!completed.Succeeded() || completed.ExitCode() != 0) {
		auto detail = Diagnostic(completed.StandardError());
		if (detail.empty()) detail = Diagnostic(completed.StandardOutput());
		return { Status::BuildFailed, {}, std::move(detail) };
	}
	return ReadPdf(output.pdf);
}

} // namespace tex
