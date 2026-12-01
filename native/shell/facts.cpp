#include "facts.h"
#include "artwork.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <strings.h>
#include <vector>

namespace {
const char *FFPROBE = "/opt/unplugged-sdk/arm64/bin/ffprobe";

std::string unquote(const std::string &v) {
    if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
        return v.substr(1, v.size() - 2);
    return v;
}

std::string url_encode(const std::string &s) {
    std::string out;
    char buf[4];
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += (char)c;
        } else {
            snprintf(buf, sizeof buf, "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

bool has_token(const std::string &upper, const char *token) {
    size_t p = 0;
    while ((p = upper.find(token, p)) != std::string::npos) {
        bool before = p == 0 || !isalnum((unsigned char)upper[p - 1]);
        size_t e = p + strlen(token);
        bool after = e >= upper.size() || !isalnum((unsigned char)upper[e]);
        if (before && after) return true;
        p += 1;
    }
    return false;
}

// Disc images and some containers cannot be probed. Derive what the release
// name states, exactly the facts the 2.1.0 badge falls back on.
void derive_from_name(const std::string &path, Facts &out) {
    size_t slash = path.find_last_of('/');
    std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
    std::string stem = base;
    size_t dot = stem.find_last_of('.');
    if (dot != std::string::npos) stem = stem.substr(0, dot);
    bool generic = stem.size() <= 8;
    for (char c : stem)
        if (!isdigit((unsigned char)c)) generic = false;
    std::string name = base;
    if (generic) {
        std::string dir = path.substr(0, slash == std::string::npos ? 0 : slash);
        size_t up = dir.find_last_of('/');
        if (up != std::string::npos) dir = dir.substr(up + 1);
        name = dir;
    }
    std::string upload = name;
    for (auto &c : upload) c = (char)toupper((unsigned char)c);

    if (has_token(upload, "DV") || upload.find("DOLBY VISION") != std::string::npos)
        out.hdr = "Dolby Vision";
    else if (upload.find("HDR10") != std::string::npos ||
             has_token(upload, "HDR"))
        out.hdr = "HDR10";
    if (!out.hdr.empty()) out.gamut = "BT.2020";

    if (has_token(upload, "ATMOS")) {
        out.audio = has_token(upload, "TRUEHD") ? "TrueHD Atmos" : "Atmos";
        out.hd = true;
    } else if (has_token(upload, "TRUEHD")) {
        out.audio = "TrueHD";
        out.hd = true;
    } else if (upload.find("DTS-HD") != std::string::npos) {
        out.audio = "DTS-HD MA";
        out.hd = true;
    } else if (has_token(upload, "DDP")) {
        out.audio = "E-AC-3";
    } else if (has_token(upload, "AC3")) {
        out.audio = "AC-3";
    }

    if (upload.find("2160P") != std::string::npos) {
        out.width = 3840;
        out.height = 2160;
    } else if (upload.find("1080P") != std::string::npos) {
        out.width = 1920;
        out.height = 1080;
    }
    if (out.width > 0 && out.height > 0) {
        char buf[32];
        snprintf(buf, sizeof buf, "%.2f:1", (double)out.width / out.height);
        out.ar = buf;
    }
}

std::string audio_name(const std::string &codec, const std::string &profile) {
    if (codec == "truehd") return "TrueHD";
    if (codec == "eac3") return "E-AC-3";
    if (codec == "ac3") return "AC-3";
    if (codec == "dts") {
        if (profile.find("DTS-HD") != std::string::npos) return "DTS-HD MA";
        return "DTS";
    }
    if (codec == "aac") return "AAC";
    if (codec == "flac") return "FLAC";
    if (codec == "opus") return "Opus";
    if (codec == "mp3") return "MP3";
    if (codec.rfind("pcm_", 0) == 0) return "PCM";
    return codec;
}

// "Heat (1995)" -> "Heat"; OMDb matches the bare title much more reliably.
std::string query_title(const std::string &title) {
    std::string t = title;
    size_t p = t.rfind(" (");
    if (p != std::string::npos && t.back() == ')') t = t.substr(0, p);
    return t;
}

std::string strip_region_tag(const std::string &t) {
    static const char *tags[] = {" USA", " US", " UK", " AU", " CA", " NZ",
                                 " IE"};
    std::string out = t;
    for (const char *tag : tags) {
        size_t n = strlen(tag);
        if (out.size() > n &&
            strcasecmp(out.c_str() + out.size() - n, tag) == 0) {
            out = out.substr(0, out.size() - n);
            break;
        }
    }
    return out;
}

void omdb_lookup(const std::string &key, const std::string &title, int year,
                 Facts &out) {
    if (key.empty() || title.empty()) return;
    std::string base = "https://www.omdbapi.com/?apikey=" + key + "&t=";
    std::string bare = query_title(title);
    std::vector<std::string> variants{bare};
    std::string stripped = strip_region_tag(bare);
    if (stripped != bare) variants.push_back(stripped);

    for (auto &v : variants) {
        std::vector<std::string> urls;
        if (year > 0)
            urls.push_back(base + url_encode(v) + "&y=" + std::to_string(year));
        urls.push_back(base + url_encode(v));
        for (auto &url : urls) {
            std::string cmd = "wget -qO- --timeout=8 '" + url + "' 2>/dev/null";
            FILE *p = popen(cmd.c_str(), "r");
            if (!p) continue;
            std::string body;
            char buf[1024];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, p)) > 0 &&
                   body.size() < 65536)
                body.append(buf, n);
            pclose(p);
            if (body.find("\"Response\":\"False\"") != std::string::npos)
                continue;

            auto field = [&](const char *name) {
                std::string pat = std::string("\"") + name + "\":\"";
                size_t at = body.find(pat);
                if (at == std::string::npos) return std::string();
                at += pat.size();
                size_t end = body.find('"', at);
                if (end == std::string::npos) return std::string();
                std::string val = body.substr(at, end - at);
                return val == "N/A" ? std::string() : val;
            };
            out.genre = field("Genre");
            out.imdb = field("imdbRating");
            out.votes = field("imdbVotes");
            if (!out.genre.empty() || !out.imdb.empty()) return;
        }
    }
}

