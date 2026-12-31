#include "license_activation.h"
#include "license_service.h"

#include <windows.h>
#include <bcrypt.h>
#include <dpapi.h>
#include <winhttp.h>
#include <array>
#include <charconv>
#include <chrono>
#include <cstring>
#include <memory>
#include <utility>

namespace WatchmanActivation {
namespace {
constexpr wchar_t profile[] = WATCHMAN_PROFILE;
constexpr wchar_t installation_value[] = L"InstallationV1";
constexpr wchar_t grant_value[] = L"GrantV1";
constexpr wchar_t trial_value[] = L"TrialV1";
int64_t MonotonicSeconds() { return static_cast<int64_t>(GetTickCount64() / 1000); }
constexpr std::string_view revoked_marker = WATCHMAN_SCOPE "/rejected/v1";
constexpr wchar_t host[] = WATCHMAN_HOST;
constexpr size_t wire_limit = 512;
constexpr size_t blob_header = sizeof(BCRYPT_ECCKEY_BLOB);
constexpr size_t coordinates = 64;
constexpr size_t private_length = blob_header + coordinates + 32;

struct AlgorithmCloser { void operator()(void* handle) const { BCryptCloseAlgorithmProvider(handle, 0); } };
struct KeyCloser { void operator()(void* handle) const { BCryptDestroyKey(handle); } };
struct InternetCloser { void operator()(void* handle) const { WinHttpCloseHandle(handle); } };
using Algorithm = std::unique_ptr<void, AlgorithmCloser>;
using Key = std::unique_ptr<void, KeyCloser>;
using Internet = std::unique_ptr<void, InternetCloser>;

Algorithm OpenAlgorithm(LPCWSTR name) {
    BCRYPT_ALG_HANDLE handle = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&handle, name, nullptr, 0))) return {};
    return Algorithm(handle);
}

bool ValidHex(std::string_view text, size_t length) {
    return text.size() == length && text.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

std::string Hex(const uint8_t* bytes, size_t length) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result(length * 2, '0');
    for (size_t i = 0; i < length; ++i) {
        result[2 * i] = digits[bytes[i] >> 4];
        result[2 * i + 1] = digits[bytes[i] & 15];
    }
    return result;
}

void Decode(std::string_view text, uint8_t* output) {
    const auto digit = [](char c) -> uint8_t { return static_cast<uint8_t>(c <= '9' ? c - '0' : c - 'a' + 10); };
    for (size_t i = 0; i < text.size(); i += 2)
        output[i / 2] = static_cast<uint8_t>(digit(text[i]) * 16 + digit(text[i + 1]));
}

bool Hash(std::string_view message, std::array<uint8_t, 32>& output) {
    const auto algorithm = OpenAlgorithm(BCRYPT_SHA256_ALGORITHM);
    return algorithm && BCRYPT_SUCCESS(BCryptHash(algorithm.get(), nullptr, 0,
        reinterpret_cast<PUCHAR>(const_cast<char*>(message.data())), static_cast<ULONG>(message.size()),
        output.data(), static_cast<ULONG>(output.size())));
}

Key ImportKey(const Algorithm& algorithm, LPCWSTR kind, const uint8_t* bytes, size_t count) {
    BCRYPT_KEY_HANDLE handle = nullptr;
    if (!algorithm || !BCRYPT_SUCCESS(BCryptImportKeyPair(algorithm.get(), nullptr, kind,
        &handle, const_cast<PUCHAR>(bytes), static_cast<ULONG>(count), 0))) return {};
    return Key(handle);
}

Key ImportPublicKey(const Algorithm& algorithm, std::string_view key) {
    if (!ValidHex(key, 128)) return {};
    std::array<uint8_t, blob_header + coordinates> blob{};
    const BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32};
    std::memcpy(blob.data(), &header, sizeof(header));
    Decode(key, blob.data() + blob_header);
    return ImportKey(algorithm, BCRYPT_ECCPUBLIC_BLOB, blob.data(), blob.size());
}

bool IsId(std::string_view id) {
    if (id.size() != 36) return false;
    for (size_t i = 0; i < id.size(); ++i) {
        const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? id[i] != '-' : !ValidHex(id.substr(i, 1), 1)) return false;
    }
    return true;
}

