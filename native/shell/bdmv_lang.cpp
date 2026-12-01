#include "bdmv_lang.h"

#include <dirent.h>

#include <cstdio>
#include <cstring>
#include <map>

namespace uq {
namespace {

typedef std::vector<unsigned char> Bytes;

Bytes slurp(const std::string &path) {
    Bytes out;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return out;
    unsigned char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        out.insert(out.end(), buf, buf + n);
    fclose(f);
    return out;
}

unsigned be16(const Bytes &b, size_t at) {
    if (at + 1 >= b.size()) return 0;
    return ((unsigned)b[at] << 8) | b[at + 1];
}

unsigned be32(const Bytes &b, size_t at) {
    if (at + 3 >= b.size()) return 0;
    return ((unsigned)b[at] << 24) | ((unsigned)b[at + 1] << 16) |
           ((unsigned)b[at + 2] << 8) | b[at + 3];
}

bool is_lower(unsigned char c) { return c >= 'a' && c <= 'z'; }

// Three lowercase ASCII letters at `at` ("eng"), or "".
std::string lang_at(const Bytes &b, size_t at) {
    if (at + 2 >= b.size()) return std::string();
    if (!is_lower(b[at]) || !is_lower(b[at + 1]) || !is_lower(b[at + 2]))
        return std::string();
    return std::string(1, (char)b[at]) + (char)b[at + 1] + (char)b[at + 2];
}

// Walk one .mpls: does it reference `wantClip`, and what languages does its
// PlayItem declare? The STN is walked by its own length rather than by
// fixed offsets — the item header fields differ between MPLS versions, the
// stream entries do not.
bool parse_mpls(const std::string &path, const std::string &wantClip,
                std::vector<std::string> *pg, std::vector<std::string> *audio,
                std::string *clipOut) {
    const Bytes b = slurp(path);
    if (b.size() < 20 || memcmp(b.data(), "MPLS", 4) != 0) return false;

    const unsigned plOff = be32(b, 8);
    if (plOff + 12 > b.size()) return false;
    const unsigned nItems = be16(b, plOff + 6);

    size_t pos = plOff + 10;
    bool matched = false;
    for (unsigned item = 0; item < nItems && pos + 4 < b.size(); item++) {
        const unsigned itemLen = be16(b, pos);
        const size_t itemEnd = pos + 2 + itemLen;
        if (itemEnd > b.size()) break;

        std::string clip;
        for (size_t i = 0; i < 5; i++) {
            const unsigned char c = b[pos + 2 + i];
            if (c < 0x20 || c > 0x7e) break;
            clip += (char)c;
        }
        if (item == 0 && clipOut) *clipOut = clip;

        if (clip == wantClip) {
            // Scan the item body for the stream-entry type bytes. A PG entry is
            // 90 + lang; an audio entry is 81 + char_code + lang. Order is
            // preserved, which is what the caller maps by index.
            std::vector<std::string> localPg, localAudio;
            for (size_t at = pos + 2; at + 6 < itemEnd; at++) {
                if (b[at] == 0x90) {
                    const std::string l = lang_at(b, at + 1);
                    if (l.size() == 3) localPg.push_back(l);
                } else if ((b[at] & 0xf0) == 0x80) {
                    // Audio, incl. the 0x83 variant some discs use. The byte
                    // after the type is the character code ('1' = ISO 639-1,
                    // 'a'/'b' = 639-2), then the three letters.
                    const std::string l = lang_at(b, at + 2);
                    if (l.size() == 3) localAudio.push_back(l);
                }
            }
            if (!localPg.empty() || !localAudio.empty()) {
                if (pg) *pg = localPg;
                if (audio) *audio = localAudio;
                matched = true;
                break;
            }
        }
        pos = itemEnd;
    }
    return matched;
}

}  // namespace

bool bdmv_languages(const char *mediaPath, std::vector<std::string> *pgLangs,
                    std::vector<std::string> *audioLangs) {
    if (!mediaPath) return false;
    const std::string file(mediaPath);
    const size_t stream = file.find("/STREAM/");
    if (stream == std::string::npos) return false;
    const std::string plDir = file.substr(0, stream) + "/PLAYLIST";
    const std::string clip = file.substr(stream + 8, 5);

    DIR *d = opendir(plDir.c_str());
    if (!d) return false;
    bool found = false;
    while (struct dirent *e = readdir(d)) {
        const std::string name = e->d_name;
        if (name.size() < 6 || name.compare(name.size() - 5, 5, ".mpls")) continue;
        std::vector<std::string> pg, au;
        std::string first;
        if (!parse_mpls(plDir + "/" + name, clip, &pg, &au, &first)) continue;
        // Prefer the playlist that declares the most graphics streams: a disc
        // has several playlists over the same clip and only the feature one
        // carries the full language set.
        if (!found || pg.size() > pgLangs->size()) {
            if (pgLangs) *pgLangs = pg;
            if (audioLangs) *audioLangs = au;
            found = true;
        }
    }
    closedir(d);
    if (found) {
        std::string line;
        for (const auto &l : *pgLangs) line += l + " ";
        fprintf(stderr, "bdmv: clip %s languages (graphics): %s\n", clip.c_str(),
                line.c_str());
    }
    return found;
}

const char *language_name(const std::string &code) {
    static const struct {
        const char *code;
        const char *name;
    } kLang[] = {
        {"eng", "English"},    {"en", "English"},     {"fre", "French"},
        {"fra", "French"},     {"fr", "French"},      {"spa", "Spanish"},
        {"es", "Spanish"},     {"ger", "German"},     {"deu", "German"},
        {"de", "German"},      {"ita", "Italian"},    {"it", "Italian"},
        {"por", "Portuguese"}, {"pt", "Portuguese"},  {"jpn", "Japanese"},
        {"ja", "Japanese"},    {"kor", "Korean"},     {"ko", "Korean"},
        {"chi", "Chinese"},    {"zho", "Chinese"},    {"zh", "Chinese"},
        {"rus", "Russian"},    {"ru", "Russian"},     {"dut", "Dutch"},
        {"nld", "Dutch"},      {"nl", "Dutch"},       {"swe", "Swedish"},
        {"sv", "Swedish"},     {"nor", "Norwegian"},  {"dan", "Danish"},
        {"da", "Danish"},      {"fin", "Finnish"},    {"fi", "Finnish"},
        {"pol", "Polish"},     {"pl", "Polish"},      {"cze", "Czech"},
        {"ces", "Czech"},      {"hun", "Hungarian"},  {"tur", "Turkish"},
        {"ara", "Arabic"},     {"heb", "Hebrew"},     {"hin", "Hindi"},
        {"tha", "Thai"},       {"vie", "Vietnamese"}, {"bul", "Bulgarian"},
        {"gre", "Greek"},      {"ell", "Greek"},      {"rum", "Romanian"},
        {"ron", "Romanian"},   {"ukr", "Ukrainian"},  {"hrv", "Croatian"},
        {"srp", "Serbian"},    {"slv", "Slovenian"},  {"slo", "Slovak"},
        {"slk", "Slovak"},     {"est", "Estonian"},   {"lav", "Latvian"},
        {"lit", "Lithuanian"}, {"ice", "Icelandic"},  {"isl", "Icelandic"},
    };
    for (const auto &l : kLang)
        if (code == l.code) return l.name;
    return nullptr;
}

const char *codec_display_name(const std::string &codec) {
    if (codec == "hdmv_pgs_subtitle") return "PGS";
    if (codec == "subrip" || codec == "srt" || codec == "ass" ||
        codec == "ssa" || codec == "mov_text" || codec == "webvtt")
        return "Text";
    if (codec == "truehd") return "TrueHD";
    if (codec == "eac3") return "E-AC3";
    if (codec == "ac3") return "AC3";
    if (codec == "dts" || codec.rfind("dts", 0) == 0) return "DTS";
    if (codec == "aac") return "AAC";
    if (codec == "flac") return "FLAC";
    if (codec == "pcm_bluray" || codec == "pcm_s16le" || codec == "pcm_s24le")
        return "PCM";
    if (codec == "mlp") return "MLP";
    return nullptr;
}

}  // namespace uq