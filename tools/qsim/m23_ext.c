/* SPDX-License-Identifier: Apache-2.0
 * M2/M3 (0x67 texture upload command, 0x66 lightmap unit) support for the
 * frame model.  Included by env.c after m1_ext.c; everything here is static.
 *
 *  1. m23_frames.csv: per flipped frame
 *       fence_cmds      FENCE (0x02) commands stored to the ring = of_gpu_finish/of_gpu_submit calls
 *       fence_reads     GPU_FENCE_REACHED reads (of_gpu_wait polls; with the software queue also
 *                       its drain polls)
 *       mmio_up_words   words written through the MMIO upload port (reg 0x3C)
 *       mmio_flushes    GPU_TEX_FLUSH writes (reg 0x28)
 *       mmio_routes     texture-route writes (reg 0x38)
 *       up_cmds/up_words   0x67 commands executed / their payload words (address word included)
 *       lm_cmds         0x66 commands executed
 *       lit_px/lit_src  fragments written / issued with the lightmap unit multiplying (single pass)
 *       pass2_px/pass2_src  the same for the blend-4 depth-EQUAL second pass
 *       g0..g31         deltas of the renderer's own counters (symbol hlp_gc_stat, if present)
 *       t0..t15         pass2_px by the label of a diagnostic ELF (gpu.h gc_pass2_tag)
 *       i0..i7          the renderer's hlp_gc_info as is (lightmap atlas: fast offset, page rows,
 *                       block rows reserved, pages, block rows in use)
 *  2. QSIM_GC_PIXDUMP=f1,a-b,...  per-pixel record of those frames -> <dir>/pix_<frame>.bin
 *     (gpu.c gc_pixdump, followed by the 153,600-byte framebuffer at the flip);
 *     <dir> = QSIM_GC_PIXDUMP_DIR or the run's output directory
 *  3. QSIM_GC_LMCK=1  lightmap-unit address checker (gpu.c gc_lmck): columns k0..k7 (fragments checked,
 *     outside the atlas, unwritten luxel, outside the face's block, block uploaded for another face, stale
 *     cache line, outside the face's page rectangle by more than a luxel, no cell label; k8..k10: second-pass
 *     fragments of labelled two-pass faces checked, outside the face's luxel rectangle, outside by more than one luxel) and stale (stale
 *     texture-cache bytes served to any draw); examples in <out>/lmck.log.
 *     QSIM_GC_POISON=1 fills fast texture memory with a green/red pattern before the first frame.
 * The GPU-side counters are attributed at the flip, which the model executes in stream order.
 */
static struct {
    int init;
    FILE *f;
    uint64_t c_fence_cmd, p_fence_cmd, p_fence_reads, p_texflush;
    uint64_t p_up_words, p_routes, p_c67, p_w67, p_c66, p_lit, p_lits, p_p2, p_p2s;
    uint32_t stat_addr, stat_n, p_stat[32], info_addr, info_n;
    uint64_t p_tag[16];
    int lmck; uint64_t p_ck[11], p_stale, p_flips; uint32_t p_res[5]; gpu_t *gpu;
    uint64_t dump_lo[64], dump_hi[64]; int ndump; char out[4200], pixdir[4200];
} M23;

static void m23_ring_cmd(uint32_t op) { if (op == 0x02) M23.c_fence_cmd++; }