bool ReadTime(std::string_view field, int64_t& value) {
    if (field.size() < 9 || field.size() > 11 || field.front() == '0') return false;
    const auto result = std::from_chars(field.data(), field.data() + field.size(), value);
    return result.ec == std::errc{} && result.ptr == field.data() + field.size() && value > 0;
}

void Wipe(std::vector<uint8_t>& bytes) {
    if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size());
}

enum class ReadState { Missing, Found, Failed };

ReadState ReadValue(const wchar_t* name, std::vector<uint8_t>& bytes) {
    DWORD length = 0;
    const LONG size_result = RegGetValueW(HKEY_CURRENT_USER, profile, name, RRF_RT_REG_BINARY,
        nullptr, nullptr, &length);
    if (size_result == ERROR_FILE_NOT_FOUND || size_result == ERROR_PATH_NOT_FOUND) return ReadState::Missing;
    if (size_result != ERROR_SUCCESS || length == 0 || length > 4096) return ReadState::Failed;
    std::vector<uint8_t> protected_bytes(length);
    if (RegGetValueW(HKEY_CURRENT_USER, profile, name, RRF_RT_REG_BINARY, nullptr,
                     protected_bytes.data(), &length) != ERROR_SUCCESS) return ReadState::Failed;
    protected_bytes.resize(length);
    bytes = Unprotect(protected_bytes);
    return bytes.empty() ? ReadState::Failed : ReadState::Found;
}

bool WriteValue(const wchar_t* name, const std::vector<uint8_t>& bytes) {
    const auto data = Protect(bytes);
    return !data.empty() && RegSetKeyValueW(HKEY_CURRENT_USER, profile, name, REG_BINARY,
        data.data(), static_cast<DWORD>(data.size())) == ERROR_SUCCESS;
}
} // namespace

std::string NormalizeKey(std::wstring_view text) {
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == std::wstring_view::npos) return {};
    text = text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
    if (text.size() != 40) return {};
    std::string normalized;
    for (wchar_t c : text) {
        if (c >= L'a' && c <= L'z') c -= L'a' - L'A';
        if (c > 127) return {};
        normalized += static_cast<char>(c);
    }
    if (normalized.compare(0, 5, "WTCH-") != 0) return {};
    for (size_t i = 5; i < normalized.size(); ++i) {
        const char c = normalized[i];
        const bool dash = i == 13 || i == 22 || i == 31;
        if (dash ? c != '-' : !((c >= 'A' && c <= 'F') || (c >= '0' && c <= '9'))) return {};
    }
    return normalized;
}

std::vector<uint8_t> GenerateInstallation() {
    const auto algorithm = OpenAlgorithm(BCRYPT_ECDSA_P256_ALGORITHM);
    BCRYPT_KEY_HANDLE generated = nullptr;
    if (!algorithm || !BCRYPT_SUCCESS(BCryptGenerateKeyPair(algorithm.get(), &generated, 256, 0))) return {};
    const Key key(generated);
    if (!BCRYPT_SUCCESS(BCryptFinalizeKeyPair(key.get(), 0))) return {};
    std::vector<uint8_t> blob(private_length);
    ULONG bytes = 0;
    if (!BCRYPT_SUCCESS(BCryptExportKey(key.get(), nullptr, BCRYPT_ECCPRIVATE_BLOB,
        blob.data(), static_cast<ULONG>(blob.size()), &bytes, 0)) || bytes != blob.size()) {
        Wipe(blob);
        return {};
    }
    return blob;
}

std::string InstallationKey(const std::vector<uint8_t>& private_blob) {
    if (private_blob.size() != private_length) return {};
    BCRYPT_ECCKEY_BLOB header{};
    std::memcpy(&header, private_blob.data(), sizeof(header));
    if (header.dwMagic != BCRYPT_ECDSA_PRIVATE_P256_MAGIC || header.cbKey != 32) return {};
    const auto algorithm = OpenAlgorithm(BCRYPT_ECDSA_P256_ALGORITHM);
    const auto key = ImportKey(algorithm, BCRYPT_ECCPRIVATE_BLOB, private_blob.data(), private_blob.size());
    return key ? Hex(private_blob.data() + blob_header, coordinates) : std::string{};
}

