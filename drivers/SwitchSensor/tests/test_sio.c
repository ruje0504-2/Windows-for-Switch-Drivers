/* HDH-001 SIO framing and report regression. Run with a host C11 compiler. */
#include "../src/sio_protocol.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned Feed(SIO_STREAM *stream, const uint8_t *bytes, unsigned size)
{
    unsigned frames = 0;
    for (unsigned i = 0; i < size; ++i) frames += (unsigned)SioPush(stream, bytes[i]);
    return frames;
}

static void ExpectKey(SIO_POINTER_STATE *s, uint8_t modifiers, uint8_t first, uint8_t second)
{
    SIO_KEYBOARD_REPORT r, retry;
    assert(SioNextKeyboardReport(s, &r));
    assert(r.id == 3 && r.modifiers == modifiers && !r.reserved);
    assert(r.keys[0] == first && r.keys[1] == second);
    for (unsigned i = 2; i < sizeof(r.keys); ++i) assert(!r.keys[i]);
    assert(SioNextKeyboardReport(s, &retry) && !memcmp(&r, &retry, sizeof(r)));
    SioKeyboardReportAccepted(s);
}

static void TestDesktopButtons(void)
{
    SIO_POINTER_STATE state = {0};
    SIO_KEYBOARD_REPORT keys;
    SIO_PAD pad = {0};
    SIO_MOTION motion;
    /* Physical right byte in the SIO packet, independent of HID numbering. */
    static const uint8_t rawBits[] = {8, 4, 2, 1};
    static const uint16_t decoded[] = {SioPadA, SioPadB, SioPadX, SioPadY};
    static const uint8_t usages[] = {0x28, 0x2a, 0x29, 0x2b};
    uint8_t raw[12] = {0};
    (void)SioPointerReport(&state, &pad, 8);
    for (unsigned i = 0; i < 4; ++i) {
        raw[3] = rawBits[i];
        assert(SioInputReport(raw, sizeof(raw), &pad, &motion));
        assert(pad.buttons == decoded[i]);
        (void)SioPointerReport(&state, &pad, 8);
        assert(pad.buttons == decoded[i]);
        ExpectKey(&state, i == 3 ? 4 : 0, usages[i], 0);
        if (i == 3) ExpectKey(&state, 0, 0, 0);
        for (unsigned n = 0; n < 20; ++n) {
            (void)SioPointerReport(&state, &pad, 8);
            assert(!SioNextKeyboardReport(&state, &keys));
        }
        pad.buttons = 0;
        (void)SioPointerReport(&state, &pad, 8);
        if (i != 3) ExpectKey(&state, 0, 0, 0);
        assert(!SioNextKeyboardReport(&state, &keys));
    }

    pad.buttons = SioPadA;
    pad.dpad = SioLeft;
    (void)SioPointerReport(&state, &pad, 8);
    ExpectKey(&state, 0, 0x50, 0x28);
    pad.buttons |= SioPadY;
    (void)SioPointerReport(&state, &pad, 8);
    ExpectKey(&state, 0, 0, 0);
    ExpectKey(&state, 4, 0x2b, 0);
    /* Delayed release of Alt must survive Capture and a reconnect. */
    pad.buttons |= SioPadCapture;
    (void)SioPointerReport(&state, &pad, 8);
    assert(state.disabled);
    SioPointerResync(&state);
    ExpectKey(&state, 0, 0, 0);
    (void)SioPointerReport(&state, &pad, 8);
    assert(state.disabled && !SioNextKeyboardReport(&state, &keys));
    for (unsigned face = 0; face < 16; ++face) {
        pad.buttons = (uint16_t)(face | SioPadPlus | SioPadZr);
        SIO_MOUSE_REPORT m = SioPointerReport(&state, &pad, 8);
        assert(state.disabled && !m.buttons && !m.dx && !m.dy && !m.wheel && !m.pan);
        assert(!SioNextKeyboardReport(&state, &keys));
        assert(pad.buttons == (face | SioPadPlus | SioPadZr));
    }
    pad.buttons |= SioPadCapture;
    (void)SioPointerReport(&state, &pad, 8);
    (void)SioPointerReport(&state, &pad, 8);
    assert(!state.disabled && !SioNextKeyboardReport(&state, &keys));
    pad.dpad = 0; pad.buttons = 0;
    (void)SioPointerReport(&state, &pad, 8);
    pad.buttons = SioPadB;
    (void)SioPointerReport(&state, &pad, 8);
    ExpectKey(&state, 0, 0x2a, 0);
    pad.buttons |= SioPadCapture;
    (void)SioPointerReport(&state, &pad, 8);
    ExpectKey(&state, 0, 0, 0);
    assert(state.disabled && !SioNextKeyboardReport(&state, &keys));

    state = (SIO_POINTER_STATE){0};
    pad.buttons = SioPadX | SioPadY; /* already held on connection */
    (void)SioPointerReport(&state, &pad, 8);
    assert(!SioNextKeyboardReport(&state, &keys));
    pad.buttons = 0;
    (void)SioPointerReport(&state, &pad, 8);
    pad.buttons = SioPadPlus | SioPadY;
    (void)SioPointerReport(&state, &pad, 8);
    ExpectKey(&state, 9, 0x12, 0);
    ExpectKey(&state, 0, 0, 0);
    assert(!SioNextKeyboardReport(&state, &keys));
    pad.buttons = SioPadA | SioPadB | SioPadX;
    pad.dpad = 15;
    (void)SioPointerReport(&state, &pad, 8);
    assert(SioNextKeyboardReport(&state, &keys) && !keys.modifiers && keys.keys[5] == 0x2a);
    SioKeyboardReportAccepted(&state);
    SioPointerResync(&state);
    ExpectKey(&state, 0, 0, 0);
    puts("PASS SIO A=Enter B=Backspace X=Esc Y=Alt+Tab, Capture, reconnect, retries and Plus");
}

