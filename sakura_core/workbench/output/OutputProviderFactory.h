/*! @file
 * @brief One-shot Output provider selection and construction boundary.
 */
/*
 * Copyright (C) 2026, Sakura Editor Organization
 *
 * SPDX-License-Identifier: Zlib
 */

#pragma once

#include "workbench/output/IOutputService.h"
#include "workbench/output/OutputProviderTypes.h"

#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace workbench::output {

//! A provider creator is an explicit composition seam.  The creator must
//! return exactly one fully initialized provider or null.  It must not return
//! a C++ provider for a Rust request.
using OutputProviderCreator = std::function<std::unique_ptr<IOutputService>(
	const OutputServiceLimits&)>;

class OutputProviderFactoryDependencies final {
public:
	OutputProviderFactoryDependencies() = default;
	//! Test-only creator pair. Production leaves both empty. A Rust request
	//! never uses the C++ creator, including when Rust is compiled out.
	OutputProviderFactoryDependencies(OutputProviderCreator cpp, OutputProviderCreator rust)
		: m_cpp(std::move(cpp)), m_rust(std::move(rust)) {}

	[[nodiscard]] const OutputProviderCreator* OverrideFor(EOutputProviderKind kind) const noexcept
	{
		switch (kind) {
		case EOutputProviderKind::Cpp: return m_cpp ? &m_cpp : nullptr;
		case EOutputProviderKind::Rust: return m_rust ? &m_rust : nullptr;
		default: return nullptr;
		}
	}

private:
	OutputProviderCreator m_cpp;
	OutputProviderCreator m_rust;
};

struct OutputProviderFactoryRequest final {
	EOutputProviderKind kind{ EOutputProviderKind::Cpp };
	OutputServiceLimits limits{};
};

class OutputProviderFactoryResult final {
public:
	OutputProviderFactoryResult() = default;
	OutputProviderFactoryResult(std::unique_ptr<IOutputService> provider, const OutputProviderHealthSnapshot& health)
		: m_provider(std::move(provider)), m_health(health) {}
	OutputProviderFactoryResult(std::string diagnostic, const OutputProviderHealthSnapshot& health)
		: m_diagnostic(std::move(diagnostic)), m_health(health) {}

	[[nodiscard]] bool Succeeded() const noexcept
	{
		return m_health.factoryStatus == EOutputProviderFactoryStatus::Created && m_provider != nullptr;
	}
	[[nodiscard]] const OutputProviderHealthSnapshot& Health() const noexcept { return m_health; }
	[[nodiscard]] std::string TakeDiagnostic() && noexcept { return std::move(m_diagnostic); }
	[[nodiscard]] std::unique_ptr<IOutputService> TakeProvider() && noexcept
	{
		return Succeeded() ? std::move(m_provider) : nullptr;
	}

private:
	std::unique_ptr<IOutputService> m_provider;
	std::string m_diagnostic;
	OutputProviderHealthSnapshot m_health{};
};

//! Returns the compile-selected default.  Only the output backend selector
//! controls this value; UTF-16/SIMD selectors are intentionally ignored.
[[nodiscard]] EOutputProviderKind DefaultOutputProviderKind() noexcept;

//! Builds exactly the requested provider.  This function never probes one
//! provider and then substitutes another provider on failure.
[[nodiscard]] OutputProviderFactoryResult CreateOutputProvider(
	const OutputProviderFactoryRequest& request,
	const OutputProviderFactoryDependencies& dependencies = {});

} // namespace workbench::output
