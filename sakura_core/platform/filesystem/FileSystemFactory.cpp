/*! @file */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#include "CFileService.h"
#include "CWin32FileSystemProvider.h"

#include <sakura/foundation/CallbackBoundary.h>

#include <new>
#include <utility>

namespace platform::filesystem {
namespace {

using ServiceResult = FileResult<std::unique_ptr<IFileService>>;

[[nodiscard]] ServiceResult MakeService(bool local)
{
	// The service becomes observable only once the requested provider is
	// installed. Even a failure to allocate the diagnostic leaves a typed
	// failure with no partially configured service.
	const wchar_t* diagnostic = L"file service construction failed";
	auto result = foundation::CallbackBoundary::Invoke([&] {
		try {
			auto service = std::make_unique<CFileService>();
			if (local) {
				auto registration = service->RegisterProvider(L"file", std::make_shared<CWin32FileSystemProvider>());
				if (!registration.Succeeded()) {
					return ServiceResult::Failure(registration.Status(), std::move(registration).TakeDiagnostic());
				}
			}
			return ServiceResult::Success(std::move(service));
		} catch (const std::bad_alloc&) {
			diagnostic = L"file service allocation failed";
			return ServiceResult::Failure(EFileResultStatus::Failed);
		}
	}, []() noexcept { return ServiceResult::Failure(EFileResultStatus::Failed); });
	if (!result.Succeeded() && result.Diagnostic().empty()) {
		(void)foundation::CallbackBoundary::Try([&] { result = ServiceResult::Failure(result.Status(), diagnostic); });
	}
	return result;
}

} // namespace

FileResult<std::unique_ptr<IFileService>> CreateFileService()
{
	return MakeService(false);
}

FileResult<std::unique_ptr<IFileService>> CreateWin32FileService()
{
	return MakeService(true);
}

} // namespace platform::filesystem