static void TestDesktopNavigation(void)
{
    SIO_POINTER_STATE state = {0};
    SIO_PAD pad = {0};
    SIO_MOTION motion;
    SIO_KEYBOARD_REPORT keys;
    uint8_t raw[12] = {0};
    raw[7] = raw[10] = 8;
    raw[8] = raw[11] = 0x80;
    assert(SioInputReport(raw, sizeof(raw), &pad, &motion));
    (void)SioPointerReport(&state, &pad, 8);

    /* Right/up on the Lite's inverted right stick, with R3 and two arrows.
     * The gamepad keeps its original axes, hat and thumb button. */
    raw[4] = 1u << (10 - 8);
    raw[5] = SioUp | SioRight;
    raw[10] = 4; raw[11] = 0xc0; /* raw RX=1024, RY=3072 */
    assert(SioInputReport(raw, sizeof(raw), &pad, &motion));
    assert(pad.axis[2] == 32767 && pad.axis[3] == -32767 && pad.hat == 1);
    assert(pad.buttons == SioPadRightStick);
    int wheel = 0, pan = 0;
    for (unsigned i = 0; i < 125; ++i) {
        SIO_MOUSE_REPORT m = SioPointerReport(&state, &pad, 8);
        assert(m.buttons == 4 && !m.dx && !m.dy);
        wheel += m.wheel; pan += m.pan;
    }
    assert(wheel == 31 && pan == 31);
    assert(SioNextKeyboardReport(&state, &keys) && !keys.modifiers &&
           keys.keys[0] == 0x52 && keys.keys[1] == 0x4f && !keys.keys[2]);
    /* A failed VHF submission is offered again until acknowledged. */
    assert(SioNextKeyboardReport(&state, &keys) && keys.keys[0] == 0x52);
    SioKeyboardReportAccepted(&state);
    assert(!SioNextKeyboardReport(&state, &keys)); /* Windows handles typematic */

    pad.axis[2] = -32767; pad.axis[3] = 32767;
    SIO_MOUSE_REPORT m = SioPointerReport(&state, &pad, 32);
    assert(m.pan == -1 && m.wheel == -1);
    pad.axis[2] = 5000; pad.axis[3] = -4999;
    m = SioPointerReport(&state, &pad, 32);
    assert(!m.pan && !m.wheel && !state.scrollFraction[0] && !state.scrollFraction[1]);

    pad.dpad = SioDown | SioLeft;
    (void)SioPointerReport(&state, &pad, 8);
    assert(SioNextKeyboardReport(&state, &keys) && keys.keys[0] == 0x51 && keys.keys[1] == 0x50);
    SioKeyboardReportAccepted(&state);
    pad.buttons |= SioPadPlus;
    (void)SioPointerReport(&state, &pad, 8);
    assert(SioNextKeyboardReport(&state, &keys) && !keys.modifiers && !keys.keys[0]);
    SioKeyboardReportAccepted(&state);
    assert(SioNextKeyboardReport(&state, &keys) && keys.modifiers == 9 && keys.keys[0] == 0x12 && !keys.keys[1]);
    SioKeyboardReportAccepted(&state);
    assert(SioNextKeyboardReport(&state, &keys) && !keys.modifiers && !keys.keys[0]);
    SioKeyboardReportAccepted(&state);
    assert(!SioNextKeyboardReport(&state, &keys));

    pad.dpad = 0; pad.buttons = 0; (void)SioPointerReport(&state, &pad, 8);
    pad.dpad = SioDown; pad.buttons = SioPadRightStick;
    m = SioPointerReport(&state, &pad, 8);
    assert(m.buttons == 4 && SioNextKeyboardReport(&state, &keys) && keys.keys[0] == 0x51);
    SioKeyboardReportAccepted(&state);
    pad.axis[2] = pad.axis[3] = 32767; pad.buttons |= SioPadCapture;
    m = SioPointerReport(&state, &pad, 32);
    assert(state.disabled && !m.buttons && !m.pan && !m.wheel);
    assert(SioNextKeyboardReport(&state, &keys) && !keys.keys[0]);
    SioKeyboardReportAccepted(&state);
    pad.buttons = SioPadRightStick;
    m = SioPointerReport(&state, &pad, 32);
    assert(!m.buttons && !m.pan && !m.wheel && !SioNextKeyboardReport(&state, &keys));
    pad.buttons |= SioPadCapture;
    m = SioPointerReport(&state, &pad, 32);
    assert(!state.disabled && !m.buttons && !m.pan && !m.wheel && !SioNextKeyboardReport(&state, &keys));
    pad.dpad = SioDown | SioRight; /* only Right is a fresh press */
    (void)SioPointerReport(&state, &pad, 8);
    assert(SioNextKeyboardReport(&state, &keys) && keys.keys[0] == 0x4f && !keys.keys[1]);
    SioKeyboardReportAccepted(&state);
    SioPointerResync(&state);
    assert(SioNextKeyboardReport(&state, &keys) && !keys.keys[0]);
    SioKeyboardReportAccepted(&state);
    m = SioPointerReport(&state, &pad, 32);
    assert(!m.buttons && !m.wheel && !m.pan && !SioNextKeyboardReport(&state, &keys));

    raw[5] = SioDown | SioUp | SioRight | SioLeft;
    assert(SioInputReport(raw, sizeof(raw), &pad, &motion));
    assert(pad.hat == SioNeutralHat && pad.dpad == 15);
}

