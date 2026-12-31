#include "license_activation.h"
#include "license_service.h"

#include <ctime>
#include <iostream>
#include <stdexcept>

using namespace WatchmanActivation;

namespace {
void Check(bool pass, const char* message) {
    if (!pass) throw std::runtime_error(message);
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 6 && std::string_view(argv[1]) == "--verify-trial") {
            Check(VerifyTrial(argv[2], argv[3], argv[4], argv[5]).has_value(), "Trial receipt rejected");
            return 0;
        }
        // Explicit, local upgrade smoke check. Never submit a key or refresh the
        // grant, and never print any installation or license identifiers.
        if (argc == 3 && std::string_view(argv[1]) == "--check-saved") {
            Client installed(argv[2]);
            installed.Load();
            Check(installed.Ready() && installed.Activated(std::time(nullptr)),
                "No currently valid saved activation for this issuer");
            std::cout << "Saved activation verified locally\n";
            return 0;
        }
        if (argc == 5 && std::string_view(argv[1]) == "--verify-grant") {
            Check(VerifyGrant(argv[2], argv[3], argv[4]).has_value(), "Watchman rejected the Worker grant");
            return 0;
        }
        if (argc == 4 && std::string_view(argv[1]) == "--prove-installation") {
            const std::string subject(argv[2]);
            const int64_t now = std::stoll(argv[3]);
            const auto installation = GenerateInstallation();
            const auto public_key = InstallationKey(installation);
            const auto proof = Sign(installation, ProofMessage(false, subject, public_key, now));
            Check(!public_key.empty() && !proof.empty(), "Could not create the native installation fixture");
            std::cout << public_key << '\n' << proof << '\n';
            return 0;
        }
        constexpr int64_t now = 1798624800;
        constexpr std::string_view id = "11111111-1111-4111-8111-111111111111";
        constexpr auto sample = L"WTCH-01234567-89ABCDEF-01234567-89ABCDEF";
        Check(NormalizeKey(sample) == "WTCH-01234567-89ABCDEF-01234567-89ABCDEF", "Full key rejected");
        Check(NormalizeKey(L"\twtch-01234567-89abcdef-01234567-89abcdef\r\n") == NormalizeKey(sample),
            "Clipboard whitespace and lowercase should normalize");
        Check(NormalizeKey(L"WTCH-DEMO-4K7P-9RX2").empty(), "Demo key accepted by staging");
        Check(NormalizeKey(L"WTCH-01234567-89ABCDEF-01234567-89ABCDEG").empty(), "Non-hex digit accepted");

        const auto local = GenerateInstallation();
        const auto issuer = GenerateInstallation();
        const auto another = GenerateInstallation();
        const auto device_key = InstallationKey(local);
        const auto issuer_key = InstallationKey(issuer);
        Check(device_key.size() == 128 && issuer_key.size() == 128 && device_key != issuer_key,
            "Keys must be unique fixed-size public coordinates");
        const auto protected_local = Protect(local);
        Check(!protected_local.empty() && protected_local != local && Unprotect(protected_local) == local,
            "DPAPI round trip failed");
        auto damaged = protected_local;
        damaged[damaged.size() / 2] ^= 1;
        Check(Unprotect(damaged).empty(), "Damaged DPAPI data was accepted");

