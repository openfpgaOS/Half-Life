/* SPDX-License-Identifier: Apache-2.0 */
/* Functional model of the kernel's handle mixer services (hal/mixer.c) over
 * the hardware mixer (audio_mixer.v). Native 16.16 rates, forward loops,
 * generation handles, group-ordered allocation with priority stealing,
 * volume/pan shadows (the kernel's pan tables), per-voice ramp rates, group
 * and master volumes, the ended-handle queue, committed SDRAM, the core's
 * final mix-down (accumulator >> 2 on API 0.9.1 cores, >> 4 before) and the
 * 31+stream split are modeled. Bidirectional loops are a kernel no-op. This is NOT AXI arbitration,
 * FIFO latency, service instruction cost or a hardware timing measurement.
 * Output counters/hash describe hardware effects only; the separate stream
 * observer records CPU-mixed speech and unsupported sources (on the device
 * that stream is voice 31 of the same accumulator, so it shares the shift). */
static int pocket_mixer_sample(qenv *E, pocket_mixer_voice *v, unsigned index)
{
    if(index >= v->length) { E->hw_audio.errors++; return 0; }
    uint32_t offset = v->offset + index * 2;
    const uint8_t *memory = E->lint && E->lint->strict ? E->lint->C : E->cpu->sdram;
    if(E->lint) { lint_gpu_rd(E->lint, offset); lint_gpu_rd(E->lint, offset + 1); }
    return (int16_t)(memory[offset] | (unsigned)memory[offset + 1] << 8);
}

/* audio_mixer ramp_step(): step 0 jumps to the target. */
static unsigned pocket_mixer_ramp(unsigned current, unsigned target, unsigned step)
{
    if(step && current < target) return target - current > step ? current + step : target;
    if(step && current > target) return current - target > step ? current - step : target;
    return target;
}

/* hal/mixer.c pan_cos[i] ~= cos(i*pi/510)*255, pan_sin[i] = pan_cos[255-i]. */
static const uint8_t pocket_mixer_pan_cos[256] = {
    255,255,255,255,255,255,255,255,255,255,255,254,254,254,254,254,
    254,254,253,253,253,253,253,252,252,252,252,251,251,251,251,250,
    250,250,249,249,249,248,248,248,247,247,247,246,246,245,245,244,
    244,243,243,243,242,242,241,241,240,239,239,238,238,237,237,236,
    235,235,234,234,233,232,232,231,230,230,229,228,228,227,226,225,
    225,224,223,222,222,221,220,219,218,218,217,216,215,214,213,213,
    212,211,210,209,208,207,206,205,204,203,203,202,201,200,199,198,
    197,196,195,194,193,192,191,190,188,187,186,185,184,183,182,181,
    180,179,178,176,175,174,173,172,171,169,168,167,166,165,164,162,
    161,160,159,157,156,155,154,152,151,150,149,147,146,145,143,142,
    141,140,138,137,136,134,133,132,130,129,128,126,125,123,122,121,
    119,118,116,115,114,112,111,109,108,107,105,104,102,101, 99, 98,
     96, 95, 94, 92, 91, 89, 88, 86, 85, 83, 82, 80, 79, 77, 76, 74,
     73, 71, 70, 68, 67, 65, 64, 62, 61, 59, 58, 56, 55, 53, 51, 50,
     48, 47, 45, 44, 42, 41, 39, 38, 36, 34, 33, 31, 30, 28, 27, 25,
     24, 22, 20, 19, 17, 16, 14, 13, 11,  9,  8,  6,  5,  3,  2,  0,
};

static void pocket_mixer_levels(pocket_mixer *m)
{
    if(m->levels_set) return;
    m->levels_set = 1;
    m->master_volume = 255;
    for(unsigned g = 0; g < 4; ++g) m->group_volume[g] = 255;
}

/* apply_vol_pan(): the voice's volume and pan shadows set both targets. */
static void pocket_mixer_apply_pan(pocket_mixer_voice *v)
{
    v->left = (v->volume * pocket_mixer_pan_cos[v->pan]) >> 8;
    v->right = (v->volume * pocket_mixer_pan_cos[255 - v->pan]) >> 8;
}

