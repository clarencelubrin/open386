/********************************************* PC Speaker Tests *********************************************
 * @file test_speaker.c
 * @author Lubrin, Clarence, U.
 * @details Port 61h: the bits the guest writes and reads back, the refresh bit that flips on every read,
 *          the gate of timer channel 2 on bit 0, the output of that channel on bit 5, and the audio hook.
 *
 * The speaker is driven only through port 61h. Behind it is a real PIT on a fake cycle clock, programmed
 * through its own ports the way a guest does it.
 */
#include "test.h"
#include "dev/speaker.h"
#include "dev/pit8254.h"
#include "dev/irq.h"

/* exactly 4 CPU cycles per PIT tick, so a time in ticks is an easy integer */
#define CPT 4u
#define HZ  (PIT_FREQ_HZ * CPT)

#define CH2_MODE0 0xB0      // ch2, LOHI, mode 0, binary
#define CH2_MODE3 0xB6      // ch2, LOHI, mode 3, binary, what a tone is played with

static PCSpeaker spk;
static PIT8254   pit;
static u64  clock_now;

/* fake audio hook, it records the last levels it was told and how often */
static int  audio_calls;
static bool audio_gate, audio_data;
static void *audio_seen_ctx;

static void fake_set_irq(void *ctx, u8 irq, bool level) {
    (void) ctx; (void) irq; (void) level;
}
static const IRQLine line0 = { fake_set_irq, NULL, 0 };

static void fake_audio(void *ctx, bool gate, bool data) {
    audio_seen_ctx = ctx;
    audio_calls++;
    audio_gate = gate;
    audio_data = data;
}
/* a speaker after reset on a PIT after reset, wired the way machine_create does it */
static void fresh(void) {
    memset(&pit, 0, sizeof pit);
    memset(&spk, 0, sizeof spk);
    clock_now = 0;
    audio_calls = 0;
    audio_seen_ctx = NULL;
    pit_init(&pit, HZ, &line0);
    pit.clock = &clock_now;
    pit_reset(&pit);
    speaker_init(&spk, &pit);
    pit_set_speaker_callback(&pit, speaker_set_pit_out, &spk);
}
static void out(u8 v) { speaker_io_write(&spk, SPEAKER_PORT_B, 1, v); }
static u8   in(void)  { return (u8) speaker_io_read(&spk, SPEAKER_PORT_B, 1); }

/* control word, then a LOHI count to channel 2 */
static void program(u8 control, u16 count) {
    pit_io_write(&pit, PIT_PORT_CONTROL, 1, control);
    pit_io_write(&pit, PIT_PORT_CH2, 1, count & 0xFF);
    pit_io_write(&pit, PIT_PORT_CH2, 1, count >> 8);
}
/* move the clock on by a number of PIT ticks */
static void ticks_pass(u32 ticks) {
    clock_now += (u64) ticks * CPT;
}

/* the bits the guest owns */