static void m23_frame(qenv *E, uint64_t seq, int idx)
{
    if (!E->gpu) return;
    const gpu_stats_t *s = gpu_get_stats(E->gpu);
    if (M23.f) {
        fprintf(M23.f, "%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64,
                seq, M23.c_fence_cmd - M23.p_fence_cmd, M1.c_fence - M23.p_fence_reads, s->gc_mmio_up_words - M23.p_up_words,
                M1.c_texflush - M23.p_texflush, s->gc_mmio_route_writes - M23.p_routes,
                s->cmd_count[0x67] - M23.p_c67, s->cmd_words[0x67] - M23.p_w67, s->cmd_count[0x66] - M23.p_c66,
                s->gc_lit_px - M23.p_lit, s->gc_lit_src - M23.p_lits, s->gc_pass2_px - M23.p_p2, s->gc_pass2_src - M23.p_p2s);
        for (uint32_t i = 0; i < 32; i++) {
            uint32_t v = i < M23.stat_n ? rd32(E, M23.stat_addr + 4u * i) : 0;
            fprintf(M23.f, ",%u", v - M23.p_stat[i]); M23.p_stat[i] = v;
        }
        for (int i = 0; i < 16; i++) { fprintf(M23.f, ",%" PRIu64, s->gc_pass2_tag[i] - M23.p_tag[i]); M23.p_tag[i] = s->gc_pass2_tag[i]; }
        for (uint32_t i = 0; i < 8; i++) fprintf(M23.f, ",%u", i < M23.info_n ? rd32(E, M23.info_addr + 4u * i) : 0);
        const uint64_t *ck = gpu_gc_lmck_counts(E->gpu);
        for (int i = 0; i < 11; i++) { fprintf(M23.f, ",%" PRIu64, ck ? ck[i] - M23.p_ck[i] : 0); if (ck) M23.p_ck[i] = ck[i]; }
        fprintf(M23.f, ",%" PRIu64, gpu_gc_stale_served(E->gpu) - M23.p_stale); M23.p_stale = gpu_gc_stale_served(E->gpu);
        fputc('\n', M23.f);
    }
    if (M23.lmck && M23.info_n >= 6) {
        /* a new atlas reservation in this frame: luxels written before the frame began are older than it */
        uint32_t r[5] = { rd32(E, M23.info_addr), rd32(E, M23.info_addr + 4), rd32(E, M23.info_addr + 8), rd32(E, M23.info_addr + 12), rd32(E, M23.info_addr + 20) };
        if (r[1] && memcmp(r, M23.p_res, sizeof r)) { gpu_gc_lmck_reserve(E->gpu, r[1], r[2], (uint32_t)M23.p_flips); memcpy(M23.p_res, r, sizeof r); }
    }
    M23.p_flips = s->flips;
    M23.p_fence_cmd = M23.c_fence_cmd; M23.p_fence_reads = M1.c_fence; M23.p_up_words = s->gc_mmio_up_words;
    M23.p_texflush = M1.c_texflush; M23.p_routes = s->gc_mmio_route_writes;
    M23.p_c67 = s->cmd_count[0x67]; M23.p_w67 = s->cmd_words[0x67]; M23.p_c66 = s->cmd_count[0x66];
    M23.p_lit = s->gc_lit_px; M23.p_lits = s->gc_lit_src; M23.p_p2 = s->gc_pass2_px; M23.p_p2s = s->gc_pass2_src;
    int now = 0, next = 0;
    for (int k = 0; k < M23.ndump; k++) { now |= seq >= M23.dump_lo[k] && seq <= M23.dump_hi[k]; next |= seq + 1 >= M23.dump_lo[k] && seq + 1 <= M23.dump_hi[k]; }
    if (now && idx >= 0 && idx <= 2) {
        char p[8600]; snprintf(p, sizeof p, "%s/pix_%05" PRIu64 ".bin", M23.pixdir, seq);
        if (!gpu_gc_pixdump_end(E->gpu, p)) { FILE *f = fopen(p, "ab"); if (f) { fwrite(E->scan + ((uint32_t)idx << 20), 1, 153600, f); fclose(f); } }
    }
    if (next) gpu_gc_pixdump_begin(E->gpu);
}

static void m23_open(qenv *E, const char *out)
{
    char p[4300];
    snprintf(M23.out, sizeof M23.out, "%s", out);
    snprintf(p, sizeof p, "%s/m23_frames.csv", out); M23.f = fopen(p, "w");
    if (M23.f) {
        fprintf(M23.f, "frame,fence_cmds,fence_reads,mmio_up_words,mmio_flushes,mmio_routes,up_cmds,up_words,lm_cmds,lit_px,lit_src,pass2_px,pass2_src");
        for (int i = 0; i < 32; i++) fprintf(M23.f, ",g%d", i);
        for (int i = 0; i < 16; i++) fprintf(M23.f, ",t%d", i);
        for (int i = 0; i < 8; i++) fprintf(M23.f, ",i%d", i);
        for (int i = 0; i < 11; i++) fprintf(M23.f, ",k%d", i);
        fprintf(M23.f, ",stale");
        fputc('\n', M23.f);
    }
    const qsim_sym *st = m1_sym(E, "hlp_gc_stat");
    if (st && st->size >= 4) { M23.stat_addr = st->addr; M23.stat_n = st->size / 4u > 32 ? 32 : st->size / 4u; }
    st = m1_sym(E, "hlp_gc_info");
    if (st && st->size >= 4) { M23.info_addr = st->addr; M23.info_n = st->size / 4u > 8 ? 8 : st->size / 4u; }
    if (E->gpu && getenv("QSIM_GC_LMCK")) { snprintf(p, sizeof p, "%s/lmck.log", out); gpu_gc_lmck_enable(E->gpu, p); M23.lmck = 1; M23.gpu = E->gpu; }
    if (E->gpu && getenv("QSIM_GC_POISON")) gpu_gc_poison_fast(E->gpu);
    const char *s = getenv("QSIM_GC_PIXDUMP"), *d = getenv("QSIM_GC_PIXDUMP_DIR");
    snprintf(M23.pixdir, sizeof M23.pixdir, "%s", d ? d : out);
    while (s && *s && M23.ndump < 64) {
        char *e; uint64_t a = strtoull(s, &e, 10), b = a; if (e == s) break;
        if (*e == '-') b = strtoull(e + 1, &e, 10);
        M23.dump_lo[M23.ndump] = a; M23.dump_hi[M23.ndump++] = b; s = *e == ',' ? e + 1 : e;
    }
}

static void m23_close(void)
{
    if (M23.gpu) { char p[4300]; snprintf(p, sizeof p, "%s/lmck_tpp.csv", M23.out); gpu_gc_lmck_dump(M23.gpu, p); M23.gpu = NULL; }
    if (M23.f) fclose(M23.f);
    M23.f = NULL;
}
