// FreedomUniteRecomp launcher -- see cloud.h.
#include "cloud.h"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <dpapi.h>

#include "google_client.h"          // MHFU_GOOGLE_ID, MHFU_GOOGLE_SECRET (launcher/CMakeLists.txt)
#include "http.h"
#include "savekeep.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace cloud {

static const char *const SCOPE = "https://www.googleapis.com/auth/drive.file";
static const char *const MAIN_FILE = "MHP2NDG.BIN";     // without it there is no save
static const char *const FOLDER = "Freedom Unite saves";
static const size_t MOST = 4800000;                     // Drive takes 5 MB in one piece; a save is 1.8

// ---- small things ------------------------------------------------------------------------------

static fs::path P(const std::string &s) { return fs::u8path(s); }

// A stand-in for Google on this PC (tools/mhfu_cloudcheck.cpp), and nowhere else.
static const std::string &test_url() {
    static const std::string u = [] {
        const char *e = getenv("MHFU_CLOUD_TEST");
        return std::string(e && !strncmp(e, "http://127.0.0.1:", 17) ? e : "");
    }();
    return u;
}
static std::string auth_url(const char *path) { return (test_url().empty() ? "https://oauth2.googleapis.com" : test_url()) + path; }
static std::string drive_url(const std::string &path) { return (test_url().empty() ? "https://www.googleapis.com" : test_url()) + path; }
static std::string client_id() { return test_url().empty() ? MHFU_GOOGLE_ID : "test-id"; }
static std::string client_secret() { return test_url().empty() ? MHFU_GOOGLE_SECRET : "test-secret"; }

bool available() { return !client_id().empty(); }

static std::string escape(const std::string &s) {
    std::string o;
    char b[4];
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
        else { snprintf(b, sizeof b, "%%%02X", c); o += b; }
    }
    return o;
}

static std::string str(const json &j, const char *k) { return j.is_object() && j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : ""; }
static json parse(const std::string &s) { return json::parse(s, nullptr, false); }

static bool read_file(const fs::path &p, std::string &out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return !f.bad();
}

struct Sha {
    BCRYPT_HASH_HANDLE h = NULL;
    Sha() { BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &h, NULL, 0, NULL, 0, 0); }
    ~Sha() { if (h) BCryptDestroyHash(h); }
    void add(const void *p, size_t n) { BCryptHashData(h, (PUCHAR)p, (ULONG)n, 0); }
    std::string hex() {
        unsigned char d[32] = {};
        char b[3];
        std::string o;
        if (!h || BCryptFinishHash(h, d, sizeof d, 0) != 0) return "";
        for (unsigned char c : d) { snprintf(b, sizeof b, "%02x", c); o += b; }
        return o;
    }
};

// ---- the save here -----------------------------------------------------------------------------

struct File { std::string name, data; };
struct Save {
    bool have = false;
    std::string sha, when;              // when: "2026-12-28 17:40:05"
    std::vector<File> files;            // by name
};

// Names, sizes and bytes: CloudSave.java makes the same of the same files.
static std::string fingerprint(std::vector<File> &files) {
    std::sort(files.begin(), files.end(), [](const File &a, const File &b) { return a.name < b.name; });
    Sha s;
    for (auto &f : files) {
        const std::string n = std::to_string(f.data.size());
        s.add(f.name.c_str(), f.name.size() + 1);
        s.add(n.c_str(), n.size() + 1);
        s.add(f.data.data(), f.data.size());
    }
    return s.hex();
}

static bool is_part(const std::string &n) { return n.size() >= 5 && !n.compare(n.size() - 5, 5, ".part"); }

// Each file's size and time in one line: it changes when the game saves. `age`: seconds since the last write.
static std::string signature(const fs::path &dir, double &age, std::string *when) {
    std::map<std::string, std::string> all;
    std::error_code e;
    fs::file_time_type newest{};
    for (fs::directory_iterator i(dir, e), end; !e && i != end; i.increment(e)) {
        std::error_code x;
        const std::string n = i->path().filename().u8string();
        if (is_part(n) || !fs::is_regular_file(i->path(), x)) continue;
        const auto t = fs::last_write_time(i->path(), x);
        const auto size = fs::file_size(i->path(), x);
        if (x) { all[n] = "?"; continue; }
        all[n] = std::to_string(size) + ":" + std::to_string(t.time_since_epoch().count());
        newest = std::max(newest, t);
    }
    age = all.empty() ? 1e9 : std::chrono::duration<double>(fs::file_time_type::clock::now() - newest).count();
    if (when) {
        WIN32_FILE_ATTRIBUTE_DATA a;
        SYSTEMTIME u, t;
        when->clear();
        if (GetFileAttributesExW((dir / MAIN_FILE).c_str(), GetFileExInfoStandard, &a) &&
            FileTimeToSystemTime(&a.ftLastWriteTime, &u) && SystemTimeToTzSpecificLocalTime(NULL, &u, &t)) {
            char b[40];
            snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
            *when = b;
        }
    }
    std::string o;
    for (auto &f : all) o += f.first + "=" + f.second + ";";
    return o;
}

