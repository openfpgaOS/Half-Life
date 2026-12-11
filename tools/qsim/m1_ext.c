/* SPDX-License-Identifier: Apache-2.0
 * M1 (SDK software command queue) support for the frame model.  Included by
 * env.c after the gc capture block; everything here is static.
 *
 *  1. Kernel timer callback (services 43/44) as a real periodic interrupt.
 *  2. Per-frame GPU MMIO counters and a hash of the ring word stream.
 *  3. Staging hook: watches the SDK's _gpu_swq_tail store and walks the units
 *     the renderer just handed to the pump (hash, frame-lock clock, capture).
 *  4. Capture mode "stage" for the RTL replay of a queued ELF.
 *
 * Environment:
 *   QSIM_TIMER_OFF=1        never deliver the timer callback
 *   QSIM_TIMER_PERIOD=N     tick period in model CPU cycles (default 100000 = 1 kHz)
 *   QSIM_TIMER_RAND=LO-HI   random period in [LO,HI] cycles (xorshift, fixed seed)
 *   QSIM_TIMER_COST=N       cycles charged per delivered tick for kernel entry/exit
 *                           (default 300, an estimate; profiling runs only)
 *   QSIM_GPU_NOBP=1         no ring back-pressure: a GPU_RING_RDPTR read retires
 *                           every published command (capture of a queued ELF)
 *   QSIM_M1_RINGBIN=1       write every ring word (in order) to m1_ring.bin
 *   QSIM_M1_DUMP=LO-HI      write the ring words of those stream frames to m1_ringdump.txt
 *   QSIM_GCAP_MODE=stage    capture staged units (event 7) with pump time
 *                           removed from the cycle stamps; ring stores,
 *                           publishes and RDPTR reads are not recorded.
 *                           Events added to the gc capture format:
 *                             7 STAGE  a=words b=bytes + the unit's command words
 *                             8 PUMP   a=words the SDK pump copied at this point
 *                            10 CLOSE  a=why the next unit was closed (0 size, 2 flush/wait, 3 timer request)
 *                             9 SWQ    a=tail index b=FIFO words (range start)
 */

#define M1_TIMER_VEC (ENV_SVC_BASE + 0x810u)
#define M1_TIMER_RET (ENV_SVC_BASE + 0x814u)
#define M1_SWQ_WRAP  0xFFFFFFFFu
#define M1_CMD_FLIP  0x42u

typedef struct { uint32_t rem, op, argi, arg[2]; uint64_t hash, words, frames; FILE *f; } m1_stream;

static struct {
    int init;
    /* timer */
    int t_off, t_in_cb, t_deferred;
    uint32_t t_fn;
    uint64_t t_period, t_rlo, t_rhi, t_rng, t_next, t_cost;
    uint32_t t_sx[33], t_sf[32], t_spc; uint8_t t_sfflags, t_sfrm;
    uint64_t t_ticks, t_taken, t_cyc0, t_cb_cycles, t_cb_max, t_skip0;
    /* mmio counters (cumulative; m1_frame writes deltas) */
    uint64_t c_pub, c_rdptr, c_fence, c_status, c_ring, c_units, c_swords;
    uint64_t p_pub, p_rdptr, p_fence, p_status, p_ring, p_units, p_swords, p_ticks, p_cbcyc;
    FILE *fcsv;
    m1_stream ring, stage;
    FILE *bin_f;                               /* QSIM_M1_RINGBIN=1: every ring word -> m1_ring.bin */
    FILE *dump_f; uint64_t dump_lo, dump_hi;   /* QSIM_M1_DUMP=LO-HI: ring words of those stream frames -> m1_ringdump.txt */
    /* staging hook */
    int swq, nobp;
    uint32_t q_buf, q_tail_addr, q_words, q_shadow, q_stat, q_fc, q_tc;
    uint64_t c_reason[4], c_texflush, c_texflush_busy; uint32_t q_cmdw;
    uint32_t ann[64]; unsigned ann_n;
    uint64_t swq_unannounced;
    /* capture, stage mode */
    int cap_stage, in_pump;
    uint64_t pump_t0, poll_t, pump_cycles, pump_words;
    uint32_t s_rem, s_op, s_argi, s_arg[2], pump_n;
} M1;

static uint64_t m1_now(qenv *E) { return E->cpu->model ? E->cpu->model->cyc : E->cpu->instret; }

