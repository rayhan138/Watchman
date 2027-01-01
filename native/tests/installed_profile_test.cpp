// Redirect this process's settings and history before running migration.
#include "legacy_migration.h"
#include "profile_commit.h"
#include "scoped_handle.h"
#include "storage.h"
#ifdef WATCHMAN_PRODUCTION
#include "license_activation.h"
#include "license_service.h"
#endif
#include <objbase.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
namespace fs = std::filesystem;
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Fixture {
    fs::path folder;
    std::wstring key;
    HKEY hive = nullptr;
    bool redirected = false;
    void Start() {
        GUID unique{};
        wchar_t value[40]{};
        Require(SUCCEEDED(CoCreateGuid(&unique)) && StringFromGUID2(unique, value, 40), "Test identity");
        const auto id = std::wstring(L"WatchmanTest-") + value;
        const auto empty = fs::temp_directory_path() / id;
        Require(fs::create_directory(empty), "New test directory required");
        folder = empty;
        Require(SetEnvironmentVariableW(L"APPDATA", folder.c_str()) &&
                SetEnvironmentVariableW(L"LOCALAPPDATA", folder.c_str()), "Profile redirection");
        const auto subkey = L"Software\\" + id;
        DWORD disposition = 0;
        Require(RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS,
                    nullptr, &hive, &disposition) == ERROR_SUCCESS &&
                disposition == REG_CREATED_NEW_KEY, "New settings fixture required");
        key = subkey;
        Require(RegOverridePredefKey(HKEY_CURRENT_USER, hive) == ERROR_SUCCESS, "Settings redirection");
        redirected = true;
    }
    ~Fixture() {
        if (redirected) RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        if (hive) RegCloseKey(hive);
        if (!key.empty()) RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
        std::error_code ignored;
        if (!folder.empty()) fs::remove_all(folder, ignored);
    }
};

