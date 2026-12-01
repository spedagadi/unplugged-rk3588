// Poster artwork: the cache is keyed by sha1(path), exactly as the player
// writes it, so every already-fetched poster is found without any network.
#pragma once

#include <cairo/cairo.h>

#include <string>
#include <unordered_map>

class Artwork {
public:
    bool open();

    // Cover-cropped surface at w x h, or nullptr when there is no artwork.
    // Results are cached; callers must not destroy the returned surface.
    cairo_surface_t *get(const std::string &media_path, int w, int h);

    // True when the cached art is absent, was a failed lookup, or is not
    // portrait artwork (a frame grab is 16:9 and reads wrong on a card).
    bool needs_fetch(const std::string &media_path) const;

    // Fetch a real poster from OMDb; blocking (network + disk).
    bool fetch(const std::string &media_path, const std::string &title,
               int year);

    // Drop decoded surfaces for a title after its artwork was replaced.
    void forget(const std::string &media_path);

    // The mtime of the art file this title resolves to, or 0 when there is
    // none. Callers that cache anything ABOVE the poster (the UI caches the
    // whole rendered card) must include this in their key, or a card drawn
    // before the backfill fetched the poster stays a placeholder forever —
    // which is exactly the bug that made posters "arrive only after a restart".
    long long stamp(const std::string &media_path);

    static std::string key_for(const std::string &path);

private:
    std::string dir_;
    std::string omdb_key_;
    std::unordered_map<std::string, cairo_surface_t *> cache_;
};