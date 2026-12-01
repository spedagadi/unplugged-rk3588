// Language names for a Blu-ray's streams.
//
// A BDMV .m2ts carries NO language metadata: the PMT has no ISO-639
// descriptor for the presentation-graphics streams, so mpv and ffprobe both
// report "hdmv_pgs_subtitle" and nothing else. The languages live in the
// disc's playlist (BDMV/PLAYLIST/*.mpls), in the STN table of each PlayItem:
//
//   PG entry     90 <lang[3]>                     (presentation graphics)
//   audio entry  81 <char_code> <lang[3]>
//
// mpv on this image is not built with libbluray, so the playlist is read here.
// Streams are returned in STN order, which is the order both the PMT and mpv
// list them in — the caller assigns them by index. A plain .mkv needs none of
// this (mpv reports the tags itself).
#pragma once

#include <string>
#include <vector>

namespace uq {

// Fills `pgLangs` / `audioLangs` from the playlist that contains `mediaPath`.
// False when the path is not a BDMV stream or no playlist matched.
bool bdmv_languages(const char *mediaPath, std::vector<std::string> *pgLangs,
                    std::vector<std::string> *audioLangs);

// "eng" -> "English". Null when unknown.
const char *language_name(const std::string &code);

// "hdmv_pgs_subtitle" -> "PGS", "subrip" -> "Text", "truehd" -> "TrueHD"...
// Null when there is no nicer name than the codec id itself.
const char *codec_display_name(const std::string &codec);

}  // namespace uq