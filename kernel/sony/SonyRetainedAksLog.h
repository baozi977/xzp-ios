/* Sony retained console rate limit for the four observed missing-SEP messages. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum { SonyAksLogKinds = 4, SonyAksLogKeepPerKind = 16 };
struct SonyRetainedAksLog {
    char line[160];
    unsigned used;
    bool passthrough;
    unsigned seen[SonyAksLogKinds];
    uint64_t suppressed;
};

static inline int
sony_retained_aks_kind(const char *line, unsigned bytes)
{
    static const char *const prefixes[] = {"2917:", "3023:", "3133:", "12674:"};
    static const char *const suffixes[] = {
        ": SEP is not booted. AKS request is not processed\n",
        ": sep_endpoint() failed to initialize\n",
        ": no sks endpoint to send to\n",
        ": operation failed (sel: 7 ret: e00002d8)\n",
    };
    static const char service[] = "\"AppleSEPKeyStore\":";
    for (int i = 0; i < SonyAksLogKinds; ++i) {
        unsigned at = sizeof(service) - 1;
        unsigned prefix = (unsigned)strlen(prefixes[i]);
        if (bytes <= at + prefix || memcmp(line + at, prefixes[i], prefix)) {
            continue;
        }
        at += prefix;
        unsigned first_digit = at;
        while (at < bytes && line[at] >= '0' && line[at] <= '9') {
            ++at;
        }
        if (at > first_digit && bytes - at == strlen(suffixes[i]) &&
            !memcmp(line + at, suffixes[i], bytes - at)) {
            return i;
        }
    }
    return -1;
}

static inline void
sony_retained_aks_flush(struct SonyRetainedAksLog *filter, void (*emit)(char))
{
    for (unsigned i = 0; i < filter->used; ++i) {
        emit(filter->line[i]);
    }
    filter->used = 0;
}

static inline void
sony_retained_aks_putc(struct SonyRetainedAksLog *filter, char c, void (*emit)(char))
{
    static const char service[] = "\"AppleSEPKeyStore\":";
    if (c == '\r') {
        return;
    }
    if (filter->passthrough || filter->used == sizeof(filter->line)) {
        sony_retained_aks_flush(filter, emit);
        emit(c);
        filter->passthrough = c != '\n';
        return;
    }
    unsigned at = filter->used++;
    filter->line[at] = c;
    if (at < sizeof(service) - 1 && c != service[at]) {
        sony_retained_aks_flush(filter, emit);
        filter->passthrough = c != '\n';
        return;
    }
    if (c != '\n') {
        return;
    }
    int kind = sony_retained_aks_kind(filter->line, filter->used);
    if (kind < 0) {
        sony_retained_aks_flush(filter, emit);
    } else if (filter->seen[kind] < SonyAksLogKeepPerKind) {
        ++filter->seen[kind];
        sony_retained_aks_flush(filter, emit);
    } else {
        ++filter->suppressed;
        filter->used = 0;
    }
}
