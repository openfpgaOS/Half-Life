//------------------------------------------------------------------------------
// SPDX-License-Identifier: Apache-2.0
// SPDX-FileType: SOURCE
// SPDX-FileCopyrightText: (c) 2026, ThinkElastic <Think@Elastic.com>
//------------------------------------------------------------------------------

/*
 * qsim timing model for the Pocket os25 VexiiRiscv (see cache.h).
 *
 * Source roots used for provenance below:
 *   CFG  = openfpgaOS/src/fpga/vendor/vexriscv/configs/os25.cfg
 *   GEN  = openfpgaOS/src/fpga/vendor/vexriscv/generate_vexii.sh
 *   VX   = openfpgaOS/src/fpga/vendor/vexriscv/VexiiRiscv/src/main/scala/vexiiriscv
 *   VOS  = openfpgaOS/src/fpga/vendor/vexriscv/VexiiRiscv/VexiiRiscv_os25.v
 *   SDR  = openfpgaOS/src/fpga/targets/pocket/io_sdram.v
 */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include "cache.h"

typedef struct { const char *name; size_t off; const char *src; } param_doc;
#define PD(n, s) { #n, offsetof(qsim_model_params, n), s }
static const param_doc param_docs[] = {
    PD(ic_sets,  "CFG:18 ICACHE_SETS=256; GEN:154 --fetch-l1-sets"),
    PD(ic_ways,  "GEN:154 --fetch-l1-ways=2"),
    PD(ic_line,  "VX/Param.scala:885 FetchL1Plugin(lineSize = 64)"),
    PD(ic_nl_prefetch, "GEN:158 --fetch-l1-hardware-prefetch=nl; VX/fetch/Prefetch.scala:27-54"),
    PD(pen_prefetch_cmd, "VX/fetch/FetchL1Plugin.scala:385 fetch(readAt).haltWhen(PREFETCH): 1 cycle per prefetch command"),
    PD(ic_redo,  "GUESS: REDO trap raised at fetch ctrlAt=3 (GEN:157) -> refetch through fetch stages 0..3"),
    PD(dc_sets,  "CFG:19 DCACHE_SETS=1024; GEN:159"),
    PD(dc_ways,  "GEN:101 LSU_L1_WAYS=2"),
    PD(dc_line,  "VX/execute/lsu/LsuL1Plugin.scala:86 lineSize = 64"),
    PD(sb_slots, "GEN:102 LSU_SB_SLOTS=2"),
    PD(sb_ops,   "GEN:103 LSU_SB_OPS=16"),
    PD(dc_redo,  "VX/execute/lsu/LsuPlugin.scala:775-781 REDO trap at ctrlAt=2 (=execute_ctrl4, VOS); 9 earlier stages re-run"),
    PD(btb_sets, "CFG:30 BTB_SETS=256; GEN:164; VX/prediction/BtbPlugin.scala:116 direct-mapped"),
    PD(btb_hash_bits, "VX/Param.scala:191 btbHashWidth=16; BtbPlugin.scala:106"),
    PD(gshare_counters, "CFG:29 GSHARE_BYTES=1024 -> 4096 2-bit counters (VX/prediction/GSharePlugin.scala:57), 2 slices/word"),
    PD(gshare_hist_bits, "VX/Param.scala:843 historyWidth=12 (hash uses 11 bits, GSharePlugin.scala:63)"),
    PD(ras_depth, "VX/Param.scala:832 rasDepth = 8"),
    PD(pen_btb_taken, "APPROXIMATION: VX/Param.scala:836 redirect at fetch stage 2; additive penalty omits fetch/execute overlap (os25 RTL tight loop: about 2 cycles for 2 instructions)"),
    PD(pen_mispredict, "VX/Param.scala:968 BranchPlugin jumpAt=relaxedBranch=1 -> execute_ctrl3 (VOS stage names); fetch0-3,decode1-2,execute1-2 = 8 stages flushed"),
    PD(lat_zero, "ALU/branch/jal results bypass from execute (GEN:166 --allow-bypass-from=0)"),
    PD(lat_load, "VX/execute/lsu/LsuPlugin.scala:75 ctrlAt=2 completion; VX/Param.scala:806 intWritebackAt=2"),
    PD(lat_mul,  "VX/execute/MulPlugin.scala:47 writebackAt=2"),
    PD(lat_div,  "VX/execute/DivPlugin.scala:36 writebackAt=1 (after the freeze)"),
    PD(lat_csr,  "GUESS (CsrAccessPlugin writeback)"),
    PD(lat_f2i,  "VX/execute/fpu/FpuF2iPlugin.scala:22 intWbAt=2"),
    PD(lat_fcmp, "GEN:168 --fpu-wb-at=1 (FPU->int writeback); GUESS for cmp/class/mv"),
    PD(lat_fadd, "GEN:169-170 --fpu-add-pack-at=5, +1 packer (GUESS)"),
    PD(lat_fmul, "VX/execute/fpu/FpuMulPlugin.scala:17 packAt=3, +1 packer (GUESS)"),
    PD(lat_fma,  "MEASURED os25: dependent FMA interval 10 cycles = lat 9 + issue 1; openfpgaOS tools/check_pocket_cpu_latency.py (2026-09-19)"),
    PD(lat_fdiv, "GUESS: packer after the div/sqrt freeze"),
    PD(lat_fmisc, "VX/Param.scala:1235 FpuMvPlugin floatWbAt=2; GUESS for sgnj/min/max"),
    PD(lat_fload, "GUESS: same as integer load"),
    PD(lat_i2f,  "GUESS: FpuUnpacker int path + packer"),
    PD(div_base, "VX/execute/DivPlugin.scala:115-127 relaxedInputs cmd delay + VX/misc/DivRadix.scala done register"),
    PD(div_per_byte, "CFG:35 DIV_RADIX=4: 2 quotient bits/cycle; VX/misc/DivRadix.scala:88-106 skips leading zero dividend bytes"),
    PD(fdiv_extra, "VX/execute/fpu/FpuDivPlugin.scala:31-32 bitsNeeded=27 -> 14 radix-4 iterations; +3 control GUESS"),
    PD(fsqrt_extra, "VX/execute/fpu/FpuSqrt.scala:33 iterations=mantissaWidth+2=25; +2 control GUESS"),
    PD(f2i_extra, "VX/execute/fpu/FpuF2iPlugin.scala:108-111 halfRate freeze"),
    PD(sdram_setup, "GUESS 4 (AXI fabric/arbiter) + SDR:571,671 request dispatch 2 + SDR:109 CAS=3 + 2 (first 32-bit word)"),
    PD(sdram_per_word, "SDR:907-934 one READ per 2 cycles (BL=2 half-words) -> 2 cycles per 32-bit word"),
    PD(sdram_row_miss, "SDR:112-115 precharge 2 + ACT + tRCD 2; open row per bank (SDR:565-571)"),
    PD(sdram_wr_setup, "GUESS (burst write path SDR:ST_BURSTWR_*)"),
    PD(bram_setup, "GUESS (local AXI BRAM)"),
    PD(bram_per_word, "GUESS"),
    PD(io_access_base, "VX/execute/lsu/LsuPlugin.scala:611-633 io path: tooEarly 1 + cmd reg 1 + rsp halfPipe 1"),
    PD(io_bram_extra, "GUESS"),
    PD(io_mmio_extra, "GUESS"),
    PD(io_cram_extra, "GUESS (CRAM0 PSRAM controller)"),
    PD(io_sdram_uc_extra, "GUESS = sdram_setup + one word: 0x5xxxxxxx uncached alias goes through LSU p_axi (GEN:59-60)"),
    PD(misaligned_trap_cycles, "GUESS: LsuPlugin.scala:571,829-832 raise mcause 4/6; kernel/misaligned.c emulates (trap entry+decode+access+mret)"),
    PD(sdram_row_track, "1 = model per-bank open row for CPU traffic only (GPU/audio contention not modeled)"),
    PD(pen_btbw, "mr"), PD(pen_jal_static, "mr"), PD(static_btfn, "mr"), PD(pen_jalr_extra, "mr"), PD(st_late, "mr"),
    PD(late_slack, "mr"), PD(pen_w2r, "mr"), PD(dc_redo_hz, "mr"), PD(lat_shift, "mr"), PD(pen_csr, "mr"),
    PD(l0_entries, "mr"), PD(l0_policy, "mr"), PD(pen_l0_miss, "mr"), PD(fq_parcels, "mr"), PD(ic_skew, "mr"), PD(ic_w32, "mr"), PD(ic_ways1, "mr: 1 = shifts are not late-capable"),
};