void CheckFolderLocks(const fs::path& root) {
    const auto stage = root / L"Watchman.Migrating-test";
    const auto target = root / L"Watchman.Native";
    auto lock = [&] {
        Watchman::ScopedHandle reader(CreateFileW(stage.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        Require(reader.IsValid(), "Could not hold a real Windows directory lock");
        return reader;
    };
    fs::create_directory(stage);
    std::ofstream(stage / "marker") << "ready";
    auto reader = lock();
    unsigned waits = 0;
    Watchman::CommitProfileDirectory(stage, target, [&](DWORD) {
        ++waits;
        reader.Close(); // Release the lock only after Windows rejected the first move.
    });
    Require(waits > 0 && !fs::exists(stage) && fs::is_regular_file(target / "marker"),
            "Temporary directory lock did not recover");

    fs::create_directory(stage);
    std::ofstream(stage / "second") << "preserve";
    auto expectFailure = [&](const fs::path& destination) {
        waits = 0;
        try {
            Watchman::CommitProfileDirectory(stage, destination, [&](DWORD) {
                Require(++waits <= 5, "Unbounded directory retries");
            });
        } catch (const fs::filesystem_error&) {
            Require(fs::is_regular_file(stage / "second"), "Failed move lost staged files");
            return;
        }
        throw std::runtime_error("Unexpected profile replacement or locked move");
    };
    reader = lock();
    expectFailure(root / "blocked");
    Require(waits == 5 && !fs::exists(root / "blocked"), "Permanent lock was not bounded");
    reader.Close();
    expectFailure(target);
    Require(!waits && fs::is_regular_file(target / "marker") && !fs::exists(target / "second"),
            "Existing destination changed or retried");
    std::cout << "Temporary lock, permanent lock and existing profile checks passed.\n";
}

DWORD Setting(const wchar_t* name) {
    DWORD data = 0, bytes = sizeof(data);
    Require(RegGetValueW(HKEY_CURRENT_USER, L"Software\\Watchman", name, RRF_RT_REG_DWORD,
                         nullptr, &data, &bytes) == ERROR_SUCCESS, "Missing migrated setting");
    return data;
}

void CheckHistory(TrafficStorage& history, uint64_t down, uint64_t up) {
    const auto records = history.LoadHistory();
    Require(records.size() == 1 && records[0].date == L"2026-12-10" &&
            records[0].rx_bytes == down && records[0].tx_bytes == up, "History mismatch");
}

#ifdef WATCHMAN_PRODUCTION
// Use only an ephemeral test issuer in the already redirected registry.
// Load() is local. Never start an online trial or contact the real issuer.
void CheckSavedActivation() {
    using namespace WatchmanActivation;
    const auto device = GenerateInstallation();
    const auto fixture = GenerateInstallation();
    const auto issuer = InstallationKey(fixture);
    Require(!issuer.empty() && !device.empty(), "Test identities");
    const auto save = [](const wchar_t* path, const wchar_t* name, const std::vector<uint8_t>& bytes) {
        const auto encrypted = Protect(bytes);
        Require(!encrypted.empty() && RegSetKeyValueW(HKEY_CURRENT_USER, path, name, REG_BINARY,
            encrypted.data(), static_cast<DWORD>(encrypted.size())) == ERROR_SUCCESS, "Fixture storage");
    };
    const std::string id = "11111111-1111-4111-8111-111111111111";
    constexpr int64_t issued = 1798624800, end = issued + OfflineSeconds;
    const auto wire = id + "\n" + std::to_string(issued) + "\n" + std::to_string(end) + "\n" +
        Sign(fixture, GrantMessage(id, InstallationKey(device), issued, end));
    const std::vector<uint8_t> receipt(wire.begin(), wire.end());
    const auto testProfile = L"Software\\Dhoni Labs\\Watchman\\CheckoutRehearsal16";
    save(testProfile, L"InstallationV1", device);
    save(testProfile, L"GrantV1", receipt);
    Client clean(issuer);
    clean.Load();
    Require(!clean.HasGrant(), "Production inherited a test activation");
    save(WATCHMAN_PROFILE, L"InstallationV1", device);
    save(WATCHMAN_PROFILE, L"GrantV1", receipt);
    for (int launch = 0; launch < 2; ++launch) {
        Client reopened(issuer);
        reopened.Load();
        Require(reopened.Activated(issued + 60) && !reopened.Activated(end), "Activation restart or cutoff");
    }
    Client wrongIssuer(InstallationKey(GenerateInstallation()));
    wrongIssuer.Load();
    Require(wrongIssuer.Result() == Status::Untrusted && !wrongIssuer.HasGrant(), "Unexpected issuer accepted");
    std::cout << "Separate activation profile, saved receipt and issuer checks passed.\n";
}
#endif
}

int main(int argc, char** argv) try {
    Fixture test;
    test.Start();
    if (argc == 2 && std::string_view(argv[1]) == "--folder-lock") {
        CheckFolderLocks(test.folder);
        return 0;
    }
#ifdef WATCHMAN_PRODUCTION
    CheckSavedActivation();
#endif
    const auto legacy = test.folder / L"Watchman";
    const auto native = test.folder / L"Watchman.Native";
    fs::create_directory(legacy);
    const auto db = legacy / L"watchman.db";
    {
        TrafficStorage history(db.wstring());
        Require(history.SaveTrafficForDate(L"2026-12-10", 123456, 789, {}), "Seed history");
    }
    std::ofstream(legacy / L"settings.json") <<
        R"({"theme":"dark","unitModeBits":true,"widgetSettings":{"mode":"network-only"}})";
    const DWORD chosenTheme = 1;
    Require(RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Watchman", L"Theme", REG_DWORD,
                &chosenTheme, sizeof(chosenTheme)) == ERROR_SUCCESS, "Seed preference");
    PrepareNativeProfile();
    Require(fs::is_regular_file(native / L"migration-v2.complete") &&
            fs::is_regular_file(native / L"original-v1/watchman.db"), "Migration backup");
    Require(Setting(L"Theme") == chosenTheme && Setting(L"UnitModeBits") == 1 &&
            Setting(L"WidgetMode") == 1, "Existing or imported preferences changed");
    {
        TrafficStorage upgraded;
        Require(fs::equivalent(upgraded.GetDatabaseFilePath(), native / L"watchman.db"), "Wrong profile");
        CheckHistory(upgraded, 123456, 789);
        Require(upgraded.SaveTrafficForDate(L"2026-12-10", 100, 10, {}), "New history write");
    }
    PrepareNativeProfile();  // Repeat launch must keep subsequent activity.
    TrafficStorage reopened, original(db.wstring());
    CheckHistory(reopened, 123556, 799);
    CheckHistory(original, 123456, 789);
    Require(Setting(L"Theme") == chosenTheme, "Existing theme changed on restart");
    std::cout << "History, preferences, backup and restart passed.\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
