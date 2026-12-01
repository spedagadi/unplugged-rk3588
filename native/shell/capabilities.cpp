#include "capabilities.h"

#include <cstdio>
#include <cstring>

// The table itself lives in the header (it is a compile-time constant the
// schema dump reads). See capabilities.h for the audit rules.

bool cap_key_available(const char *key, const char **feature,
                       const char **reason) {
    if (feature) *feature = nullptr;
    if (reason) *reason = nullptr;
    if (!key) return true;
    for (int i = 0; i < kCapabilityCount; i++) {
        if (!strcmp(kCapabilities[i].key, key)) {
            if (feature) *feature = kCapabilities[i].feature;
            if (reason) *reason = kCapabilities[i].reason;
            return false;
        }
    }
    return true;
}

const char *cap_report() {
    static char buf[512];
    if (kCapabilityCount == 0) return "none";
    buf[0] = 0;
    for (int i = 0; i < kCapabilityCount; i++) {
        const size_t n = strlen(buf);
        snprintf(buf + n, sizeof buf - n, "%s%s (%s)", n ? ", " : "",
                 kCapabilities[i].key, kCapabilities[i].reason);
    }
    return buf;
}