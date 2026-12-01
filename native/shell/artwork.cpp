#include "artwork.h"

#include <jpeglib.h>

#include <cctype>
#include <csetjmp>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <vector>

#include <sys/stat.h>

// ---------------------------------------------------------------- sha1
// Public-domain style SHA-1; only used to reproduce the player's cache key.
namespace {
struct Sha1 {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476,
                     0xC3D2E1F0};
    uint64_t bits = 0;
    unsigned char buf[64];
    size_t used = 0;

    static uint32_t rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

    void block(const unsigned char *p) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 |
                   (uint32_t)p[i * 4 + 2] << 8 | (uint32_t)p[i * 4 + 3];
        for (int i = 16; i < 80; i++)
            w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }

    void update(const void *data, size_t n) {
        const unsigned char *p = (const unsigned char *)data;
        bits += (uint64_t)n * 8;
        while (n) {
            size_t take = std::min(n, 64 - used);
            memcpy(buf + used, p, take);
            used += take; p += take; n -= take;
            if (used == 64) { block(buf); used = 0; }
        }
    }

    std::string finish() {
        uint64_t total = bits;
        unsigned char pad = 0x80;
        update(&pad, 1);
        unsigned char zero = 0;
        while (used != 56) update(&zero, 1);
        unsigned char len[8];
        for (int i = 0; i < 8; i++) len[i] = (unsigned char)(total >> (56 - i * 8));
        update(len, 8);
        char out[41];
        for (int i = 0; i < 5; i++) snprintf(out + i * 8, 9, "%08x", h[i]);
        return std::string(out, 40);
    }
};
}  // namespace

std::string Artwork::key_for(const std::string &path) {
    Sha1 s;
    s.update(path.data(), path.size());
    return s.finish();
}

// ---------------------------------------------------------------- jpeg
namespace {
struct JpegErr {
    jpeg_error_mgr pub;
    jmp_buf jump;
};
void jpeg_fail(j_common_ptr cinfo) {
    JpegErr *e = (JpegErr *)cinfo->err;
    longjmp(e->jump, 1);
}

// Decode a JPEG into a cairo RGB24 surface, optionally at a reduced DCT scale.
//
// A POSTER IS ONLY EVER SHOWN AT CARD SIZE (~308x462 on the 4K panel), but the
// file OMDb serves is often 1000-2000 px tall. Decoding it at full resolution
// and scaling down happens on the UI thread, once per card, on the first paint
// of a screen — that was the 190-260 ms hitch when opening a show. libjpeg can
// decode at 1/2, 1/4 or 1/8 scale, which is 4-64x cheaper and still lands at or
// above the size the poster is drawn at, so nothing visible is lost.
cairo_surface_t *load_jpeg(const std::string &path, int want_w, int want_h) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return nullptr;

    jpeg_decompress_struct c;
    JpegErr err;
    c.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = jpeg_fail;
    if (setjmp(err.jump)) {
        jpeg_destroy_decompress(&c);
        fclose(f);
        return nullptr;
    }
    jpeg_create_decompress(&c);
    jpeg_stdio_src(&c, f);
    jpeg_read_header(&c, TRUE);
    // Fast integer DCT: at poster size the difference is invisible and the
    // slow path is the one that costs frames.
    c.dct_method = JDCT_IFAST;
    if (want_w > 0 && want_h > 0) {
        for (int d : {8, 4, 2}) {
            if ((c.image_width + d - 1) / d >= want_w &&
                (c.image_height + d - 1) / d >= want_h) {
                c.scale_num = 1;
                c.scale_denom = d;
                break;
            }
        }
    }
    c.out_color_space = JCS_RGB;
    jpeg_start_decompress(&c);

    int w = (int)c.output_width, h = (int)c.output_height;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    unsigned char *dst = cairo_image_surface_get_data(s);
    int stride = cairo_image_surface_get_stride(s);