unsigned vxr_cur_h; uint64_t vxr_icnt, vxr_cons[QDEP_COUNT][512], vxr_cons_n[QDEP_COUNT][512];
uint64_t vxr_w2r[4], vxr_alias_ld, vxr_alias_st, vxr_sameset_ld, vxr_sameset_st, vxr_ophist[512];
uint32_t vxr_st_word[2] = {0xffffffffu, 0xffffffffu}; uint64_t vxr_st_i[2];
uint32_t vxr_rf_line = 0xffffffffu; uint64_t vxr_rf_end;
const char *vxr_opname(unsigned h);
static void vxr_overrides(qsim_model_params *p);
static int getenv_nosb; static uint64_t vxr_btbw;
int vxr_late; uint64_t vxr_late_pending, vxr_late_used, vxr_late_brx; uint8_t vxr_cls[512];
uint64_t vxr_alias_win, vxr_alias_rem; uint32_t vxr_win_flag;
void qsim_model_default_params(qsim_model_params *p)
{
    memset(p, 0, sizeof *p);
    p->ic_sets = 512; p->ic_ways = 2; p->ic_line = 64;
    p->ic_nl_prefetch = 0; p->pen_prefetch_cmd = 1; p->ic_redo = 4;
    p->dc_sets = 512; p->dc_ways = 2; p->dc_line = 64;
    p->sb_slots = 1; p->sb_ops = 4; p->dc_redo = 9;
    p->btb_sets = 1024; p->btb_hash_bits = 16;
    p->gshare_counters = 16384; p->gshare_hist_bits = 12; p->ras_depth = 8;
    p->pen_btb_taken = 2; p->pen_mispredict = 8;
    p->lat_zero = 0;
    p->lat_load = 2; p->lat_mul = 2; p->lat_div = 1; p->lat_csr = 1;
    p->lat_f2i = 2; p->lat_fcmp = 1;
    p->lat_fadd = 6; p->lat_fmul = 4; p->lat_fma = 9; p->lat_fdiv = 1;
    p->lat_fmisc = 2; p->lat_fload = 2; p->lat_i2f = 2;
    p->div_base = 2; p->div_per_byte = 4;
    p->fdiv_extra = 17; p->fsqrt_extra = 27; p->f2i_extra = 1;
    p->sdram_setup = 11; p->sdram_per_word = 2; p->sdram_row_miss = 5; p->sdram_wr_setup = 8;
    p->bram_setup = 3; p->bram_per_word = 1;
    p->io_access_base = 3; p->io_bram_extra = 1; p->io_mmio_extra = 2; p->io_cram_extra = 10;
    p->io_sdram_uc_extra = 13; p->misaligned_trap_cycles = 400;
    p->sdram_row_track = 1;
    p->late_slack = 2; p->dc_redo_hz = 999; p->pen_l0_miss = 1;
    {   /* QSIM_SDRAM_MHZ / QSIM_SDRAM_CDC: rescale the SDRAM-clock part of the
         * memory model (CPU stays at 100 MHz).  setup = 4 fabric CPU cycles +
         * 7 SDRAM cycles (dispatch 2, CL3, first word 2); 2 SDRAM cycles per
         * 32-bit word (16-bit bus); row miss tRP+ACT+tRCD = 5 SDRAM cycles at
         * 100 MHz, 7 at >100 MHz (18 ns tRP/tRCD); write setup 4 + 4. */
        const char *e = getenv("QSIM_SDRAM_MHZ"), *c = getenv("QSIM_SDRAM_CDC");
        double mhz = e ? atof(e) : 100.0, cdc = c ? atof(c) : 0.0, r = 100.0 / mhz;
        p->sd_setup_m = (unsigned)((4.0 + cdc) * 1000 + 7.0 * r * 1000 + 0.5);
        p->sd_pw_m    = (unsigned)(2.0 * r * 1000 + 0.5);
        p->sd_row_m   = (unsigned)((mhz > 100.5 ? 7.0 : 5.0) * r * 1000 + 0.5);
        p->sd_wr_m    = (unsigned)((4.0 + cdc) * 1000 + 4.0 * r * 1000 + 0.5);
        p->io_sdram_uc_extra = (p->sd_setup_m + p->sd_pw_m + 500) / 1000;
        if (e || c) fprintf(stderr, "qsim: SDRAM %.1f MHz cdc %.1f: setup %u pw %u row %u wr %u (milli) uc %u\n",
                            mhz, cdc, p->sd_setup_m, p->sd_pw_m, p->sd_row_m, p->sd_wr_m, p->io_sdram_uc_extra);
    }
    p->sd_base = 0x10000000u; p->sd_size = 64u << 20; p->bram_size = 0x8000; p->sd_alias_base = 0x50000000u;
    vxr_overrides(p);
}