std::string cache_file(const std::string &dir, const std::string &path) {
    // v6: MaxFALL and mastering-display max/min added.
    return dir + "/" + FactsStore::key_for(path) + ".v6.txt";
}

void save_facts(const std::string &dir, const std::string &path,
                const Facts &out) {
    std::string file = cache_file(dir, path);
    FILE *f = fopen(file.c_str(), "w");
    if (!f) return;
    fprintf(f, "probed=1\n");
    fprintf(f, "valid=%d\n", out.valid ? 1 : 0);
    fprintf(f, "duration=%.3f\n", out.duration);
    fprintf(f, "bitrate=%.0f\n", out.bitrate);
    fprintf(f, "width=%d\n", out.width);
    fprintf(f, "height=%d\n", out.height);
    fprintf(f, "cll=%d\n", out.cll);
    fprintf(f, "fall=%d\n", out.fall);
    fprintf(f, "mmax=%d\n", out.master_max);
    fprintf(f, "mmin=%d\n", out.master_min);
    fprintf(f, "dvp=%d\n", out.dv_profile);
    fprintf(f, "hd=%d\n", out.hd ? 1 : 0);
    fprintf(f, "ar=%s\n", out.ar.c_str());
    fprintf(f, "hdr=%s\n", out.hdr.c_str());
    fprintf(f, "gamut=%s\n", out.gamut.c_str());
    fprintf(f, "audio=%s\n", out.audio.c_str());
    fprintf(f, "genre=%s\n", out.genre.c_str());
    fprintf(f, "imdb=%s\n", out.imdb.c_str());
    fprintf(f, "votes=%s\n", out.votes.c_str());
    fclose(f);
}
}  // namespace