    std::vector<unsigned char> row((size_t)w * 3);
    while (c.output_scanline < c.output_height) {
        // Capture the destination row BEFORE reading: jpeg_read_scanlines()
        // advances output_scanline, and using it afterwards wrote one row past
        // the surface buffer — heap corruption that showed up as
        // "corrupted size vs. prev_size" during a later allocation.
        int y = (int)c.output_scanline;
        JSAMPROW rp = row.data();
        jpeg_read_scanlines(&c, &rp, 1);
        unsigned char *out = dst + (size_t)y * stride;
        for (int x = 0; x < w; x++) {
            out[x * 4 + 0] = row[x * 3 + 2];  // B
            out[x * 4 + 1] = row[x * 3 + 1];  // G
            out[x * 4 + 2] = row[x * 3 + 0];  // R
            out[x * 4 + 3] = 0;
        }
    }
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    fclose(f);
    cairo_surface_mark_dirty(s);
    return s;
}
}  // namespace

bool Artwork::open() {
    const char *home = getenv("HOME");
    dir_ = std::string(home ? home : ".") + "/.unplugged_mpv/art";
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
    return true;
}

namespace {
// Header-only JPEG read: cheap enough to check every poster on startup.
bool jpeg_size(const std::string &file, int *w, int *h) {
    FILE *f = fopen(file.c_str(), "rb");
    if (!f) return false;
    jpeg_decompress_struct c;
    JpegErr err;
    c.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = jpeg_fail;
    if (setjmp(err.jump)) {
        jpeg_destroy_decompress(&c);
        fclose(f);
        return false;
    }
    jpeg_create_decompress(&c);
    jpeg_stdio_src(&c, f);
    bool ok = jpeg_read_header(&c, TRUE) == JPEG_HEADER_OK;
    if (ok) {
        *w = (int)c.image_width;
        *h = (int)c.image_height;
    }
    jpeg_destroy_decompress(&c);
    fclose(f);
    return ok;
}

std::string http_get(const std::string &url) {
    std::string cmd = "wget -qO- --timeout=10 '" + url + "' 2>/dev/null";
    FILE *p = popen(cmd.c_str(), "r");
    if (!p) return std::string();
    std::string body;
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0 && body.size() < 65536)
        body.append(buf, n);
    pclose(p);
    return body;
}

std::string json_field(const std::string &body, const char *name) {
    std::string field = std::string("\"") + name + "\":\"";
    size_t at = body.find(field);
    if (at == std::string::npos) return std::string();
    at += field.size();
    size_t end = body.find('"', at);
    if (end == std::string::npos) return std::string();
    return body.substr(at, end - at);
}