static void vxr_overrides(qsim_model_params *p)
{
    getenv_nosb = getenv("QSIM_NOSB") != NULL;
    vxr_late = getenv("QSIM_LATEALU") != NULL;
    for (unsigned hh = 0; hh < 512; hh++) {
        const char *n = vxr_opname(hh); vxr_cls[hh] = 0;
        static const char *alu[] = {"ADDI","SLTI","SLTIU","XORI","ORI","ANDI","SLLI","SRLI","SRAI","ADD","SUB","SLL","SLT","SLTU","XOR","SRL","SRA","OR","AND",0};
        static const char *br[] = {"BEQ","BNE","BLT","BGE","BLTU","BGEU","BFAR",0};
        for (int i = 0; alu[i]; i++) if (!strcmp(n, alu[i])) vxr_cls[hh] = 1;
        for (int i = 0; br[i]; i++) if (!strcmp(n, br[i])) vxr_cls[hh] = 2;
    }
    const char *o = getenv("QSIM_P"); if (!o) return;
    char b[512]; snprintf(b, sizeof b, "%s", o);
    for (char *t = strtok(b, ","); t; t = strtok(NULL, ",")) {
        char *eq = strchr(t, '='); if (!eq) continue; *eq = 0; int ok = 0;
        for (size_t i = 0; i < sizeof param_docs / sizeof param_docs[0]; i++)
            if (!strcmp(param_docs[i].name, t)) { *(unsigned *)((char *)p + param_docs[i].off) = (unsigned)atoi(eq + 1); ok = 1; }
        fprintf(stderr, "qsim: QSIM_P %s=%s %s\n", t, eq + 1, ok ? "ok" : "UNKNOWN");
    }
    if (p->ic_ways1) for (unsigned hh = 0; hh < 512; hh++) {
        const char *n = vxr_opname(hh);
        static const char *sh[] = {"SLLI","SRLI","SRAI","SLL","SRL","SRA",0};
        for (int i = 0; sh[i]; i++) if (!strcmp(n, sh[i])) vxr_cls[hh] = 0;
    }
}

void qsim_model_print_params(const qsim_model_params *p, FILE *out)
{
    for (size_t i = 0; i < sizeof param_docs / sizeof param_docs[0]; i++) {
        unsigned v = *(const unsigned *)((const char *)p + param_docs[i].off);
        fprintf(out, "  %-18s %6u  %s\n", param_docs[i].name, v, param_docs[i].src);
    }
}

qsim_model *qsim_model_new(const qsim_model_params *p)
{
    qsim_model *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->p = *p;
    m->cur_line = 0xffffffffu;
    {   /* QSIM_DC=opt,opt,...  data-cache design experiment (default: none = shipped os30)
         *  er   early restart: a load miss resumes when its word arrives (line still fills in order)
         *  cwf  critical word first: refill starts at the missed word and wraps (implies er)
         *  wba  dirty victim written back AFTER the refill instead of before it
         *  sb2  store buffer 2 line slots / 16 ops (generator default) instead of 1 / 4
         *  pf   tagged next-line prefetch on load miss / first use of a prefetched line
         *  l32  32-byte lines, same 64 KB capacity (2x sets) */
        const char *o = getenv("QSIM_DC"); char b[256]; b[0] = 0;
        if (o) { snprintf(b, sizeof b, ",%s,", o); }
        #define DCOPT(x) (strstr(b, "," x ",") != NULL)
        m->opt_cwf = DCOPT("cwf"); m->opt_er = DCOPT("er") || m->opt_cwf;
        m->opt_wba = DCOPT("wba"); m->opt_pf = DCOPT("pf");
        if (DCOPT("sb2")) { m->p.sb_slots = 2; m->p.sb_ops = 16; }
        if (DCOPT("l32")) { m->p.dc_sets *= 2; m->p.dc_line = 32; }
        #undef DCOPT
        m->dc_shift = m->p.dc_line == 32 ? 5 : 6; m->dc_words = m->p.dc_line / 4;
        if (o) fprintf(stderr, "qsim: QSIM_DC=%s er %u cwf %u wba %u pf %u sb %u/%u line %u sets %u\n", o,
                       m->opt_er, m->opt_cwf, m->opt_wba, m->opt_pf, m->p.sb_slots, m->p.sb_ops, m->p.dc_line, m->p.dc_sets);
    }
    if (m->p.ic_ways != 2 || m->p.dc_ways != 2) { free(m); return NULL; }  /* model assumes 2 ways */
    if (m->p.ras_depth > 32) m->p.ras_depth = 32;
    if (m->p.sb_slots > 8) m->p.sb_slots = 8;
    m->ic = calloc((size_t)m->p.ic_sets * 2, sizeof *m->ic);
    m->ic_mru = calloc(m->p.ic_sets, 1);
    m->dc = calloc((size_t)m->p.dc_sets * 2, sizeof *m->dc);
    m->dc_mru = calloc(m->p.dc_sets, 1);
    m->btb = calloc(m->p.btb_sets, sizeof *m->btb);
    m->gshare = calloc(m->p.gshare_counters, 1);
    if (!m->ic || !m->ic_mru || !m->dc || !m->dc_mru || !m->btb || !m->gshare) {
        qsim_model_free(m);
        return NULL;
    }
    for (unsigned i = 0; i < m->p.btb_sets; i++) m->btb[i].hash = 0xffffffffu;
    for (unsigned i = 0; i < 4; i++) m->open_row[i] = 0xffffffffu;
    m->ic_nl_line = 0xffffffffu;
    return m;
}

void qsim_model_free(qsim_model *m)
{
    if (!m) return;
    free(m->ic); free(m->ic_mru); free(m->dc); free(m->dc_mru);
    free(m->btb); free(m->gshare);
    free(m);
}

void qsim_model_reset_stats(qsim_model *m)
{
    size_t first = offsetof(qsim_model, n_insn_fetch_lines);
    memset((char *)m + first, 0, sizeof *m - first);
    m->cyc = 0;
    memset(m->ready, 0, sizeof m->ready);
    memset(m->wcls, 0, sizeof m->wcls);
    memset(m->pen_dep_by, 0, sizeof m->pen_dep_by);
}

/* ------------------------------------------------------------------------ */
/* memory transfer timing                                                    */

