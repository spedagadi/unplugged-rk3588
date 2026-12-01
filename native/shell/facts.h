// File facts for the library badge: duration, bitrate, aspect, HDR/gamut,
// audio. Probed once with ffprobe and cached, because a 4K remux takes ~12 s
// to inspect over USB and must never block the UI.
#pragma once

#include <string>

struct Facts {
    bool probed = false;      // we have run a probe (result may still be thin)
    bool valid = false;
    bool hd = false;
    double duration = 0;      // seconds
    double bitrate = 0;       // bits/s
    int width = 0, height = 0;
    int cll = 0;              // MaxCLL, 0 = absent
    int fall = 0;             // MaxFALL, 0 = absent
    int master_max = 0;       // mastering display max, nits
    int master_min = 0;       // mastering display min, 0.0001 nits
    int dv_profile = 0;       // Dolby Vision profile, 0 = none
    std::string ar;           // "2.39:1"
    std::string hdr;          // "Dolby Vision" / "HDR10" / "HLG" / "SDR"
    std::string gamut;        // "BT.2020" / "BT.709"
    std::string audio;        // "TrueHD 7.1"
    std::string genre;        // "Action, Crime, Drama" (OMDb)
    std::string imdb;         // "8.1" (OMDb imdbRating)
    std::string votes;        // "1,234,567" (OMDb imdbVotes)
};

class FactsStore {
public:
    void open();

    // Cache only: false when this title has not been probed yet.
    bool load(const std::string &path, Facts &out) const;

    // Runs ffprobe and the OMDb genre lookup (blocking, seconds) and writes the
    // cache. Call from a worker thread.
    Facts probe(const std::string &path, const std::string &title,
                int year) const;

    static std::string key_for(const std::string &path);

private:
    std::string dir_;
    std::string omdb_key_;
};