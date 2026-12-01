// Where the subtitle block should sit, decided from where the disc PUT it.
//
// mpv's sub-pos is a SHIFT of the position the disc authored: 100 leaves it
// alone and one unit is 1% of the frame height. Romulus authors its captions
// INSIDE the 2.39 picture; other discs author them in the black bar. So the
// first question is the one that decides everything: is the DEFAULT position in
// a black bar or not? That is measured once, from the renderer's view of the
// frame, at sub-pos 100 (the only position where the measurement names the
// disc's own choice). Everything after that is arithmetic:
//
//   NLS off, bars present  -> push the block down into the bar. For a bitmaps
//                             part this is a pin (sub-pos 150 puts its bottom
//                             at the frame's bottom), so it needs no knowledge
//                             at all; text parts default there already.
//   NLS on, bars removed   -> if the default was in the bar, raise the block by
//                             exactly the distance to just above the picture's
//                             edge. If it was already inside the picture,
//                             leave it alone.
//
// The block's height never enters: both rules place its BOTTOM edge.
#pragma once

struct SubPlaceInput {
    int srcH = 0;            // source frame height, rows
    int picBot = 0;          // the picture's bottom edge, rows from the top
    int subTop = 0, subBot = 0;   // the measured block, when bandValid
    bool bandValid = false;  // the renderer found a block in a bar
    bool bandTrusted = false; // ...and it is evidence worth learning from
    bool nlsOn = false;      // the warp is actually running
    bool bitmap = true;      // PGS/DVD/DVB (bitmap part) vs text (libass)
    double curPos = 100.0;   // the sub-pos mpv is using now
    bool haveAuthored = false;   // the disc's own bottom row is known
    int authoredBot = -1;        // it, in rows
};

struct SubPlaceOutput {
    bool set = false;        // false: nothing to change
    double pos = 100.0;
    // Evidence accepted this call: the caller keeps it for the rest of the file.
    bool learned = false;
    int authoredBot = -1;
    const char *why = "";
};

// bandTrusted is the caller's judgement that the reading describes a frame
// rendered with the CURRENT sub-pos. It cannot be derived from a frame id:
// measured, mpv re-renders a PGS cue lazily — after sub-pos goes 150 -> 100 the
// block keeps being reported at the pinned rows for seconds, and the last such
// detection carries a frame id well past any fixed margin. The reliable test is
// that the block's position is no longer the one that was in force at the last
// write: a stale render repeats it exactly.
SubPlaceOutput ComputeSubPlacement(const SubPlaceInput &in);