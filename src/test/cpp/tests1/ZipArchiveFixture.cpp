/*! @file */
/*
	Copyright (C) 2026, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
 */
#include "pch.h"

#include "ZipArchiveFixture.h"

#include <miniz-cpp/zip_file.hpp>
#include <utility>

namespace tests1 {

std::vector<ZipArchiveEntry> ReadZipArchive(const std::filesystem::path& zipPath)
{
	miniz_cpp::zip_file archive(zipPath.string());
	std::vector<ZipArchiveEntry> entries;
	auto names = archive.namelist();
	entries.reserve(names.size());
	for (auto& name : names) {
		auto content = !name.empty() && name.back() != '/' ? archive.read(name) : std::string{};
		entries.emplace_back(std::move(name), std::move(content));
	}
	return entries;
}

} // namespace tests1