std::string FactsStore::key_for(const std::string &path) {
    return Artwork::key_for(path);
}

void FactsStore::open() {
    const char *home = getenv("HOME");
    dir_ = std::string(home ? home : ".") + "/.unplugged_mpv/probe";
    char cmd[512];
    snprintf(cmd, sizeof cmd, "mkdir -p '%s'", dir_.c_str());
    if (system(cmd) != 0) { /* best effort */ }

    std::string keyfile = std::string(home ? home : ".") +
                          "/.unplugged_mpv/omdb.key";
    if (FILE *f = fopen(keyfile.c_str(), "r")) {
        char buf[256];
        if (fgets(buf, sizeof buf, f)) {
            std::string k = buf;
            while (!k.empty() && (k.back() == '\n' || k.back() == '\r' ||
                                  k.back() == ' '))
                k.pop_back();
            omdb_key_ = k;
        }
        fclose(f);
    }
}

bool FactsStore::load(const std::string &path, Facts &out) const {
    out = Facts();
    std::string file = cache_file(dir_, path);
    FILE *f = fopen(file.c_str(), "r");
    if (!f) return false;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        std::string k = line, v = eq + 1;
        while (!v.empty() && (v.back() == '\n' || v.back() == '\r')) v.pop_back();
        if (k == "duration") out.duration = atof(v.c_str());
        else if (k == "bitrate") out.bitrate = atof(v.c_str());
        else if (k == "width") out.width = atoi(v.c_str());
        else if (k == "height") out.height = atoi(v.c_str());
        else if (k == "cll") out.cll = atoi(v.c_str());
        else if (k == "fall") out.fall = atoi(v.c_str());
        else if (k == "mmax") out.master_max = atoi(v.c_str());
        else if (k == "mmin") out.master_min = atoi(v.c_str());
        else if (k == "dvp") out.dv_profile = atoi(v.c_str());
        else if (k == "ar") out.ar = v;
        else if (k == "hdr") out.hdr = v;
        else if (k == "gamut") out.gamut = v;
        else if (k == "audio") out.audio = v;
        else if (k == "genre") out.genre = v;
        else if (k == "imdb") out.imdb = v;
        else if (k == "votes") out.votes = v;
        else if (k == "hd") out.hd = atoi(v.c_str()) != 0;
        else if (k == "valid") out.valid = atoi(v.c_str()) != 0;
        else if (k == "probed") out.probed = atoi(v.c_str()) != 0;
    }
    fclose(f);
    // A cached negative result is still a result: never re-probe forever.
    return out.probed;
}

