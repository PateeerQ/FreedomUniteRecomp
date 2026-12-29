// The launcher's cloud save (launcher/cloud.cpp) without the launcher, a step at a time:
//   mhfu_cloudcheck DIR signin | sync | send | here | cloud | out [...]
// DIR/state has the sign-in and the base, DIR/root the profile. "send" may not fetch
// (as while playing); "here" and "cloud" answer the question the sync before asked.
// tools/cloud_check.py runs it, and the phone's CloudSave.java, against a stand-in for
// Google (MHFU_CLOUD_TEST=http://127.0.0.1:port).
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>

#include "cloud.h"
#include "savekeep.h"

static void show(const std::string &code, const std::string &url) {
    printf("code %s at %s\n", code.c_str(), url.c_str());
    fflush(stdout);
}

int main(int argc, char **argv) {
    if (argc < 3) return printf("usage: mhfu_cloudcheck DIR signin|sync|send|skip|here|cloud|out...\n"), 2;
    mhfu_saves_paths_utf8();
    const std::string dir = std::filesystem::absolute(argv[1]).generic_u8string();
    std::error_code e;
    std::filesystem::create_directories(std::filesystem::u8path(dir + "/state"), e);
    std::filesystem::create_directories(std::filesystem::u8path(dir + "/root"), e);
    if (!cloud::available()) return printf("this build has no cloud save\n"), 2;
    cloud::init(dir + "/state");
    cloud::select({"FUC", "ULUS10391", "Check", dir + "/root"});
    int r = 0;
    for (int i = 2; i < argc; i++) {
        const std::string c = argv[i];
        if (c == "signin") r = cloud::sign_in_now(show);
        else if (c == "out") { cloud::sign_out(); r = 0; }
        else if (c == "skip") {                 // the player does not wait: nothing may be fetched after that
            cloud::sync(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
            r = cloud::cancel() ? 0 : 4;
            while (cloud::view().busy) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        else r = cloud::sync_now(c != "send", c == "here" ? cloud::Choice::Here : c == "cloud" ? cloud::Choice::Cloud : cloud::Choice::None);
        const cloud::View v = cloud::view();
        printf("%s: %d signed_in %d ask %d stop %d | %s\n", c.c_str(), r, v.signed_in, v.ask, v.stop, v.text.c_str());
        if (v.ask) printf("  here %s | cloud %s (%s)\n", v.here_when.c_str(), v.cloud_when.c_str(), v.cloud_device.c_str());
        fflush(stdout);
    }
    return r;
}