static void m1_setup(void)
{
    M1.init = 1;
    const char *s;
    M1.t_off = (s = getenv("QSIM_TIMER_OFF")) && atoi(s);
    M1.t_period = (s = getenv("QSIM_TIMER_PERIOD")) ? strtoull(s, 0, 10) : 100000u;
    if (!M1.t_period) M1.t_period = 100000u;
    if ((s = getenv("QSIM_TIMER_RAND"))) {
        char *e; M1.t_rlo = strtoull(s, &e, 10); M1.t_rhi = *e == '-' ? strtoull(e + 1, 0, 10) : M1.t_rlo;
        if (M1.t_rhi < M1.t_rlo) M1.t_rhi = M1.t_rlo;
        if (!M1.t_rlo) M1.t_rlo = 1;
    }
    M1.t_rng = 0x9E3779B97F4A7C15ull;
    M1.t_cost = (s = getenv("QSIM_TIMER_COST")) ? strtoull(s, 0, 10) : 300u;
    M1.nobp = (s = getenv("QSIM_GPU_NOBP")) && atoi(s);
    M1.cap_stage = (s = getenv("QSIM_GCAP_MODE")) && !strcmp(s, "stage");
}

/* ---- 1. timer ------------------------------------------------------------ */

static uint64_t m1_timer_interval(void)
{
    if (!M1.t_rhi) return M1.t_period;
    uint64_t x = M1.t_rng; x ^= x << 13; x ^= x >> 7; x ^= x << 17; M1.t_rng = x;
    return M1.t_rlo + x % (M1.t_rhi - M1.t_rlo + 1);
}

/* services 43 (timer_set_callback) and 44 (timer_stop).  The kernel pins the
 * tick at 1 kHz whatever rate the app asks for (services_table.c). */
static void m1_timer_set(qenv *E, uint32_t fn, uint32_t hz)
{
    if (!M1.init) m1_setup();
    M1.t_fn = hz ? fn : 0;
    if (M1.t_fn && !M1.t_off) {
        /* The model has no guest kernel: interrupts are taken through a hook
         * address in mtvec.  mstatus.MIE is 1 from reset (env_init), as on the
         * device where apps run in machine mode with interrupts enabled, so a
         * guest csrrci/csrrsi on mstatus bit 3 masks and unmasks the tick. */
        E->cpu->mtvec = M1_TIMER_VEC;
        E->cpu->mie |= 1u << 7;
        M1.t_next = m1_now(E) + m1_timer_interval();
    } else {
        qsim_set_mip(E->cpu, 1u << 7, 0);
    }
}

/* Called by the run loop: instruction budget until the next tick is due. */
uint64_t env_m1_budget(qenv *E, uint64_t budget)
{
    if (!M1.t_fn || M1.t_off) return budget;
    uint64_t now = m1_now(E);
    uint64_t rem = M1.t_next > now ? M1.t_next - now : 0;
    uint64_t chunk = rem / 4u;                    /* an instruction costs >= 1 cycle */
    if (!chunk) chunk = 1;
    return chunk < budget ? chunk : budget;
}

/* Called by the run loop after every qsim_run. */
void env_m1_poll(qenv *E)
{
    if (!M1.t_fn || M1.t_off) return;
    uint64_t now = m1_now(E);
    if (now < M1.t_next && !M1.t_deferred) return;
    if (now >= M1.t_next) { M1.t_next = now + m1_timer_interval(); M1.t_ticks++; }
    if (E->file_async.in_callback) { M1.t_deferred = 1; return; }   /* kernel context: not interruptible */
    M1.t_deferred = 0;
    qsim_set_mip(E->cpu, 1u << 7, 1);             /* level stays pending while the guest masks MIE */
}

static int m1_timer_enter(qenv *E)
{
    qsim_cpu *cpu = E->cpu;
    qsim_set_mip(cpu, 1u << 7, 0);
    if (!M1.t_fn || M1.t_in_cb || E->file_async.in_callback) {
        if (M1.t_fn) M1.t_deferred = 1;
        cpu->pc = cpu->mepc;                       /* spurious: undo the trap entry */
        cpu->mstatus |= 1u << 3;
        cpu->async = 1;
        return QSIM_TRAP_RESUME;
    }
    memcpy(M1.t_sx, cpu->x, sizeof cpu->x);
    memcpy(M1.t_sf, cpu->f, sizeof cpu->f);
    M1.t_spc = cpu->mepc; M1.t_sfflags = cpu->fflags; M1.t_sfrm = cpu->frm;
    M1.t_in_cb = 1; M1.t_taken++; M1.t_cyc0 = m1_now(E); M1.t_skip0 = m1_cap_skip;
    if (M1.t_cost) qsim_charge_cycles(cpu, M1_TIMER_VEC, M1.t_cost);
    cpu->x[2] -= 256;                              /* the handler's own frame */
    cpu->x[1] = M1_TIMER_RET;
    cpu->pc = M1.t_fn;                             /* MIE is 0 (trap entry) until the return */
    return QSIM_TRAP_RESUME;
}

