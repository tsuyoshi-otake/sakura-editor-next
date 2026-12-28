/*! @file */
/*
Copyright (C) 2026, Sakura Editor Organization

SPDX-License-Identifier: Zlib
*/
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace senp {

//! Manifest entries are constructed only once all of the entry's fields have
//! decoded. They remain independently movable in the published catalog.
class LanguageContribution final {
public:
	LanguageContribution(
		std::wstring id, std::vector<std::wstring> aliases,
		std::vector<std::wstring> extensions, std::vector<std::wstring> filenames,
		std::vector<std::wstring> filenamePatterns, std::vector<std::wstring> mimetypes,
		std::wstring firstLine, std::wstring configuration) noexcept
		: m_id(std::move(id)), m_aliases(std::move(aliases)),
		  m_extensions(std::move(extensions)), m_filenames(std::move(filenames)),
		  m_filenamePatterns(std::move(filenamePatterns)), m_mimetypes(std::move(mimetypes)),
		  m_firstLine(std::move(firstLine)), m_configuration(std::move(configuration)) {}
	[[nodiscard]] const std::wstring& Id() const noexcept { return m_id; }
	[[nodiscard]] const std::vector<std::wstring>& Aliases() const noexcept { return m_aliases; }
	[[nodiscard]] const std::vector<std::wstring>& Extensions() const noexcept { return m_extensions; }
	[[nodiscard]] const std::vector<std::wstring>& Filenames() const noexcept { return m_filenames; }
	[[nodiscard]] const std::vector<std::wstring>& FilenamePatterns() const noexcept { return m_filenamePatterns; }
	[[nodiscard]] const std::vector<std::wstring>& Mimetypes() const noexcept { return m_mimetypes; }
	[[nodiscard]] const std::wstring& FirstLine() const noexcept { return m_firstLine; }
	[[nodiscard]] const std::wstring& Configuration() const noexcept { return m_configuration; }
private:
	[[nodiscard]] friend bool operator==(const LanguageContribution&, const LanguageContribution&) = default;
	std::wstring m_id;
	std::vector<std::wstring> m_aliases;
	std::vector<std::wstring> m_extensions;
	std::vector<std::wstring> m_filenames;
	std::vector<std::wstring> m_filenamePatterns;
	std::vector<std::wstring> m_mimetypes;
	std::wstring m_firstLine;
	std::wstring m_configuration;
};

class GrammarContribution final {
public:
	GrammarContribution(
		std::wstring language, std::wstring scopeName,
		std::wstring path, std::vector<std::wstring> injectTo) noexcept
		: m_language(std::move(language)), m_scopeName(std::move(scopeName)),
		  m_path(std::move(path)), m_injectTo(std::move(injectTo)) {}
	[[nodiscard]] const std::wstring& Language() const noexcept { return m_language; }
	[[nodiscard]] const std::wstring& ScopeName() const noexcept { return m_scopeName; }
	[[nodiscard]] const std::wstring& Path() const noexcept { return m_path; }
	[[nodiscard]] const std::vector<std::wstring>& InjectTo() const noexcept { return m_injectTo; }
private:
	[[nodiscard]] friend bool operator==(const GrammarContribution&, const GrammarContribution&) = default;
	std::wstring m_language;
	std::wstring m_scopeName;
	std::wstring m_path;
	std::vector<std::wstring> m_injectTo;
};

class ViewContainerContribution final {
public:
	ViewContainerContribution(
		std::wstring id, std::wstring title,
		std::wstring icon, std::int32_t order = 0) noexcept
		: m_id(std::move(id)), m_title(std::move(title)),
		  m_icon(std::move(icon)), m_order(order) {}
	[[nodiscard]] const std::wstring& Id() const noexcept { return m_id; }
	[[nodiscard]] const std::wstring& Title() const noexcept { return m_title; }
	[[nodiscard]] const std::wstring& Icon() const noexcept { return m_icon; }
	[[nodiscard]] std::int32_t Order() const noexcept { return m_order; }
private:
	[[nodiscard]] friend bool operator==(const ViewContainerContribution&, const ViewContainerContribution&) = default;
	std::wstring m_id;
	std::wstring m_title;
	std::wstring m_icon;
	std::int32_t m_order;
};

class ViewContribution final {
public:
	ViewContribution(
		std::wstring id, std::wstring containerId,
		std::wstring title, std::wstring provider,
		std::int32_t order = 0) noexcept
		: m_id(std::move(id)), m_containerId(std::move(containerId)),
		  m_title(std::move(title)), m_provider(std::move(provider)),
		  m_order(order) {}
	[[nodiscard]] const std::wstring& Id() const noexcept { return m_id; }
	[[nodiscard]] const std::wstring& ContainerId() const noexcept { return m_containerId; }
	[[nodiscard]] const std::wstring& Title() const noexcept { return m_title; }
	[[nodiscard]] const std::wstring& Provider() const noexcept { return m_provider; }
	[[nodiscard]] std::int32_t Order() const noexcept { return m_order; }
private:
	[[nodiscard]] friend bool operator==(const ViewContribution&, const ViewContribution&) = default;
	std::wstring m_id;
	std::wstring m_containerId;
	std::wstring m_title;
	std::wstring m_provider;
	std::int32_t m_order;
};

//! One declared command. `icon` is the manifest's `$(codicon)` ThemeIcon or
//! package-relative image path, or empty when it names none; a path draws
//! only as an inline Tree item action. Immutable once constructed: a parsed
//! manifest command never changes shape after it is recorded.
class CommandContribution final {
public:
	CommandContribution(std::wstring command, std::wstring title, std::wstring icon = {}) noexcept
		: m_command(std::move(command)), m_title(std::move(title)), m_icon(std::move(icon))
	{
	}

	[[nodiscard]] const std::wstring& Command() const noexcept { return m_command; }
	[[nodiscard]] const std::wstring& Title() const noexcept { return m_title; }
	[[nodiscard]] const std::wstring& Icon() const noexcept { return m_icon; }

private:
	// The defaulted comparison is compiler-synthesized machinery, not part of
	// this type's public accessor surface, so it lives with the data it
	// compares rather than as the class's last public declaration.
	[[nodiscard]] friend bool operator==(const CommandContribution&, const CommandContribution&) = default;

	std::wstring m_command;
	std::wstring m_title;
	std::wstring m_icon;
};

//! One `menus["view/item/context"]` item: a declared, icon-bearing command drawn
//! inline on the rows whose contextValue contains every `contains` token and
//! equals every `equals` value. An empty `views` means every View of the package.
//! Built incrementally by its manifest parser (`command` is filled in only once
//! the enclosing declared command has been verified), hence the mutator methods
//! rather than a one-shot constructor.
class ViewItemMenuContribution final {
public:
	ViewItemMenuContribution() = default;
	//! Convenience constructor for a fully-known item (tests and fixtures that
	//! do not go through the incremental manifest parser).
	ViewItemMenuContribution(std::wstring command, std::vector<std::wstring> views,
		std::vector<std::wstring> contains, std::vector<std::wstring> equals) noexcept
		: m_command(std::move(command)), m_views(std::move(views)), m_contains(std::move(contains)),
		m_equals(std::move(equals))
	{
	}

	void SetCommand(std::wstring command) { m_command = std::move(command); }
	void AddView(std::wstring view) { m_views.push_back(std::move(view)); }
	void AddContains(std::wstring token) { m_contains.push_back(std::move(token)); }
	void AddEquals(std::wstring value) { m_equals.push_back(std::move(value)); }

	[[nodiscard]] const std::wstring& Command() const noexcept { return m_command; }
	[[nodiscard]] const std::vector<std::wstring>& Views() const noexcept { return m_views; }
	[[nodiscard]] const std::vector<std::wstring>& Contains() const noexcept { return m_contains; }
	[[nodiscard]] const std::vector<std::wstring>& Equals() const noexcept { return m_equals; }

private:
	// See CommandContribution: the defaulted comparison is not an accessor,
	// so it is declared with the private data it compares.
	[[nodiscard]] friend bool operator==(const ViewItemMenuContribution&, const ViewItemMenuContribution&) = default;

	std::wstring m_command;
	std::vector<std::wstring> m_views;
	std::vector<std::wstring> m_contains;
	std::vector<std::wstring> m_equals;
};

//! One `menus["view/title"]` item: a declared, icon-bearing command placed in
//! the inline `navigation` group of each View its `when` clause names.
class ViewTitleMenuContribution final {
public:
	ViewTitleMenuContribution(std::wstring command, std::vector<std::wstring> views) noexcept
		: m_command(std::move(command)), m_views(std::move(views))
	{
	}

	[[nodiscard]] const std::wstring& Command() const noexcept { return m_command; }
	[[nodiscard]] const std::vector<std::wstring>& Views() const noexcept { return m_views; }

private:
	// See CommandContribution: the defaulted comparison is not an accessor,
	// so it is declared with the private data it compares.
	[[nodiscard]] friend bool operator==(const ViewTitleMenuContribution&, const ViewTitleMenuContribution&) = default;

	std::wstring m_command;
	std::vector<std::wstring> m_views;
};

//! Package-authority metadata, not permission to execute or issue tool grants.
class RuntimeContribution final {
public:
	RuntimeContribution() = default;
	RuntimeContribution(std::uint32_t schema, std::wstring abi, std::vector<std::wstring> activation = {},
		std::vector<std::wstring> capabilities = {}, bool compatible = true,
		std::vector<CommandContribution> commands = {}, std::vector<ViewTitleMenuContribution> titles = {},
		std::vector<ViewItemMenuContribution> items = {}) noexcept
		: m_schemaVersion(schema), m_abi(std::move(abi)), m_activationEvents(std::move(activation)),
		  m_capabilities(std::move(capabilities)), m_compatible(compatible), m_commands(std::move(commands)),
		  m_viewTitle(std::move(titles)), m_viewItemContext(std::move(items)) {}
	[[nodiscard]] std::uint32_t SchemaVersion() const noexcept { return m_schemaVersion; }
	[[nodiscard]] const std::wstring& Abi() const noexcept { return m_abi; }
	[[nodiscard]] const auto& ActivationEvents() const noexcept { return m_activationEvents; }
	[[nodiscard]] const auto& Capabilities() const noexcept { return m_capabilities; }
	//! Decided by sakura_senp, the only owner of the runtime ABI. An installed
	//! package built for another WIT world can be refreshed or removed, but
	//! never activated or granted tools.
	[[nodiscard]] bool Compatible() const noexcept { return m_compatible; }
	[[nodiscard]] const auto& Commands() const noexcept { return m_commands; }
	[[nodiscard]] const auto& ViewTitle() const noexcept { return m_viewTitle; }
	[[nodiscard]] const auto& ViewItemContext() const noexcept { return m_viewItemContext; }
	//! The manifest parser adds declarations only after validating the entry
	//! against the commands it has already accepted for this runtime.
	void AddCommand(CommandContribution command) { m_commands.push_back(std::move(command)); }
	void AddViewTitle(ViewTitleMenuContribution item) { m_viewTitle.push_back(std::move(item)); }
	void AddViewItemContext(ViewItemMenuContribution item) { m_viewItemContext.push_back(std::move(item)); }
private:
	[[nodiscard]] friend bool operator==(const RuntimeContribution&, const RuntimeContribution&) = default;
	std::uint32_t m_schemaVersion{ 1 };
	std::wstring m_abi;
	std::vector<std::wstring> m_activationEvents;
	std::vector<std::wstring> m_capabilities;
	bool m_compatible{ true };
	std::vector<CommandContribution> m_commands;
	std::vector<ViewTitleMenuContribution> m_viewTitle;
	std::vector<ViewItemMenuContribution> m_viewItemContext;
};

enum class EManagementState : std::uint8_t {
	Created,
	Ready,
	ReadyWithDiagnostics,
	Failed,
	Stopped,
};

//! Borrowed input for constructing a catalog record. All strings are copied
//! into the descriptor before the manifest or tool output can be released.
struct ExtensionListing final {
	const std::wstring_view id{};
	const std::wstring_view displayName{};
	const std::wstring_view version{};
	const std::wstring_view publisher{};
	const std::wstring_view description{};
	const std::wstring_view extensionPath{};
	const std::wstring_view modulePath{};
	//! SHA-256 of the runtime component validated by the package authority.
	//! Empty only for a declarative extension without a module.
	const std::wstring_view moduleSha256{};
	const std::wstring_view archiveSha256{};
	const bool installed = true;
	const bool builtIn = false;
	const bool enabled = false;
	const bool signedPackage = false;
	const bool contributesIndentDecorations = false;
	const std::wstring_view trust{};
	//! Nonempty for a kind:"invalid" marker. Such a row cannot be enabled,
	//! activated, or granted authority. An undecodable line uses "invalidRow".
	const std::wstring_view invalidCode{};
	//! Bounded display text for an invalid row.
	const std::wstring_view invalidMessage{};
	//! File name under profiles/ for removing an invalid row. Its manifest id
	//! cannot be relied on. Installed rows derive the name from their id.
	const std::wstring_view stateName{};
};

//! One registration is an indivisible value. A new package revision replaces
//! the whole record so consumers cannot mix identities, grants or manifests.
class ExtensionDescriptor final {
public:
	ExtensionDescriptor() = default;
	explicit ExtensionDescriptor(const ExtensionListing& listing,
		std::vector<LanguageContribution> languages = {}, std::vector<GrammarContribution> grammars = {},
		std::vector<ViewContainerContribution> containers = {}, std::vector<ViewContribution> views = {},
		RuntimeContribution runtime = {})
		: m_id(listing.id), m_displayName(listing.displayName),
		  m_version(listing.version), m_publisher(listing.publisher),
		  m_description(listing.description), m_extensionPath(listing.extensionPath),
		  m_modulePath(listing.modulePath), m_moduleSha256(listing.moduleSha256),
		  m_archiveSha256(listing.archiveSha256), m_installed(listing.installed),
		  m_builtIn(listing.builtIn), m_enabled(listing.enabled),
		  m_signedPackage(listing.signedPackage), m_contributesIndentDecorations(listing.contributesIndentDecorations),
		  m_trust(listing.trust), m_invalidCode(listing.invalidCode),
		  m_invalidMessage(listing.invalidMessage), m_stateName(listing.stateName),
		  m_languages(std::move(languages)), m_grammars(std::move(grammars)),
		  m_viewContainers(std::move(containers)), m_views(std::move(views)), m_runtime(std::move(runtime)) {}
	[[nodiscard]] const std::wstring& Id() const noexcept { return m_id; }
	[[nodiscard]] const std::wstring& DisplayName() const noexcept { return m_displayName; }
	[[nodiscard]] const std::wstring& Version() const noexcept { return m_version; }
	[[nodiscard]] const std::wstring& Publisher() const noexcept { return m_publisher; }
	[[nodiscard]] const std::wstring& Description() const noexcept { return m_description; }
	[[nodiscard]] const std::wstring& ExtensionPath() const noexcept { return m_extensionPath; }
	[[nodiscard]] const std::wstring& ModulePath() const noexcept { return m_modulePath; }
	[[nodiscard]] const std::wstring& ModuleSha256() const noexcept { return m_moduleSha256; }
	[[nodiscard]] const std::wstring& ArchiveSha256() const noexcept { return m_archiveSha256; }
	[[nodiscard]] bool Installed() const noexcept { return m_installed; }
	[[nodiscard]] bool BuiltIn() const noexcept { return m_builtIn; }
	[[nodiscard]] bool Enabled() const noexcept { return m_enabled; }
	[[nodiscard]] bool SignedPackage() const noexcept { return m_signedPackage; }
	[[nodiscard]] bool ContributesIndentDecorations() const noexcept { return m_contributesIndentDecorations; }
	[[nodiscard]] const std::wstring& Trust() const noexcept { return m_trust; }
	[[nodiscard]] const std::wstring& InvalidCode() const noexcept { return m_invalidCode; }
	[[nodiscard]] const std::wstring& InvalidMessage() const noexcept { return m_invalidMessage; }
	[[nodiscard]] const std::wstring& StateName() const noexcept { return m_stateName; }
	[[nodiscard]] const auto& Languages() const noexcept { return m_languages; }
	[[nodiscard]] const auto& Grammars() const noexcept { return m_grammars; }
	[[nodiscard]] const auto& ViewContainers() const noexcept { return m_viewContainers; }
	[[nodiscard]] const auto& Views() const noexcept { return m_views; }
	[[nodiscard]] const auto& Runtime() const noexcept { return m_runtime; }
private:
	[[nodiscard]] friend bool operator==(const ExtensionDescriptor&, const ExtensionDescriptor&) = default;
	std::wstring m_id;
	std::wstring m_displayName;
	std::wstring m_version;
	std::wstring m_publisher;
	std::wstring m_description;
	std::wstring m_extensionPath;
	std::wstring m_modulePath;
	std::wstring m_moduleSha256;
	std::wstring m_archiveSha256;
	bool m_installed = true;
	bool m_builtIn = false;
	bool m_enabled = false;
	bool m_signedPackage = false;
	bool m_contributesIndentDecorations = false;
	std::wstring m_trust;
	std::wstring m_invalidCode;
	std::wstring m_invalidMessage;
	std::wstring m_stateName;
	std::vector<LanguageContribution> m_languages;
	std::vector<GrammarContribution> m_grammars;
	std::vector<ViewContainerContribution> m_viewContainers;
	std::vector<ViewContribution> m_views;
	RuntimeContribution m_runtime;
};

//! Decode bounded output from the package authority. These functions perform
//! no filesystem access and do not make unverified manifests installable.
//! `list` emits JSON Lines: one object per package, so one bad line degrades
//! to an invalid descriptor instead of discarding the whole listing.
[[nodiscard]] std::optional<std::vector<ExtensionDescriptor>> DecodeInstalledExtensions(std::string_view output);
[[nodiscard]] std::optional<ExtensionDescriptor> DecodeBuiltInExtension(std::string_view json);

//! Stable IDs of every package embedded in this executable, in catalog order.
//! Presentation that keys built-in metadata by ID is checked against this list.
[[nodiscard]] std::vector<std::wstring_view> EmbeddedBuiltInExtensionIds();

//! Startup's decision for an embedded built-in that the profile lacks or holds
//! in an outdated copy: true when startup installs or refreshes it before the
//! runtime starts. An explicit uninstall is honored across product updates. An
//! installed-by-default built-in is installed whenever the profile lacks it, so
//! a product update brings it into an existing profile; an offered one is only
//! refreshed when the profile already holds it as a built-in.
[[nodiscard]] bool StartupInstallsBuiltIn(std::wstring_view extensionId,
	bool explicitlyUninstalled, bool installedAsBuiltIn) noexcept;

//! Only the management service updates a live catalog, under its package
//! lock. Callers receive one coherent state, revision, listing and diagnostic.
class ManagementSnapshot final {
public:
	ManagementSnapshot() = default;
	ManagementSnapshot(EManagementState state, std::uint64_t revision, std::vector<ExtensionDescriptor> extensions = {},
		std::wstring diagnostic = {}) noexcept
		: m_state(state), m_revision(revision), m_extensions(std::move(extensions)), m_diagnostic(std::move(diagnostic)) {}
	[[nodiscard]] EManagementState State() const noexcept { return m_state; }
	[[nodiscard]] std::uint64_t Revision() const noexcept { return m_revision; }
	[[nodiscard]] const std::vector<ExtensionDescriptor>& Extensions() const noexcept { return m_extensions; }
	[[nodiscard]] const std::wstring& Diagnostic() const noexcept { return m_diagnostic; }
private:
	friend class CWin32SenpManagementService;
	EManagementState m_state{ EManagementState::Created };
	std::uint64_t m_revision{};
	std::vector<ExtensionDescriptor> m_extensions;
	std::wstring m_diagnostic;
};

enum class EManagementOperationStatus : std::uint8_t {
	Succeeded,
	AlreadyReady,
	InvalidRequest,
	Unavailable,
	Failed,
	Stopped,
};

class ManagementOperationResult final {
public:
	ManagementOperationResult() = default;
	ManagementOperationResult(EManagementOperationStatus status, ManagementSnapshot snapshot) noexcept
		: m_status(status), m_snapshot(std::move(snapshot)) {}
	[[nodiscard]] EManagementOperationStatus Status() const noexcept { return m_status; }
	[[nodiscard]] const ManagementSnapshot& Snapshot() const noexcept { return m_snapshot; }
	[[nodiscard]] bool Succeeded() const noexcept
	{
		return m_status == EManagementOperationStatus::Succeeded
			|| m_status == EManagementOperationStatus::AlreadyReady;
	}
private:
	EManagementOperationStatus m_status{ EManagementOperationStatus::Failed };
	ManagementSnapshot m_snapshot;
};

class ISenpManagementService {
public:
	virtual ~ISenpManagementService() = default;
	[[nodiscard]] virtual ManagementOperationResult Start() = 0;
	[[nodiscard]] virtual ManagementOperationResult InstallDeveloperPackage(
		std::wstring_view packagePath, bool enable) = 0;
	[[nodiscard]] virtual ManagementOperationResult InstallBuiltInPackage(
		std::wstring_view extensionId) = 0;
	[[nodiscard]] virtual ManagementOperationResult UninstallBuiltInPackage(
		std::wstring_view extensionId) = 0;
	//! VS Code Enable/Disable on an installed non-built-in extension.
	[[nodiscard]] virtual ManagementOperationResult SetExtensionEnabled(
		std::wstring_view extensionId, bool enabled) = 0;
	//! Removes one profile state entry. `stateName` is the `profiles/` file
	//! name: `<id>.json` for an installed row, the invalid row's `stateName`
	//! field for a corrupt state. Not for built-ins (tombstones belong to
	//! UninstallBuiltInPackage).
	[[nodiscard]] virtual ManagementOperationResult UninstallPackage(
		std::wstring_view stateName) = 0;
	[[nodiscard]] virtual ManagementOperationResult Refresh() = 0;
	virtual void Stop() noexcept = 0;
	[[nodiscard]] virtual ManagementSnapshot Snapshot() const = 0;
	//! The revision of the last published snapshot, without copying it.
	//! Callers poll this and take `Snapshot()` only when it changed.
	[[nodiscard]] virtual std::uint64_t Revision() const = 0;
};

namespace detail {

//! The decoded output of one `sakura-senp-tool.exe` invocation. `output` and
//! `error` are cut at 4 MiB; the truncation flags record that the producer was
//! allowed to write more, so a cut stream is never parsed as complete output.
class ToolResult final {
public:
	//! No child launched. A successful launch records the complete outcome
	//! only after both bounded streams have been joined.
	ToolResult() = default;
	ToolResult(unsigned long code, std::string output, std::string error = {}, bool timedOut = false,
		bool outputTruncated = false, bool errorTruncated = false) noexcept
		: m_launched(true), m_timedOut(timedOut), m_exitCode(code), m_output(std::move(output)),
		  m_error(std::move(error)), m_outputTruncated(outputTruncated), m_errorTruncated(errorTruncated) {}
	[[nodiscard]] bool Launched() const noexcept { return m_launched; }
	[[nodiscard]] bool TimedOut() const noexcept { return m_timedOut; }
	[[nodiscard]] unsigned long ExitCode() const noexcept { return m_exitCode; }
	[[nodiscard]] const std::string& Output() const noexcept { return m_output; }
	[[nodiscard]] const std::string& Error() const noexcept { return m_error; }
	[[nodiscard]] bool OutputTruncated() const noexcept { return m_outputTruncated; }
	[[nodiscard]] bool ErrorTruncated() const noexcept { return m_errorTruncated; }
private:
	bool m_launched{};
	bool m_timedOut{};
	unsigned long m_exitCode{ 0x80004005UL /* E_FAIL */ };
	std::string m_output;
	std::string m_error;
	bool m_outputTruncated{};
	bool m_errorTruncated{};
};

//! Test seam for the two OS dependencies of CWin32SenpManagementService:
//! spawning the package tool and reading this executable's embedded package
//! resources. Hooks are constructor-injected per instance, never global; an
//! empty std::function means the production path.
struct SenpServiceHooks final {
	std::function<ToolResult(const std::vector<std::wstring>& arguments)> runTool;
	std::function<std::optional<std::vector<std::byte>>(int resourceId)> embeddedResource;
};

//! The 4 MiB bound applied to one tool output stream. `pipe` is a Win32
//! HANDLE passed as void* so this header stays free of windows.h.
void ReadPipeBounded(void* pipe, std::string& target, bool& overflow) noexcept;

//! The built-in catalog cache record: `key`, then one `inspect-builtin` output
//! per embedded built-in in table order, each line newline-terminated.
[[nodiscard]] std::string EncodeBuiltInCatalogCache(std::string_view key, const std::vector<std::string>& lines);
//! The `count` entries of a record written under exactly `key`; nothing for a
//! record under another key, a cut record, or one with another entry count.
[[nodiscard]] std::optional<std::vector<std::string>> DecodeBuiltInCatalogCache(
	std::string_view text, std::string_view key, std::size_t count);
//! The installed listings cache record: the key line, then the `list` and the
//! `list-uninstalled` output, each as its byte count on a line and its bytes.
[[nodiscard]] std::string EncodeInstalledListingsCache(
	std::string_view key, std::string_view installed, std::string_view uninstalled);
//! The two outputs of a record written under exactly `key`; nothing for a
//! record under another key or one that is cut, padded or miscounted.
[[nodiscard]] std::optional<std::pair<std::string, std::string>> DecodeInstalledListingsCache(
	std::string_view text, std::string_view key);
//! Names every file a listing of `installRoot` reads: path, size and write
//! time of everything under `profiles`, `uninstalled` and `content`. Empty
//! when the store cannot be walked or holds anything but files and directories.
[[nodiscard]] std::string InstalledStoreStamp(std::wstring_view installRoot);

} // namespace detail

//! Owns profile-scoped SENP package state. It never loads extension code; the
//! runtime service consumes only enabled module paths from this authority.
class CWin32SenpManagementService final : public ISenpManagementService {
public:
	explicit CWin32SenpManagementService(std::wstring profileRoot);
	//! Tests can inject both dependencies for the lifetime of this instance.
	explicit CWin32SenpManagementService(std::wstring profileRoot, detail::SenpServiceHooks hooks);
	~CWin32SenpManagementService() override;

	[[nodiscard]] ManagementOperationResult Start() override;
	[[nodiscard]] ManagementOperationResult InstallDeveloperPackage(
		std::wstring_view packagePath, bool enable) override;
	[[nodiscard]] ManagementOperationResult InstallBuiltInPackage(
		std::wstring_view extensionId) override;
	[[nodiscard]] ManagementOperationResult UninstallBuiltInPackage(
		std::wstring_view extensionId) override;
	[[nodiscard]] ManagementOperationResult SetExtensionEnabled(
		std::wstring_view extensionId, bool enabled) override;
	[[nodiscard]] ManagementOperationResult UninstallPackage(
		std::wstring_view stateName) override;
	[[nodiscard]] ManagementOperationResult Refresh() override;
	void Stop() noexcept override;
	[[nodiscard]] ManagementSnapshot Snapshot() const override;
	[[nodiscard]] std::uint64_t Revision() const override;

private:
	[[nodiscard]] ManagementOperationResult LoadBuiltInCatalog();
	class InstalledListings;
	//! Runs both listings; touches no service state, so it may run beside other reads.
	//! With `allowCached` a record of an earlier run over the unchanged store answers instead.
	[[nodiscard]] InstalledListings ReadInstalledListings(bool allowCached) const;
	//! Validates the listings and publishes them as the installed snapshot.
	[[nodiscard]] ManagementOperationResult AdoptInstalledListings(const InstalledListings& listings);
	[[nodiscard]] ManagementOperationResult ReloadInstalled();
	[[nodiscard]] ManagementOperationResult Terminal(
		EManagementOperationStatus status, std::wstring diagnostic = {});
	[[nodiscard]] bool IsStopped() const noexcept;

	const std::wstring m_profileRoot;
	const std::wstring m_installRoot;
	class PackageState;
	const std::unique_ptr<PackageState> m_packages;
	//! Constructor-injected test seam; both std::functions stay empty in
	//! production.
	detail::SenpServiceHooks m_hooks;
};

} // namespace senp
