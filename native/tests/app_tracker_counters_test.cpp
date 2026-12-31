// Fake process identities and connection tables exercise the production event
// decoder, intervals and grouping without opening a live tracing session.
#include "app_tracker.h"
#include <iostream>
#include <stdexcept>

namespace {
void Check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
void MirrorsCanonical(const AppNetworkInfo& info) {
    Check(info.download_speed_kbps == info.download_speed_kib_per_sec, "Download alias diverged");
    Check(info.upload_speed_kbps == info.upload_speed_kib_per_sec, "Upload alias diverged");
    Check(info.activity_score_kbps == info.activity_score, "Activity alias diverged");
}
}
struct AppFixture {
    static void Test() {
        AppTracker tracker;
        auto& images = tracker.fixture_processes_;
        const auto first = L"C:\\A\\helper.exe";
        const auto second = L"C:\\B\\helper.exe";
        for (uint32_t pid : {0,4,100,101,102}) {
            auto& d = images[pid];
            d.is_running = pid != 0;
            if (pid > 4) {
                d.created = 100;
                d.path = pid == 102 ? second : first;
            }
        }
        auto event = [&](uint32_t pid, uint32_t size, USHORT event_id, uint64_t when = 200) {
            uint32_t payload[2]{pid,size};
            EVENT_RECORD r{};
            r.UserContext = &tracker;
            r.UserData = payload;
            r.UserDataLength = sizeof(payload);
            r.EventHeader.ProviderId = {0x7dd42a49,0x5329,0x4832,{0x8d,0xfd,0x43,0xd9,0x79,0x15,0x3a,0x88}};
            r.EventHeader.TimeStamp.QuadPart = when;
            r.EventHeader.EventDescriptor.Id = event_id;
            AppTracker::EtwEventRecordCallback(&r);
        };
        auto find = [&](const std::wstring& path, uint32_t pid = 0) -> const AppNetworkInfo& {
            for (const auto& app : tracker.GetActiveApps())
                if (app.path == path && (!path.empty() || app.pid == pid)) return app;
            throw std::runtime_error("Missing captured process");
        };
        event(0,3,10);
        event(4,1,43);
        event(100,17,11);
        event(101,12,58);
        event(102,7,59);
        event(102,500,33); // unrelated event
        tracker.Refresh(0,0);
        Check(tracker.GetActiveApps().size()==4,"Keep System and Unattributed and separate same-name installs");
        Check(find(L"",4).total_download_bytes==1 && find(L"").total_upload_bytes==3,"Small background activity was dropped");
        Check(find(first).total_bytes==29 && find(first).processes.size()==2 && find(second).total_bytes==7,
              "Group only matching paths, including TCP and UDP");
        images[100].created = 500;
        images[100].path = L"C:\\New\\new.exe";
        event(100,22,10,400);
        tracker.Refresh(0,0);
        Check(find(first).total_bytes==29 && !find(first).interval_download_bytes && find(L"").total_upload_bytes==25,
            "PID reuse must preserve old totals without charging a new owner or replaying bytes");
        event(100,13,27,600);
        tracker.Refresh(0,0);
        Check(find(images[100].path).total_download_bytes==13 && find(first).total_bytes==29,"New PID generation owns only fresh traffic");
        images[102] = {};
        images[102].connection_count = 1;
        event(102,9,11,700);
        tracker.Refresh(0,0);
        Check(find(second).total_bytes==7 && !find(second).is_running &&
              find(L"").total_download_bytes==9 && find(L"",102).connection_count==1,
              "An unreadable PID must not inherit a previous path or lose bytes");
        images[102].created = 750;
        images[102].path = second;
        event(102,2,11,800);
        tracker.Refresh(0,0);
        Check(find(second).total_bytes==9 && find(L"").total_download_bytes==9,
              "Restoring process identity must not double-count ambiguous traffic");
        Check(WatchmanApps::LocalPath(first) && !WatchmanApps::LocalPath(L"\\\\server\\share\\app.exe") &&
            WatchmanApps::FileName(first)==L"helper.exe","Explorer actions require a local file");
    }
};

int main() {
    try {
        AppFixture::Test();
        AppNetworkInfo first;
        first.download_speed_kib_per_sec = 125.5;
        first.upload_speed_kib_per_sec = 12.25;
        first.activity_score = 80.5;
        first.total_download_bytes = 10240;
        first.total_upload_bytes = 2048;
        first.interval_download_bytes = 1024;
        first.interval_upload_bytes = 128;
        // Deliberately different legacy values must not poison canonical rates.
        first.download_speed_kbps = first.upload_speed_kbps = first.activity_score_kbps = 999;
        AppNetworkInfo group;
        group.AddTrafficCounters(first);
        Check(group.download_speed_kib_per_sec == 125.5 && group.upload_speed_kib_per_sec == 12.25,
            "Grouping dropped the live KiB/s fields used by WatchmanEngine");
        Check(group.activity_score == 80.5, "Grouping dropped canonical activity");
        MirrorsCanonical(group);
        group.AddTrafficCounters(first);
        Check(group.download_speed_kib_per_sec == 251 && group.upload_speed_kib_per_sec == 24.5,
            "Multiple processes did not sum live rates");
        Check(group.total_download_bytes == 20480 && group.total_upload_bytes == 4096 && group.total_bytes == 24576,
            "Session bytes did not sum");
        Check(group.interval_download_bytes == 2048 && group.interval_upload_bytes == 256,
            "Interval bytes did not sum");
        MirrorsCanonical(group);
        group.AddTrafficCounters(AppNetworkInfo{});
        Check(group.download_speed_kib_per_sec == 251 && group.total_bytes == 24576,
            "An idle process changed grouped counters");
        MirrorsCanonical(group);
        std::cout << "App tracker canonical/legacy counter aggregation passed (no ETW or OS access)\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
