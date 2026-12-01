#include "schema_dump.h"

#include <cstring>
#include <string>
#include <vector>

#include "capabilities.h"
#include "settings_rows.h"

namespace {

// JSON string escaping for the labels (they carry arrows and ellipses).
void jstr(FILE *o, const char *s) {
    if (!s) {
        fputs("null", o);
        return;
    }
    fputc('"', o);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
            case '"': fputs("\\\"", o); break;
            case '\\': fputs("\\\\", o); break;
            case '\n': fputs("\\n", o); break;
            case '\r': fputs("\\r", o); break;
            case '\t': fputs("\\t", o); break;
            default:
                if (*p < 0x20)
                    fprintf(o, "\\u%04x", *p);
                else
                    fputc(*p, o);
        }
    }
    fputc('"', o);
}

// Options as {label, value} pairs. Labels are \x1f-separated (the Windows
// table's unit separator); values are '|' separated in the same order.
void joptions(FILE *o, const char *opts, const char *optvals) {
    std::vector<std::string> labels;
    if (opts) {
        std::string cur;
        for (const char *p = opts; *p; p++) {
            if (*p == '\x1f') {
                labels.push_back(cur);
                cur.clear();
            } else cur += *p;
        }
        if (!cur.empty() || !labels.empty()) labels.push_back(cur);
    }
    fputc('[', o);
    if (optvals && *optvals) {
        const char *v = optvals;
        size_t i = 0;
        bool first = true;
        while (*v) {
            const char *bar = strchr(v, '|');
            const size_t n = bar ? (size_t)(bar - v) : strlen(v);
            if (!first) fputc(',', o);
            first = false;
            fputs("{\"label\":", o);
            jstr(o, i < labels.size() ? labels[i].c_str() : "");
            fputs(",\"value\":", o);
            fwrite(v, 1, n, o);
            fputc('}', o);
            v += n;
            if (*v == '|') v++;
            i++;
        }
    }
    fputc(']', o);
}

}  // namespace

void schema_dump_json(FILE *out, int curve, bool showInternals) {
    if (!out) return;
    fputs("{\"schemaVersion\":1,", out);
    fprintf(out, "\"curve\":%d,\"showInternals\":%s,", curve,
            showInternals ? "true" : "false");
    fprintf(out, "\"capabilities\":%d,", kCapabilityCount);
    fputs("\"rows\":[", out);
    for (int i = 0; i < kRows210Count; i++) {
        const Row210 &r = kRows210[i];
        const bool hasLabel = r.label && *r.label;
        const bool devOk = !r.dev || showInternals;
        const bool curveOk = !r.curves || (r.curves & (1 << curve));
        const char *feat = nullptr, *why = nullptr;
        const bool avail = cap_key_available(r.key, &feat, &why);
        if (i) fputc(',', out);
        fputs("{\"i\":", out);
        fprintf(out, "%d,\"group\":%d,\"kind\":", i, r.group);
        jstr(out, r.kind);
        fputs(",\"section\":", out);
        jstr(out, r.section);
        fputs(",\"label\":", out);
        jstr(out, r.label);
        fputs(",\"key\":", out);
        jstr(out, r.key);
        // def/min/max/step are DOUBLES (a %d here silently shifted every following
    // vararg, which is how the parity check read a whole row misaligned).
        fprintf(out, ",\"def\":%g,\"min\":%g,\"max\":%g,\"step\":%g", r.def,
                r.mn, r.mx, r.st);
        fprintf(out, ",\"dev\":%d,\"curves\":%d", r.dev, r.curves);
        fputs(",\"options\":", out);
        joptions(out, r.opts, r.optvals);
        // Gates, computed HERE and nowhere else.
        fprintf(out, ",\"hasLabel\":%s,\"visible\":%s,\"available\":%s",
                hasLabel ? "true" : "false",
                (hasLabel && devOk && curveOk) ? "true" : "false",
                avail ? "true" : "false");
        if (!avail) {
            fputs(",\"gated\":", out);
            jstr(out, feat);
            fputs(",\"reason\":", out);
            jstr(out, why);
        }
        fputc('}', out);
    }
    fputs("]}", out);
    fputc('\n', out);
}