static fs::path save_dir(const What &w) { return P(w.root) / "ms" / "PSP" / "SAVEDATA" / P(w.save); }

// The save, whole: not while the game writes it. False: it could not be read.
static bool read_save(const What &w, Save &s) {
    const fs::path dir = save_dir(w);
    for (int i = 0; i < 25; i++, Sleep(200)) {
        double age;
        s = Save();
        const std::string before = signature(dir, age, &s.when);
        if (before.empty()) return true;                            // none
        if (age >= 0 && age < 1.5) continue;
        bool ok = true;
        std::error_code e;
        for (fs::directory_iterator it(dir, e), end; !e && it != end; it.increment(e)) {
            const std::string n = it->path().filename().u8string();
            std::error_code x;
            if (is_part(n) || !fs::is_regular_file(it->path(), x)) continue;
            File f{n, ""};
            ok = ok && read_file(it->path(), f.data);
            s.files.push_back(std::move(f));
        }
        if (!ok || e || signature(dir, age, nullptr) != before) continue;
        for (auto &f : s.files) s.have |= f.name == MAIN_FILE && !f.data.empty();
        if (s.have) s.sha = fingerprint(s.files);
        return !s.have || !s.sha.empty();
    }
    return false;
}

// "2026-12-28 17:40:05" as the menus show it.
static bool when_of(const std::string &s, mhfu_save_backup &b) {
    memset(&b, 0, sizeof b);
    return sscanf(s.c_str(), "%4d-%2d-%2d %2d:%2d:%2d", &b.year, &b.month, &b.day, &b.hour, &b.minute, &b.second) == 6 &&
           b.year > 1999 && b.year < 10000 && b.month > 0 && b.month < 13 && b.day > 0 && b.day < 32 &&
           b.hour >= 0 && b.hour < 24 && b.minute >= 0 && b.minute < 60 && b.second >= 0 && b.second < 61;
}
static std::string show(const std::string &s) {
    mhfu_save_backup b;
    char o[64];
    if (!when_of(s, b)) return "an unknown time";
    mhfu_saves_when(&b, o, sizeof o);
    return o;
}

// ---- the zip: stored, so that it opens anywhere and needs no library ----------------------------

static uint32_t crc32(const std::string &d) {
    static uint32_t t[256];
    if (!t[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; t[i] = c; }
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char ch : d) c = t[(c ^ ch) & 255] ^ (c >> 8);
    return ~c;
}
static void put(std::string &o, uint32_t v, int bytes) { while (bytes--) { o += (char)(v & 255); v >>= 8; } }
static uint32_t get(const std::string &s, size_t at, int bytes) {
    uint32_t v = 0;
    for (int i = bytes; i--;) v = v << 8 | (unsigned char)s[at + i];
    return v;
}

static std::string zip(const std::string &folder, const std::vector<File> &files) {
    std::string o, dir;
    for (auto &f : files) {
        const std::string n = folder + "/" + f.name;
        std::string h;                                  // what both headers have
        put(h, 20, 2); put(h, 0x0800, 2); put(h, 0, 2); // version, UTF-8 names, stored
        put(h, 0, 2); put(h, 0x5C21, 2);                // 1 Jan 2026: the save's time is beside the zip
        put(h, crc32(f.data), 4); put(h, (uint32_t)f.data.size(), 4); put(h, (uint32_t)f.data.size(), 4);
        put(h, (uint32_t)n.size(), 2); put(h, 0, 2);
        put(dir, 0x02014b50, 4); put(dir, 20, 2); dir += h;
        put(dir, 0, 2); put(dir, 0, 2); put(dir, 0, 2); put(dir, 0, 4); put(dir, (uint32_t)o.size(), 4);
        dir += n;
        put(o, 0x04034b50, 4);
        o += h + n + f.data;
    }
    const uint32_t at = (uint32_t)o.size();
    o += dir;
    put(o, 0x06054b50, 4); put(o, 0, 4); put(o, (uint32_t)files.size(), 2); put(o, (uint32_t)files.size(), 2);
    put(o, (uint32_t)dir.size(), 4); put(o, at, 4); put(o, 0, 2);
    return o;
}

