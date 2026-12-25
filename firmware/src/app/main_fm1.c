/* SPDX-License-Identifier: GPL-3.0-only
 * Boot, audio ISR and main loop adapted from Felucca's main.c / audio.c, Copyright (C) 2026
 * Leo Kuroshita (@kurogedelic), Hugelton Instruments. */
/* FiMba-1 on the FM-1 (FoMni's, from X0X's): boot (WDT first, boot-loop guard, guards), LCD, input (TIMER5
 * 10 kHz), audio (ALNK0), USB; then the main loop: UI at ~60 frames/s, input polled in between. */
extern uint32_t _data_start[], _data_end[], _data_load[], _bss_start[], _bss_end[];
extern uint32_t _pool_start[], _pool_end[], _rt_start[], _rt_end[], _rt_load[];

/* --------------------------------------------------------------- audio --- */
/* Felucca's 256-frame halves (5.8 ms): a pluck wants the short latency */
#define HALF_FRAMES 256u                    /* I2S half buffer: 5.8 ms at 44.1 kHz */
#define HALF_WORDS (HALF_FRAMES * 2u)
#define FS 44100u
#define REND_FRAMES 256u                    /* km_render's frames per call */
#if FELUCCA_UAC
_Static_assert(REND_FRAMES == UA_HALF, "usb.c sizes the USB audio ring band for this block");
#endif
static int32_t abuf[2u * HALF_WORDS] __attribute__((aligned(4)));

#define DBG_MAGIC 0x44424731u                       /* "DBG1": read with `fm1t memr` */
struct om_dbg {
    uint32_t magic, halves, max_us, nested, in_audio, late, timer_irqs, ui_frames;
    uint32_t last_us, cpu_q8, boots, stage;
    uint32_t crash_seen;                            /* the crash count already reported at a boot */
} om_dbg __attribute__((section(".noinit")));
static uint8_t safe_mode;                           /* two failed boots: no audio, USB on (safe_main) */

static void render_block(int32_t *o)                /* ALNK0: one half, measured */
{
    uint32_t t0 = fm1_ticks(), us, budget = HALF_FRAMES * 1000000u / FS;
    om_dbg.in_audio = 1;
#if FELUCCA_UAC
    uac_render_start();
#endif
    {
        uint32_t k;
        for (k = 0; k < HALF_FRAMES; k += REND_FRAMES) {
            km_render(o + 2u * k, REND_FRAMES, master_q12);
#if FELUCCA_UAC
            uac_tap(o + 2u * k, REND_FRAMES);       /* the USB audio input: the same master output */
#endif
        }
    }
    us = (fm1_ticks() - t0) / FM1_TICKS_PER_US;
    om_dbg.cpu_q8 = (om_dbg.cpu_q8 * 15u + (us * 256u) / budget) / 16u;
    audio_cpu_pct = (om_dbg.cpu_q8 * 100u) >> 8;
    om_dbg.halves++;
    om_dbg.last_us = us;
    if (us > om_dbg.max_us)
        om_dbg.max_us = us;
    om_dbg.in_audio = 0;
}

void fm1_alnk0_irq(void)                            /* via isr_alnk0 (hal/fm1_isr.S) */
{
    uint8_t p = fm1_audio_pending();
    fm1_audio_ack_aux(p);
    if (p & FM1_AUDIO_HALF) {
        uint32_t half = fm1_audio_free_half();
        render_block(&abuf[half * HALF_WORDS]);
        fm1_audio_ack_half();
        if (fm1_audio_free_half() != half) {
            om_dbg.late++;                         /* the DMA moved on while we rendered */
            audio_xruns++;
        }
    }
}
extern void isr_alnk0(void);

static void audio_init(void)
{
    uint32_t i;
    for (i = 0; i < 2u * HALF_WORDS; i++)
        abuf[i] = 0;
    fm1_audio_init(abuf, HALF_WORDS, isr_alnk0, 3);
}

static void audio_silence(void)                     /* IRQs off (flash erase): the DMA would loop stale audio */
{
    uint32_t i;
    for (i = 0; i < sizeof abuf / sizeof abuf[0]; i++)
        abuf[i] = 0;
}

