// Wi-Fi control for the shell's web page.
//
// NetworkManager owns the device, the profiles and the credentials. This layer
// only asks it questions and hands it decisions: nothing here writes a config
// file, and the password is never read back out of NM.
//
// The scripts (wifi_ctl.sh / wifi_revert.sh) live next to the shell binary so
// the same code runs on the board and in a test tree.
#pragma once

#include <string>

struct WifiStatus {
    bool present = false;   // a wireless device exists (dongle plugged in)
    std::string ifname;     // "wlan0"
    std::string state;      // connected / connecting / disconnected / unavailable
    std::string ssid;
    std::string ip;         // address with prefix stripped
    std::string sec;        // "WPA2", "" = open
    // The last join attempt, written by the scripts: "", "connecting",
    // "connected", "reverted", "failed:<why>". The page shows it and then it is
    // superseded by the next attempt.
    std::string pending;
    int signal = 0;         // 0..100
};

// A snapshot for the Device page's facts. One nmcli call set; cache it upstream.
bool wifi_status(WifiStatus *out);

// Rescan and return the networks as JSON:
//   {"networks":[{"ssid":"…","signal":88,"sec":"WPA2","chan":36,"active":1}]}
// Failures come back as {"error":"…"} — the page parses one shape either way.
std::string wifi_scan_json();

// Start a join in the background and return at once. The board-side watchdog
// (wifi_revert.sh) restores the previous network if this one does not come up,
// which matters when the page the user clicked on is being served over Wi-Fi.
bool wifi_connect(const std::string &ssid, const std::string &psk,
                  std::string *err);

// Delete the saved profile for this SSID.
bool wifi_forget(const std::string &ssid, std::string *err);