static int m1_timer_return(qenv *E)
{
    qsim_cpu *cpu = E->cpu;
    if (!M1.t_in_cb) { fatal(E, "unexpected timer callback return"); return QSIM_TRAP_STOP; }
    uint64_t d = m1_now(E) - M1.t_cyc0;
    M1.t_cb_cycles += d; if (d > M1.t_cb_max) M1.t_cb_max = d;
    /* stage capture: the tick is not part of the frame's CPU work (the replay engine runs its own);
     * a pump inside the callback already removed its span, so close any open span first */
    if (GC.f && M1.cap_stage) { M1.in_pump = 0; M1.poll_t = 0; m1_cap_skip += d - (m1_cap_skip - M1.t_skip0); }   /* d includes the entry cost */
    memcpy(cpu->x, M1.t_sx, sizeof cpu->x);
    memcpy(cpu->f, M1.t_sf, sizeof cpu->f);
    cpu->pc = M1.t_spc; cpu->fflags = M1.t_sfflags; cpu->frm = M1.t_sfrm;
    cpu->mstatus |= (1u << 3) | (1u << 7);         /* mret: MIE = MPIE (was 1), MPIE = 1 */
    cpu->async = 1;                                /* a tick that became due meanwhile is taken now */
    M1.t_in_cb = 0;
    return QSIM_TRAP_RESUME;
}

/* ---- 2. command stream hashes -------------------------------------------- */

/* Feed one command word; returns 1 when it completes a command and leaves the
 * opcode in *op and the first two payload words in arg[]. */
static int m1_stream_word(m1_stream *s, uint32_t w, uint32_t *op)
{
    uint8_t b[4]; memcpy(b, &w, 4);
    if (!s->words) s->hash = FNV64_INIT;
    s->hash = fnv1a64(s->hash, b, 4); s->words++;
    if (!s->rem) { s->op = w >> 24; s->rem = w & 0x1FFF; s->argi = 0; }
    else { if (s->argi < 2) s->arg[s->argi] = w; s->argi++; s->rem--; }
    if (s->rem) return 0;
    *op = s->op;
    if (s->op == M1_CMD_FLIP) {
        if (s->f) fprintf(s->f, "%" PRIu64 ",%" PRIu64 ",%016" PRIx64 "\n", s->frames, s->words, s->hash);
        s->frames++; s->words = 0;
    }
    return 1;
}

static void m1_frame(qenv *E, uint64_t seq)
{
    (void)E;
    if (!M1.fcsv) return;
    fprintf(M1.fcsv, "%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
            seq, M1.c_pub - M1.p_pub, M1.c_rdptr - M1.p_rdptr, M1.c_fence - M1.p_fence, M1.c_status - M1.p_status,
            M1.c_ring - M1.p_ring, M1.c_units - M1.p_units, M1.c_swords - M1.p_swords,
            M1.t_taken - M1.p_ticks, M1.t_cb_cycles - M1.p_cbcyc);
    M1.p_pub = M1.c_pub; M1.p_rdptr = M1.c_rdptr; M1.p_fence = M1.c_fence; M1.p_status = M1.c_status;
    M1.p_ring = M1.c_ring; M1.p_units = M1.c_units; M1.p_swords = M1.c_swords; M1.p_ticks = M1.t_taken; M1.p_cbcyc = M1.t_cb_cycles;
}

/* ---- 3. staging hook ----------------------------------------------------- */

static void flip_announce(qenv *E, uint32_t token);          /* env.c: frame-lock clock + flip_pub */
static void gcap_ev(qenv *E, uint32_t t, uint32_t a, uint32_t b);

/* A FLIP reached the ring.  Returns 1 if it was already announced when the
 * renderer staged it (queued ELF), 0 if the caller must announce it now. */
