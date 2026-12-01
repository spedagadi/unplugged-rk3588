#include "config_store.h"

#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <string>

#include "router.h"

namespace cfg {
namespace {

// ~/.unplugged — same layout as the Windows shell, different home.
std::string home_dir(const char *overrideDir) {
    if (overrideDir && *overrideDir) return std::string(overrideDir);
    const char *home = getenv("HOME");
    if (!home || !*home) home = "/home/pi";
    return std::string(home) + "/.unplugged";
}

void mkdir_p(const std::string &path) {
    std::string cur;
    for (size_t i = 0; i < path.size(); i++) {
        cur += path[i];
        if (path[i] == '/' || i + 1 == path.size()) mkdir(cur.c_str(), 0775);
    }
}

std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return std::string();
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// Preset names are filenames on Windows, so the same care applies here: no
// separators, no leading dots, nothing that leaves the presets directory.
std::string sanitize(const char *name) {
    std::string out;
    for (const char *p = name ? name : ""; *p; p++) {
        const unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' ) continue;
        if (*p == '.' && out.empty()) continue;
        out += (char)c;
    }
    // Trim trailing dots/spaces: Windows silently drops them from filenames.
    while (!out.empty() && (out.back() == '.' || out.back() == ' '))
        out.pop_back();
    if (out.size() > 60) out.resize(60);
    return out;
}

}  // namespace

bool Presets::init(Router *router, const char *dir) {
    router_ = router;
    if (!router_) return false;
    dir_ = home_dir(dir);
    presetsDir_ = dir_ + "/presets";
    iniPath_ = dir_ + "/s3_shell.ini";
    mkdir_p(presetsDir_);

    // The build-time baseline, captured BEFORE anything is read from disk:
    // "Default" restores this, which is why it must be the shipped picture and
    // not whatever the box happens to be at when the user asks.
    for (const auto &kv : router_->snapshot(true)) {
        if (Router::in_preset(kv.key)) defaults_[kv.key] = kv.value;
    }

    // 1. base INI (ui.* markers are not settings rows; they are read below)
    std::map<std::string, double> base;
    std::string unused;
    if (read_values(iniPath_, nullptr, &base, &unused)) {
        for (const auto &kv : base) {
            if (!strncmp(kv.first.c_str(), "ui.", 3)) continue;
            router_->set_unlocked(kv.first.c_str(), kv.second);
        }
    }
    // ui.activePreset is textual: read it directly.
    {
        FILE *f = fopen(iniPath_.c_str(), "r");
        if (f) {
            char line[512];
            while (fgets(line, sizeof line, f)) {
                std::string s = trim(line);
                if (!strncmp(s.c_str(), "ui.activePreset=", 16)) {
                    active_ = trim(s.substr(16));
                }
            }
            fclose(f);
        }
    }

    // 2. the first start on a fresh box gets the Windows starter set
    if (names().empty()) {
        for (int i = 1; i <= 5; i++) save_as(("Preset " + std::to_string(i)).c_str());
        active_.clear();          // save_as leaves the last one active
        active_ = "Preset 1";
    }

    // 3. the active preset wins over the INI ("Default" = the locked baseline)
    if (active_.empty()) {
        apply(nullptr);
    } else if (!apply(active_.c_str())) {
        apply(names().empty() ? nullptr : names()[0].c_str());
    }
    sync_lock();
    router_->take_changed();      // loading is not a user change
    return true;
}

void Presets::sync_lock() { router_->set_locked(locked()); }

std::string Presets::path_for(const std::string &name) const {
    return presetsDir_ + "/" + sanitize(name.c_str()) + ".ini";
}

std::vector<std::string> Presets::names() const {
    std::vector<std::string> out;
    DIR *d = opendir(presetsDir_.c_str());
    if (!d) return out;
    while (struct dirent *e = readdir(d)) {
        std::string s = e->d_name;
        if (s.size() < 5 || s.compare(s.size() - 4, 4, ".ini")) continue;
        s.resize(s.size() - 4);
        out.push_back(s);
    }
    closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

bool Presets::read_values(const std::string &path, const char *wantSection,
                          std::map<std::string, double> *out,
                          std::string *displayName) const {
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return false;
    char line[1024];
    std::string section;
    bool any = false;
    while (fgets(line, sizeof line, f)) {
        std::string s = trim(line);
        if (s.empty() || s[0] == '#' || s[0] == ';') continue;
        if (s[0] == '[') {
            size_t e = s.find(']');
            section = e == std::string::npos ? s.substr(1) : s.substr(1, e - 1);
            continue;
        }
        const size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(s.substr(0, eq));
        const std::string val = trim(s.substr(eq + 1));
        if (wantSection && section != wantSection) continue;
        if (key == "name" && displayName) {
            *displayName = val;
            continue;
        }
        if (key.empty() || val.empty()) continue;
        (*out)[key] = atof(val.c_str());
        any = true;
    }
    fclose(f);
    return any;
}

bool Presets::write_atomic(const std::string &path, const std::string &body) const {
    const std::string tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "w");
    if (!f) return false;
    if (fwrite(body.data(), 1, body.size(), f) != body.size()) {
        fclose(f);
        ::remove(tmp.c_str());
        return false;
    }
    fflush(f);
    fclose(f);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::remove(tmp.c_str());
        return false;
    }
    return true;
}