std::string Sign(const std::vector<uint8_t>& private_blob, std::string_view message) {
    if (private_blob.size() != private_length) return {};
    const auto algorithm = OpenAlgorithm(BCRYPT_ECDSA_P256_ALGORITHM);
    const auto key = ImportKey(algorithm, BCRYPT_ECCPRIVATE_BLOB, private_blob.data(), private_blob.size());
    std::array<uint8_t, 32> digest{};
    std::array<uint8_t, 64> signature{};
    ULONG count = 0;
    if (!key || !Hash(message, digest) || !BCRYPT_SUCCESS(BCryptSignHash(key.get(), nullptr,
        digest.data(), static_cast<ULONG>(digest.size()), signature.data(), static_cast<ULONG>(signature.size()),
        &count, 0)) || count != signature.size()) return {};
    return Hex(signature.data(), signature.size());
}

std::string ProofMessage(bool refresh, std::string_view subject, std::string_view device, int64_t now) {
    return std::string(WATCHMAN_SCOPE "/installation/v1\n") + (refresh ? "refresh\n" : "activate\n") +
        std::string(subject) + "\n" + std::string(device) + "\n" + std::to_string(now);
}

std::string GrantMessage(std::string_view license_id, std::string_view device, int64_t issued, int64_t expires,
                         int64_t access_until) {
    const char* context = access_until ? WATCHMAN_SCOPE "/grant/v2\n" : WATCHMAN_SCOPE "/grant/v1\n";
    return context + std::string(license_id) + "\n" + std::string(device) +
        "\n" + std::to_string(issued) + "\n" + std::to_string(expires) +
        (access_until ? "\n" + std::to_string(access_until) : "");
}

static bool VerifySignature(std::string_view issuer, std::string_view message, std::string_view encoded) {
    if (!ValidHex(encoded, 128)) return false;
    const auto algorithm = OpenAlgorithm(BCRYPT_ECDSA_P256_ALGORITHM);
    const auto key = ImportPublicKey(algorithm, issuer);
    std::array<uint8_t, 32> digest{};
    std::array<uint8_t, 64> signature{};
    Decode(encoded, signature.data());
    return key && Hash(message, digest) &&
        BCRYPT_SUCCESS(BCryptVerifySignature(key.get(), nullptr, digest.data(), static_cast<ULONG>(digest.size()),
            signature.data(), static_cast<ULONG>(signature.size()), 0));
}

std::optional<TrialReceipt> VerifyTrial(std::string_view wire, std::string_view device,
    std::string_view issuer, std::string_view expected_challenge) {
    if (wire.size() > wire_limit || !ValidHex(device, 128) || !ValidHex(issuer, 128)) return {};
    const auto original = wire;
    std::array<std::string_view, 3> fields;
    for (auto& field : fields) {
        const auto end = wire.find('\n');
        if (end == std::string_view::npos) return {};
        field = wire.substr(0, end);
        wire.remove_prefix(end + 1);
    }
    TrialReceipt r;
    if (!ValidHex(fields[0], 32) || (!expected_challenge.empty() && expected_challenge != fields[0]) ||
        !ReadTime(fields[1], r.started) || !ReadTime(fields[2], r.verified) || r.started > r.verified) return {};
    const auto message = WATCHMAN_SCOPE "/trial/v1\n" + std::string(device) + "\n" +
        std::string(original.substr(0, original.size() - wire.size() - 1));
    if (!VerifySignature(issuer, message, wire)) return {};
    return r;
}

std::optional<Grant> VerifyGrant(std::string_view wire, std::string_view device, std::string_view issuer) {
    if (wire.size() > wire_limit || !ValidHex(device, 128) || !ValidHex(issuer, 128)) return {};
    std::array<std::string_view, 4> fields;
    for (size_t i = 0; i < fields.size() - 1; ++i) {
        const auto end = wire.find('\n');
        if (end == std::string_view::npos) return {};
        fields[i] = wire.substr(0, end);
        wire.remove_prefix(end + 1);
    }
    Grant grant{std::string(fields[0])};
    if (!IsId(fields[0]) || !ReadTime(fields[1], grant.issued_at) || !ReadTime(fields[2], grant.expires_at)) return {};
    auto expected = grant.issued_at + OfflineSeconds;
    const auto end = wire.find('\n');
    if (end != std::string_view::npos) {
        if (!ReadTime(wire.substr(0, end), grant.access_until) || grant.access_until <= grant.issued_at) return {};
        if (grant.access_until < expected) expected = grant.access_until;
        wire.remove_prefix(end + 1);
    }
    fields.back() = wire;
    if (grant.expires_at != expected || !ValidHex(fields[3], 128)) return {};

    if (!VerifySignature(issuer, GrantMessage(grant.license_id, device, grant.issued_at,
        grant.expires_at, grant.access_until), fields[3])) return {};
    return grant;
}