static int m1_flip_published(qenv *E, uint32_t token)
{
    (void)E;
    for (unsigned i = 0; i < M1.ann_n; i++) if (M1.ann[i] == token) {
        M1.ann_n -= i + 1; memmove(M1.ann, M1.ann + i + 1, M1.ann_n * sizeof M1.ann[0]);
        return 1;
    }
    if (M1.swq) M1.swq_unannounced++;
    return 0;
}

static void m1_stage_unit(qenv *E, const uint32_t *w, uint32_t n)
{
    M1.c_units++; M1.c_swords += n;
    /* Why the SDK closed this unit (its counters are in memory before the tail store):
     * 2 = kick/flush/wait, 3 = at the timer tick's request, 0 = the next reservation did not fit. */
    uint32_t reason = 0;
    if (M1.q_stat) {
        uint32_t fc = rd32(E, M1.q_stat + 48), tc = rd32(E, M1.q_stat + 52);
        if (fc != M1.q_fc) reason = 2; else if (tc != M1.q_tc) reason = 3;
        M1.q_fc = fc; M1.q_tc = tc;
        M1.c_reason[reason]++;
    }
    if (GC.f && M1.cap_stage) {
        /* Fetched lists first: their memory must be in the replay's SDRAM image BEFORE the unit that
         * references it becomes pumpable (an idle GPU can reach the command within a few cycles). */
        for (uint32_t i = 0; i < n; i++) {
            if (!M1.s_rem) { M1.s_op = w[i] >> 24; M1.s_rem = w[i] & 0x1FFF; M1.s_argi = 0; }
            else { if (M1.s_argi < 2) M1.s_arg[M1.s_argi] = w[i]; M1.s_argi++; M1.s_rem--;
                if (!M1.s_rem && M1.s_argi == 2 && (M1.s_op == 0x5f || M1.s_op == 0x65)) {
                    uint32_t nb = M1.s_op == 0x5f ? (M1.s_arg[1] & 63) * 24 : M1.s_arg[1] * 4;
                    if (nb && nb <= 4096 && M1.s_arg[0] <= 0x03ffefffu) {
                        uint32_t a = M1.s_arg[0] & ~3u; gcap_ev(E, 4, a, nb); fwrite(E->scan + a, 1, nb, GC.f);
                        if (nb & 3) { uint32_t z = 0; fwrite(&z, 1, 4 - (nb & 3), GC.f); } } } }
        }
        gcap_ev(E, 10, reason, 0); gcap_ev(E, 7, n, n * 4u); fwrite(w, 4, n, GC.f);
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t op;
        if (m1_stream_word(&M1.stage, w[i], &op) && op == M1_CMD_FLIP && M1.stage.argi >= 2 && E->host_framecount_addr) {
            if (M1.ann_n == 64) { M1.ann_n--; memmove(M1.ann, M1.ann + 1, M1.ann_n * sizeof M1.ann[0]); }
            M1.ann[M1.ann_n++] = M1.stage.arg[1];
            flip_announce(E, M1.stage.arg[1]);
        }
    }
}

/* Store watch on _gpu_swq_tail: [shadow, tail) became visible to the pump. */
static void m1_tail_store(void *ctx, qsim_cpu *cpu, uint32_t tail)
{
    qenv *E = ctx; (void)cpu;
    uint32_t p = M1.q_shadow, guard = 0;
    while (p != tail && guard++ < 2u * M1.q_words) {
        if (p >= M1.q_words) { fatal(E, "swq walk out of range (%u -> %u)", M1.q_shadow, tail); return; }
        uint32_t len = rd32(E, M1.q_buf + 4u * p);
        if (len == M1_SWQ_WRAP) { p = 0; continue; }
        if (len == 0 || p + 1u + len > M1.q_words) { fatal(E, "swq walk: bad unit length %u at %u (%u -> %u)", len, p, M1.q_shadow, tail); return; }
        const uint32_t *w = (const uint32_t *)(const void *)gp(E, M1.q_buf + 4u * (p + 1u), 4u * len);
        if (!w) { fatal(E, "swq walk: unit outside memory"); return; }
        m1_stage_unit(E, w, len);
        p += 1u + len;
    }
    if (p != tail) { fatal(E, "swq walk did not reach the tail (%u -> %u)", M1.q_shadow, tail); return; }
    M1.q_shadow = tail;
}

/* Capture range start (stage mode): queue geometry for the replay engine. */
static void m1_cap_start(qenv *E)
{
    M1.in_pump = 0; M1.poll_t = 0; M1.pump_n = 0; M1.s_rem = 0;
    if (!M1.cap_stage || !M1.swq) return;
    uint32_t tail = rd32(E, M1.q_tail_addr);
    if (tail != M1.q_shadow) fprintf(stderr, "gcap: WARNING swq shadow %u != tail %u\n", M1.q_shadow, tail);
    gcap_ev(E, 9, tail, M1.q_words);
}