static void pocket_mixer_advance(qenv *E)
{
    pocket_mixer *m = &E->hw_audio;
    uint64_t clocks = (E->vt_us - m->last_us) * 48000u + m->clock_fraction;
    uint64_t ticks = clocks / 1000000u;
    m->clock_fraction = clocks % 1000000u;
    m->last_us = E->vt_us;
    unsigned active = 0;
    for(unsigned i = 0; i < 31; ++i) active += m->voices[i].active;
    if(active > m->max_active) m->max_active = active;
    if(!active) return;
    pocket_mixer_levels(m);
    const unsigned shift = m->mixdown_shift ? m->mixdown_shift : 2u;
    for(uint64_t t = 0; t < ticks; ++t) {
        int left = 0, right = 0;
        for(unsigned i = 0; i < 31; ++i) {
            pocket_mixer_voice *v = &m->voices[i];
            if(!v->active || v->stalled) continue;
            unsigned pos = v->phase >> 16, next = pos + 1;
            if(next >= (v->loop ? v->loop_end : v->length)) next = v->loop ? v->loop_start : pos;
            int a = pocket_mixer_sample(E, v, pos), b = pocket_mixer_sample(E, v, next);
            int sample = a + (int)(((int64_t)(b - a) * (v->phase & 65535u)) >> 16);
            left += (sample * (int)v->current_left) >> 8;
            right += (sample * (int)v->current_right) >> 8;
            ++m->voice_samples;
            /* Target = vol * (group * master >> 8) >> 8 (both 255: 254). */
            unsigned gxm = m->group_volume[v->group & 3] * m->master_volume >> 8;
            v->current_left = pocket_mixer_ramp(v->current_left, v->left * gxm >> 8, v->ramp);
            v->current_right = pocket_mixer_ramp(v->current_right, v->right * gxm >> 8, v->ramp);
            v->phase += v->rate;
            uint64_t end = (uint64_t)(v->loop ? v->loop_end : v->length) << 16;
            if(v->phase >= end) {
                if(v->loop) v->phase = ((uint64_t)v->loop_start << 16) +
                    (v->phase - end) % ((uint64_t)(v->loop_end - v->loop_start) << 16);
                else { v->active = 0; v->phase = end; ++m->ends; } /* owned until reaped */
            }
        }
        unsigned sum = (unsigned)(abs(left) > abs(right) ? abs(left) : abs(right));
        if(sum > m->sum_peak) m->sum_peak = sum;
        left >>= shift; right >>= shift;             /* arithmetic, as >>> */
        if(left < -32768 || left > 32767 || right < -32768 || right > 32767) ++m->clipped;
        if(left < -32768) left = -32768;
        if(left > 32767) left = 32767;
        if(right < -32768) right = -32768;
        if(right > 32767) right = 32767;
        int16_t pcm[2] = {left, right};
        m->hash = fnv1a64(m->hash, (const uint8_t *)pcm, sizeof(pcm));
        if(left || right) ++m->nonzero;
        unsigned peak = abs(left) > abs(right) ? abs(left) : abs(right);
        if(peak > m->peak) m->peak = peak;
        ++m->samples;
    }
}

static pocket_mixer_voice *pocket_mixer_lookup(qenv *E, uint64_t handle)
{
    unsigned index = handle & 255u;
    if(!handle || index >= 31 || E->hw_audio.voices[index].handle != handle) return NULL;
    return &E->hw_audio.voices[index];
}

/* alloc_voice_grouped(): MUSIC takes the lowest free slot, every other
 * group the highest; with none free, steal the lowest priority below the
 * request, within the group first. */
static int pocket_mixer_allocate(pocket_mixer *m, unsigned group, int priority)
{
    if(group == 1) { for(int i = 0; i < 31; ++i) if(!m->voices[i].owned) return i; }
    else for(int i = 30; i >= 0; --i) if(!m->voices[i].owned) return i;
    for(int pass = 0; pass < 2; ++pass) {
        int victim = -1, lowest = priority;
        for(int i = 0; i < 31; ++i) {
            if(!pass && m->voices[i].group != group) continue;
            if(m->voices[i].priority < lowest) { lowest = m->voices[i].priority; victim = i; }
        }
        if(victim >= 0) return victim;
    }
    return -1;
}

static uint64_t pocket_mixer_play_group(qenv *E, unsigned group, uint32_t address,
    uint32_t length, uint32_t rate, int priority, int volume)
{
    pocket_mixer *m = &E->hw_audio;
    uint32_t offset = address - E->cpu->sdram_base;
    int cached = offset < E->cpu->sdram_size;
    if(!cached) offset = address - E->cpu->sdram_alias_base;
    if(!length || length >= (1u << 22) || offset >= E->cpu->sdram_size ||
       length > (E->cpu->sdram_size - offset) / 2) { ++m->errors; return 0; }
    if(cached && E->lint) lint_cbo_range(E->lint, 2, offset, length * 2, E->lint->env_pc);
    if(group > 3) group = 0;                        /* OF_MIXER_GROUP_SFX */
    int i = pocket_mixer_allocate(m, group, priority);
    if(i < 0) { ++m->rejected; return 0; }
    uint64_t handle = (++m->generation << 8) | (unsigned)i;
    m->voices[i] = (pocket_mixer_voice){.handle = handle, .active = 1, .owned = 1,
        .offset = offset, .length = length, .loop_end = length,
        .rate = (uint32_t)(((uint64_t)rate << 16) / 48000u),
        .group = group, .volume = (unsigned)volume & 255u, .pan = 128,
        .ramp = 8, .priority = (int8_t)priority};
    pocket_mixer_apply_pan(&m->voices[i]);
    ++m->starts;
    return handle;
}

