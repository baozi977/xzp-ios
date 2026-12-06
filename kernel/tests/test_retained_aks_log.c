#include <assert.h>
#include "SonyRetainedAksLog.h"

static struct SonyRetainedAksLog filter;
static char output[8192];
static unsigned length;

static void emit(char c) {
    assert(length + 1 < sizeof(output));
    output[length++] = c;
    output[length] = 0;
}

static void write_line(const char *line) {
    for (; *line; ++line) sony_retained_aks_putc(&filter, *line, emit);
}

int main(void) {
    const char *messages[] = {
        "\"AppleSEPKeyStore\":2917:160: SEP is not booted. AKS request is not processed\n",
        "\"AppleSEPKeyStore\":3023:160: sep_endpoint() failed to initialize\n",
        "\"AppleSEPKeyStore\":3133:160: no sks endpoint to send to\n",
        "\"AppleSEPKeyStore\":12674:160: operation failed (sel: 7 ret: e00002d8)\n",
    };
    for (unsigned i = 0; i < 40; ++i) {
        for (unsigned k = 0; k < SonyAksLogKinds; ++k) write_line(messages[k]);
    }
    unsigned expected = 0;
    for (unsigned k = 0; k < SonyAksLogKinds; ++k) {
        assert(filter.seen[k] == SonyAksLogKeepPerKind);
        expected += SonyAksLogKeepPerKind * (unsigned)strlen(messages[k]);
    }
    assert(length == expected && filter.suppressed == (40 - SonyAksLogKeepPerKind) * SonyAksLogKinds);
    write_line("\"AppleSEPKeyStore\":12674:160: operation failed (sel: 17 ret: e00002d8)\r\n");
    write_line("M2C_STACKSHOT_BEGIN keep this line\n");
    write_line("\"AppleSEPKeyStore\":12674:-1: operation failed (sel: 7 ret: e00002d8)\n");
    assert(strstr(output, "sel: 17") && strstr(output, "M2C_STACKSHOT_BEGIN") && strstr(output, "12674:-1"));

    unsigned prior = length;
    write_line("\"AppleSEPKeyStore\":");
    for (unsigned i = 0; i < 400; ++i) sony_retained_aks_putc(&filter, '0', emit);
    write_line("\n");
    assert(length == prior + strlen("\"AppleSEPKeyStore\":") + 401);
    write_line("\"AppleSEPKeyStore\":interrupted");
    sony_retained_aks_flush(&filter, emit);
    assert(strstr(output, "interrupted"));
}