static const qsim_sym *m1_sym(qenv *E, const char *part)
{
    for (size_t i = 0; i < E->syms.n; i++)
        if (E->syms.s[i].name && strstr(E->syms.s[i].name, part) && E->syms.s[i].type == 1 /* STT_OBJECT */) return &E->syms.s[i];
    return NULL;
}

static void m1_init(qenv *E)
{
    if (!M1.init) m1_setup();
    qsim_add_hook(E->cpu, M1_TIMER_VEC);
    qsim_add_hook(E->cpu, M1_TIMER_RET);
    const qsim_sym *b = m1_sym(E, "_gpu_swq_buf"), *t = m1_sym(E, "_gpu_swq_tail"), *st = m1_sym(E, "_gpu_swq_stat");
    if (b && t && b->size >= 16) {
        { const qsim_sym *cw = m1_sym(E, "_gpu_cmd_words"); M1.q_cmdw = cw ? cw->addr : 0; }
        M1.swq = 1; M1.q_buf = b->addr; M1.q_words = b->size / 4u; M1.q_tail_addr = t->addr; M1.q_stat = st ? st->addr : 0;
        E->cpu->watch_off = t->addr - E->cpu->sdram_base;
        E->cpu->watch = m1_tail_store;
        fprintf(E->log, "qsim: m1: SDK software queue found (%u words at %08x, tail at %08x)\n", M1.q_words, b->addr, t->addr);
    }
    if (M1.cap_stage && !M1.swq) fprintf(E->log, "qsim: m1: QSIM_GCAP_MODE=stage needs an ELF with the software queue\n");
}

/* ---- 4. GPU MMIO taps (counters, ring hash, capture filter) --------------- */

/* Returns 1 when the capture must not record this access (stage mode). */
static int m1_mmio(qenv *E, int write, uint32_t off, uint32_t val)
{
    int transport = 0;
    if (write) {
        if (off == 0x04) {
            uint32_t op;
            if (M1.dump_f && M1.ring.frames >= M1.dump_lo && M1.ring.frames <= M1.dump_hi) fprintf(M1.dump_f, "%" PRIu64 " %08x\n", M1.ring.frames, val);
            if (M1.bin_f) fwrite(&val, 4, 1, M1.bin_f);
            M1.c_ring++; if (m1_stream_word(&M1.ring, val, &op)) m23_ring_cmd(op); transport = 1;
        }
        else if (off == 0x00 && (val & 8) && !(val & 4)) { M1.c_pub++; transport = 2; }
        else if (off == 0x28) {
            /* GPU_TEX_FLUSH is immediate and needs an idle GPU: nothing may be waiting in the SDK queue
             * (closed or open unit), in the ring or in the model GPU's command queue. */
            M1.c_texflush++;
            uint32_t open = M1.q_cmdw ? rd32(E, M1.q_cmdw) : 0;
            if ((M1.swq && (M1.c_swords != M1.c_ring || open)) || (E->gpu && gpu_queued_words(E->gpu))) M1.c_texflush_busy++;
        }
    } else {
        if (off == 0x10) { M1.c_rdptr++; transport = 3; if (M1.nobp && E->gpu) gpu_drain(E->gpu, -1); }
        else if (off == 0x18) M1.c_fence++;
        else if (off == 0x14) M1.c_status++;
    }
    if (!(GC.f && M1.cap_stage) || !transport) return 0;
    /* Pump time is not CPU work of the frame: the replay engine re-times the
     * copy against the RTL ring.  A pump span runs from its first access (an
     * RDPTR read directly before the first ring store counts) to its publish. */
    uint64_t now = m1_now(E);
    if (transport == 3) { M1.poll_t = now; return 1; }
    if (!M1.in_pump) { M1.in_pump = 1; M1.pump_t0 = (M1.poll_t && now - M1.poll_t < 400) ? M1.poll_t : now; }
    if (transport == 1) M1.pump_words++;
    if (transport == 1) M1.pump_n++;
    if (transport == 2) {
        m1_cap_skip += now - M1.pump_t0; M1.pump_cycles += now - M1.pump_t0; M1.in_pump = 0; M1.poll_t = 0;
        gcap_ev(E, 8, M1.pump_n, 0); M1.pump_n = 0;                /* the SDK pumped here (main thread) */
    }
    return 1;
}