// Only what zip() and CloudSave.java write. False for anything else.
static bool unzip(const std::string &z, const std::string &folder, std::vector<File> &files) {
    size_t at = 0;
    files.clear();
    while (at + 30 <= z.size() && get(z, at, 4) == 0x04034b50) {
        const uint32_t flags = get(z, at + 6, 2), method = get(z, at + 8, 2), crc = get(z, at + 14, 4), size = get(z, at + 22, 4),
                       n = get(z, at + 26, 2), x = get(z, at + 28, 2);
        const size_t data = at + 30 + n + x;
        if (method || flags & 9 || get(z, at + 18, 4) != size || data > z.size() || size > z.size() - data || files.size() >= 32) return false;
        const std::string name = z.substr(at + 30, n);
        if (name.compare(0, folder.size() + 1, folder + "/")) return false;
        File f{name.substr(folder.size() + 1), z.substr(data, size)};
        if (f.name.empty() || f.name.find_first_of("/\\:") != std::string::npos || crc32(f.data) != crc) return false;
        files.push_back(std::move(f));
        at = data + size;
    }
    return !files.empty() && at + 4 <= z.size() && get(z, at, 4) == 0x02014b50;
}

// ---- what is kept between runs --------------------------------------------------------------------

static std::mutex g_lock;               // everything below, and g_view
static std::string g_dir;
static What g_what;
static View g_view;
static std::string g_refresh;           // the sign-in
static std::string g_access;            // ... and the hour's pass made from it
static std::chrono::steady_clock::time_point g_access_until;
static struct { std::string tag, profile, base, saved, device; } g_link;    // cloud.json

static std::string link_path() { return (P(g_dir) / "cloud.json").u8string(); }
static std::string key_path() { return (P(g_dir) / "google.bin").u8string(); }

static void link_write() {
    const json j = {{"tag", g_link.tag}, {"profile", g_link.profile}, {"base", g_link.base}, {"saved", g_link.saved}, {"device", g_link.device}};
    const std::string s = j.dump(1, ' ', false, json::error_handler_t::replace);
    mhfu_file_put(link_path().c_str(), s.data(), s.size());
}

