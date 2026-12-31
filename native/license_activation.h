#pragma once

#include "license_trial.h"

#include <cstdint>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace WatchmanActivation {
inline constexpr int64_t OfflineSeconds = 30 * 86400;
inline constexpr int64_t RefreshSeconds = 3 * 86400;

struct Grant {
    std::string license_id;
    int64_t issued_at = 0;
    int64_t expires_at = 0;
    int64_t access_until = 0; // Zero for permanent access. Separate from the offline deadline.
    bool ValidAt(int64_t now) const {
        return now > 0 && issued_at - ClockTolerance <= now && now < expires_at &&
               (!access_until || now < access_until);
    }
    bool AcceptsRefresh(const Grant& next) const {
        // Only the offline window can move. A new term requires a new key.
        return next.license_id == license_id && next.issued_at >= issued_at &&
               next.access_until == access_until;
    }
};

// The same byte representation is used by Web Crypto and Windows CNG.
std::string NormalizeKey(std::wstring_view text);
std::vector<uint8_t> GenerateInstallation();
std::string InstallationKey(const std::vector<uint8_t>& private_blob);
std::string Sign(const std::vector<uint8_t>& private_blob, std::string_view message);
std::string ProofMessage(bool refresh, std::string_view subject, std::string_view device, int64_t now);
std::string GrantMessage(std::string_view license_id, std::string_view device, int64_t issued, int64_t expires,
                         int64_t access_until = 0);
std::optional<Grant> VerifyGrant(std::string_view wire, std::string_view device, std::string_view issuer);
std::vector<uint8_t> Protect(const std::vector<uint8_t>& bytes);
std::vector<uint8_t> Unprotect(const std::vector<uint8_t>& bytes);

enum class Status {
    Idle, Working, InvalidFormat, InvalidKey, OtherPC, Rejected, Clock, Throttled,
    Unavailable, Untrusted, Storage, Setup, Expired
};

// A temporary route or edge failure must not erase an offline grant.
bool IsRefreshRejection(unsigned code, std::string_view body);

class Client {
public:
    explicit Client(std::string issuer);
    ~Client();
    void Load();
    void Tick(int64_t now);
    bool Activate(std::wstring_view input, int64_t now);
    bool Refresh(int64_t now);
    bool CheckTrial(int64_t now);
    TrialInfo Trial() const { return trial_; }
    bool Ready() const { return issuer_.size() == 128; }
    bool Busy() const { return request_.valid(); }
    bool Activated(int64_t now) const { return grant_ && grant_->ValidAt(now); }
    bool HasGrant() const { return grant_.has_value(); }
    bool Ended(int64_t now) const { return revoked_ || (grant_ && grant_->access_until && now >= grant_->access_until); }
    int64_t LastVerified() const { return grant_ ? grant_->issued_at : 0; }
    int64_t OfflineUntil() const { return grant_ ? grant_->expires_at : 0; }
    Status Result() const { return status_; }

private:
    struct Reply { unsigned code = 0; std::string wire; };
    enum class Operation { Activate, Refresh, Trial };
    static Reply Send(Operation operation, std::string body);
    bool EnsureInstallation();
    void TickTrial(int64_t now);
    void LoadTrial();
    bool SaveTrial();
    bool Start(bool refresh, std::string subject, int64_t now);
    std::string issuer_;
    std::string device_;
    std::vector<uint8_t> installation_;
    std::optional<Grant> grant_;
    std::future<Reply> request_;
    Status status_ = Status::Idle;
    bool refreshing_ = false;
    bool revoked_ = false;
    bool installation_unreadable_ = false;
    int64_t refresh_after_ = 0;
    TrialClock trial_clock_;
    TrialInfo trial_;
    std::future<Reply> trial_request_;
    std::string trial_challenge_, trial_wire_;
    int64_t trial_saved_ = 0, trial_retry_ = 0;
    bool trial_denied_ = false;
};
} // namespace WatchmanActivation