TEST_CASE(reset_reads_the_written_bits_as_zero) {
    fresh();
    TEST_ASSERT_EQ_U32(in() & 0x0F, 0x00);
    TEST_ASSERT(!pit.ch[2].gate);
}
TEST_CASE(written_low_bits_read_back) {
    // Initial values
    u8 count_wrong = 0;
    fresh();

    // Expected
    for(u8 i=0; i<16; i++) {
        out(i);
        if((in() & 0x0F) != i) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(written_high_bits_are_not_kept) {
    fresh();
    out(0xFF);
    // Expected: the parity error bits read as 0, the low four as written
    TEST_ASSERT_EQ_U32(in() & 0xC0, 0x00);
    TEST_ASSERT_EQ_U32(in() & 0x0F, 0x0F);
}
TEST_CASE(refresh_bit_flips_on_every_read) {
    // Initial values
    u8 count_wrong = 0;
    fresh();
    u8 last = in() & PORTB_REFRESH;

    // Expected
    for(u8 i=0; i<8; i++) {
        u8 now = in() & PORTB_REFRESH;
        if(now == last) count_wrong++;
        last = now;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(reset_clears_the_written_bits) {
    fresh();
    out(0x0F);
    speaker_reset(&spk);
    TEST_ASSERT_EQ_U32(in() & 0x0F, 0x00);
}

/* bit 0, the gate of timer channel 2 */

TEST_CASE(bit_0_opens_the_channel_2_gate) {
    fresh();
    out(PORTB_TIMER2_GATE);
    TEST_ASSERT(pit.ch[2].gate);
}
TEST_CASE(clearing_bit_0_closes_the_gate) {
    fresh();
    out(PORTB_TIMER2_GATE);
    out(0x00);
    TEST_ASSERT(!pit.ch[2].gate);
}
TEST_CASE(speaker_data_bit_alone_leaves_the_gate_closed) {
    fresh();
    out(PORTB_SPEAKER_DATA);
    TEST_ASSERT(!pit.ch[2].gate);
}
TEST_CASE(reset_closes_the_gate) {
    fresh();
    out(PORTB_TIMER2_GATE);
    speaker_reset(&spk);
    TEST_ASSERT(!pit.ch[2].gate);
}
TEST_CASE(gate_leaves_the_other_channels_alone) {
    fresh();
    out(PORTB_TIMER2_GATE);
    out(0x00);
    // Expected: their gates are wired high
    TEST_ASSERT(pit.ch[0].gate);
    TEST_ASSERT(pit.ch[1].gate);
}

/* bit 5, the output of timer channel 2 */

TEST_CASE(tone_shows_on_bit_5_as_a_square_wave) {
    // Initial values: a period of 100 ticks, gate open
    fresh();
    program(CH2_MODE3, 100);
    out(PORTB_TIMER2_GATE | PORTB_SPEAKER_DATA);

    // Expected: high for the first half, low for the second, high again in the next period
    TEST_ASSERT(in() & PORTB_TIMER2_OUT);
    ticks_pass(49);
    TEST_ASSERT(in() & PORTB_TIMER2_OUT);
    ticks_pass(1);
    TEST_ASSERT(!(in() & PORTB_TIMER2_OUT));
    ticks_pass(49);
    TEST_ASSERT(!(in() & PORTB_TIMER2_OUT));
    ticks_pass(1);
    TEST_ASSERT(in() & PORTB_TIMER2_OUT);
}
TEST_CASE(odd_tone_count_stays_high_the_longer_half) {
    // Initial values: a period of 5 ticks, 3 high then 2 low
    fresh();
    program(CH2_MODE3, 5);
    out(PORTB_TIMER2_GATE);

    // Expected
    ticks_pass(2);
    TEST_ASSERT(in() & PORTB_TIMER2_OUT);
    ticks_pass(1);
    TEST_ASSERT(!(in() & PORTB_TIMER2_OUT));
    ticks_pass(2);
    TEST_ASSERT(in() & PORTB_TIMER2_OUT);
}
TEST_CASE(closed_gate_holds_bit_5_high) {
    // Initial values: the tone is in its low half
    fresh();
    program(CH2_MODE3, 100);
    out(PORTB_TIMER2_GATE);
    ticks_pass(60);
    TEST_ASSERT(!(in() & PORTB_TIMER2_OUT));

    out(0x00);

    // Expected: high at once and for as long as the gate is closed
    TEST_ASSERT(in() & PORTB_TIMER2_OUT);
    ticks_pass(60);
    TEST_ASSERT(in() & PORTB_TIMER2_OUT);
}
TEST_CASE(opening_the_gate_starts_a_new_period) {
    // Initial values: the gate opens 60 ticks after the count was written
    fresh();
    program(CH2_MODE3, 100);
    ticks_pass(60);

    out(PORTB_TIMER2_GATE);

    // Expected: a whole high half from the moment the gate opened
    ticks_pass(49);
    TEST_ASSERT(in() & PORTB_TIMER2_OUT);
    ticks_pass(1);
    TEST_ASSERT(!(in() & PORTB_TIMER2_OUT));
}
TEST_CASE(one_shot_raises_bit_5_when_the_count_runs_out) {
    // Initial values: what a guest does to time a delay with channel 2
    fresh();
    out(PORTB_TIMER2_GATE);
    program(CH2_MODE0, 1000);

    // Expected
    TEST_ASSERT(!(in() & PORTB_TIMER2_OUT));
    ticks_pass(999);
    TEST_ASSERT(!(in() & PORTB_TIMER2_OUT));
    ticks_pass(1);
    TEST_ASSERT(in() & PORTB_TIMER2_OUT);
    ticks_pass(5000);
    TEST_ASSERT(in() & PORTB_TIMER2_OUT);
}
TEST_CASE(one_shot_waits_while_the_gate_is_closed) {
    // Initial values: 400 ticks counted, then the gate closes for a long time
    fresh();
    out(PORTB_TIMER2_GATE);
    program(CH2_MODE0, 1000);
    ticks_pass(400);
    out(0x00);
    ticks_pass(5000);
    TEST_ASSERT(!(in() & PORTB_TIMER2_OUT));

    out(PORTB_TIMER2_GATE);

    // Expected: the 600 ticks that were left
    ticks_pass(599);
    TEST_ASSERT(!(in() & PORTB_TIMER2_OUT));
    ticks_pass(1);
    TEST_ASSERT(in() & PORTB_TIMER2_OUT);
}
TEST_CASE(one_shot_written_with_the_gate_closed_starts_when_it_opens) {
    // Initial values
    fresh();
    program(CH2_MODE0, 1000);
    ticks_pass(5000);
    TEST_ASSERT(!(in() & PORTB_TIMER2_OUT));

    out(PORTB_TIMER2_GATE);

    // Expected
    ticks_pass(999);
    TEST_ASSERT(!(in() & PORTB_TIMER2_OUT));
    ticks_pass(1);
    TEST_ASSERT(in() & PORTB_TIMER2_OUT);
}
TEST_CASE(closed_gate_stops_the_count_of_channel_2) {
    // Initial values: 30 ticks counted, then the gate closes
    fresh();
    out(PORTB_TIMER2_GATE);
    program(CH2_MODE0, 1000);
    ticks_pass(30);
    out(0x00);
    ticks_pass(500);

    // Expected: the count read back is where it stopped
    pit_io_write(&pit, PIT_PORT_CONTROL, 1, 0x80);      // latch channel 2
    u32 lo = pit_io_read(&pit, PIT_PORT_CH2, 1);
    u32 hi = pit_io_read(&pit, PIT_PORT_CH2, 1);
    TEST_ASSERT_EQ_U32(lo | hi << 8, 970);
}

/* the audio hook */

TEST_CASE(audio_hook_is_told_the_gate_and_data_bits) {
    // Initial values
    fresh();
    spk.audio_cb = fake_audio;

    // Expected: both on is a tone, both off is silence
    out(PORTB_TIMER2_GATE | PORTB_SPEAKER_DATA);
    TEST_ASSERT_EQ_U32(audio_calls, 1);
    TEST_ASSERT(audio_gate && audio_data);
    out(0x00);
    TEST_ASSERT_EQ_U32(audio_calls, 2);
    TEST_ASSERT(!audio_gate && !audio_data);
    out(PORTB_SPEAKER_DATA);
    TEST_ASSERT(!audio_gate && audio_data);
}
TEST_CASE(audio_hook_gets_the_context_it_was_set_with) {
    // Initial values
    static int host_audio;
    fresh();
    spk.audio_cb = fake_audio;
    spk.audio_ctx = &host_audio;

    out(PORTB_TIMER2_GATE | PORTB_SPEAKER_DATA);

    // Expected: its own context, not the speaker
    TEST_ASSERT(audio_seen_ctx == &host_audio);
}
TEST_CASE(init_leaves_no_audio_hook) {
    // Initial values: a speaker with a hook from an earlier life
    fresh();
    spk.audio_cb = fake_audio;
    spk.audio_ctx = &spk;

    speaker_init(&spk, &pit);

    // Expected
    TEST_ASSERT(spk.audio_cb == NULL);
    TEST_ASSERT(spk.audio_ctx == NULL);
}
TEST_CASE(no_audio_hook_is_not_called) {
    fresh();
    out(PORTB_TIMER2_GATE | PORTB_SPEAKER_DATA);
    TEST_ASSERT_EQ_U32(audio_calls, 0);
}
TEST_CASE(reads_do_not_reach_the_audio_hook) {
    fresh();
    spk.audio_cb = fake_audio;
    in();
    in();
    TEST_ASSERT_EQ_U32(audio_calls, 0);
}

TEST_MAIN_BEGIN("speaker")
TEST_RUN(reset_reads_the_written_bits_as_zero);
TEST_RUN(written_low_bits_read_back);
TEST_RUN(written_high_bits_are_not_kept);
TEST_RUN(refresh_bit_flips_on_every_read);
TEST_RUN(reset_clears_the_written_bits);
TEST_RUN(bit_0_opens_the_channel_2_gate);
TEST_RUN(clearing_bit_0_closes_the_gate);
TEST_RUN(speaker_data_bit_alone_leaves_the_gate_closed);
TEST_RUN(reset_closes_the_gate);
TEST_RUN(gate_leaves_the_other_channels_alone);
TEST_RUN(tone_shows_on_bit_5_as_a_square_wave);
TEST_RUN(odd_tone_count_stays_high_the_longer_half);
TEST_RUN(closed_gate_holds_bit_5_high);
TEST_RUN(opening_the_gate_starts_a_new_period);
TEST_RUN(one_shot_raises_bit_5_when_the_count_runs_out);
TEST_RUN(one_shot_waits_while_the_gate_is_closed);
TEST_RUN(one_shot_written_with_the_gate_closed_starts_when_it_opens);
TEST_RUN(closed_gate_stops_the_count_of_channel_2);
TEST_RUN(audio_hook_is_told_the_gate_and_data_bits);
TEST_RUN(audio_hook_gets_the_context_it_was_set_with);
TEST_RUN(init_leaves_no_audio_hook);
TEST_RUN(no_audio_hook_is_not_called);
TEST_RUN(reads_do_not_reach_the_audio_hook);
TEST_MAIN_END()