// The sign-in, encrypted by Windows for this user on this PC.
static bool key_write(const std::string &t) {
    if (t.empty()) { std::error_code e; fs::remove(P(key_path()), e); return true; }
    DATA_BLOB in{(DWORD)t.size(), (BYTE *)t.data()}, out{};
    if (!CryptProtectData(&in, L"FreedomUniteRecomp cloud save", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    const int r = mhfu_file_put(key_path().c_str(), out.pbData, out.cbData);
    LocalFree(out.pbData);
    return r == 0;
}
static std::string key_read() {
    std::string s;
    if (!read_file(P(key_path()), s) || s.empty()) return "";
    DATA_BLOB in{(DWORD)s.size(), (BYTE *)s.data()}, out{};
    if (!CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) return "";
    std::string t((char *)out.pbData, out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return t;
}

static bool linked_locked() { return !g_refresh.empty() && g_link.tag == g_what.tag && g_link.profile == g_what.profile && !g_what.root.empty(); }

void init(const std::string &dir) {
    std::lock_guard<std::mutex> l(g_lock);
    std::string s;
    g_dir = dir;
    if (!available()) return;
    g_refresh = key_read();
    if (read_file(P(link_path()), s)) {
        const json j = parse(s);
        g_link = {str(j, "tag"), str(j, "profile"), str(j, "base"), str(j, "saved"), str(j, "device")};
    }
}

static void say(const std::string &text, int tone) {
    std::lock_guard<std::mutex> l(g_lock);
    g_view.text = text;
    g_view.tone = tone;
}

// ---- Google ------------------------------------------------------------------------------------------

enum Res { OK = 0, ASK = 1, OFFLINE = 2, SIGNED_OUT = 3, FAILED = 4 };

static const char *const FORM = "Content-Type: application/x-www-form-urlencoded\r\n";

static Res pass(std::string &token, bool fresh, std::string &why) {
    std::string refresh;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (g_refresh.empty()) return SIGNED_OUT;
        if (!fresh && !g_access.empty() && std::chrono::steady_clock::now() < g_access_until) { token = g_access; return OK; }
        refresh = g_refresh;
    }
    std::string body, err;
    const int st = http_send("POST", auth_url("/token"), FORM, "client_id=" + escape(client_id()) + "&client_secret=" + escape(client_secret()) +
                             "&grant_type=refresh_token&refresh_token=" + escape(refresh), body, err);
    if (!st) { why = err; return OFFLINE; }
    const json j = parse(body);
    if (st == 200 && !str(j, "access_token").empty()) {
        token = str(j, "access_token");
        const int left = j.contains("expires_in") && j["expires_in"].is_number_integer() ? j["expires_in"].get<int>() : 3600;
        std::lock_guard<std::mutex> l(g_lock);
        if (g_refresh != refresh) return SIGNED_OUT;                // signed out meanwhile
        g_access = token;
        g_access_until = std::chrono::steady_clock::now() + std::chrono::seconds(std::max(0, left - 60));
        return OK;
    }
    if (str(j, "error") == "invalid_grant") {                       // cancelled on Google's side, or too old
        std::lock_guard<std::mutex> l(g_lock);
        if (g_refresh == refresh) { g_refresh.clear(); g_access.clear(); key_write(""); }
        return SIGNED_OUT;
    }
    why = "Google answered " + std::to_string(st);
    return st >= 500 || st == 429 ? OFFLINE : FAILED;
}

// One call to Drive; a pass that ran out is renewed once.
static Res drive(const char *method, const std::string &path, const std::string &headers, const std::string &data, std::string &body, std::string &why) {
    for (int i = 0;; i++) {
        std::string token, err;
        const Res r = pass(token, i > 0, why);
        if (r != OK) return r;
        const int st = http_send(method, drive_url(path), "Authorization: Bearer " + token + "\r\n" + headers, data, body, err);
        if (!st) { why = err; return OFFLINE; }
        if (st == 200) return OK;
        if (st == 401 && !i) continue;
        const json j = parse(body);
        why = "Google Drive answered " + std::to_string(st);
        if (j.is_object() && j.contains("error") && j["error"].is_object()) {
            const json &e = j["error"];
            std::string reason;
            if (e.contains("errors") && e["errors"].is_array() && !e["errors"].empty()) reason = str(e["errors"][0], "reason");
            if (reason == "storageQuotaExceeded") { why = "your Google Drive is full"; return FAILED; }
            if (!reason.empty()) why += " (" + reason + ")";
            if (reason == "rateLimitExceeded" || reason == "userRateLimitExceeded") return OFFLINE;
        }
        return st >= 500 || st == 429 ? OFFLINE : FAILED;
    }
}

struct Remote {
    bool have = false;
    std::string id, sha, when, device;
};

// The first of its kind that was made: two devices that both made one agree on it.
static Res find(const std::string &kind, Remote &r, std::string &why) {
    std::string body;
    r = Remote();
    const std::string q = "appProperties has { key='mhfu' and value='" + kind + "' } and trashed = false";
    const Res x = drive("GET", "/drive/v3/files?spaces=drive&pageSize=10&orderBy=createdTime&fields=" + escape("files(id,appProperties)") +
                        "&q=" + escape(q), "", "", body, why);
    if (x != OK) return x;
    const json j = parse(body);
    if (!j.is_object() || !j.contains("files") || !j["files"].is_array()) { why = "Google Drive's answer made no sense"; return OFFLINE; }
    if (j["files"].empty()) return OK;
    const json &f = j["files"][0], a = f.contains("appProperties") ? f["appProperties"] : json::object();
    r.have = true;
    r.id = str(f, "id"); r.sha = str(a, "sha"); r.when = str(a, "saved"); r.device = str(a, "device");
    if (r.id.empty()) { why = "Google Drive's answer made no sense"; return OFFLINE; }
    return OK;
}

static Res download(const What &w, const Remote &r, std::vector<File> &files, std::string &why) {
    std::string body;
    const Res x = drive("GET", "/drive/v3/files/" + escape(r.id) + "?alt=media", "", "", body, why);
    if (x != OK) return x;
    if (body.size() > MOST || !unzip(body, w.save, files) || fingerprint(files) != r.sha) {
        why = "the save in Google Drive arrived damaged, so nothing was changed";
        return FAILED;
    }
    for (auto &f : files) if (f.name == MAIN_FILE && !f.data.empty()) return OK;
    why = "the file in Google Drive is not a save, so nothing was changed";
    return FAILED;
}

static Res upload(const What &w, const Save &s, const std::string &device, const Remote &there, std::string &why) {
    json meta = {{"appProperties", {{"mhfu", w.tag}, {"sha", s.sha}, {"saved", s.when}, {"device", device}}}};
    if (!there.have) {
        Remote folder;
        Res x = find("folder", folder, why);
        if (x != OK) return x;
        if (!folder.have) {
            std::string body;
            const json f = {{"name", FOLDER}, {"mimeType", "application/vnd.google-apps.folder"}, {"appProperties", {{"mhfu", "folder"}}}};
            x = drive("POST", "/drive/v3/files?fields=id", "Content-Type: application/json; charset=UTF-8\r\n", f.dump(), body, why);
            if (x != OK) return x;
            folder.id = str(parse(body), "id");
        }
        meta["name"] = "save " + w.tag + ".zip";
        meta["mimeType"] = "application/zip";
        if (!folder.id.empty()) meta["parents"] = {folder.id};
    }
    const std::string z = zip(w.save, s.files), line = "mhfu-" + s.sha;
    if (z.size() > MOST) { why = "the save is too big"; return FAILED; }
    const std::string data = "--" + line + "\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n" +
                             meta.dump(-1, ' ', false, json::error_handler_t::replace) + "\r\n--" + line +
                             "\r\nContent-Type: application/zip\r\n\r\n" + z + "\r\n--" + line + "--\r\n";
    std::string body;
    const Res x = drive(there.have ? "PATCH" : "POST", (there.have ? "/upload/drive/v3/files/" + escape(there.id) : std::string("/upload/drive/v3/files")) +
                        "?uploadType=multipart&fields=" + escape("id,size,appProperties"), "Content-Type: multipart/related; boundary=" + line + "\r\n", data, body, why);
    if (x != OK) return x;
    const json j = parse(body);
    if (str(j, "size") != std::to_string(z.size()) || !j.contains("appProperties") || str(j["appProperties"], "sha") != s.sha) {
        why = "Google Drive did not keep the whole save";
        return FAILED;
    }
    return OK;
}

// ---- one sync ------------------------------------------------------------------------------------------

enum class Act { None, Fetch, Send, Ask };

static Act decide(const Save &here, const Remote &there, const std::string &base) {
    if (!there.have) return here.have ? Act::Send : Act::None;
    if (!here.have) return Act::Fetch;
    if (here.sha == there.sha) return Act::None;
    if (here.sha == base) return Act::Fetch;
    if (there.sha == base) return Act::Send;
    return Act::Ask;
}

// 0 may be cancelled, 1 was, 2 is writing here: too late.
static std::atomic<int> g_phase{0};
static std::string g_asked_here, g_asked_there;         // what the last question was about

// The game holds this while it runs, even without its launcher (game.cpp).
static bool being_played() {
    HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\mhfu-playing");
    if (m) CloseHandle(m);
    return m != NULL;
}

static std::vector<mhfu_save_file> views(const std::vector<File> &files) {
    std::vector<mhfu_save_file> v;
    for (auto &f : files) v.push_back({f.name.c_str(), f.data.data(), f.data.size()});
    return v;
}

static Res run(bool may_fetch, Choice choice, std::string &text, int &tone) {
    What w;
    std::string base, base_saved, why;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (g_refresh.empty()) { text = "Sign in again to keep your cloud save going."; tone = 2; return SIGNED_OUT; }
        if (!linked_locked()) return OK;
        w = g_what;
        base = g_link.base;
        base_saved = g_link.saved;
        g_view.ask = g_view.stop = g_view.fetching = false;
    }
    auto fail = [&](Res r) {
        tone = r == FAILED ? 3 : 2;
        text = r == SIGNED_OUT ? "Google asks you to sign in again. Your saves are safe on this PC."
             : r == OFFLINE ? "Google Drive could not be reached (" + why + ")." : "Cloud save: " + why + ".";
        return r;
    };
    auto keep = [&](const std::string &sha, const std::string &saved, const std::string &device) {
        std::lock_guard<std::mutex> l(g_lock);
        if (g_link.tag != w.tag || g_link.profile != w.profile) return;
        g_link.base = sha; g_link.saved = saved; g_link.device = device;
        link_write();
    };

    Save here;
    Remote there;
    if (!read_save(w, here)) { why = "the save on this PC could not be read"; return fail(FAILED); }
    if (here.have && here.sha == base && !base_saved.empty()) here.when = base_saved;   // fetched: its file's time is the fetch's
    Res r = find(w.tag, there, why);
    if (r != OK) return fail(r);

    Act act = decide(here, there, base);
    if (act == Act::Ask && choice != Choice::None && here.sha == g_asked_here && there.sha == g_asked_there)
        act = choice == Choice::Here ? Act::Send : Act::Fetch;
    else choice = Choice::None;

    if (act == Act::Ask) {
        std::lock_guard<std::mutex> l(g_lock);
        g_asked_here = here.sha; g_asked_there = there.sha;
        g_view.ask = true;
        g_view.here_when = show(here.when);
        g_view.cloud_when = show(there.when);
        g_view.cloud_device = there.device;
        text = "This PC and Google Drive both have new progress: choose which one to keep.";
        tone = 2;
        return ASK;
    }
    if (act == Act::None) {
        if (there.have && here.sha != base) keep(here.sha, there.when, there.device);
        text = there.have ? "Your save is the same here and in Google Drive." : "No save to send yet.";
        tone = 1;
        return OK;
    }
    if (act == Act::Fetch) {
        if (!may_fetch || being_played()) {
            text = "Google Drive has a newer save. It is fetched the next time you start the game.";
            tone = 2;
            return OK;
        }
        { std::lock_guard<std::mutex> l(g_lock); g_view.fetching = true; g_view.text = "Fetching your save from Google Drive..."; g_view.tone = 0; }
        std::vector<File> files;
        if ((r = download(w, there, files, why)) != OK) return fail(r);
        double age;
        const std::string sig = signature(save_dir(w), age, nullptr);
        Save again;
        if (!read_save(w, again) || again.sha != here.sha || signature(save_dir(w), age, nullptr) != sig) {
            why = "the save on this PC changed meanwhile, so nothing was fetched";
            return fail(FAILED);
        }
        int free_ = 0;
        if (!g_phase.compare_exchange_strong(free_, 2)) { text = "Skipped."; return OK; }
        char err[300];
        auto v = views(files);
        if (mhfu_saves_take(w.root.c_str(), w.save.c_str(), v.data(), (int)v.size(), err, sizeof err) != 0) {
            std::lock_guard<std::mutex> l(g_lock);
            g_view.stop = true;
            text = err; tone = 3;
            return FAILED;
        }
        keep(there.sha, there.when, there.device);
        text = "Your save from " + show(there.when) + (there.device.empty() ? "" : " (" + there.device + ")") + " was fetched from Google Drive.";
        tone = 1;
        return OK;
    }
    // Send. The cloud's own one is not lost either when the player preferred this one.
    if (choice == Choice::Here) {
        std::vector<File> files;
        if ((r = download(w, there, files, why)) == OFFLINE || r == SIGNED_OUT) return fail(r);
        mhfu_save_backup b;
        if (!when_of(there.when, b)) when_of("2000-01-01 00:00:00", b);
        auto v = views(files);
        if (r == OK && mhfu_saves_take_aside(w.root.c_str(), w.save.c_str(), v.data(), (int)v.size(), &b) != 0) {
            why = "the other save could not be kept as a backup, so nothing was sent. Is the disk full?";
            return fail(FAILED);
        }
    }
    { std::lock_guard<std::mutex> l(g_lock); g_view.text = "Sending your save to Google Drive..."; g_view.tone = 0; }
    Remote now;
    if ((r = find(w.tag, now, why)) != OK) return fail(r);
    if (now.have != there.have || now.sha != there.sha) {
        text = "Another device sent its save just now. You will be asked which one to keep.";
        tone = 2;
        return ASK;
    }
    if ((r = upload(w, here, "PC", there, why)) != OK) return fail(r);
    keep(here.sha, here.when, "PC");
    SYSTEMTIME t;
    char at[16];
    GetLocalTime(&t);
    snprintf(at, sizeof at, "%02d:%02d", t.wHour, t.wMinute);
    text = std::string("Sent to Google Drive at ") + at + ".";
    tone = 1;
    return OK;
}

// ---- in the background --------------------------------------------------------------------------------

static bool g_worker;                   // a thread is at it (g_lock)
static bool g_signing;
static std::atomic<bool> g_sign_stop{false};
static Res g_last = OK;                 // how the last sync ended
static std::string g_sent_sig;          // the files as they were when it began
static std::chrono::steady_clock::time_point g_retry;
static int g_wait = 30;

static std::string sig_now(double &age) {
    What w;
    { std::lock_guard<std::mutex> l(g_lock); w = g_what; }
    return signature(save_dir(w), age, nullptr);
}

static Res one(bool may_fetch, Choice choice) {
    double age;
    const std::string sig = sig_now(age);
    std::string text;
    int tone = 0;
    const Res r = run(may_fetch, choice, text, tone);
    const std::string after = sig_now(age);
    std::lock_guard<std::mutex> l(g_lock);
    g_view.fetching = false;
    if (g_phase == 1 && r != OK) { text = "Skipped: this game uses the save on this PC."; tone = 2; g_view.ask = false; }
    if (!text.empty()) { g_view.text = text; g_view.tone = tone; }
    g_last = r;
    g_sent_sig = r == OK && g_phase == 2 ? after : sig;
    g_wait = r == OFFLINE ? std::min(g_wait * 2, 240) : r == FAILED ? 120 : 15;
    g_retry = std::chrono::steady_clock::now() + std::chrono::seconds(g_wait);
    return r;
}

static bool begin() {
    std::lock_guard<std::mutex> l(g_lock);
    if (g_worker) return false;
    g_worker = true;
    g_phase = 0;
    return true;
}
static void end() { std::lock_guard<std::mutex> l(g_lock); g_worker = false; }

void sync(bool may_fetch, Choice choice) {
    if (!available() || !begin()) return;
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_view.ask = g_view.stop = false;
        g_view.text = "Checking your cloud save...";
        g_view.tone = 0;
    }
    std::thread([may_fetch, choice] { one(may_fetch, choice); end(); }).detach();
}