static uint64_t sdram_burst_start(qsim_model *m, uint32_t addr, uint64_t earliest)
{
    uint64_t t = m->ic_bus_free > earliest ? m->ic_bus_free : earliest;   /* shared SDRAM port */
    unsigned add = m->p.sd_setup_m;
    if (m->p.sdram_row_track) {
        uint32_t off = addr - m->p.sd_base;
        uint32_t bank = (off >> 24) & 3, row = off >> 11;
        if (m->open_row[bank] != row) { add += m->p.sd_row_m; m->open_row[bank] = row; }
    }
    t += (add + 500) / 1000;
    return t;   /* word k of the line available at t + per_word * (k + 1) */
}

/* ------------------------------------------------------------------------ */
/* instruction cache                                                         */

static unsigned ic_word_cycles(qsim_model *m, int bram, unsigned last_byte)
{
    /* FetchL1 memDataWidth = 64 (GEN:155) over a 32-bit AXI (FetchL1Bridge
     * resizer(32)): the 8-byte bank word holding last_byte needs 2*(w+1) beats */
    unsigned beats = m->p.ic_w32 ? (last_byte >> 2) + 1 : 2 * ((last_byte >> 3) + 1);
    return bram ? beats * m->p.bram_per_word : (beats * m->p.sd_pw_m + 500) / 1000;
}

static void ic_fill(qsim_model *m, qsim_cline *w, uint32_t line, int bram, uint32_t addr)
{
    uint64_t start;
    if (bram) {
        start = m->cyc + m->p.bram_setup;
    } else {
        start = sdram_burst_start(m, addr, m->cyc);
        m->ic_bus_free = start + ((16ull * m->p.sd_pw_m + 500) / 1000);
    }
    w->tag = line + 1;
    w->fill_start = start;
    w->dirty = (uint8_t)bram;   /* reuse: remembers the refill source */
}

static void ic_prefetch(qsim_model *m, uint32_t line)
{
    m->ic_prefetch_cmds++;
    m->cyc += m->p.pen_prefetch_cmd;
    m->pen_prefetch += m->p.pen_prefetch_cmd;
    m->ic_nl_line = line;
    uint32_t addr = line << 6;
    int bram = addr < m->p.bram_size;
    if (!bram && (uint32_t)(addr - m->p.sd_base) >= m->p.sd_size) return;
    uint32_t set = line & (m->p.ic_sets - 1);
    qsim_cline *w = &m->ic[set * 2];
    if (w[0].tag == line + 1 || w[1].tag == line + 1) return;
    unsigned victim = m->ic_mru[set] ^ 1;
    ic_fill(m, &w[victim], line, bram, addr);
    m->ic_prefetch_fills++;
}

static void ic_access(qsim_model *m, uint32_t addr, unsigned last_byte)
{
    uint32_t line = addr >> 6;
    uint32_t set = line & (m->p.ic_sets - 1);
    qsim_cline *w = &m->ic[set * 2];
    int bram = addr < m->p.bram_size;
    unsigned way;
    m->n_insn_fetch_lines++;
    if (w[0].tag == line + 1) way = 0;
    else if (w[1].tag == line + 1) way = 1;
    else {
        way = m->ic_mru[set] ^ 1;
        { static int rnd = -1; static uint32_t lf = 0x1234567u; if (rnd < 0) rnd = getenv("QSIM_IC_RANDOM") != NULL;
          if (rnd) { lf ^= lf << 13; lf ^= lf >> 17; lf ^= lf << 5; way = (unsigned)((lf ^ (uint32_t)m->cyc) & 1); } }
        ic_fill(m, &w[way], line, bram, addr);
        { unsigned lb = last_byte + m->p.ic_skew; if (lb > 63) lb = 63; if ((lb >> 6) == 0 && m->p.ic_skew) last_byte = lb; }
        uint64_t ready = w[way].fill_start + ic_word_cycles(m, bram, last_byte);
        uint64_t pen = m->p.ic_redo + (ready > m->cyc ? ready - m->cyc : 0);
        m->cyc += pen; m->fe_cyc += pen;
        m->pen_icache += pen;
        if (bram) m->ic_miss_bram++; else m->ic_miss_sdram++;
        if (m->ev_ic) m->ev_ic[*m->ev_i]++;
        m->ic_mru[set] = (uint8_t)way;
        if (m->p.ic_nl_prefetch) ic_prefetch(m, line + 1);
        return;
    }
    m->ic_mru[set] = (uint8_t)way;
    uint64_t ready = w[way].fill_start + ic_word_cycles(m, w[way].dirty, last_byte);
    if (ready > m->cyc) {
        uint64_t pen = ready - m->cyc;
        m->cyc += pen; m->fe_cyc += pen;
        m->pen_icache += pen;
        m->ic_inflight_wait++;
    }
    if (m->p.ic_nl_prefetch && line == m->ic_nl_line) ic_prefetch(m, line + 1);
}

void qsim_model_fetch_line(qsim_model *m, uint32_t pc, unsigned bytes)
{
    unsigned o = pc & 63;
    if (o + bytes <= 64) {
        ic_access(m, pc, o + bytes - 1);
    } else {
        ic_access(m, pc, 63);
        ic_access(m, (pc | 63) + 1, o + bytes - 65);
    }
}

/* ------------------------------------------------------------------------ */
/* data cache                                                                */

static void sb_expire(qsim_model *m)
{
    for (unsigned i = 0; i < m->p.sb_slots; i++)
        if (m->sb[i].ops && m->sb[i].ready <= m->cyc) m->sb[i].ops = 0;
}

static int sb_find(qsim_model *m, uint32_t line)
{
    for (unsigned i = 0; i < m->p.sb_slots; i++)
        if (m->sb[i].ops && m->sb[i].line == line) return (int)i;
    return -1;
}

static unsigned dc_hz;
static void dc_charge(qsim_model *m, uint64_t until, uint64_t *bucket)
{
    uint64_t pen = (dc_hz && m->p.dc_redo_hz != 999 ? m->p.dc_redo_hz : m->p.dc_redo) + (until > m->cyc ? until - m->cyc : 0);
    dc_hz = 0;
    m->cyc += pen;
    *bucket += pen;
}

