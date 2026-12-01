// /schema, as a pure data dump.
//
// The row model is shared with the Windows shell (the oracle). This emits EVERY
// row with its gates already evaluated — `visible` (label/dev/curves) and
// `available` (this board's capability table) — instead of pre-filtering, so a
// missing control is always explainable and the parity check can compare the
// full set against rows_210.py.
#pragma once

#include <cstdio>

// curve: the tone-curve selection the gates are evaluated against (a row with a
// `curves` mask applies only on the curves in it). showInternals mirrors the
// "show internals" toggle, which is what `dev` rows are gated on.
void schema_dump_json(FILE *out, int curve, bool showInternals);