/* ------------------------------------------------------------ timer --- */
static uint8_t usb_due;
void fm1_timer5_irq(void)
{
    static uint32_t sub;
    fm1_timer5_ack();
    om_dbg.timer_irqs++;
    if (om_dbg.in_audio)
        om_dbg.nested++;
    fm1_input_tick();
    /* 2 kHz: all USB SIE traffic lives here. This ISR now nests into the audio render (so the key
     * matrix keeps its rhythm, below); USB shares the MIDI queues with the audio ISR, so a poll that
     * falls inside the render waits for the first tick outside it, as it did before the nesting. */
    if (sub % 5u == 0u) {
        usb_due = 1;
#if FELUCCA_UAC
        /* the USB audio stream cannot wait for the render (one packet per 1 ms frame, a render takes
         * up to ~11.6 ms): it runs nested too. It touches only EP4 (INDEX is set on every access) and
         * the consumer side of its ring, and usb_poll never runs nested, so the two never interleave */
        if (om_dbg.in_audio)
            uac_service();
#endif
    }
    if (usb_due && !om_dbg.in_audio) {
        usb_due = 0;
        usb_poll();
#if OM_TRS
        uart_midi_poll();                           /* the TRS jack: same context, same queue */
#endif
    }
    if (++sub == 10u)
        sub = 0;
    {
        static uint32_t last, acc;
        uint32_t now = fm1_ticks();
        acc += now - last;
        last = now;
        while (acc >= 1000u * FM1_TICKS_PER_US) {
            acc -= 1000u * FM1_TICKS_PER_US;
            fm1_ms++;
        }
    }
}
extern void isr_timer5(void);

/* ------------------------------------------------------------- boot --- */
#define BOOTGUARD_MAGIC 0x42475244u
struct bootguard_s bootguard __attribute__((section(".noinit")));   /* declared in main.c (ota_commit) */

static void hexs(char *b, uint32_t v)
{
    uint32_t i;
    for (i = 0; i < 8u; i++)
        b[i] = "0123456789ABCDEF"[(v >> (28u - 4u * i)) & 15u];
    b[8] = 0;
}

static void fm1_fault(const fm1_crash_t *c)
{
    char b[12];
    uint32_t t0;
    fm1_audio_stop();
    lcd_fill(0, 0, 240, 240, RGB(160, 0, 0));
    draw_text_box(0, 8, 240, &FONT_S, "FiMba-1 CRASH", C_WHITE, 1);
    hexs(b, c->vec);
    draw_text_box(10, 40, 220, &FONT_S, b, C_WHITE, 0);
    hexs(b, c->pc);
    draw_text_box(10, 60, 220, &FONT_S, b, C_WHITE, 0);
    hexs(b, c->emu);
    draw_text_box(10, 84, 220, &FONT_S, b, C_WHITE, 0);
    hexs(b, c->dbg);
    draw_text_box(10, 102, 220, &FONT_S, b, C_WHITE, 0);
    hexs(b, c->rets);
    draw_text_box(10, 120, 220, &FONT_S, b, C_WHITE, 0);
    t0 = fm1_ticks();
    while ((uint32_t)(fm1_ticks() - t0) < 4000u * 1000u * FM1_TICKS_PER_US)
        ;
    fm1_reboot();
}

static void enter_uboot(const char *why)
{
    fm1_audio_stop();
    lcd_fill(0, 0, 240, 240, C_BLACK);
    draw_text_box(0, 110, 240, &FONT_S, why, C_WHITE, 1);
    fm1_delay_ms(20);
    usb_detach();
    fm1_delay_ms(30);
    bootguard.pending = 0;                          /* intentional reset: not a failed boot */
    fm1_enter_uboot();
}

/* SAFE MODE: the firmware crashed (or hung) twice while starting. Nothing that makes sound runs: no audio,
 * no engine, no UI; USB is on, so the web installer (this firmware, or the stock one) and M-UPGRADE can
 * reach it. PLAY tries again. The chip's own update mode stays the last resort (fm1_cstart). */