std::vector<uint8_t> Protect(const std::vector<uint8_t>& bytes) {
    if (bytes.empty()) return {};
    DATA_BLOB input{static_cast<DWORD>(bytes.size()), const_cast<BYTE*>(bytes.data())}, output{};
    if (!CryptProtectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) return {};
    const std::unique_ptr<void, decltype(&LocalFree)> owned(output.pbData, LocalFree);
    return {output.pbData, output.pbData + output.cbData};
}

std::vector<uint8_t> Unprotect(const std::vector<uint8_t>& bytes) {
    if (bytes.empty()) return {};
    DATA_BLOB input{static_cast<DWORD>(bytes.size()), const_cast<BYTE*>(bytes.data())}, output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) return {};
    const std::unique_ptr<void, decltype(&LocalFree)> owned(output.pbData, LocalFree);
    std::vector<uint8_t> result(output.pbData, output.pbData + output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    return result;
}

Client::Client(std::string issuer) : issuer_(std::move(issuer)) {
    if (!issuer_.empty()) {
        const auto algorithm = OpenAlgorithm(BCRYPT_ECDSA_P256_ALGORITHM);
        if (!ImportPublicKey(algorithm, issuer_)) issuer_.clear();
    }
}

Client::~Client() {
    if (!grant_ && !revoked_ && !trial_wire_.empty() && trial_clock_.High() > trial_saved_) SaveTrial();
    Wipe(installation_);
}

void Client::Load() {
    if (!Ready()) return;
    const auto read = ReadValue(installation_value, installation_);
    device_ = InstallationKey(installation_);
    if (read != ReadState::Missing && device_.empty()) {
        installation_unreadable_ = true;
        status_ = Status::Storage;
        Wipe(installation_);
        installation_.clear();
        return;
    }
    if (device_.empty()) return;
    std::vector<uint8_t> cached;
    const auto read_grant = ReadValue(grant_value, cached);
    if (read_grant == ReadState::Found) {
        const std::string_view wire(reinterpret_cast<const char*>(cached.data()), cached.size());
        if (wire == revoked_marker) { revoked_ = true; status_ = Status::Rejected; return; }
        grant_ = VerifyGrant(wire, device_, issuer_);
        if (grant_) refresh_after_ = grant_->issued_at + RefreshSeconds;
        else status_ = Status::Untrusted;
    } else if (read_grant == ReadState::Missing) LoadTrial();
    else status_ = Status::Storage;
}

void Client::LoadTrial() {
    std::vector<uint8_t> bytes;
    if (ReadValue(trial_value, bytes) != ReadState::Found) return;
    const std::string saved(bytes.begin(), bytes.end());
    if (saved == "claimed") { trial_denied_ = true; trial_.state = TrialState::Ineligible; return; }
    const auto split = saved.find('\n');
    int64_t high = 0;
    if (split == std::string::npos || !ReadTime(std::string_view(saved).substr(0, split), high)) return;
    const auto wire = saved.substr(split + 1);
    const auto receipt = VerifyTrial(wire, device_, issuer_, {});
    if (!receipt || high < receipt->verified) return;
    trial_wire_ = wire;
    trial_saved_ = high;
    trial_clock_.Reset(*receipt, high, MonotonicSeconds());
}

bool Client::SaveTrial() {
    const auto high = trial_clock_.High();
    const auto text = std::to_string(high) + "\n" + trial_wire_;
    if (!WriteValue(trial_value, std::vector<uint8_t>(text.begin(), text.end()))) return false;
    trial_saved_ = high;
    return true;
}

