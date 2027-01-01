// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* PC Speaker *********************************************
 * @file speaker.c
 * @author Lubrin, Clarence, U.
 * @details Port 61h, system control port B: the gate of timer channel 2, the speaker data bit, the
 *          refresh bit delay loops watch and the output of timer channel 2. No sound is made yet,
 *          a front end can ask to be told the speaker bits through the audio hook.
 */
#include "dev/speaker.h"
#include "dev/pit8254.h"

void speaker_init(PCSpeaker *spk, PIT8254 *pit) {
    spk->pit = pit;
    spk->audio_cb = NULL;
    spk->audio_ctx = NULL;
    speaker_reset(spk);
}
void speaker_reset(PCSpeaker *spk) {
    spk->port_b = 0;
    spk->pit_out = false;
    spk->refresh_toggle = false;
    pit_set_gate(spk->pit, 2, false);
}
u32 speaker_io_read(void *ctx, u16 port, u8 size) {
    // the toggle flips on every read, which is what a delay loop looks for
    PCSpeaker *spk = (PCSpeaker *) ctx;
    spk->refresh_toggle = !spk->refresh_toggle;

    u32 value = spk->port_b & 0x0F;     // the bits the guest wrote
    if(spk->refresh_toggle)
        value |= PORTB_REFRESH;
    if(pit_get_out(spk->pit, 2))
        value |= PORTB_TIMER2_OUT;
    return value;
}
void speaker_io_write(void *ctx, u16 port, u8 size, u32 value) {
    PCSpeaker *spk = (PCSpeaker *) ctx;
    spk->port_b = value & 0x0F;
    pit_set_gate(spk->pit, 2, value & PORTB_TIMER2_GATE);
    if(spk->audio_cb)
        spk->audio_cb(spk->audio_ctx, value & PORTB_TIMER2_GATE, value & PORTB_SPEAKER_DATA);
}
void speaker_set_pit_out(void *ctx, bool level) {
    PCSpeaker *spk = (PCSpeaker *) ctx;
    spk->pit_out = level;
}