static void safe_main(void)
{
    char b[24];
    uint32_t t0, play;
    lcd_fill(0, 0, 240, 240, C_BLACK);
    draw_text_box(0, 18, 240, &FONT_B, "FiMba-1 SAFE MODE", C_HI, 1);
    draw_text_box(0, 52, 240, &FONT_S, "IT CRASHED TWICE", C_WHITE, 1);
    draw_text_box(0, 72, 240, &FONT_S, "WHILE STARTING.", C_WHITE, 1);
    draw_text_box(0, 102, 240, &FONT_S, "NO SOUND. USB IS ON:", C_WHITE, 1);
    draw_text_box(0, 122, 240, &FONT_S, "REINSTALL FROM THE", C_WHITE, 1);
    draw_text_box(0, 142, 240, &FONT_S, "WEB INSTALLER.", C_WHITE, 1);
    draw_text_box(0, 172, 240, &FONT_S, "PLAY: TRY AGAIN", C_HI, 1);
    if (fm1_crash.magic == FM1_CRASH_MAGIC) {
        b[0] = 'P';
        b[1] = 'C';
        b[2] = ' ';
        hexs(b + 3, fm1_crash.pc);
        draw_text_box(0, 208, 240, &FONT_S, b, C_GRAY, 1);
    }
    fm1_input_init();
    panel_init();
    usb_start();
    fm1_timer5_start(isr_timer5, 1);
    fm1_guard_lock_top();
    fm1_irq_enable_all();
    play = 1u << panel.btn[B_PLAY];
    t0 = fm1_ms;
    for (;;) {
        fm1_wdt_feed();
        usb_retry(fm1_ms);
        if (bootguard.pending && fm1_ms - t0 > 10000u)
            bootguard.pending = 0;                  /* safe mode itself is up: not another failed boot */
        if ((fm1_in.buttons & play) && fm1_ms - t0 > 500u) {
            bootguard.failed = 0;                   /* try again, from scratch */
            bootguard.pending = 0;
            draw_text_box(0, 172, 240, &FONT_S, "STARTING...", C_HI, 1);
            usb_detach();
            fm1_delay_ms(30);
            fm1_reboot();
        }
        ota_service();
        if (usb.ota_req) {
            usb.ota_req = 0;
            if (flash_ok)
                ota_session();                      /* an install commits and resets; else back here */
        }
        if (usb.uboot_req)
            enter_uboot("UBOOT (USB)");
    }
}

static void splash(void)
{
    lcd_fill(0, 0, 240, 240, RGB(250, 244, 232));
    cv_begin(240, 84, RGB(250, 244, 232));
    {
        int32_t w = text_w(&FONT_L, "FiMba-1");
        cv_text((240 - w) / 2, 0, &FONT_L, "FiMba-1", RGB(196, 142, 92));
        w = text_w(&FONT_S, "A thumb piano for the FM-1");
        cv_text((240 - w) / 2, 42, &FONT_S, "A thumb piano for the FM-1", RGB(150, 132, 110));
        w = text_w(&FONT_XS, OM_VERSION);              /* "DEV", or a release's "0.1.0 BETA" */
        cv_text((240 - w) / 2, 66, &FONT_XS, OM_VERSION, RGB(170, 152, 130));
    }
    cv_blit(0, 92);
    lcd_sync();
}

#if BOARD_SMK37
/* SMK-37 extra controls:
 *   - 4 faders with 4 banks cycled by the Fader Bank button (soft takeover on bank/page switch):
 *       Bank A (Tine & Body): Hardness, Decay, Tone, Wah
 *       Bank B (Page K5-K8):  current screen page's 4 parameters
 *       Bank C (Reverb/Grain): Reverb, Size, Grains, Spray
 *       Bank D (Delay/Space):  Delay, Feedback, Width, Worn
 *   - < / > buttons step through pages backward / forward
 *   - Pitch wheel (ADC ch 5) -> +-2 semitone pitch bend + MIDI Pitch Bend out
 *   - Mod wheel (ADC ch 8)   -> Sound-hole cover (wah) + MIDI CC1 out
 *   - 16 RGB pad LEDs show the 16 kalimba tines (material tint, tonic marker, ringing glow) */