static void TestRestCadence(void)
{
    const int centers[] = {1850, 2250};
    for (unsigned c = 0; c < 2; ++c) {
        SIO_PAD baseline = {.hat = SioNeutralHat};
        for (unsigned i = 0; i < 4; ++i) baseline.axis[i] = SioAxis(centers[c]);
        for (unsigned axis = 0; axis < 4; ++axis) for (int sign = -1; sign <= 1; sign += 2) {
            SIO_CADENCE cadence = {0};
            SIO_PAD pad = baseline;
            SioObserve(&cadence, &pad, 0, 0);
            assert(!memcmp(&pad, &baseline, sizeof(pad)));
            pad.axis[axis] += (int16_t)(sign * SioRestJitter);
            SioObserve(&cadence, &pad, 0, 4999999);
            assert(SioPeriodMs(&cadence,4999999)==8 && SioPeriodMs(&cadence,5000000)==20);
            pad.axis[axis] += (int16_t)sign;
            SioObserve(&cadence, &pad, 0, 5100000);
            assert(SioPeriodMs(&cadence,5100000)==8 && cadence.restAxis[axis]==pad.axis[axis]);
            assert(SioPeriodMs(&cadence,10099999)==8);
            SioObserve(&cadence, &pad, 0, 10100000);
            int centered = pad.axis[axis] >= -8192 && pad.axis[axis] <= 8192;
            assert(SioPeriodMs(&cadence,10100000)==(centered ? 20u : 8u));
        }
        for (unsigned key = 0; key < 4; ++key) {
            SIO_CADENCE cadence = {0};
            SIO_PAD pad = baseline;
            SioObserve(&cadence, &pad, 0, 0);
            if (key == 0) pad.buttons = SioPadZr;
            if (key == 1) pad.dpad = SioDown | SioUp;
            if (key == 2) pad.hat = 0;
            SioObserve(&cadence, &pad, key == 3, 5000000);
            assert(SioPeriodMs(&cadence,5000000)==8 && SioPeriodMs(&cadence,18000000)==8);
            SioObserve(&cadence, &baseline, 0, 19000000);
            assert(SioPeriodMs(&cadence,23999999)==8 && SioPeriodMs(&cadence,24000000)==20);
        }
    }
    puts("PASS raw centers 1850/2250, four axes +/-2048, cumulative motion, exact 500 ms, buttons/D-pad/hat/Home");
}