        const auto end = now + OfflineSeconds;
        const std::string challenge(32, 'b');
        const auto trial_text = challenge + "\n" + std::to_string(now) + "\n" + std::to_string(now);
        const auto trial_wire = trial_text + "\n" + Sign(issuer, WATCHMAN_SCOPE "/trial/v1\n" +
            device_key + "\n" + trial_text);
        auto receipt = VerifyTrial(trial_wire,device_key,issuer_key,challenge);
        Check(receipt && receipt->started == now && receipt->verified == now, "Trial signature");
        auto changed_trial = trial_wire;
        changed_trial[34] = '0';
        Check(!VerifyTrial(changed_trial,device_key,issuer_key,challenge) &&
              !VerifyTrial(trial_wire,device_key,issuer_key,std::string(32,'c')) &&
              !VerifyTrial(trial_wire,InstallationKey(another),issuer_key,challenge) &&
              !VerifyTrial(trial_wire,device_key,InstallationKey(another),challenge) &&
              !VerifyGrant(trial_wire,device_key,issuer_key), "Trial replay, cross-device or altered receipt");
        TrialClock clock;
        clock.Reset(*receipt, now, 500);
        Check(clock.Advance(now,500).days == 30, "First day");
        Check(clock.Advance(now + TrialOffline - 1, 500 + TrialOffline - 1).remaining == 1 &&
            clock.Advance(now + TrialOffline, 500 + TrialOffline).state == TrialState::Offline,
            "Trial offline limit");
        clock.Reset({now, now + 26 * TrialDay}, now + 26 * TrialDay, 0);
        Check(clock.Advance(end - 1, 4 * TrialDay - 1).days == 1 &&
            clock.Advance(end, 4 * TrialDay).state == TrialState::Expired, "30-day cutoff");
        const auto persisted = clock.High();
        clock.Reset(*receipt,persisted,0);
        Check(clock.Advance(now,0).state == TrialState::Clock &&
            clock.Advance(now + TrialDay,1).state == TrialState::Clock, "Rollback across restart");
        clock.Reset(*receipt,now,0);
        Check(clock.Advance(now,50).remaining == TrialOffline - 50 &&
            clock.Advance(now,301).state == TrialState::Clock, "Frozen clock");
        clock.Reset({now, now + 20 * TrialDay}, now + 20 * TrialDay, 0);
        Check(clock.Advance(now + 20 * TrialDay, 0).days == 10, "Online clock recovery");
        const auto sign_grant = [&](int64_t expires) {
            return std::string(id) + "\n" + std::to_string(now) + "\n" + std::to_string(expires) + "\n" +
                Sign(issuer, GrantMessage(id, device_key, now, expires));
        };
        const auto wire = sign_grant(end);
        const auto grant = VerifyGrant(wire, device_key, issuer_key);
        Check(grant && grant->ValidAt(now) && grant->ValidAt(end - 1) && !grant->ValidAt(end),
            "Offline validity did not end at the signed expiration");
        Check(!grant->ValidAt(now - ClockTolerance - 1), "Receipt accepted before its allowed clock skew");
        Check(!VerifyGrant(wire, InstallationKey(another), issuer_key), "Receipt accepted on another installation");
        Check(!VerifyGrant(wire, device_key, InstallationKey(another)), "Receipt accepted from another issuer");
        Check(!VerifyGrant(wire + "0", device_key, issuer_key), "Receipt accepted with trailing data");
        Check(!VerifyGrant(sign_grant(end + 1), device_key, issuer_key), "Overlong receipt validity was accepted");
        const auto timed = [&](int64_t issued, int64_t offline, int64_t until) {
            return std::string(id) + "\n" + std::to_string(issued) + "\n" + std::to_string(offline) +
                "\n" + std::to_string(until) + "\n" + Sign(issuer, GrantMessage(id, device_key, issued, offline, until));
        };
        const auto until = end + 86400;
        const auto initial = VerifyGrant(timed(now, end, until), device_key, issuer_key);
        const auto final = VerifyGrant(timed(end, until, until), device_key, issuer_key);
        Check(initial && initial->access_until == until && !initial->ValidAt(end),
            "Timed key must still renew the offline window");
        Check(final && final->ValidAt(until - 1) && !final->ValidAt(until) && initial->AcceptsRefresh(*final),
            "Last offline window must stop exactly at the end of access");
        Check(!final->AcceptsRefresh(*initial) && !initial->AcceptsRefresh(*grant) &&
              !grant->AcceptsRefresh(*initial), "Refresh changed type or went backwards");
        auto extended = *final;
        ++extended.access_until;
        Check(!initial->AcceptsRefresh(extended), "Refresh extended giveaway access");
        Check(!VerifyGrant(timed(end, until + 1, until), device_key, issuer_key) &&
              !VerifyGrant(timed(now, end - 1, until), device_key, issuer_key) &&
              !VerifyGrant(timed(end, end, end), device_key, issuer_key),
            "A timed grant with inconsistent dates must fail validation");
        auto changed_date = timed(now, end, until);
        changed_date.replace(changed_date.find(std::to_string(until)), std::to_string(until).size(),
            std::to_string(until + 1));
        Check(!VerifyGrant(changed_date, device_key, issuer_key), "Unsigned giveaway date accepted");
        Check(IsRefreshRejection(410, WATCHMAN_SCOPE "/expired/v1") &&
              !IsRefreshRejection(410, "") && !IsRefreshRejection(410, "<html>Gone</html>"),
            "Only explicit expiry should clear a saved activation");
        auto changed = wire;
        changed.back() = changed.back() == '0' ? '1' : '0';
        Check(!VerifyGrant(changed, device_key, issuer_key), "Damaged signature was accepted");
        Check(Sign(local, ProofMessage(false, NormalizeKey(sample), device_key, now)).size() == 128,
            "Installation proof encoding was not raw P-256");
        Check(IsRefreshRejection(403, WATCHMAN_SCOPE "/rejected/v1"), "Explicit revocation was ignored");
        Check(!IsRefreshRejection(404, "") && !IsRefreshRejection(403, "<html>Blocked</html>"),
            "An edge failure must preserve a valid offline grant");

        Client unconfigured("");
        Check(!unconfigured.Activate(sample, now) && unconfigured.Result() == Status::Setup && !unconfigured.Busy(),
            "Missing Sandbox issuer should stop before any request");
        std::cout << "Watchman native activation checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