static const uint8_t SMK_FADER_MAP[4][4] = {
    {P_HARD, P_DECAY, P_TONE, P_WAH},
    {K_NONE, K_NONE, K_NONE, K_NONE},               /* Bank B: dynamic view_knob(0..3) */
    {P_REVERB, P_SIZE, P_GRAIN, P_GSPRAY},
    {P_DELAY, P_FEEDBACK, P_WIDTH, P_WORN},
};
static const char *const SMK_FBANK_TITLE[4] = {
    "A TINE & BODY", "B PAGE K5-8", "C REVERB/GRAIN", "D DELAY/SPACE"
};
static const char *const SMK_FBANK_SUB[4] = {
    "HARD/DEC/TON/WAH", "PAGE KNOBS 1-4", "REV/SIZ/GRN/SPR", "DLY/FBK/WID/WRN"
};

static void smk_arrows(void)
{
    static uint32_t prev_raw;
    uint32_t raw = fm1_in.buttons, edge = raw & ~prev_raw, i, used = 0;
    prev_raw = raw;
    for (i = 0; i < NB; i++)
        used |= 1u << panel.btn[i];
    if ((edge & (1u << SMK_BTN_LEFT)) && !(used & (1u << SMK_BTN_LEFT))) {
        set_view((ui.view + NVIEWS - 1) % NVIEWS);
        ui.act_t = fm1_ms;
    }
    if ((edge & (1u << SMK_BTN_RIGHT)) && !(used & (1u << SMK_BTN_RIGHT))) {
        set_view((ui.view + 1) % NVIEWS);
        ui.act_t = fm1_ms;
    }
}

static void smk_faders(void)
{
    static int32_t filt[4];
    static int32_t last_fv[4];
    static uint8_t pickup[4], fader_bank, prev_fbank_btn, warm, last_view = 0xFFu;
    static int16_t last_layout = -1;
    uint32_t i, fbank_now = (fm1_in.buttons >> SMK_BTN_FADER_BANK) & 1u;
    if (fbank_now && !prev_fbank_btn) {
        fader_bank = (uint8_t)((fader_bank + 1u) & 3u);
        for (i = 0; i < 4u; i++) {
            pickup[i] = 0;
            last_fv[i] = filt[i] >> 4;
        }
        ui_say(SMK_FBANK_TITLE[fader_bank], SMK_FBANK_SUB[fader_bank]);
        ui.act_t = fm1_ms;
    }
    prev_fbank_btn = (uint8_t)fbank_now;
    if (fader_bank == 1u && (ui.view != last_view || proj.par[P_LAYOUT] != last_layout)) {
        for (i = 0; i < 4u; i++) {
            pickup[i] = 0;
            last_fv[i] = filt[i] >> 4;
        }
    }
    last_view = ui.view;
    last_layout = proj.par[P_LAYOUT];
    fm1_led[SMK_BTN_FADER_BANK] = (uint8_t)(fader_bank != 0u);
    if (fm1_in.frames < 4u)
        return;
    for (i = 0; i < 4u; i++) {
        int32_t raw = (int32_t)fm1_in.fad_acc[i], v10, target, diff, mv, span, val;
        int par = fader_bank == 1u ? view_knob((int)i) : (int)SMK_FADER_MAP[fader_bank][i];
        const km_param_t *p;
        if (!warm)
            filt[i] = raw;
        else
            filt[i] += (raw - filt[i]) / 4;
        v10 = filt[i] >> 4;
        if (warm < 24u) {
            last_fv[i] = v10;
            continue;
        }
        mv = v10 - last_fv[i];
        if (mv < 0)
            mv = -mv;
        if (!pickup[i] && mv < 10)
            continue;
        if (par == K_NONE || knob_off(par))
            continue;
        p = km_param_info(par);
        span = (int32_t)p->hi - (int32_t)p->lo;
        if (span <= 0)
            continue;
        target = (((int32_t)proj.par[par] - (int32_t)p->lo) * 1023 + span / 2) / span;
        diff = v10 - target;
        if (diff < 0)
            diff = -diff;
        if (!pickup[i]) {
            if (diff <= 48)
                pickup[i] = 1;
            else
                continue;
        }
        last_fv[i] = v10;
        val = (int32_t)p->lo + (v10 * span + 511) / 1023;
        if (val != proj.par[par]) {
            int k_idx = -1, j;
            knob_set(par, (int)val);
            for (j = 0; j < 4; j++)
                if (view_knob(j) == par)
                    k_idx = j;
            if (k_idx >= 0) {
                ui.touched = (int8_t)k_idx;
                ui.touch_until = fm1_ms + 900u;
            } else {
                say_param(par);
            }
            ui.act_t = fm1_ms;
        }
    }
    if (warm < 24u)
        warm++;
}