int sync_now(bool may_fetch, Choice choice) {
    if (!begin()) return FAILED;
    const Res r = one(may_fetch, choice);
    end();
    return r;
}

bool cancel() {
    int free_ = 0;
    return g_phase.compare_exchange_strong(free_, 1) || free_ == 1;
}

View view() {
    std::lock_guard<std::mutex> l(g_lock);
    View v = g_view;
    v.signed_in = !g_refresh.empty();
    v.linked = linked_locked();
    v.link_profile = g_link.profile;
    v.busy = g_worker;
    return v;
}

void select(const What &what) {
    std::lock_guard<std::mutex> l(g_lock);
    if (what.tag == g_what.tag && what.profile == g_what.profile && what.root == g_what.root) return;
    g_what = what;
    g_view.ask = g_view.stop = false;
    if (!g_signing) g_view.text.clear();
    g_sent_sig.clear();
    g_last = OK;
}

static void link_to_current() {                 // g_lock held
    g_link = {g_what.tag, g_what.profile, "", "", ""};
    link_write();
}

void link_here() {
    { std::lock_guard<std::mutex> l(g_lock); if (g_refresh.empty() || g_worker) return; link_to_current(); }
    sync(true);
}

static Res sign_in_run(void (*show_code)(const std::string &, const std::string &)) {
    std::string body, err;
    int st = http_send("POST", auth_url("/device/code"), FORM, "client_id=" + escape(client_id()) + "&scope=" + escape(SCOPE), body, err);
    json j = parse(body);
    const std::string device = str(j, "device_code"), code = str(j, "user_code"), url = str(j, "verification_url");
    if (st != 200 || device.empty() || code.empty() || url.empty()) {
        say(st ? "Google did not give a code (answer " + std::to_string(st) + "). Try again later." : "No connection to Google (" + err + ").", 3);
        return st ? FAILED : OFFLINE;
    }
    int wait = j.contains("interval") && j["interval"].is_number_integer() ? std::max(1, j["interval"].get<int>()) : 5;
    const int life = j.contains("expires_in") && j["expires_in"].is_number_integer() ? j["expires_in"].get<int>() : 1800;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(life);
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_view.code = code; g_view.url = url;
        g_view.text = "Waiting for you to allow it in the browser...";
        g_view.tone = 0;
    }
    if (show_code) show_code(code, url);
    while (std::chrono::steady_clock::now() < until) {
        for (int i = 0; i < wait * 10; i++) {
            if (g_sign_stop) { say("Not signed in.", 0); return FAILED; }
            Sleep(100);
        }
        st = http_send("POST", auth_url("/token"), FORM, "client_id=" + escape(client_id()) + "&client_secret=" + escape(client_secret()) +
                       "&device_code=" + escape(device) + "&grant_type=" + escape("urn:ietf:params:oauth:grant-type:device_code"), body, err);
        if (!st || st >= 500) continue;                 // no answer this time
        j = parse(body);
        const std::string e = str(j, "error");
        if (e == "authorization_pending") continue;
        if (e == "slow_down") { wait += 5; continue; }
        if (e == "access_denied") { say("You did not allow it, so nothing was changed.", 2); return FAILED; }
        if (e == "expired_token") break;
        if (st != 200 || str(j, "refresh_token").empty() || str(j, "access_token").empty()) {
            say("Google did not finish the sign-in (" + (e.empty() ? "answer " + std::to_string(st) : e) + ").", 3);
            return FAILED;
        }
        if (str(j, "scope").find("drive.file") == std::string::npos) {
            say("The box for Google Drive was not ticked. Sign in once more and tick it.", 3);
            return FAILED;
        }
        std::lock_guard<std::mutex> l(g_lock);
        if (g_sign_stop) return FAILED;
        g_refresh = str(j, "refresh_token");
        g_access = str(j, "access_token");
        g_access_until = std::chrono::steady_clock::now() + std::chrono::minutes(50);
        if (!key_write(g_refresh)) { g_refresh.clear(); g_access.clear(); g_view.text = "The sign-in could not be stored on this PC."; g_view.tone = 3; return FAILED; }
        link_to_current();
        return OK;
    }
    say("The code ran out. Sign in once more.", 2);
    return FAILED;
}

