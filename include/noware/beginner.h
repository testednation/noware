#pragma once
// NoWare beginner polish (v2.7.0): first-run wizard state + update checker.
//
// Wizard: shown once on first GUI launch, skippable, never re-nags. State
// is a small key=value file (default %APPDATA%\NoWare\wizard.ini on
// Windows; NOWARE_WIZARD_STATE overrides, used by tests/CLI --state).
// `noware-cli wizard --status/--reset` inspects/clears it.
//
// Update checker: explicit user action only (CLI `update-check`, GUI
// button), plus an opt-in background check chosen in the wizard. It
// queries the GitLab latest release for ibay770/noware with a latest.txt
// fallback, compares semver, and reports a plain verdict + download
// link. It NEVER downloads or installs anything by itself.
#include <cstdint>
#include <string>
#include <vector>

namespace noware::beginner {

struct WizardState {
    bool completed = false;        // finished OR skipped (never re-nag)
    bool skipped = false;
    bool update_opt_in = false;    // background update check allowed
    bool context_menu = false;     // user accepted context menus in wizard
    bool driver_offered = false;   // driver step was shown
    std::string completed_version; // version that completed the wizard
};

std::string DefaultWizardStatePath();
bool LoadWizardState(const std::string& path, WizardState* out);
bool SaveWizardState(const std::string& path, const WizardState& st,
                     std::string* err = nullptr);
bool ResetWizardState(const std::string& path, std::string* err = nullptr);
// True when the wizard should run: no completed state on file.
bool WizardShouldRun(const std::string& path);

struct WizardStep {
    const char* title;
    const char* body; // plain language, beginner-first
};
// The exact steps the GUI walks through (also printed by CLI --status).
const std::vector<WizardStep>& WizardSteps();
// Plain driver-status sentence for wizard/GUI (unsigned warning included).
std::string DriverStatusText(bool driver_running);

// ---------------------------------------------------------- update check
struct SemVer {
    int major = 0, minor = 0, patch = 0;
    bool valid = false;
};
SemVer ParseSemVer(const std::string& s); // "v2.7.0", "2.7", "2.7.0-rc1"
int CompareSemVer(const SemVer& a, const SemVer& b); // <0, 0, >0

// Parse GitLab releases API JSON ({"tag_name":"v2.7.0",...}) and the
// plain latest.txt ("v2.7.0\n"). Return "" when unparseable.
std::string ParseGitLabReleaseTag(const std::string& json);
std::string ParseLatestTxt(const std::string& body);

struct UpdateInfo {
    bool ok = false;               // a latest version was obtained
    bool update_available = false;
    std::string current;           // e.g. "2.7.0"
    std::string latest;            // e.g. "2.8.0" (no leading v)
    std::string download_url;      // release page (never auto-downloaded)
    std::string detail;            // plain-language verdict / error
};
UpdateInfo EvaluateUpdate(const std::string& current,
                          const std::string& latest_tag);
// Network check (Windows WinINet; clear offline error otherwise).
// GitLab API latest release first, latest.txt fallback.
UpdateInfo CheckForUpdates(const std::string& current_version);

extern const char* kReleasesUrl;
extern const char* kGitLabLatestApiUrl;
extern const char* kLatestTxtUrl;

} // namespace noware::beginner