static int32_t smk_wh_span(int32_t d, int32_t span, int32_t out_max)
{
    if (d <= 28 || span <= 40)
        return 0;
    d -= 28;
    span -= 28;
    if (d >= span)
        return out_max;
    return (d * out_max) / span;
}

static void smk_wheels(void)
{
    static int32_t p_filt = 512 * 16, m_filt;
    static int32_t p_center = 512, p_lo = 380, p_hi = 644;
    static int32_t m_lo = 512, m_hi = 640;
    static uint8_t warm;
    static int16_t last_bend, last_cc1;
    int32_t pb = (int32_t)fm1_in.wheel[0], mw = (int32_t)fm1_in.wheel[1];
    int32_t p, m, d, bend = 0, cc1 = 0;
    if (fm1_in.frames < 4u)
        return;
    if (!warm) {
        p_filt = pb * 16;
        m_filt = mw * 16;
    } else {
        p_filt += (pb * 16 - p_filt) / 4;
        m_filt += (mw * 16 - m_filt) / 4;
    }
    p = p_filt >> 4;
    m = m_filt >> 4;
    if (warm < 24u) {
        warm++;
        p_center = p;
        p_lo = p - 140;
        p_hi = p + 140;
        m_lo = m;
        m_hi = m + 140;
        return;
    }
    if (p < p_lo)
        p_lo = p;
    if (p > p_hi)
        p_hi = p;
    if (m < m_lo)
        m_lo = m;
    if (m > m_hi)
        m_hi = m;
    d = p - p_center;
    if (d > 0)
        bend = smk_wh_span(d, p_hi - p_center, 8191);
    else if (d < 0)
        bend = -smk_wh_span(-d, p_center - p_lo, 8192);
    cc1 = smk_wh_span(m - m_lo, m_hi - m_lo, 127);
    if (bend != last_bend && (bend == 0 || bend - last_bend >= 64 || last_bend - bend >= 64)) {
        uint32_t pb14 = (uint32_t)(bend + 8192);
        last_bend = (int16_t)bend;
        km_bend((int)bend);
        if (proj.par[P_MIDIOUT]) {
            uint32_t st = 0xE0u | (uint32_t)midi_ch();
            plat_midi_out(0x0Eu | (st << 8) | ((pb14 & 0x7Fu) << 16) | (((pb14 >> 7) & 0x7Fu) << 24));
        }
        ui.act_t = fm1_ms;
    }
    if (cc1 != last_cc1 && (cc1 == 0 || cc1 == 127 || cc1 - last_cc1 >= 2 || last_cc1 - cc1 >= 2)) {
        last_cc1 = (int16_t)cc1;
        km_hole(HOLE_MIDI, (int)cc1);
        if (proj.par[P_MIDIOUT]) {
            uint32_t st = 0xB0u | (uint32_t)midi_ch();
            plat_midi_out(0x0Bu | (st << 8) | (1u << 16) | ((uint32_t)cc1 << 24));
        }
        ui.act_t = fm1_ms;
    }
}

static uint32_t smk_pad_last = 0xFFFFFFFFu;
static void smk_pads(void)
{
    uint16_t mat = MAT_COL[proj.par[P_MATERIAL] % MAT_N];
    uint8_t mr = (uint8_t)(((mat >> 11) & 31u) >> 1),
            mg = (uint8_t)(((mat >> 5) & 63u) >> 2),
            mb = (uint8_t)((mat & 31u) >> 1);
    uint32_t p, sig;
    smk_pad_grid = (uint8_t)(!keyboard());
    sig = smk_keys_lit ^ (smk_keys_dim << 1) ^ ((uint32_t)(proj.par[P_MATERIAL] & 7) << 27) ^
          ((uint32_t)(smk_pad_grid != 0) << 31);
    if (sig == smk_pad_last)
        return;
    smk_pad_last = sig;
    for (p = 0; p < SMK_NPAD; p++) {
        uint32_t w = SMK_WHITE_OF_PAD(p);
        uint32_t k = WHITE_K[w];
        uint8_t r = mr, g = mg, b = mb;
        if ((smk_keys_lit >> k) & 1u) {
            r = 56;
            g = 24;
            b = 8;
        } else if ((smk_keys_dim >> k) & 1u) {
            r = 10;
            g = 32;
            b = 38;
        }
        padled_set(p, r, g, b);
    }
    padled_flush();
}

