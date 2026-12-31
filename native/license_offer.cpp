#include "license_offer.h"
#include "license_service.h"
#include <windows.h>
#include <windows.data.json.h>
#include <winhttp.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>
#include <array>
#include <cmath>
#include <memory>

namespace WatchmanLicense {
namespace {
using namespace ABI::Windows::Data::Json;
using namespace Microsoft::WRL::Wrappers;
using Microsoft::WRL::ComPtr;
constexpr size_t max_bytes = 4096;
struct Close { void operator()(void* h) const { if (h) WinHttpCloseHandle(h); } };
using Internet = std::unique_ptr<void, Close>;

std::optional<Offer> Parse(const std::string& body) {
    if (body.empty() || body.size() > max_bytes || body.find('\0') != std::string::npos) return {};
    wchar_t text[max_bytes];
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, body.data(), int(body.size()), text, int(max_bytes));
    if (!n) return {};
    RoInitializeWrapper apartment(RO_INIT_MULTITHREADED);
    if (FAILED(apartment)) return {};
    ComPtr<IJsonObjectStatics> factory;
    if (FAILED(RoGetActivationFactory(HStringReference(L"Windows.Data.Json.JsonObject").Get(),
        IID_PPV_ARGS(&factory)))) return {};
    HString json;
    if (FAILED(json.Set(text, n))) return {};
    ComPtr<IJsonObject> obj;
    boolean valid = false;
    if (FAILED(factory->TryParse(json.Get(), &obj, &valid)) || !valid || !obj) return {};
    const auto field = [&](const wchar_t* name) -> std::wstring {
        HString value;
        if (FAILED(obj->GetNamedString(HStringReference(name).Get(), value.GetAddressOf()))) return {};
        UINT32 length = 0;
        const auto raw = value.GetRawBuffer(&length);
        return raw ? std::wstring(raw, length) : std::wstring{};
    };
    const auto number = [&](const wchar_t* name) {
        double d = 0;
        if (FAILED(obj->GetNamedNumber(HStringReference(name).Get(), &d)) ||
            !(d >= 1 && d <= 99999 && std::floor(d) == d)) return 0;
        return int(d);
    };
    const int version = number(L"version");
    if ((version != 1 && version != 2) || field(L"currency") != L"USD") return {};
#ifdef WATCHMAN_LICENSE_ACTIVATION
    if (version != 2) return {};
#endif
    Offer o;
    o.cents = number(L"priceCents");
    o.regular = number(L"regularCents");
    if (!Offer::ValidPrice(o.cents) || o.regular < o.cents) return {};
    o.message = field(L"message");
    if (o.message.empty() || o.message.size() > 24 || o.message.find_first_not_of(L' ') == std::wstring::npos)
        return {};
    for (wchar_t ch : o.message) if (ch < 32 || ch > 126) return {};
    const auto animation = field(L"animation");
    if (animation == L"none") o.motion = Motion::None;
    else if (animation == L"fade") o.motion = Motion::Fade;
    else if (animation == L"confetti") o.motion = Motion::Confetti;
    else if (animation == L"snow") o.motion = Motion::Snow;
    else if (animation == L"crescent") o.motion = Motion::Crescent;
    else if (animation == L"lights") o.motion = Motion::Lights;
    else if (animation != L"wave") return {};
    const auto palette = field(L"palette");
    if (palette == L"ocean") o.palette = Palette::Ocean;
    else if (palette == L"apricot") o.palette = Palette::Apricot;
    else if (palette == L"mint") o.palette = Palette::Mint;
    else if (palette != L"rose") return {};
    if (version == 2) {
#if defined(WATCHMAN_PRODUCTION) || defined(WATCHMAN_CHECKOUT_REHEARSAL)
        boolean enabled = false;
        if (FAILED(obj->GetNamedBoolean(HStringReference(L"checkoutEnabled").Get(), &enabled))) return {};
        o.checkout_enabled = enabled;
#endif
        const auto line = [&](const wchar_t* name, size_t limit, std::wstring& out) {
            HString value;
            if (FAILED(obj->GetNamedString(HStringReference(name).Get(), value.GetAddressOf()))) return false;
            UINT32 length = 0;
            const auto raw = value.GetRawBuffer(&length);
            if (!length) return true;
            if (!raw || length > limit) return false;
            out.assign(raw, length);
            for (wchar_t ch : out) if (ch < 32 || ch > 126) return false;
            return out.find_first_not_of(L' ') != std::wstring::npos;
        };
        if (!line(L"spotlightTitle",22,o.spotlight_title) || !line(L"spotlightText",40,o.spotlight_text) ||
            o.spotlight_title.empty() != o.spotlight_text.empty()) return {};
    }
    return o;
}

std::optional<Offer> Fetch(
#ifdef WATCHMAN_OFFER_TEST
    unsigned short port = 0
#endif
) {
    const auto deadline = GetTickCount64() + 6000;
#ifdef WATCHMAN_LICENSE_ACTIVATION
    const wchar_t* host = WATCHMAN_HOST;
#else
    const wchar_t* host = L"watchman.blinkeye.app";
#endif
    INTERNET_PORT target = INTERNET_DEFAULT_HTTPS_PORT;
    DWORD flags = WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH;
#ifdef WATCHMAN_OFFER_TEST
    if (port) { host = L"127.0.0.1"; target = port; flags = WINHTTP_FLAG_REFRESH; }
#endif
    Internet session(WinHttpOpen(L"Watchman offers", WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 1500, 1500, 1500, 2000)) return {};
    Internet connection(WinHttpConnect(session.get(), host, target, 0));
    if (!connection) return {};
    Internet request(WinHttpOpenRequest(connection.get(), L"GET", L"/watchman-offer.json",
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
        !WinHttpSendRequest(request.get(), L"Accept: application/json\r\n", DWORD(-1), nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) return {};
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        nullptr, &status, &size, nullptr) || status != 200) return {};
    wchar_t type[128]{};
    size = sizeof(type);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CONTENT_TYPE, nullptr, type, &size, nullptr) ||
        _wcsnicmp(type,L"application/json",16) || (type[16] && type[16] != L';')) return {};
    std::string body;
    std::array<char, 1024> buffer{};
    while (GetTickCount64() < deadline) {
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), buffer.data(), DWORD(buffer.size()), &read) ||
            body.size() + read > max_bytes) return {};
        if (!read) return Parse(body);
        body.append(buffer.data(), read);
    }
    return {};
}
} // namespace

bool OfferFeed::Refresh(uint64_t now, Offer& current) {
    bool changed = false;
    try {
#ifdef WATCHMAN_LICENSE_ACTIVATION
        if (now >= valid_until_ && current.cents) {
            current = Offer::Unavailable();
            changed = true;
        }
#endif
        if (request_.valid()) {
            if (request_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return changed;
            auto result = request_.get();
            // A result left pending while the window was closed may be stale.
#ifdef WATCHMAN_LICENSE_ACTIVATION
            if (now >= next_) result.reset();
            if (!result && current.cents) { current = Offer::Unavailable(); changed = true; }
#endif
            if (result) valid_until_ = next_ + 6500;
            if (result && !(*result == current)) {
                current = std::move(*result);
                return true;
            }
        }
        if (now >= next_) {
            next_ = now + 60000;
            request_ = std::async(std::launch::async, [] { return Fetch(); });
        }
    } catch (const std::exception&) {
        // The in-memory offer expires independently of a failed fetch.
    }
    return changed;
}

#ifdef WATCHMAN_OFFER_TEST
std::optional<Offer> FetchLoopbackOffer(unsigned short port) { return Fetch(port); }
#endif
} // namespace WatchmanLicense