std::string url_encode(const std::string &s) {
    std::string out;
    char buf[4];
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            out += (char)c;
        else {
            snprintf(buf, sizeof buf, "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

std::string query_title(const std::string &title) {
    std::string t = title;
    size_t p = t.rfind(" (");
    if (p != std::string::npos && t.back() == ')') t = t.substr(0, p);
    return t;
}
}  // namespace

bool Artwork::needs_fetch(const std::string &media_path) const {
    std::string base = dir_ + "/" + key_for(media_path);
    if (FILE *m = fopen((base + ".miss").c_str(), "r")) {
        fclose(m);
        return true;
    }
    for (const char *ext : {".jpg", ".png"}) {
        std::string p = base + ext;
        if (FILE *f = fopen(p.c_str(), "rb")) {
            fclose(f);
            int w = 0, h = 0;
            if (!jpeg_size(p, &w, &h)) return true;
            // Posters are portrait 2:3. A 16:9 frame grab is not artwork.
            if (w < 250 || h < (int)(w * 1.15)) return true;
            return false;
        }
    }
    return true;
}

namespace {
struct Candidate {
    std::string title, year, type, poster;
};

std::string norm_title(const std::string &s) {
    std::string o;
    for (unsigned char c : s)
        if (isalnum(c)) o += (char)tolower(c);
    return o;
}

int edit_distance(const std::string &a, const std::string &b) {
    if (a.size() > 64 || b.size() > 64) return 99;
    std::vector<int> prev(b.size() + 1), cur(b.size() + 1);
    for (size_t j = 0; j <= b.size(); j++) prev[j] = (int)j;
    for (size_t i = 1; i <= a.size(); i++) {
        cur[0] = (int)i;
        for (size_t j = 1; j <= b.size(); j++) {
            int cost = a[i - 1] == b[j - 1] ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        prev = cur;
    }
    return prev[b.size()];
}

// OMDb answers "t=" with one object and "s=" with a Search array; both are
// handled by scanning for each Title field and reading its object.
std::vector<Candidate> candidates(const std::string &body) {
    std::vector<Candidate> out;
    size_t at = 0;
    while ((at = body.find("\"Title\":\"", at)) != std::string::npos) {
        size_t obj_end = body.find('}', at);
        if (obj_end == std::string::npos) obj_end = body.size();
        std::string obj = body.substr(at, obj_end - at);
        Candidate c;
        c.title = json_field(obj, "Title");
        c.year = json_field(obj, "Year");
        c.type = json_field(obj, "Type");
        c.poster = json_field(obj, "Poster");
        out.push_back(c);
        at = obj_end;
    }
    return out;
}

bool year_matches(const std::string &y, int want) {
    if (want <= 0) return true;
    int v = atoi(y.c_str());
    if (v == 0) return true;
    return std::abs(v - want) <= 1;
}

// "Se7en" -> "Seven": stylised titles with digits rarely match OMDb directly.
std::string deleet(const std::string &t) {
    std::string o = t;
    for (char &c : o) {
        if (c == '7') c = 'v';
        else if (c == '3') c = 'e';
        else if (c == '1') c = 'i';
        else if (c == '0') c = 'o';
        else if (c == '4') c = 'a';
        else if (c == '5') c = 's';
        else if (c == '8') c = 'b';
    }
    return o;
}

void collect_posters(const std::vector<Candidate> &cs, const std::string &want,
                     int year, std::vector<std::string> *out) {
    std::string wn = norm_title(want);
    for (const auto &c : cs) {
        if (c.poster.rfind("http", 0) != 0 || c.poster.size() < 12) continue;
        if (c.type == "episode") continue;
        if (!year_matches(c.year, year)) continue;
        std::string cn = norm_title(c.title);
        if (cn.empty()) continue;
        bool similar = cn == wn || cn.find(wn) != std::string::npos ||
                       wn.find(cn) != std::string::npos ||
                       edit_distance(cn, wn) <= 2;
        if (!similar) continue;
        if (std::find(out->begin(), out->end(), c.poster) == out->end())
            out->push_back(c.poster);
    }
}
}  // namespace

bool Artwork::fetch(const std::string &media_path, const std::string &title,
                    int year) {
    if (omdb_key_.empty() || title.empty()) return false;
    std::string bare = query_title(title);

    // Release names carry region tags the catalogue does not: "Euphoria US"
    // is simply "Euphoria". Try the plain title first, then stripped variants.
    auto strip_region = [](const std::string &t) {
        static const char *tags[] = {" USA", " US", " UK", " AU", " CA",
                                     " NZ", " IE"};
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
    };

    struct Query {
        std::string url;
        std::string want;
    };
    std::vector<Query> queries;
    auto add_variant = [&](const std::string &v) {
        if (v.empty()) return;
        std::string e = url_encode(v);
        std::string base = "https://www.omdbapi.com/?apikey=" + omdb_key_;
        queries.push_back({base + "&t=" + e + "&y=" + std::to_string(year), v});
        queries.push_back({base + "&s=" + e + "&y=" + std::to_string(year), v});
        queries.push_back({base + "&s=" + e, v});
    };
    add_variant(bare);
    std::string stripped = strip_region(bare);
    if (stripped != bare) add_variant(stripped);
    std::string alt = deleet(bare);
    if (alt != bare) add_variant(alt);
    std::string alt_stripped = deleet(stripped);
    if (alt_stripped != stripped) add_variant(alt_stripped);

    std::vector<std::string> posters;
    for (auto &q : queries) {
        std::string body = http_get(q.url);
        if (body.empty()) continue;
        if (body.find("\"Response\":\"False\"") != std::string::npos) continue;
        collect_posters(candidates(body), q.want, year, &posters);
    }
    if (posters.empty()) return false;

    std::string base = dir_ + "/" + key_for(media_path);
    std::string tmp = base + ".tmp.jpg";
    // Try each candidate until one is real portrait artwork. OMDb happily
    // returns a same-worded but different work, or a 16:9 still.
    for (auto &poster : posters) {
        std::string cmd = "wget -qO '" + tmp + "' --timeout=30 '" + poster +
                          "' 2>/dev/null";
        if (system(cmd.c_str()) != 0) continue;
        int w = 0, h = 0;
        bool ok = jpeg_size(tmp, &w, &h) && w >= 200 && h >= (int)(w * 1.15);
        if (!ok) {
            remove(tmp.c_str());
            continue;
        }
        if (rename(tmp.c_str(), (base + ".jpg").c_str()) != 0) {
            remove(tmp.c_str());
            continue;
        }
        remove((base + ".miss").c_str());
        remove((base + ".frame").c_str());
        return true;
    }
    return false;
}

void Artwork::forget(const std::string &media_path) {
    std::string prefix = key_for(media_path) + "@";
    for (auto it = cache_.begin(); it != cache_.end();) {
        if (it->first.rfind(prefix, 0) == 0) {
            if (it->second) cairo_surface_destroy(it->second);
            it = cache_.erase(it);
        } else {
            ++it;
        }
    }
}

long long Artwork::stamp(const std::string &media_path) {
    std::string base = dir_ + "/" + key_for(media_path);
    for (const char *ext : {".jpg", ".png"}) {
        std::string p = base + ext;
        struct stat st{};
        if (stat(p.c_str(), &st) == 0) return (long long)st.st_mtime;
    }
    return 0;
}

cairo_surface_t *Artwork::get(const std::string &media_path, int w, int h) {
    std::string base = dir_ + "/" + key_for(media_path);
    std::string file;
    long long mtime = 0;
    for (const char *ext : {".jpg", ".png"}) {
        std::string p = base + ext;
        struct stat st{};
        if (stat(p.c_str(), &st) == 0) {
            file = p;
            mtime = (long long)st.st_mtime;
            break;
        }
    }
    // The file's MTIME is part of the key. The backfill replaces a frame grab
    // with a real poster (or creates art for the first time) while the shell
    // is running; a key of art@WxH alone kept serving the old surface, so the
    // poster only appeared after a restart.
    std::string key = key_for(media_path) + "@" + std::to_string(w) + "x" +
                      std::to_string(h) + "@" + std::to_string(mtime);
    auto found = cache_.find(key);
    if (found != cache_.end()) return found->second;

    cairo_surface_t *src = nullptr;
    if (!file.empty()) {
        src = load_jpeg(file, w, h);   // the cache writes JPEG; PNG falls through
        if (!src) {
            cairo_surface_t *png = cairo_image_surface_create_from_png(file.c_str());
            if (png && cairo_surface_status(png) == CAIRO_STATUS_SUCCESS)
                src = png;
            else if (png)
                cairo_surface_destroy(png);
        }
    }

    cairo_surface_t *out = nullptr;
    if (src) {
        int sw = cairo_image_surface_get_width(src);
        int sh = cairo_image_surface_get_height(src);
        if (sw > 0 && sh > 0) {
            out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
            cairo_t *cr = cairo_create(out);
            // Cover-crop: fill the cell without distorting the artwork, so
            // heads and titles are not cut off.
            double s = std::max((double)w / sw, (double)h / sh);
            cairo_translate(cr, (w - sw * s) / 2.0, (h - sh * s) / 2.0);
            cairo_scale(cr, s, s);
            cairo_set_source_surface(cr, src, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
            cairo_paint(cr);
            cairo_destroy(cr);
        }
        cairo_surface_destroy(src);
    }

    cache_[key] = out;
    return out;
}