static void TestHeldAxes(void)
{
    for (unsigned axis = 0; axis < 4; ++axis) for (int sign = -1; sign <= 1; sign += 2) {
        SIO_CADENCE cadence = {0};
        SIO_PAD pad = {.hat = SioNeutralHat};
        SioObserve(&cadence, &pad, 0, 0);
        assert(SioPeriodMs(&cadence,5000000)==20);
        for (unsigned n = 0; n <= 125; ++n) {
            uint64_t now = 5000000 + n * 80000;
            pad.axis[axis] = (int16_t)(sign * 16384 + ((int)(n % 3) - 1) * 300);
            SioObserve(&cadence, &pad, 0, now);
            assert(SioPeriodMs(&cadence,now)==8);
        }
        pad.axis[axis] = (int16_t)(sign * 8193);
        SioObserve(&cadence, &pad, 0, 16000000);
        assert(SioPeriodMs(&cadence,21000000)==8);
        pad.axis[axis] = (int16_t)(sign * 8192);
        SioObserve(&cadence, &pad, 0, 22000000);
        assert(SioPeriodMs(&cadence,26999999)==8 && SioPeriodMs(&cadence,27000000)==20);
    }
    puts("PASS P1-1 four axes held at +/-16384 with +/-300 jitter for 1 s, zero idle samples; inclusive +/-8192");
}