int sign_in_now(void (*show_code)(const std::string &, const std::string &)) {
    if (!begin()) return FAILED;
    g_sign_stop = false;
    const Res r = sign_in_run(show_code);
    { std::lock_guard<std::mutex> l(g_lock); g_view.code.clear(); g_view.url.clear(); }
    end();
    return r;
}

void sign_in() {
    if (!available()) return;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (g_signing || g_worker || !g_refresh.empty()) return;
        g_signing = true;
        g_view.text = "Asking Google for a code...";
        g_view.tone = 0;
    }
    std::thread([] {
        const int r = sign_in_now(nullptr);
        { std::lock_guard<std::mutex> l(g_lock); g_signing = false; }
        if (r == OK) sync(true);
    }).detach();
}

void sign_in_cancel() { g_sign_stop = true; }

void sign_out() {
    std::string token;
    {
        std::lock_guard<std::mutex> l(g_lock);
        token = g_refresh;
        g_refresh.clear();
        g_access.clear();
        key_write("");
        g_link.base.clear();
        link_write();
        g_view = View();
        g_view.text = "Signed out, on your other devices too. The save in Google Drive stays there.";
    }
    if (!token.empty()) std::thread([token] {
        std::string body, err;
        http_send("POST", auth_url("/revoke"), FORM, "token=" + escape(token), body, err);
    }).detach();
}