bool Client::CheckTrial(int64_t now) {
    if (grant_ || revoked_ || trial_denied_ || Busy() || trial_request_.valid()) return false;
    trial_retry_ = MonotonicSeconds() + 60;
    std::array<uint8_t, 16> random{};
    if (!EnsureInstallation() || !BCRYPT_SUCCESS(BCryptGenRandom(nullptr, random.data(),
        static_cast<ULONG>(random.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        trial_.state = TrialState::Storage;
        return false;
    }
    trial_challenge_ = Hex(random.data(), random.size());
    const auto proof = Sign(installation_, WATCHMAN_SCOPE "/installation/v1\ntrial\n" +
        trial_challenge_ + "\n" + device_ + "\n" + std::to_string(now));
    if (proof.empty()) { trial_.state = TrialState::Storage; return false; }
    auto body = "{\"subject\":\"" + trial_challenge_ + "\",\"installation\":\"" + device_ +
        "\",\"timestamp\":" + std::to_string(now) + ",\"proof\":\"" + proof + "\"}";
    try {
        trial_request_ = std::async(std::launch::async, [body = std::move(body)]() mutable {
            return Send(Operation::Trial, std::move(body));
        });
        trial_.checking = true;
        return true;
    } catch (const std::exception&) { return false; }
}

void Client::TickTrial(int64_t now) {
    if (trial_denied_) return;
    const auto ticks = MonotonicSeconds();
    if (trial_request_.valid() &&
        trial_request_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        Reply response{};
        try { response = trial_request_.get(); } catch (const std::exception&) {}
        trial_.checking = false;
        trial_retry_ = ticks + (trial_.state == TrialState::Active ? 3600 : 60);
        if (response.code == 403 && response.wire == WATCHMAN_SCOPE "/ineligible/v1") {
            trial_denied_ = true;
            trial_ = {TrialState::Ineligible};
            trial_wire_.clear();
            return;
        }
        if (response.code == 412) trial_ = {TrialState::Clock};
        const auto receipt = response.code == 200 ?
            VerifyTrial(response.wire, device_, issuer_, trial_challenge_) : std::nullopt;
        if (receipt && (trial_wire_.empty() || receipt->started == trial_clock_.Receipt().started) &&
            receipt->verified >= trial_clock_.Receipt().verified) {
            trial_clock_.Reset(*receipt, receipt->verified, ticks);
            trial_wire_ = std::move(response.wire);
            trial_saved_ = 0;
            trial_retry_ = 0;
        }
    }
    if (!trial_wire_.empty()) {
        const auto previous = trial_.state;
        trial_ = trial_clock_.Advance(now, ticks);
        trial_.checking = trial_request_.valid();
        if ((trial_saved_ == 0 || trial_clock_.High() - trial_saved_ >= 300 ||
             (trial_.state == TrialState::Expired && previous != TrialState::Expired)) && !SaveTrial()) {
            trial_ = {TrialState::Storage};
            return;
        }
        if (trial_.state == TrialState::Expired ||
            (trial_.state == TrialState::Active &&
             trial_clock_.High() < trial_clock_.Receipt().verified + RefreshSeconds)) return;
    }
    if (ticks >= trial_retry_) CheckTrial(now);
}

bool Client::Activate(std::wstring_view input, int64_t now) {
    if (Busy()) return false;
    auto subject = NormalizeKey(input);
    if (subject.empty()) { status_ = Status::InvalidFormat; return false; }
    return Start(false, std::move(subject), now);
}

bool Client::Refresh(int64_t now) {
    return grant_ && Start(true, grant_->license_id, now);
}

bool IsRefreshRejection(unsigned code, std::string_view body) {
    return (code == 403 && body == WATCHMAN_SCOPE "/rejected/v1") ||
           (code == 410 && body == WATCHMAN_SCOPE "/expired/v1");
}

bool Client::EnsureInstallation() {
    if (!Ready()) { status_ = Status::Setup; return false; }
    if (installation_unreadable_) { status_ = Status::Storage; return false; }
    if (device_.empty()) {
        auto generated = GenerateInstallation();
        auto device = InstallationKey(generated);
        if (device.empty() || !WriteValue(installation_value, generated)) {
            Wipe(generated);
            status_ = Status::Storage;
            return false;
        }
        device_ = std::move(device);
        installation_ = std::move(generated);
    }
    return true;
}

bool Client::Start(bool refresh, std::string subject, int64_t now) {
    if (Busy() || !EnsureInstallation()) return false;
    const auto proof = Sign(installation_, ProofMessage(refresh, subject, device_, now));
    if (proof.empty()) { status_ = Status::Storage; return false; }

    // All fields are ASCII identifiers or hex, so they need no JSON escaping.
    auto body = "{\"grantVersion\":2,\"subject\":\"" + subject + "\",\"installation\":\"" + device_ +
        "\",\"timestamp\":" + std::to_string(now) + ",\"proof\":\"" + proof + "\"}";
    try {
        request_ = std::async(std::launch::async, [refresh, body = std::move(body)]() mutable {
            return Send(refresh ? Operation::Refresh : Operation::Activate, std::move(body));
        });
    } catch (const std::exception&) {
        status_ = Status::Unavailable;
        return false;
    }
    refreshing_ = refresh;
    status_ = Status::Working;
    return true;
}

void Client::Tick(int64_t now) {
    if (!grant_ && !revoked_) TickTrial(now);
    if (!Busy()) {
        if (grant_ && !Ended(now) && now >= refresh_after_) {
            refresh_after_ = now + 3600;
            Refresh(now);
        }
        return;
    }
    if (request_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    Reply result;
    try { result = request_.get(); }
    catch (const std::exception&) { result = {}; }
    refresh_after_ = now + 3600;
    switch (result.code) {
        case 200: {
            auto confirmed = VerifyGrant(result.wire, device_, issuer_);
            if (!confirmed || !confirmed->ValidAt(now) ||
                (refreshing_ && (!grant_ || !grant_->AcceptsRefresh(*confirmed)))) {
                status_ = Status::Untrusted;
                return;
            }
            const std::vector<uint8_t> buffer(result.wire.begin(), result.wire.end());
            if (!WriteValue(grant_value, buffer)) { status_ = Status::Storage; return; }
            grant_ = std::move(confirmed);
            trial_wire_.clear();
            constexpr std::string_view claimed = "claimed";
            WriteValue(trial_value, std::vector<uint8_t>(claimed.begin(), claimed.end()));
            revoked_ = false;
            refresh_after_ = grant_->issued_at + RefreshSeconds;
            status_ = Status::Idle;
            return;
        }
        case 403:
        case 404:
        case 410:
            if (refreshing_) {
                if (!IsRefreshRejection(result.code, result.wire)) {
                    status_ = Status::Unavailable;
                    return;
                }
                grant_.reset();
                revoked_ = true;
                const std::vector<uint8_t> marker(revoked_marker.begin(), revoked_marker.end());
                const auto reason = result.code == 410 ? Status::Expired : Status::Rejected;
                status_ = WriteValue(grant_value, marker) ? reason : Status::Storage;
            } else {
                status_ = result.code == 410 ? Status::Expired :
                          result.code == 404 ? Status::InvalidKey : Status::Rejected;
            }
            return;
        case 409: status_ = Status::OtherPC; return;
        case 412: status_ = Status::Clock; return;
        case 429: status_ = Status::Throttled; return;
        default: status_ = Status::Unavailable; return;
    }
}

Client::Reply Client::Send(Operation operation, std::string body) {
    struct Erase { std::string& value; ~Erase() { SecureZeroMemory(value.data(), value.size()); } } erase{body};
    const ULONGLONG deadline = GetTickCount64() + 10000;
    const Internet session(WinHttpOpen(L"Watchman activation", WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 2000, 2000, 2000, 3000)) return {};
    const Internet connection(WinHttpConnect(session.get(), host, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) return {};
    const auto path = operation == Operation::Trial ? L"/v1/trial" :
        operation == Operation::Refresh ? L"/v1/refresh" : L"/v1/activate";
    const Internet request(WinHttpOpenRequest(connection.get(), L"POST", path,
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
        !WinHttpSendRequest(request.get(), L"Content-Type: application/json\r\n", DWORD(-1), body.data(),
            static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) return {};

    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        nullptr, &status, &size, nullptr)) return {};
    if (status != 200 && !(operation != Operation::Activate && (status == 403 || status == 410))) return {status, {}};

    Reply reply{status, {}};
    std::array<char, wire_limit> chunk{};
    while (GetTickCount64() < deadline) {
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), chunk.data(), static_cast<DWORD>(chunk.size()), &read) ||
            reply.wire.size() + read > wire_limit) return {};
        if (!read) return reply;
        reply.wire.append(chunk.data(), read);
    }
    return {};
}
} // namespace WatchmanActivation
