#include "SonyUsbDiagnostic.h"
#include "SonyUsbFirmwareProof.h"
#include <cassert>
#include <cstring>

int main()
{
    using namespace SonyUsbDma;
    FirmwareProof proof{1, 0x5533300a, 0x00112000, 0x10f00000, 0x00d31544, 0, 1};
    assert(proof.valid());
    proof.dctl |= 1u << 31;
    assert(!proof.valid());
    proof.dctl &= ~(1u << 31);
    proof.heldBcr = 0;
    assert(!proof.valid());

    Diagnostic diag;
    uint8_t output[128]{};
    constexpr char challenge[] = "SONY_USB_PING 0123456789abcdef0123456789abcdef\n";
    constexpr char answer[] = "SONY_USB_PONG 0123456789abcdef0123456789abcdef\n";
    auto receive = [&](const char *bytes, unsigned count) {
        diag.receive(reinterpret_cast<const uint8_t *>(bytes), count);
    };
    receive(challenge, 13);
    assert(!diag.reply(output, sizeof(output)));
    receive(challenge + 13, sizeof(challenge) - 14);
    assert(!diag.reply(output, sizeof(answer) - 2));
    receive("ignored\n", 8);
    assert(diag.reply(output, sizeof(output)) == sizeof(answer) - 1);
    assert(!memcmp(output, answer, sizeof(answer) - 1));
    assert(!diag.reply(output, sizeof(output)));
    receive("SONY_USB_PING 0123456789abcdef0123456789abcdeG\n", sizeof(challenge) - 1);
    assert(!diag.reply(output, sizeof(output)));
    receive(challenge, sizeof(challenge) - 1);
    diag.reset();
    assert(!diag.reply(output, sizeof(output)));
    receive("?", 1);
    receive(challenge, sizeof(challenge) - 1);
    assert(!diag.reply(output, sizeof(output)));
    receive(challenge, sizeof(challenge) - 1);
    assert(diag.reply(output, sizeof(output)) == sizeof(answer) - 1);
}