int main(void)
{
    static const uint8_t commands[][8] = {
        {0x91,0x01,0,0,0,0,0,0x95}, {0x91,0x03,0,0,3,4,0,0xda},
        {0x91,0x41,0,0,0,0,0,0xb0}
    };
    uint8_t command[8];
    for (unsigned i = 0; i < 3; ++i) {
        SioCommand(commands[i][1], command);
        assert(memcmp(command, commands[i], 8) == 0);
    }
    SIO_STREAM stream = {0};
    uint8_t ack[] = {0x92,0x81,0,0,0,0,0,0};
    ack[7] = SioCrc8(ack,7);
    const uint8_t noise[] = {0, 0x92, 0x81, 0xff, 0xff};
    assert(Feed(&stream,noise,sizeof(noise)) == 0);
    assert(Feed(&stream,ack,3) == 0 && Feed(&stream,ack+3,5) == 1);
    assert(stream.total == 8 && stream.bytes[1] == 0x81);

    /* B, R, plus, capture, up and right. HOME comes from a separate pin. */
    uint8_t data[13 + 15 * 12] = {0};
    data[3] = 0x44; data[4] = 0x32; data[5] = 0x06;
    data[6] = 0; data[7] = 8; data[8] = 0xc0;  /* left (2048, 3072) */
    data[9] = 0; data[10] = 4; data[11] = 0x80; /* right (1024, 2048) */
    SIO_PAD pad = {0};
    SIO_MOTION motion = {0};
    assert(!SioInputReport(data,11,&pad,&motion));
    assert(SioInputReport(data,12,&pad,&motion));
    assert(pad.buttons == ((1u<<0)|(1u<<5)|(1u<<9)|(1u<<13)));
    assert(pad.hat == 1 && pad.axis[0] == 0 && pad.axis[1] == 32767);
    assert(pad.axis[2] == 32767 && pad.axis[3] == 0 && motion.count == 0);
    data[12] = 0x1f; /* ICM SIO report, fifteen samples */
    uint8_t *last = &data[13+14*12];
    last[1] = 0x10; last[3] = 0xf0; last[5] = 0x08;
    uint8_t header[8] = {0x92,0xc1,sizeof(data),0,0,0,0,0};
    header[6] = SioCrc8(data,sizeof(data)); header[7] = SioCrc8(header,7);
    assert(Feed(&stream,header,8) == 0);
    assert(Feed(&stream,data,127) == 0);
    assert(Feed(&stream,data+127,sizeof(data)-127) == 1);
    /* The same full IMU frame delivered in four- and eight-byte RX bursts,
     * including the final timeout interrupt for a partial FIFO. */
    uint8_t wire[sizeof(header)+sizeof(data)];
    memcpy(wire,header,sizeof(header)); memcpy(wire+sizeof(header),data,sizeof(data));
    unsigned irq[2]={0};
    for(unsigned n=0;n<2;++n) {
        SIO_STREAM chunked={0};
        unsigned trigger=n?8:4,built=0;
        for(unsigned off=0;off<sizeof(wire);off+=trigger) {
            unsigned bytes=(unsigned)sizeof(wire)-off;
            built+=Feed(&chunked,wire+off,bytes<trigger?bytes:trigger);
            ++irq[n];
        }
        assert(built==1 && chunked.total==stream.total && !memcmp(stream.bytes,chunked.bytes,stream.total));
    }
    assert(SioRxFcr==0x87 && irq[0]==51 && irq[1]==26);
    SIO_STREAM bounded={0};bounded.used=sizeof bounded.bytes;
    bounded.bytes[0]=0xa5;assert(!SioPush(&bounded,0x92) && !bounded.used && bounded.bytes[0]==0xa5);
    bounded.used=UINT16_MAX;assert(!SioPush(&bounded,0x92) && !bounded.used);
    assert(Feed(&bounded,wire,sizeof(wire))==1);
    TestRestCadence();
    TestHeldAxes();
    assert(SioInputReport(stream.bytes+8,stream.total-8,&pad,&motion));
    assert(motion.count == 15 && motion.accelMg[0] == 1000 &&
           motion.accelMg[1] == 1000 && motion.accelMg[2] == 500);
    assert(SioInputReport(data,sizeof(data)-1,&pad,&motion) && !motion.count);
    data[12] = 0xff; /* missing IMU must not disable the gamepad */
    assert(SioInputReport(data,sizeof(data),&pad,&motion) && !motion.count);
    memset(data,0,sizeof(data)); data[5] = 0x0f;
    assert(SioInputReport(data,12,&pad,&motion) && pad.hat == SioNeutralHat);
    /* Raw SIO bits from Switchroot Ubuntu: ZR=7, ZL=23. */
    memset(data,0,sizeof(data));
    data[7] = data[10] = 8;
    data[8] = data[11] = 0x80;
    SIO_POINTER_STATE pointer = {0};
    for (unsigned triggers = 0; triggers < 4; ++triggers) {
        data[3] = triggers & 1 ? 0x80 : 0;
        data[5] = triggers & 2 ? 0x80 : 0;
        assert(SioInputReport(data,12,&pad,&motion));
        SIO_MOUSE_REPORT mouse = SioPointerReport(&pointer,&pad,8);
        assert(mouse.id == 2 && mouse.buttons == triggers && !mouse.dx && !mouse.dy);
    }
    data[3] = 0x80; data[5] = 0;
    data[7] = 12; data[8] = 0x40; /* left stick right and up */
    assert(SioInputReport(data,12,&pad,&motion));
    SIO_MOUSE_REPORT mouse = SioPointerReport(&pointer,&pad,8);
    assert(mouse.buttons == 1 && mouse.dx == 6 && mouse.dy == -6);
    mouse = SioPointerReport(&pointer,&pad,8);
    assert(mouse.dx == 6 && mouse.dy == -6); /* a held stick keeps moving */
    mouse = SioPointerReport(&pointer,&pad,1000);
    assert(mouse.dx < 27 && mouse.dy > -27);
    pad.buttons = 0; pad.axis[0] = 1024; pad.axis[1] = -1024; pad.axis[2] = 32767;
    mouse = SioPointerReport(&pointer,&pad,8);
    assert(!mouse.buttons && !mouse.dx && !mouse.dy && !pointer.fraction[0] && !pointer.fraction[1]);
    /* A physical Capture edge releases a current drag and leaves the pad intact. */
    pad.buttons = SioPadZr; pad.axis[0] = 32767;
    mouse = SioPointerReport(&pointer,&pad,8);
    assert(mouse.buttons == 1 && mouse.dx > 0);
    pad.buttons |= SioPadCapture;
    mouse = SioPointerReport(&pointer,&pad,8);
    assert(pointer.disabled && !mouse.buttons && !mouse.dx && pad.buttons == (SioPadZr|SioPadCapture));
    mouse = SioPointerReport(&pointer,&pad,8);
    assert(pointer.disabled && !mouse.buttons && !mouse.dx);
    SioPointerResync(&pointer); /* still holding Capture across suspend */
    mouse = SioPointerReport(&pointer,&pad,32);
    assert(pointer.disabled && !mouse.buttons && !mouse.dx);
    pad.buttons = SioPadZr;
    (void)SioPointerReport(&pointer,&pad,8);
    pad.buttons |= SioPadCapture;
    mouse = SioPointerReport(&pointer,&pad,8);
    assert(!pointer.disabled && !mouse.buttons && !mouse.dx);
    mouse = SioPointerReport(&pointer,&pad,8);
    assert(!mouse.buttons && mouse.dx > 0);
    pad.buttons = 0; (void)SioPointerReport(&pointer,&pad,8);
    pad.buttons = SioPadZr; mouse = SioPointerReport(&pointer,&pad,8);
    assert(mouse.buttons == 1);
    /* Plus is raw bit 9 and stays in the gamepad report in both modes. */
    memset(data,0,sizeof(data)); data[7] = 8; data[8] = 0x80;
    data[4] = 2;
    assert(SioInputReport(data,12,&pad,&motion) && pad.buttons == SioPadPlus);
    (void)SioPointerReport(&pointer,&pad,8);
    assert(pointer.shortcut == SioOskPress);
    SIO_KEYBOARD_REPORT chord = SioShortcutReport(pointer.shortcut);
    assert(chord.id == 3 && chord.modifiers == 9 && chord.keys[0] == 0x12);
    pointer.shortcut = SioShortcutRelease; /* a press accepted by VHF */
    SioPointerResync(&pointer);
    chord = SioShortcutReport(pointer.shortcut);
    assert(pointer.shortcut == SioShortcutRelease && chord.modifiers == 0 && chord.keys[0] == 0);
    pointer.shortcut = SioShortcutIdle;
    (void)SioPointerReport(&pointer,&pad,8); /* held across reconnection */
    (void)SioPointerReport(&pointer,&pad,8);
    assert(pointer.shortcut == SioShortcutIdle);
    pad.buttons = SioPadCapture;
    (void)SioPointerReport(&pointer,&pad,8);
    assert(pointer.disabled);
    pad.buttons = SioPadPlus;
    (void)SioPointerReport(&pointer,&pad,8);
    assert(pointer.shortcut == SioShortcutIdle && pad.buttons == SioPadPlus);
    pad.buttons |= SioPadCapture; /* enable with Plus held */
    (void)SioPointerReport(&pointer,&pad,8);
    assert(!pointer.disabled && pointer.shortcut == SioShortcutIdle);
    pad.buttons = 0; (void)SioPointerReport(&pointer,&pad,8);
    pad.buttons = SioPadPlus; (void)SioPointerReport(&pointer,&pad,8);
    assert(pointer.shortcut == SioOskPress);
    SioPointerResync(&pointer); /* cancel a press not yet accepted */
    assert(pointer.shortcut == SioShortcutIdle);
    TestDesktopButtons();
    TestDesktopNavigation();
    puts("SIO gamepad, motion, pointer, wheel, D-pad arrows, Capture and Plus shortcut passed.");
    return 0;
}