bool Presets::apply(const char *name) {
    if (!router_) return false;
    const std::string want = name ? name : "";
    // "Default" is virtual — there is no file for it, it is the baseline.
    if (want.empty() || !strcasecmp(want.c_str(), "Default")) {
        // Default: the locked baseline.
        for (const auto &kv : defaults_)
            router_->set_unlocked(kv.first.c_str(), kv.second);
        active_.clear();
        sync_lock();
        dirty_ = true;
        changedAt_ = -1.0;      // save on the next tick
        return true;
    }
    std::map<std::string, double> vals;
    std::string display;
    if (!read_values(path_for(want), "values", &vals, &display)) return false;
    for (const auto &kv : vals)
        if (Router::in_preset(kv.first.c_str()))
            router_->set_unlocked(kv.first.c_str(), kv.second);
    active_ = want;
    sync_lock();
    dirty_ = true;
    changedAt_ = -1.0;
    return true;
}

void Presets::reset_prefix(const char *prefix) {
    if (!router_ || !prefix) return;
    const size_t n = strlen(prefix);
    for (const auto &kv : defaults_) {
        if (kv.first.compare(0, n, prefix) != 0) continue;
        router_->set_unlocked(kv.first.c_str(), kv.second);
    }
    dirty_ = true;
    changedAt_ = -1.0;
}

bool Presets::save_as(const char *name) {
    if (!router_) return false;
    const std::string clean = sanitize(name);
    if (clean.empty()) return false;
    std::string body = "[preset]\nname=" + clean + "\n\n[values]\n";
    char line[160];
    for (const auto &kv : router_->snapshot(true)) {
        if (!Router::in_preset(kv.key)) continue;
        snprintf(line, sizeof line, "%s=%.6g\n", kv.key, kv.value);
        body += line;
    }
    if (!write_atomic(path_for(clean), body)) return false;
    active_ = clean;
    sync_lock();
    dirty_ = true;
    changedAt_ = -1.0;
    return true;
}

bool Presets::remove(const char *name) {
    const std::string clean = sanitize(name);
    if (clean.empty() || clean == active_) return false;
    return ::remove(path_for(clean).c_str()) == 0;
}

bool Presets::rename(const char *from, const char *to) {
    const std::string a = sanitize(from), b = sanitize(to);
    if (a.empty() || b.empty() || a == b) return false;
    if (a == "Default") return false;
    std::map<std::string, double> vals;
    std::string display;
    if (!read_values(path_for(a), "values", &vals, &display)) return false;
    std::string body = "[preset]\nname=" + b + "\n\n[values]\n";
    char line[160];
    for (const auto &kv : vals) {
        snprintf(line, sizeof line, "%s=%.6g\n", kv.first.c_str(), kv.second);
        body += line;
    }
    if (!write_atomic(path_for(b), body)) return false;
    ::remove(path_for(a).c_str());
    if (active_ == a) active_ = b;
    dirty_ = true;
    changedAt_ = -1.0;
    return true;
}

void Presets::tick(double nowMs) {
    if (router_ && router_->take_changed()) {
        dirty_ = true;
        changedAt_ = nowMs;
    }
    if (!dirty_) return;
    // Preset switches and loads ask for an immediate write (changedAt_ == -1).
    if (changedAt_ >= 0.0 && nowMs - changedAt_ < 300.0) return;
    flush();
}

void Presets::flush() {
    if (!router_) return;
    // Base INI: every row the box can persist, plus where the preset cursor is.
    std::string body =
        "# Unplugged settings — written by the shell, safe to edit by hand.\n"
        "# Presets live in ./presets/<name>.ini; Default is the locked baseline.\n";
    char line[200];
    for (const auto &kv : router_->snapshot(true)) {
        // Base INI carries the preset-owned rows AND the global preferences
        // (Playback languages), which deliberately do not travel in a preset.
        if (!Router::in_preset(kv.key) && !Router::is_global_pref(kv.key) &&
            !Router::is_device_pref(kv.key))
            continue;
        snprintf(line, sizeof line, "%s=%.6g\n", kv.key, kv.value);
        body += line;
    }
    snprintf(line, sizeof line, "ui.activePreset=%s\n",
             active_.empty() ? "Default" : active_.c_str());
    body += line;
    if (!write_atomic(iniPath_, body)) {
        fprintf(stderr, "shell: cannot save settings to %s\n", iniPath_.c_str());
        return;
    }

    // ...and the active preset itself: Windows autosaves the picture into the
    // preset you are standing on, so switching away and back returns it.
    if (!active_.empty()) {
        std::string pbody = "[preset]\nname=" + active_ + "\n\n[values]\n";
        for (const auto &kv : router_->snapshot(true)) {
            if (!Router::in_preset(kv.key)) continue;
            snprintf(line, sizeof line, "%s=%.6g\n", kv.key, kv.value);
            pbody += line;
        }
        if (!write_atomic(path_for(active_), pbody)) {
            fprintf(stderr, "shell: cannot save preset %s\n", active_.c_str());
            return;
        }
    }
    dirty_ = false;
}

}  // namespace cfg