/* start a line refill; returns completion cycle */
static uint64_t dc_refill(qsim_model *m, qsim_cline *w, uint32_t line, uint32_t addr)
{
    uint64_t t = m->cyc;
    uint64_t burst = ((uint64_t)m->dc_words * m->p.sd_pw_m + 500) / 1000, wb = 0;
    if (w->tag && w->dirty) {       /* victim writeback first (GUESS: serialized) */
        m->dc_writebacks++;
        wb = ((m->p.sd_wr_m + 500) / 1000) + burst;
        if (!m->opt_wba) {
            uint64_t s = m->ic_bus_free > t ? m->ic_bus_free : t;
            m->ic_bus_free = s + wb;
            wb = 0;
        }
    }
    uint64_t start = sdram_burst_start(m, addr, t);
    uint64_t done = start + burst;
    m->ic_bus_free = done + wb;     /* wba: the writeback follows the refill */
    w->tag = line + 1;
    w->dirty = 0;
    w->fill_start = done;           /* D-cache lines are usable only when complete */
    vxr_rf_line = line; vxr_rf_end = done; vxr_win_flag = 0;
    w->burst0 = start;
    w->crit = m->opt_cwf ? (uint8_t)((addr >> 2) & (m->dc_words - 1)) : 0;
    w->pf = 0;
    return done;
}

/* cycle at which the word holding addr is usable (er/cwf), else line completion */
static uint64_t dc_word_ready(qsim_model *m, const qsim_cline *w, uint32_t addr)
{
    if (!m->opt_er) return w->fill_start;
    unsigned k = ((addr >> 2) - w->crit) & (m->dc_words - 1);
    uint64_t r = w->burst0 + (((uint64_t)(k + 1) * m->p.sd_pw_m + 500) / 1000);
    return r < w->fill_start ? r : w->fill_start;
}

static int sb_find(qsim_model *m, uint32_t line);
static void dc_prefetch(qsim_model *m, uint32_t line)
{
    if (((uint64_t)line << m->dc_shift) >= m->p.sd_size) return;
    uint32_t set = line & (m->p.dc_sets - 1);
    qsim_cline *w = &m->dc[set * 2];
    if (w[0].tag == line + 1 || w[1].tag == line + 1) return;
    unsigned v = m->dc_mru[set] ^ 1;
    if (w[v].tag && sb_find(m, w[v].tag - 1) >= 0) return;   /* never evict a store-buffer line */
    dc_refill(m, &w[v], line, m->p.sd_base + (line << m->dc_shift));   /* bus: after the demand refill */
    w[v].pf = 1;                    /* not MRU: an unused prefetch is the next victim */
}

void qsim_model_dmiss(qsim_model *m, uint32_t addr, int flags)
{
    int is_store = flags & 1;
    uint32_t off = addr - m->p.sd_base;
    uint32_t line = off >> m->dc_shift;
    uint32_t set = line & (m->p.dc_sets - 1);
    qsim_cline *w = &m->dc[set * 2];
    sb_expire(m);
    int sbi = sb_find(m, line);
    int way = w[0].tag == line + 1 ? 0 : (w[1].tag == line + 1 ? 1 : -1);

    if (way >= 0) {
        uint64_t until = w[way].fill_start;
        if (w[way].pf) { w[way].pf = 0; if (m->opt_pf) dc_prefetch(m, line + 1); }
        if (!is_store) {
            until = dc_word_ready(m, &w[way], addr);
            if (sbi >= 0 && m->sb[sbi].ready > until) until = m->sb[sbi].ready;
            if (until > m->cyc) {
                dc_hz = 1;
                if (sbi >= 0) { m->dc_sb_hazard++; dc_charge(m, until, &m->pen_sb); }
                else { m->dc_inflight_wait++; dc_charge(m, until, &m->pen_dcache); }
            }
        } else {
            if (sbi >= 0) {
                if (m->sb[sbi].ops < m->p.sb_ops) m->sb[sbi].ops++;
            } else if (until > m->cyc) {
                m->dc_inflight_wait++; dc_hz = 1;
                dc_charge(m, until, &m->pen_dcache);
            }
            w[way].dirty = 1;
        }
        m->dc_mru[set] = (uint8_t)way;
        return;
    }

    way = m->dc_mru[set] ^ 1;
    if (!is_store) {
        m->dc_load_miss++;
        if (m->ev_dc) m->ev_dc[*m->ev_i]++;
        uint64_t done = dc_refill(m, &w[way], line, addr);
        done = dc_word_ready(m, &w[way], addr);
        if (m->opt_pf) dc_prefetch(m, line + 1);
        dc_charge(m, done, &m->pen_dcache);
        m->dc_mru[set] = (uint8_t)way;
        return;
    }
    m->dc_store_miss++;
    if (m->ev_dc) m->ev_dc[*m->ev_i]++;
    if (getenv_nosb) {   /* vxr: no store buffer - a store miss waits for its refill like a load miss */
        uint64_t d0 = dc_refill(m, &w[way], line, addr);
        w[way].dirty = 1;
        dc_charge(m, d0, &m->pen_dcache);
        m->dc_mru[set] = (uint8_t)way;
        return;
    }
    /* store miss: goes to the store buffer (no trap) if a slot is free */
    int slot = -1;
    unsigned total_ops = 0;
    for (unsigned i = 0; i < m->p.sb_slots; i++) {
        total_ops += m->sb[i].ops;
        if (!m->sb[i].ops && slot < 0) slot = (int)i;
    }
    if (slot < 0 || total_ops >= m->p.sb_ops) {
        /* store buffer full: REDO and wait for the oldest slot (LsuPlugin.scala:745,811-816) */
        uint64_t oldest = ~0ull;
        for (unsigned i = 0; i < m->p.sb_slots; i++)
            if (m->sb[i].ops && m->sb[i].ready < oldest) { oldest = m->sb[i].ready; slot = (int)i; }
        m->dc_sb_full++; dc_hz = 1;
        dc_charge(m, oldest, &m->pen_sb);
        sb_expire(m);
        if (slot < 0) slot = 0;
        m->sb[slot].ops = 0;
    }
    uint64_t done = dc_refill(m, &w[way], line, addr);
    w[way].dirty = 1;
    m->sb[slot].line = line;
    m->sb[slot].ready = done + 1;
    m->sb[slot].ops = 1;
    m->dc_mru[set] = (uint8_t)way;
}

void qsim_model_uncached(qsim_model *m, uint32_t addr)
{
    uint64_t pen = m->p.io_access_base;
    if (addr < m->p.bram_size) { m->acc_bram++; pen += m->p.io_bram_extra; }
    else if ((uint32_t)(addr - m->p.sd_alias_base) < m->p.sd_size) { m->acc_sdram_uc++; pen += m->p.io_sdram_uc_extra; }
    else if (addr >= 0x30000000u && addr < 0x40000000u) { m->acc_cram++; pen += m->p.io_cram_extra; }
    else { m->acc_mmio++; pen += m->p.io_mmio_extra; }
    m->cyc += pen;
    m->pen_uncached += pen;
}