Facts FactsStore::probe(const std::string &path, const std::string &title,
                        int year) const {
    Facts out;
    out.probed = true;

    std::string lower = path;
    for (auto &c : lower) c = (char)tolower((unsigned char)c);
    bool is_iso = lower.size() > 4 &&
                  lower.compare(lower.size() - 4, 4, ".iso") == 0;

    if (!is_iso) {
        std::string cmd = std::string(FFPROBE) +
                          " -v error -of flat -show_format -show_streams '" +
                          path + "' 2>/dev/null";
        if (FILE *p = popen(cmd.c_str(), "r")) {
            std::map<std::string, std::string> kv;
            char line[2048];
            while (fgets(line, sizeof line, p)) {
                char *eq = strchr(line, '=');
                if (!eq) continue;
                *eq = 0;
                std::string k = line, v = eq + 1;
                while (!v.empty() &&
                       (v.back() == '\n' || v.back() == '\r'))
                    v.pop_back();
                kv[k] = unquote(v);
            }
            pclose(p);

            if (!kv.empty()) {
                out.duration = atof(kv["format.duration"].c_str());
                out.bitrate = atof(kv["format.bit_rate"].c_str());

                int vi = -1, ai = -1;
                for (auto &e : kv) {
                    if (e.first.rfind("streams.stream.", 0) != 0) continue;
                    if (e.first.find(".codec_type") == std::string::npos)
                        continue;
                    int idx = atoi(e.first.c_str() + 15);
                    if (e.second == "video" && vi < 0) vi = idx;
                    if (e.second == "audio" && ai < 0) ai = idx;
                }
                auto get = [&](int idx, const char *field) {
                    char key[128];
                    snprintf(key, sizeof key, "streams.stream.%d.%s", idx,
                             field);
                    auto it = kv.find(key);
                    return it == kv.end() ? std::string() : it->second;
                };

                if (vi >= 0) {
                    out.width = atoi(get(vi, "width").c_str());
                    out.height = atoi(get(vi, "height").c_str());
                    if (out.width > 0 && out.height > 0) {
                        char buf[32];
                        snprintf(buf, sizeof buf, "%.2f:1",
                                 (double)out.width / out.height);
                        out.ar = buf;
                    }
                    std::string ct = get(vi, "color_transfer");
                    std::string cp = get(vi, "color_primaries");
                    out.gamut = cp == "bt2020" ? "BT.2020" : "BT.709";
                    int dvp = 0, cll = 0, fall = 0, mmax = 0, mmin = 0;
                    std::string prefix =
                        "streams.stream." + std::to_string(vi) +
                        ".side_data_list.side_data.";
                    for (auto &e : kv) {
                        if (e.first.rfind(prefix, 0) != 0) continue;
                        if (e.first.find(".dv_profile") != std::string::npos)
                            dvp = atoi(e.second.c_str());
                        if (e.first.find(".max_content") != std::string::npos)
                            cll = atoi(e.second.c_str());
                        if (e.first.find(".max_average") != std::string::npos)
                            fall = atoi(e.second.c_str());
                        if (e.first.find(".max_luminance") != std::string::npos)
                            mmax = atoi(e.second.c_str()) / 10000;
                        if (e.first.find(".min_luminance") != std::string::npos)
                            mmin = atoi(e.second.c_str());
                    }
                    out.dv_profile = dvp;
                    out.cll = cll;
                    out.fall = fall;
                    out.master_max = mmax;
                    out.master_min = mmin;
                    if (dvp > 0) out.hdr = "Dolby Vision";
                    else if (ct == "smpte2084") out.hdr = "HDR10";
                    else if (ct == "arib-std-b67") out.hdr = "HLG";
                    else out.hdr = "SDR";
                    if (dvp > 0) out.gamut = "BT.2020";
                }

                if (ai >= 0) {
                    std::string codec = get(ai, "codec_name");
                    std::string profile = get(ai, "profile");
                    std::string layout = get(ai, "channel_layout");
                    std::string channels = get(ai, "channels");
                    out.audio = audio_name(codec, profile);
                    std::string ch = layout;
                    size_t par = ch.find('(');
                    if (par != std::string::npos) ch = ch.substr(0, par);
                    while (!ch.empty() && ch.back() == ' ') ch.pop_back();
                    if (ch.empty()) {
                        int n = atoi(channels.c_str());
                        if (n == 8) ch = "7.1";
                        else if (n == 6) ch = "5.1";
                        else if (n == 2) ch = "2.0";
                    }
                    if (!ch.empty()) out.audio += " " + ch;
                    std::string lc = codec;
                    for (auto &c : lc)
                        c = (char)tolower((unsigned char)c);
                    out.hd = lc == "truehd" || lc == "dts-hd" ||
                             profile.find("DTS-HD") != std::string::npos;
                }
                out.valid = out.duration > 0 || out.width > 0;
            }
        }
    }

    if (!out.valid) derive_from_name(path, out);
    out.valid = out.valid || !out.hdr.empty() || !out.audio.empty();

    omdb_lookup(omdb_key_, title, year, out);
    save_facts(dir_, path, out);
    return out;
}