static inline uint64_t pocket_mixer_play(qenv *E, uint32_t address, uint32_t length,
    uint32_t rate, int volume)
{
    return pocket_mixer_play_group(E, 0, address, length, rate, 0, volume);
}

/* mixer_reap_ended_pending(): one-shots the core ended leave the kernel's
 * active set and queue their handles (64 deep, oldest dropped). */
static void pocket_mixer_reap(pocket_mixer *m)
{
    for(unsigned i = 0; i < 31; ++i) {
        pocket_mixer_voice *v = &m->voices[i];
        if(!v->owned || v->active) continue;
        v->owned = 0;
        if(m->ended_count == 64) { --m->ended_count; ++m->ended_overflows; }
        m->ended[m->ended_head] = v->handle;
        m->ended_head = (m->ended_head + 1) % 64; ++m->ended_count;
    }
}

/* of_mixer_poll_ended_h(): with no buffer, the number pending. */
static inline uint32_t pocket_mixer_poll_ended(pocket_mixer *m, uint64_t *out, uint32_t max)
{
    pocket_mixer_reap(m);
    if(!out || !max) return m->ended_count;
    uint32_t n = 0;
    while(n < max && m->ended_count) {
        out[n++] = m->ended[(m->ended_head + 64 - m->ended_count) % 64];
        --m->ended_count;
    }
    return n;
}

static void pocket_mixer_service(qenv *E, unsigned service, const uint32_t *a,
    uint32_t *r0, uint32_t *r1)
{
    pocket_mixer_advance(E);
    pocket_mixer *m = &E->hw_audio;
    pocket_mixer_levels(m);
    if(service == 73 || service == 76 || service == 81) pocket_mixer_reap(m);
    uint64_t handle = a[0] | (uint64_t)a[1] << 32;
    pocket_mixer_voice *v = pocket_mixer_lookup(E, handle);
    *r0 = *r1 = 0;
    /* mixer_handle_voice() checks the generation only; every other handle
     * service validates against the kernel's active set. */
    if(v && !v->owned && service != 78) v = NULL;
    switch(service) {
    case 18:                                        /* mixer_init */
        m->levels_set = 0; pocket_mixer_levels(m);
        /* fall through */
    case 21:                                        /* mixer_stop_all */
        memset(m->voices, 0, sizeof(m->voices));
        m->ended_count = 0; break;
    case 57: if(a[0] < 4) m->group_volume[a[0]] = a[1] & 255u; break;
    case 58: m->master_volume = a[0] & 255u; break;
    case 73:
        handle = pocket_mixer_play_group(E, a[0], a[1], a[2], a[3], (int)a[4], (int)a[5]);
        *r0 = (uint32_t)handle; *r1 = handle >> 32; break;
    case 75: if(v) { v->active = v->owned = 0; ++m->stops; } break;
    case 76: *r0 = v != NULL; break;
    case 77: *r0 = v ? v->group : (uint32_t)-1; break;
    case 78: *r0 = v ? (uint32_t)(handle & 255u) : (uint32_t)-1; break;
    case 79: if(v) { v->volume = a[2] & 255u; pocket_mixer_apply_pan(v); } break;
    case 80: if(v) { v->pan = a[2] & 255u; pocket_mixer_apply_pan(v); } break;
    case 82: if(v) v->rate = (uint32_t)(((uint64_t)(uint32_t)a[2] << 16) / 48000u); break;
    case 83: if(v) v->rate = a[2]; break;
    case 84: if(v) { v->left = a[2] & 255u; v->right = a[3] & 255u; } break;
    case 85: break;                                 /* set_bidi_h: kernel no-op */
    case 88:
        if(v) { v->rate = (uint32_t)(((uint64_t)(uint32_t)a[2] << 16) / 48000u);
                v->left = a[3] & 255u; v->right = a[4] & 255u; }
        break;
    case 90: if(v) v->ramp = a[2] & 255u; break;
    case 81:
        if(v) {
            v->stalled = 0;      /* set_loop writes CTRL */
            if((int32_t)a[2] < 0) { v->loop = 0; break; }
            if(a[2] >= a[3] || a[3] > v->length) { ++E->hw_audio.errors; break; }
            v->loop = 1; v->loop_start = a[2]; v->loop_end = a[3];
        }
        break;
    case 86: *r0 = v ? (uint32_t)(v->phase >> 16) : (uint32_t)-1; break;
    case 87:
        if(v) {
            if(a[2] >= v->length) { ++E->hw_audio.errors; break; }
            v->phase = (uint64_t)a[2] << 16;
            v->stalled = 1;      /* as the mixer RTL: silent until CTRL */
        }
        break;
    case 89:
        if(v) { v->rate = a[2]; v->left = a[3] & 255u; v->right = a[4] & 255u; }
        break;
    default: ++E->hw_audio.errors; break;
    }
}