void qsim_model_misaligned(qsim_model *m)
{
    m->n_misaligned++;
    m->cyc += m->p.misaligned_trap_cycles;
    m->pen_misaligned += m->p.misaligned_trap_cycles;
}

void qsim_model_cbo(qsim_model *m, unsigned op, uint32_t addr)
{
    m->cbo_ops++;
    uint32_t off = addr - m->p.sd_base;
    if (off >= m->p.sd_size) return;
    uint32_t line = off >> m->dc_shift, set = line & (m->p.dc_sets - 1);
    qsim_cline *w = &m->dc[set * 2];
    int way = w[0].tag == line + 1 ? 0 : (w[1].tag == line + 1 ? 1 : -1);
    if (way < 0) return;
    /* LsuPlugin.scala:236-238 decodes CBM_FLUSH exactly like CBM_CLEAN (CLEAN=1),
     * and CBM_INVALIDATE as INVALIDATE (invalIntoClean is only set below
     * M-mode, :221-226,433).  LsuL1Plugin.scala:890,951-966:
     * askCbm = WAYS_HIT && (INVALID || CLEAN && wasDirty) -> CBM_REDO;
     * tag.loaded := !INVALID (clean/flush keep the line loaded);
     * writeback only for CLEAN && wasDirty (inval discards dirty data). */
    int inval = (op == 0), clean = !inval;
    if (inval || (clean && w[way].dirty)) {
        m->cbo_redo++;
        m->cyc += m->p.dc_redo;
        m->pen_cbo += m->p.dc_redo;
        if (w[way].dirty && clean) {
            m->dc_writebacks++;
            uint64_t s = m->ic_bus_free > m->cyc ? m->ic_bus_free : m->cyc;
            m->ic_bus_free = s + ((m->p.sd_wr_m + 500) / 1000) + ((16ull * m->p.sd_pw_m + 500) / 1000);
        }
        if (inval) w[way].tag = 0;
        w[way].dirty = 0;
    }
}

/* ------------------------------------------------------------------------ */
/* branch prediction                                                         */

static inline uint32_t btb_idx(const qsim_model *m, uint32_t slice_pc)
{
    return (slice_pc >> 2) & (m->p.btb_sets - 1);
}
static inline uint32_t btb_hash(const qsim_model *m, uint32_t slice_pc)
{
    unsigned sb = 2 + (unsigned)__builtin_ctz(m->p.btb_sets);
    return (slice_pc >> sb) & ((1u << m->p.btb_hash_bits) - 1);
}
static inline uint32_t gshare_index(const qsim_model *m, uint32_t slice_pc)
{
    unsigned words = m->p.gshare_counters / 2;
    unsigned hb = (unsigned)__builtin_ctz(words);
    uint32_t a = (slice_pc >> 2) & ((1u << hb) - 1), r = 0;
    for (unsigned i = 0; i < hb; i++) if (a & (1u << i)) r |= 1u << (hb - 1 - i);
    uint32_t h = (r ^ m->ghist) & (words - 1);
    return h * 2 + ((slice_pc >> 1) & 1);
}


/* ---- mr: L0 next-PC table and front-end bubble accounting ---- */
static void mr_flush(qsim_model *m, uint64_t pen) { m->fe_cyc += pen; m->fq = 0; }
static void mr_l0_train(qsim_model *m, uint32_t sp, uint32_t target, int ret)
{
    if (!m->p.l0_entries) return;
    unsigned i = (sp >> 2) & (m->p.l0_entries - 1);
    m->l0[i].word = sp >> 2; m->l0[i].target = target; m->l0[i].par = (sp >> 1) & 1; m->l0[i].ret = (uint8_t)ret; m->l0[i].v = 1;
}
/* correctly predicted taken transfer: 0 = L0 had it */
static void mr_taken(qsim_model *m, uint32_t sp, uint32_t target, int ret)
{
    unsigned loss = 0, bub = m->p.pen_btb_taken;
    if (m->p.l0_entries) {
        unsigned i = (sp >> 2) & (m->p.l0_entries - 1);
        int hit = m->l0[i].v && m->l0[i].word == (sp >> 2) && m->l0[i].par == ((sp >> 1) & 1) &&
                  (ret ? m->l0[i].ret : (!m->l0[i].ret && m->l0[i].target == target));
        if (hit) { m->l0_hit++; bub = 0; }
        else { m->l0_miss++; bub = m->p.pen_l0_miss; mr_l0_train(m, sp, target, ret); }
    }
    if (m->p.fq_parcels) {   /* parcels thrown away around a taken transfer */
        if (!(sp & 2)) loss++;          /* second half of the branch word */
        if (target & 2) loss++;         /* first half of the target word */
        m->fq_parcel_loss += loss;
    }
    unsigned pen = qsim_model_fe_loss(m, 2 * bub + loss);
    if (bub && !pen) m->fq_absorbed++;
    if (pen) m->fq_bubbles += pen;
    m->btb_taken_redirects++;
    m->cyc += pen; m->fe_cyc += pen;
    m->pen_btb_taken += pen;
}
/* correctly predicted not-taken conditional: an L0 entry that says taken costs a bubble */
static void mr_not_taken(qsim_model *m, uint32_t sp)
{
    if (!m->p.l0_entries) return;
    unsigned i = (sp >> 2) & (m->p.l0_entries - 1);
    if (m->l0[i].v && m->l0[i].word == (sp >> 2) && m->l0[i].par == ((sp >> 1) & 1)) {
        m->l0_false++;
        if (!m->p.l0_policy) m->l0[i].v = 0;
        unsigned pen = qsim_model_fe_loss(m, 2 * m->p.pen_l0_miss);
        if (!pen) m->fq_absorbed++; else m->fq_bubbles += pen;
        m->cyc += pen; m->fe_cyc += pen; m->pen_btb_taken += pen;
    }
}

