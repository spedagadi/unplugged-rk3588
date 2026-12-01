// Settings that survive a restart, and the presets that hold them.
//
// The Windows shell is the oracle (UI-SPEC.md 5.1):
//
//   base INI    %LOCALAPPDATA%\Unplugged\s3_shell.ini   key=value, # comments,
//               written atomically
//   presets     %LOCALAPPDATA%\Unplugged\presets\<name>.ini
//               [preset] name= / [values] key=value
//   contents    groups 2-5, editable kinds, never ui.*, never a device row
//   Default     virtual and READ-ONLY: picture changes are refused while it is
//               the active preset; Playback/Source and device rows are exempt
//   autosave    300 ms after the last change
//   order       base INI first, the active preset last (presets win)
//
// On the board the same two files live under ~/.unplugged, so a preset written
// on Windows can be dropped in unchanged.
#pragma once

#include <map>
#include <string>
#include <vector>

class Router;

namespace cfg {

class Presets {
public:
    // `dir` may be null: ~/.unplugged. Captures the build-time defaults FIRST
    // (before any file is read), then loads the base INI, ensures the five
    // starter presets exist, and finally applies the active preset.
    bool init(Router *router, const char *dir);

    // Debounced autosave; call every frame. Cheap when nothing changed.
    void tick(double nowMs);
    void flush();

    std::vector<std::string> names() const;
    const std::string &active() const { return active_; }   // "" = Default
    bool locked() const { return active_.empty(); }
    bool dirty() const { return dirty_; }
    const std::string &dir() const { return dir_; }

    bool apply(const char *name);           // "" = Default (restores baseline)
    // Restore every preset row whose key starts with `prefix` to the baseline
    // (the "Reset grade to defaults" action).
    void reset_prefix(const char *prefix);
    bool save_as(const char *name);         // create or overwrite, then switch
    bool remove(const char *name);
    bool rename(const char *from, const char *to);

private:
    bool read_values(const std::string &path, const char *section,
                     std::map<std::string, double> *out,
                     std::string *displayName) const;
    bool write_atomic(const std::string &path, const std::string &body) const;
    std::string path_for(const std::string &name) const;
    void sync_lock();

    Router *router_ = nullptr;
    std::string dir_;          // ~/.unplugged
    std::string presetsDir_;   // ~/.unplugged/presets
    std::string iniPath_;      // ~/.unplugged/s3_shell.ini
    std::string active_;       // "" = Default
    std::map<std::string, double> defaults_;   // the locked baseline
    bool dirty_ = false;
    double changedAt_ = 0.0;
};

}  // namespace cfg