void env_m1_open(qenv *E, const char *out)
{
    char p[4300];
    if (!M1.init) m1_setup();
    snprintf(p, sizeof p, "%s/m1_frames.csv", out); M1.fcsv = fopen(p, "w");
    if (M1.fcsv) fprintf(M1.fcsv, "frame,publishes,rdptr_reads,fence_reads,status_reads,ring_words,staged_units,staged_words,timer_ticks,timer_cycles\n");
    snprintf(p, sizeof p, "%s/m1_ring.csv", out); M1.ring.f = fopen(p, "w");
    if (M1.ring.f) fprintf(M1.ring.f, "stream_frame,words,hash\n");
    if (M1.swq) { snprintf(p, sizeof p, "%s/m1_stage.csv", out); M1.stage.f = fopen(p, "w");
        if (M1.stage.f) fprintf(M1.stage.f, "stream_frame,words,hash\n"); }
    { const char *s = getenv("QSIM_M1_RINGBIN"); if (s && atoi(s)) { snprintf(p, sizeof p, "%s/m1_ring.bin", out); M1.bin_f = fopen(p, "wb"); } }
    { const char *s = getenv("QSIM_M1_DUMP"); if (s) { char *e; M1.dump_lo = strtoull(s, &e, 10); M1.dump_hi = *e == '-' ? strtoull(e + 1, 0, 10) : M1.dump_lo;
        snprintf(p, sizeof p, "%s/m1_ringdump.txt", out); M1.dump_f = fopen(p, "w"); } }
    m23_open(E, out);
}

void env_m1_close(qenv *E, const char *out)
{
    char p[4300]; snprintf(p, sizeof p, "%s/m1_summary.txt", out);
    FILE *f = fopen(p, "w");
    if (f) {
        const gpu_stats_t *gs = E->gpu ? gpu_get_stats(E->gpu) : NULL;
        fprintf(f, "swq=%d ring_overflows=%" PRIu64 " publishes=%" PRIu64 " rdptr_reads=%" PRIu64 " fence_reads=%" PRIu64 " ring_words=%" PRIu64
                   " staged_units=%" PRIu64 " staged_words=%" PRIu64 " flips_not_announced_at_staging=%" PRIu64 "\n",
                M1.swq, gs ? gs->ring_overflows : 0, M1.c_pub, M1.c_rdptr, M1.c_fence, M1.c_ring, M1.c_units, M1.c_swords, M1.swq_unannounced);
        fprintf(f, "timer: fn=%08x off=%d period=%" PRIu64 " rand=%" PRIu64 "-%" PRIu64 " ticks_due=%" PRIu64 " taken=%" PRIu64
                   " callback_cycles=%" PRIu64 " callback_max=%" PRIu64 " cost_per_tick=%" PRIu64 "\n",
                M1.t_fn, M1.t_off, M1.t_period, M1.t_rlo, M1.t_rhi, M1.t_ticks, M1.t_taken, M1.t_cb_cycles, M1.t_cb_max, M1.t_cost);
        fprintf(f, "tex_flush: writes=%" PRIu64 " with_commands_pending=%" PRIu64 " (SDK queue, ring or GPU queue not empty)\n", M1.c_texflush, M1.c_texflush_busy);
        fprintf(f, "capture: stage_mode=%d nobp=%d pump_cycles_removed=%" PRIu64 " pump_words=%" PRIu64 "\n", M1.cap_stage, M1.nobp, M1.pump_cycles, M1.pump_words);
        if (M1.q_stat) {
            static const char *const n[14] = { "high_water", "units", "words", "pumps", "publishes", "rdptr_polls", "tick_pumps", "tick_words",
                                               "block_waits", "block_spins", "drain_waits", "drain_spins", "flush_closes", "tick_closes" };
            fprintf(f, "sdk_queue_stats:");
            for (int i = 0; i < 14; i++) fprintf(f, " %s=%u", n[i], rd32(E, M1.q_stat + 4u * (uint32_t)i));
            fprintf(f, "\n");
        }
        fclose(f);
    }
    if (M1.dump_f) fclose(M1.dump_f);
    if (M1.bin_f) fclose(M1.bin_f);
    if (M1.fcsv) fclose(M1.fcsv);
    if (M1.ring.f) fclose(M1.ring.f);
    if (M1.stage.f) fclose(M1.stage.f);
    m23_close();
}