void qsim_model_branch(qsim_model *m, uint32_t pc, unsigned bytes, int taken, uint32_t target)
{
    uint32_t sp = pc + bytes - 2;
    qsim_btb_entry *e = &m->btb[btb_idx(m, sp)];
    int hit = e->hash == btb_hash(m, sp) && e->slice_pc == sp;
    if (e->hash == btb_hash(m, sp) && e->slice_pc != sp) m->br_btb_alias++;
    uint32_t gi = gshare_index(m, sp);
    uint8_t *ctr = &m->gshare[gi];
    int pred_taken = 0;
    uint32_t pred_target = pc + bytes;
    if (hit) {
        pred_taken = e->is_branch ? (*ctr >= 2) : 1;
        if (pred_taken) pred_target = e->target;
    }
    uint32_t actual = taken ? target : pc + bytes;
    m->br_cond++;
    if (taken) m->br_cond_taken++;
    if (!hit && m->p.static_btfn && target < pc) { pred_taken = 1; pred_target = target; }
    if (pred_target != actual) {
        unsigned pm = m->p.pen_mispredict;
        m->br_mispredict++;
        if (m->ev_bp) m->ev_bp[*m->ev_i]++;
        m->cyc += pm;
        m->pen_mispredict += pm;
        if (vxr_late && vxr_late_pending > m->cyc - pm) {   /* branch resolved at the late stage */
            uint64_t x = vxr_late_pending - (m->cyc - pm);
            m->cyc += x; m->pen_mispredict += x; vxr_late_brx += x; pm += (unsigned)x;
        }
        if (taken) {   /* BtbPlugin.scala:158 learn on badPredictedTarget && taken */
            vxr_btbw++; e->hash = btb_hash(m, sp); e->slice_pc = sp; e->target = target;
            e->is_branch = 1; e->is_push = 0; e->is_pop = 0;
            m->cyc += m->p.pen_btbw; m->pen_mispredict += m->p.pen_btbw; pm += m->p.pen_btbw;
            mr_l0_train(m, sp, target, 0);
        } else if (m->p.l0_entries) {
            unsigned i = (sp >> 2) & (m->p.l0_entries - 1);
            if (m->l0[i].v && m->l0[i].word == (sp >> 2) && !m->p.l0_policy) m->l0[i].v = 0;
        }
        mr_flush(m, pm);
    } else if (pred_taken) {
        if (!hit) {            /* static backward-taken, fixed at decode */
            m->btfn_static++;
            m->cyc += m->p.pen_jal_static; m->pen_mispredict += m->p.pen_jal_static; mr_flush(m, m->p.pen_jal_static);
            vxr_btbw++; e->hash = btb_hash(m, sp); e->slice_pc = sp; e->target = target;
            e->is_branch = 1; e->is_push = 0; e->is_pop = 0;
            mr_l0_train(m, sp, target, 0);
        } else mr_taken(m, sp, target, 0);
    } else mr_not_taken(m, sp);
    if (taken) { if (*ctr < 3) (*ctr)++; } else { if (*ctr > 0) (*ctr)--; }
    m->ghist = ((m->ghist << 1) | (unsigned)taken) & ((1u << m->p.gshare_hist_bits) - 1);
}

void qsim_model_jump(qsim_model *m, uint32_t pc, unsigned bytes, unsigned rd, unsigned rs1,
                     uint32_t target, int is_jalr)
{
    int rd_link = rd == 1 || rd == 5;
    int rs1_link = is_jalr && (rs1 == 1 || rs1 == 5);
    int push = rd_link;
    int pop = rs1_link && (!rd_link || rd != rs1);
    uint32_t sp = pc + bytes - 2;
    qsim_btb_entry *e = &m->btb[btb_idx(m, sp)];
    int hit = e->hash == btb_hash(m, sp) && e->slice_pc == sp;
    uint32_t pred = pc + bytes;
    if (is_jalr) { m->jalr_count++; if (pop && !push) m->ret_count++; }
    else m->jal_count++;
    if (hit) {
        if (e->is_pop) {
            m->ras_top = (m->ras_top + m->p.ras_depth - 1) % m->p.ras_depth;
            pred = m->ras[(m->ras_top + 1) % m->p.ras_depth];
        } else {
            pred = e->target;
        }
        if (e->is_push) {
            m->ras_top = (m->ras_top + 1) % m->p.ras_depth;
            m->ras[m->ras_top] = pc + bytes;
        }
    }
    if (pred != target) {
        unsigned pm = m->p.pen_mispredict + m->p.pen_btbw + (is_jalr ? m->p.pen_jalr_extra : 0);
        if (!is_jalr && m->p.pen_jal_static) { pm = m->p.pen_jal_static; m->jal_static++; }
        m->jump_mispredict++;
        if (m->ev_bp) m->ev_bp[*m->ev_i]++;
        if (hit && e->is_pop) m->ras_mispredict++;
        m->cyc += pm;
        m->pen_mispredict += pm;
        mr_flush(m, pm);
        vxr_btbw++; e->hash = btb_hash(m, sp); e->slice_pc = sp; e->target = target;
        e->is_branch = 0; e->is_push = (uint8_t)push; e->is_pop = (uint8_t)pop;
        mr_l0_train(m, sp, target, pop && !push);
    } else {
        mr_taken(m, sp, target, hit && e->is_pop);
    }
}

void qsim_model_csr(qsim_model *m)
{
    m->n_csr++; m->cyc += m->p.pen_csr; m->pen_csr_c += m->p.pen_csr;
}

/* ------------------------------------------------------------------------ */
/* multi-cycle integer division                                              */

void qsim_model_div(qsim_model *m, uint32_t a, uint32_t b, int is_signed)
{
    (void)b;
    uint32_t ua = (is_signed && (int32_t)a < 0) ? 0 - a : a;
    unsigned bytes = ua < 0x100u ? 1 : ua < 0x10000u ? 2 : ua < 0x1000000u ? 3 : 4;
    uint64_t extra = m->p.div_base + (uint64_t)m->p.div_per_byte * bytes;
    m->n_div++;
    m->pen_div += extra;
    m->cyc += extra;
}

/* ------------------------------------------------------------------------ */

static void line(FILE *o, const char *k, uint64_t v, uint64_t insns)
{
    fprintf(o, "  %-28s %16" PRIu64, k, v);
    if (insns) fprintf(o, "   (%.4f /insn)", (double)v / (double)insns);
    fputc('\n', o);
}