static void smk_frame(void)
{
    smk_arrows();
    smk_faders();
    smk_wheels();
    smk_pads();
}
#endif

static void fm1_main(void)
{
    int32_t knob = 512 * 16;
    uint32_t last_frame = 0;
    {
        uint32_t f = irq_save();
#if BOARD_SMK37
        flash_ok = FL_JEDEC_OK(FL_FAR(fl_jedec_ram)());   /* SMK-37: 0xEB6014 / 0x856014 */
#else
        flash_ok = FM1B_FLASH_JEDEC_OK(FL_FAR(fl_jedec_ram)());   /* a known 1 MiB part, else RAM only */
#endif
        irq_restore(f);
        if (flash_ok) {
            ota_boot_cleanup();
#if BOARD_SMK37
            st_owner_check();
#endif
        }
    }
    lcd_init();
    palette_set(1);
    splash();
    if (om_dbg.magic != DBG_MAGIC) {
        memset(&om_dbg, 0, sizeof om_dbg);
        om_dbg.magic = DBG_MAGIC;
    }
    if (safe_mode)
        safe_main();                                /* never returns */
    if (fm1_crash.magic == FM1_CRASH_MAGIC && fm1_crash.count != om_dbg.crash_seen) {
        char b[16];                                 /* a crash since the last boot: say so, a moment */
        om_dbg.crash_seen = fm1_crash.count;
        b[0] = 'P';
        b[1] = 'C';
        b[2] = ' ';
        hexs(b + 3, fm1_crash.pc);
        draw_text_box(0, 176, 240, &FONT_S, "RESTARTED AFTER A CRASH", RGB(255, 80, 60), 1);
        draw_text_box(0, 196, 240, &FONT_S, b, C_GRAY, 1);
        fm1_wdt_feed();
        fm1_delay_ms(2500);
        fm1_wdt_feed();
    }
    om_dbg.boots++;
    om_dbg.max_us = 0;
    fm1_input_init();
    fm1_adc_init();
#if BOARD_SMK37
    if (flash_ok) {
        static uint8_t trim[0x22Cu] SMK_BIG;
        st_read(SMK_TRIM_FLASH, trim, sizeof trim);
        smk_trim_load(trim);
    }
#endif
    panel_init();
    led_pos_init();
    km_init();
    project_load();                                 /* defaults when nothing (or another format) is saved */
    project_apply();
    audio_init();
    usb_start();
#if OM_TRS
    uart_midi_init();                               /* before TIMER5: it read-modify-writes port H too */
#endif
    /* above ALNK0 (3): the key / encoder / LED matrix is scanned one column per tick and must keep
     * its rhythm through a render (X0X's finding: below the audio, turns lost steps and LEDs flickered) */
    fm1_timer5_start(isr_timer5, 4);
    fm1_guard_lock_top();
    fm1_irq_enable_all();
    fm1_delay_ms(30);
#if BOARD_SMK37
    if ((fm1_in.buttons & FM1_OCT_BOTH) == FM1_OCT_BOTH)
#else
    if ((fm1_in.buttons & 3u) == 3u)
#endif
        panel_setup();                              /* OCT- + OCT+ held at power-on */
    fm1_delay_ms(400);
    ui_init();
#if BOARD_SMK37
    if (st_owner_cleared)
        ui_say("SMK STORE CLEARED", "NEW FIMBA DATA");
#endif

    for (;;) {
        fm1_wdt_feed();
        usb_retry(fm1_ms);
        if (fm1_ms > 30000u && bootguard.pending) {     /* a crash or hang in the first 30 s counts */
            bootguard.pending = 0;
            bootguard.failed = 0;
        }
        {
            int32_t a = fm1_adc_read(FM1_ADC_MASTER);
            if (a >= 0) {
                uint32_t k10;
                knob += (a * 16 - knob) / 8;
                k10 = (uint32_t)(knob / 16);
                master_q12 = (k10 * k10) >> 8;           /* 0 .. ~4096 */
            }
        }
        {   /* OCT- + OCT+ held 5 s: update mode (Felucca's, unchanged) */
            static uint32_t t0, shown;
            uint32_t both = (1u << panel.btn[B_OCTDN]) | (1u << panel.btn[B_OCTUP]);
            if ((fm1_in.buttons & both) != both) {
                if (shown)
                    ui_say("UPDATE MODE", "CANCELLED");
                shown = 0;
                t0 = fm1_ms;
            } else if (fm1_ms - t0 > 2000u && fm1_ms - t0 <= 5000u) {
                uint32_t left = (5000u - (fm1_ms - t0) + 999u) / 1000u;
                if (left != shown) {
                    char d[4] = {(char)('0' + left), '.', '.', 0};
                    ui_say("UPDATE MODE IN", d);
                    shown = left;
                }
            } else if (fm1_ms - t0 > 5000u) {
                enter_uboot("UBOOT");
            }
        }
        {   /* a screen reader's SysEx (announce.c), before the updater looks */
            const uint8_t *p;
            uint32_t n;
            if (ota_frame_get(&p, &n) && ann_frame(p, n, fm1_ms))
                ota_frame_done();
        }
        ota_service();                              /* M-UPGRADE handshake (other SysEx is dropped) */
        if (usb.ota_req) {
            usb.ota_req = 0;
            km_panic();
            if (flash_ok)
                ota_session();                      /* returns only if nothing was committed */
            ui_init();
        }
        if (usb.uboot_req)
            enter_uboot("UBOOT (USB)");
#if OM_CDC
        cdc_task();
#endif
        if (fm1_ms - last_frame >= 16u) {           /* ~60 frames/s at most; input in between */
            last_frame = fm1_ms;
            om_dbg.ui_frames++;
            ui_frame();
#if BOARD_SMK37
            smk_frame();
#endif
        } else {
            ui_input_only();
        }
    }
}