// ---- while playing ----------------------------------------------------------------------------------------

static bool g_after;                            // the game ended, and what it saved last is not sent yet
static bool g_was_playing;
static std::chrono::steady_clock::time_point g_ended;

void tick(bool playing) {
    static std::chrono::steady_clock::time_point next;
    const auto now = std::chrono::steady_clock::now();
    if (g_was_playing && !playing) { g_after = true; g_ended = now; next = {}; }
    g_was_playing = playing;
    if ((!playing && !g_after) || now < next) return;
    next = now + std::chrono::seconds(1);
    if (!view().linked) { g_after = false; return; }
    double age;
    const std::string sig = sig_now(age);
    bool sent, again;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (g_worker) return;
        sent = sig == g_sent_sig;
        again = (g_last == OFFLINE || g_last == FAILED) && now >= g_retry;
        if (sent && g_last == OK) g_after = false;
        if (sent && g_last != OFFLINE && g_last != FAILED) { g_after = false; return; }     // to ask, or signed out: nothing to do now
    }
    if (g_after && now - g_ended > std::chrono::seconds(60)) { g_after = false; return; }     // the next start sends it
    if ((!sent && age >= 3) || (sent && again) || (g_after && !sent && age < 0)) sync(false);
}

bool pending() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_worker || g_after;
}

}  // namespace cloud

#else   // Linux: not there yet

namespace cloud {
bool available() { return false; }
void init(const std::string &) {}
void select(const What &) {}
View view() { return {}; }
void sign_in() {}
void sign_in_cancel() {}
void sign_out() {}
void link_here() {}
void sync(bool, Choice) {}
bool cancel() { return true; }
void tick(bool) {}
bool pending() { return false; }
int sync_now(bool, Choice) { return 4; }
int sign_in_now(void (*)(const std::string &, const std::string &)) { return 4; }
}  // namespace cloud

#endif
