// FreedomUniteRecomp launcher -- the cloud save: one save, kept in the player's own Google Drive.
//
// The save's files travel as one zip ("Freedom Unite saves" in Drive), with its
// fingerprint beside it. Each device remembers the fingerprint it last had in
// common with the cloud (the base), which tells who has something new:
//   only the cloud    -> fetched (the save here becomes a backup first, savekeep.h)
//   only this device  -> sent
//   both              -> the player is asked; the other one becomes a backup too
// The clock never decides. The phone's side is CloudSave.java: the same zip, the
// same fingerprint, the same rules (tools/mhfu_cloudcheck.cpp runs one against the other).
//
// Sign-in is Google's for devices (a code typed in the browser), for files this
// app made only (drive.file). Its client id comes from keys/google.txt at build
// time; without it, and on Linux, available() is false and nothing is shown.
#pragma once

#include <string>

namespace cloud {

// What is synced: the release (its tag), its save folder's name, and the profile.
struct What {
    std::string tag, save, profile, root;
};

enum class Choice { None, Here, Cloud };

struct View {
    bool signed_in = false;
    bool linked = false;            // signed in, and this profile is the cloud save's
    std::string link_profile;       // whose it is
    bool busy = false;
    bool fetching = false;          // past the check: a save is on its way here
    std::string code, url;          // signing in: what to type, and where
    std::string text;               // how it went, or is going
    int tone = 0;                   // 0 plain, 1 good, 2 worth a look, 3 bad
    bool ask = false;               // both have something new
    std::string here_when, cloud_when, cloud_device;
    bool stop = false;              // the last try to fetch failed here (disk full...): tell before playing
};

bool available();
void init(const std::string &dir);              // where the sign-in and the base are kept (work/launcher)
void select(const What &what);                  // the profile and release in use
View view();

void sign_in();                                 // for the selected profile; then the first sync
void sign_in_cancel();
void sign_out();
void link_here();                               // the cloud save is this profile's from now on

void sync(bool may_fetch, Choice choice = Choice::None);
bool cancel();                                  // true: the running sync will change nothing here any more
void tick(bool playing);                        // often: sends what the game saves, while it runs and once it ended
bool pending();                                 // something may still have to be sent

// The same, waiting for the end: for tools/mhfu_cloudcheck.cpp. 0 fine, 1 to ask, 2 offline, 3 signed out, 4 failed.
int sync_now(bool may_fetch, Choice choice);
int sign_in_now(void (*show)(const std::string &code, const std::string &url));

}  // namespace cloud