void qsim_model_report(const qsim_model *m, uint64_t insns, FILE *o)
{
    fprintf(o, "timing model (os25 VexiiRiscv)\n");
    line(o, "instructions", insns, 0);
    line(o, "est_cycles", m->cyc, insns);
    fprintf(o, " instruction cache\n");
    line(o, "line_changes", m->n_insn_fetch_lines, insns);
    line(o, "icache_miss_sdram", m->ic_miss_sdram, insns);
    line(o, "icache_miss_bram", m->ic_miss_bram, insns);
    line(o, "icache_inflight_waits", m->ic_inflight_wait, insns);
    line(o, "nl_prefetch_cmds", m->ic_prefetch_cmds, insns);
    line(o, "nl_prefetch_fills", m->ic_prefetch_fills, insns);
    fprintf(o, " data cache\n");
    line(o, "loads", m->dc_load, insns);
    line(o, "stores", m->dc_store, insns);
    line(o, "dcache_load_miss", m->dc_load_miss, insns);
    line(o, "dcache_store_miss", m->dc_store_miss, insns);
    line(o, "dcache_writebacks", m->dc_writebacks, insns);
    line(o, "dcache_inflight_waits", m->dc_inflight_wait, insns);
    line(o, "storebuf_load_hazards", m->dc_sb_hazard, insns);
    line(o, "storebuf_full", m->dc_sb_full, insns);
    line(o, "cbo_ops", m->cbo_ops, insns);
    line(o, "cbo_redo", m->cbo_redo, insns);
    line(o, "uncached_bram", m->acc_bram, insns);
    line(o, "uncached_mmio", m->acc_mmio, insns);
    line(o, "uncached_cram", m->acc_cram, insns);
    line(o, "uncached_sdram_alias", m->acc_sdram_uc, insns);
    line(o, "misaligned_load_store", m->n_misaligned, insns);
    fprintf(o, " control flow\n");
    line(o, "cond_branches", m->br_cond, insns);
    line(o, "cond_taken", m->br_cond_taken, insns);
    line(o, "cond_mispredicts", m->br_mispredict, insns);
    line(o, "btb_alias", m->br_btb_alias, insns);
    line(o, "jal", m->jal_count, insns);
    line(o, "jalr", m->jalr_count, insns);
    line(o, "returns", m->ret_count, insns);
    line(o, "jump_mispredicts", m->jump_mispredict, insns);
    line(o, "ras_mispredicts", m->ras_mispredict, insns);
    line(o, "btb_taken_redirects", m->btb_taken_redirects, insns);
    fprintf(o, " multi-cycle ops\n");
    line(o, "div_rem", m->n_div, insns);
    line(o, "fdiv", m->n_fdiv, insns);
    line(o, "fsqrt", m->n_fsqrt, insns);
    line(o, "fcvt_to_int", m->n_f2i, insns);
    fprintf(o, " penalty cycles\n");
    line(o, "icache", m->pen_icache, insns);
    line(o, "nl_prefetch", m->pen_prefetch, insns);
    line(o, "dcache", m->pen_dcache, insns);
    line(o, "store_buffer", m->pen_sb, insns);
    line(o, "uncached_io", m->pen_uncached, insns);
    line(o, "cbo", m->pen_cbo, insns);
    line(o, "misaligned_traps", m->pen_misaligned, insns);
    line(o, "mispredict", m->pen_mispredict, insns);
    line(o, "btb_taken", m->pen_btb_taken, insns);
    line(o, "dependency_stalls", m->pen_dep, insns);
    {
        static const char *dn[QDEP_COUNT] = {"  dep:alu", "  dep:load", "  dep:mul", "  dep:div", "  dep:csr",
            "  dep:fcvt_to_int", "  dep:fcmp/fclass/fmv", "  dep:fadd/fsub", "  dep:fmul", "  dep:fmadd*",
            "  dep:fdiv/fsqrt", "  dep:fsgnj/fmin/fmax", "  dep:flw", "  dep:fcvt_to_float"};
        for (int i = 0; i < QDEP_COUNT; i++)
            if (m->pen_dep_by[i]) line(o, dn[i], m->pen_dep_by[i], insns);
    }
    line(o, "div_extra", m->pen_div, insns);
    line(o, "fdiv_extra", m->pen_fdiv, insns);
    line(o, "fsqrt_extra", m->pen_fsqrt, insns);
    line(o, "f2i_extra", m->pen_f2i, insns);
    fprintf(o, " mr instrumentation\n");
    line(o, "csr_ops", m->n_csr, insns); line(o, "pen_csr", m->pen_csr_c, insns);
    line(o, "w2r_charged", m->n_w2r, insns); line(o, "pen_w2r", m->pen_w2r_c, insns);
    line(o, "l0_hit", m->l0_hit, insns); line(o, "l0_miss", m->l0_miss, insns); line(o, "l0_false_taken", m->l0_false, insns);
    line(o, "fq_absorbed_bubbles", m->fq_absorbed, insns); line(o, "fq_bubble_cycles", m->fq_bubbles, insns);
    line(o, "fq_parcel_loss", m->fq_parcel_loss, insns);
    line(o, "jal_fixed_at_decode", m->jal_static, insns); line(o, "btfn_fixed_at_decode", m->btfn_static, insns);
    fprintf(o, " vxr instrumentation\n");
    line(o, "load 1 insn after store same word", vxr_w2r[1], insns);
    line(o, "load 2 insn after store same word", vxr_w2r[2], insns);
    line(o, "load 3 insn after store same word", vxr_w2r[3], insns);
    line(o, "refill-window 4KB-alias loads", vxr_alias_ld, insns);
    line(o, "refill-window 4KB-alias stores", vxr_alias_st, insns);
    line(o, "refill windows with >=1 false alias", vxr_alias_win, insns);
    line(o, "  remaining refill cycles at first false alias", vxr_alias_rem, insns);
    line(o, "BTB writes (each halts fetch 1 cycle in RTL)", vxr_btbw, insns);
    line(o, "late-alu absorbed stalls", vxr_late_used, insns);
    line(o, "late-alu extra mispredict cycles", vxr_late_brx, insns);
    line(o, "refill-window same-set loads", vxr_sameset_ld, insns);
    line(o, "refill-window same-set stores", vxr_sameset_st, insns);
    {
        static const char *dn[QDEP_COUNT] = {"alu", "load", "mul", "div", "csr", "f2i", "fcmp", "fadd", "fmul", "fma",
            "fdiv", "fmisc", "flw", "i2f"};
        for (int i = 0; i < QDEP_COUNT; i++) for (int hh = 0; hh < 512; hh++)
            if (vxr_cons[i][hh]) fprintf(o, "  vxrdep %s -> %s cycles %llu events %llu\n", dn[i], vxr_opname(hh),
                                         (unsigned long long)vxr_cons[i][hh], (unsigned long long)vxr_cons_n[i][hh]);
        for (int hh = 0; hh < 512; hh++) if (vxr_ophist[hh]) fprintf(o, "  vxrop %s %llu\n", vxr_opname(hh), (unsigned long long)vxr_ophist[hh]);
    }
}