void fm1_cstart(void)
{
    uint32_t *s, *d, p3, src, wdt;
    fm1_time_init();
    fm1_reset_reason();
    p3 = fm1_boot.p3_rst;
    src = fm1_boot.rst_src;
    wdt = fm1_boot.wdt_con;
    fm1_wdt_arm(0x0D);
    if (bootguard.magic != BOOTGUARD_MAGIC) {
        bootguard.magic = BOOTGUARD_MAGIC;
        bootguard.failed = 0;
        bootguard.pending = 0;
    }
    if (bootguard.pending)
        bootguard.failed++;
    bootguard.pending = 1;
    if (bootguard.failed >= 4u) {                   /* safe mode failed too: the chip's own update mode */
        bootguard.failed = 0;
        bootguard.pending = 0;
        fm1_enter_uboot();
    }
    p3 |= (bootguard.failed >= 2u) << 8;            /* two failed boots: safe mode (kept past the .bss clear) */
    fm1_irq_init();
    for (d = _bss_start; d < _bss_end; d++)
        *d = 0;
    for (d = _pool_start; d < _pool_end; d++)
        *d = 0;
    for (s = _data_load, d = _data_start; d < _data_end; s++, d++)
        *d = *s;
    for (s = _rt_load, d = _rt_start; d < _rt_end; s++, d++)
        *d = *s;
    fm1_mailbox_clear();
    fm1_guard_enable(FM1_GUARD_STACK | FM1_GUARD_WRITE | FM1_GUARD_BUS | FM1_GUARD_PC);
    safe_mode = (uint8_t)(p3 >> 8);
    fm1_boot.p3_rst = (uint8_t)p3;
    fm1_boot.rst_src = src;
    fm1_boot.wdt_con = (uint8_t)wdt;
    fm1_main();
    for (;;)
        ;
}
