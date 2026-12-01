// Talk to the player child over mpv's JSON IPC socket.
//
// The file player is a SEPARATE PROCESS (mpv --vo=zion owns DRM; the shell
// gives up the display). That means the shell cannot see the file's streams
// from its own memory — the only way to populate the Playback rows is to ask
// mpv. Every call here is synchronous and one-shot: send a command, read
// replies until our request_id comes back. Properties are read through mpv's
// expansion (track-list/0/lang), not by parsing the whole track-list JSON, so
// the parser only ever has to read a scalar.
#pragma once

#include <initializer_list>
#include <mutex>
#include <string>

// Request/reply over one socket: it MUST be serialised. Two callers share it
// here — the render/publish loop reading track state and the HTTP thread
// applying a setting — and interleaving them hands one caller the other's
// reply, which shows up as a web request that hangs until the read timeout.
class MpvIpc {
public:
    ~MpvIpc() { close(); }

    // Retries for a few seconds: the child needs a moment to create the socket.
    bool open(const char *path, int timeoutMs = 6000);
    void close();
    bool ok() const;

    // Property reads. Return false on missing/error.
    bool get_number(const char *prop, double *out);
    bool get_string(const char *prop, std::string *out);
    bool expand_text(const char *text, std::string *out);

    // Property writes: value is formatted as the JSON type mpv expects.
    bool set_string(const char *prop, const char *value);
    bool set_number(const char *prop, double value);
    bool set_bool(const char *prop, bool value);
    // Transport (player mode). seek() takes absolute or relative seconds and
    // asks for the exact frame (a keyframe seek would move the paused picture);
    // chapter_step is mpv's `add chapter ±1`.
    bool seek(double seconds, bool relative, bool exact);
    bool chapter_step(int dir);
    // THE CONTROL PATH MUST NEVER WAIT ON THE CORE. A synchronous command sits
    // in `mu_` until mpv answers (12 s timeout), so a busy core — a 4K seek, an
    // audio reopen that mpv itself documents as taking seconds — made every
    // later remote press wait behind it. These send the same commands with
    // `"async":true` and return as soon as the bytes are in the socket: the
    // reply that matters is the picture, and the page paints from /state.
    bool seek_async(double seconds);
    bool set_string_async(const char *prop, const char *value);
    bool add_async(const char *prop, double delta);
    // mpv's `cycle <flag>`: toggles a flag property in the player itself. Used
    // for mute, because a read-modify-write is a race AND mpv answers booleans
    // as true/false in JSON — a handler testing for "yes" never saw "already
    // muted" and sent mute-on again, so the button could only ever mute.
    bool cycle(const char *prop);
    // A transient on-screen line ("Returning to the library"). Drawn by the VO
    // over the last frame, which is the only way to say something while the
    // child still owns the panel.
    bool show_text(const char *text, int ms);
    // A zero-argument command ("ao-reload"). The async form does not wait for a
// reply, which is what long-running commands need.
    bool command(const char *name);
    bool command_async(const char *name);
    // Async command WITH arguments (mpv's subsystem commands take paths/flags,
    // e.g. `sub-add <file> select`).
    bool command_async_args(const char *name,
                            std::initializer_list<const char *> args);

private:
    int request(const char *json, std::string *reply);   // takes mu_
    bool send_async(const std::string &json);            // takes mu_
    void close_locked();
    mutable std::mutex mu_;
    int fd_ = -1;
    int nextId_ = 0;
    std::string buf_;
};