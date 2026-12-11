/* SPDX-License-Identifier: Apache-2.0
 * Included by the isolated simulator, never linked into the Pocket game.
 * External controller reports and NV backing files exercise the real service
 * boundary. They do not change CPU execution or game state. */
static int pocket_test_init(qenv *E)
{
    if (E->opt.input_script) {
        FILE *f = fopen(E->opt.input_script, "r");
        if (!f) return -1;
        char line[256];
        unsigned nline = 0;
        while (fgets(line, sizeof line, f)) {
            ++nline;
            if (line[0] == '#' || line[0] == '\n') continue;
            unsigned long long frame;
            unsigned buttons;
            int lx, ly, rx, ry;
            char extra;
            if (E->input_count == 1024 ||
                sscanf(line, "%llu %x %d %d %d %d %c", &frame, &buttons, &lx, &ly, &rx, &ry, &extra) != 6 ||
                buttons > 65535 || lx < -32768 || lx > 32767 || ly < -32768 || ly > 32767 ||
                rx < -32768 || rx > 32767 || ry < -32768 || ry > 32767 ||
                (E->input_count && frame <= E->input_events[E->input_count - 1].frame)) {
                fprintf(E->log, "qsim: invalid controller report at line %u\n", nline);
                fclose(f); return -1;
            }
            unsigned i = E->input_count++;
            E->input_events[i].frame = frame;
            E->input_events[i].buttons = buttons;
            E->input_events[i].lx = lx; E->input_events[i].ly = ly;
            E->input_events[i].rx = rx; E->input_events[i].ry = ry;
        }
        fclose(f);
    }
    if (E->opt.nv_dir) {
        for (int i = 0; i < E->nslots; ++i) {
            env_slot *s = &E->slots[i];
            if (!s->nv) continue;
            char path[4096];
            snprintf(path, sizeof path, "%s/%s", E->opt.nv_dir, s->name);
            FILE *f = fopen(path, "rb");
            if (!f) { if (errno == ENOENT) continue; return -1; }
            s->size = fread(s->mem, 1, ENV_NV_CAP, f);
            int bad = ferror(f) || fgetc(f) != EOF;
            fclose(f);
            if (bad) return -1;
        }
    }
    return 0;
}

/* input_poll: latch player 1's scripted pad (of_input_state_t, 24 bytes:
 * buttons, pressed, released, left stick, right stick, triggers) with its
 * edges against the previous poll. Other players are absent. */
static void pocket_test_input_latch(qenv *E)
{
    while (E->input_next < E->input_count && E->input_events[E->input_next].frame <= E->flips)
        ++E->input_next;
    uint32_t buttons = 0, *w = E->input_latch;
    memset(E->input_latch, 0, sizeof E->input_latch);
    if (E->input_next) {
        unsigned i = E->input_next - 1;
        buttons = E->input_events[i].buttons;
        w[3] = (uint16_t)E->input_events[i].lx | (uint32_t)(uint16_t)E->input_events[i].ly << 16;
        w[4] = (uint16_t)E->input_events[i].rx | (uint32_t)(uint16_t)E->input_events[i].ry << 16;
    }
    w[0] = buttons;
    w[1] = buttons & ~E->input_previous;
    w[2] = E->input_previous & ~buttons;
    E->input_previous = buttons;
}

/* input_get_state(player, out): the state latched by the last poll. */
static void pocket_test_input_state(qenv *E, uint32_t player, uint32_t addr)
{
    gzero(E, addr, 24);
    if (player == 0)
        for (unsigned k = 0; k < 6; ++k) if (E->input_latch[k]) wr32(E, addr + 4 * k, E->input_latch[k]);
}

/* input_poll_p0: poll, then player 1's state. */
static void pocket_test_input(qenv *E, uint32_t addr)
{
    pocket_test_input_latch(E);
    pocket_test_input_state(E, 0, addr);
}

static void pocket_test_nv_flush(qenv *E)
{
    if (!E->opt.nv_dir) return;
    for (int i = 0; i < E->nslots; ++i) {
        env_slot *s = &E->slots[i];
        if (!s->nv) continue;
        char path[4096];
        snprintf(path, sizeof path, "%s/%s", E->opt.nv_dir, s->name);
        FILE *f = fopen(path, "wb");
        if (!f) { perror(path); exit(1); }
        int bad = fwrite(s->mem, 1, (size_t)s->size, f) != s->size;
        if (fclose(f)) bad = 1;
        if (bad) { fprintf(stderr, "qsim: could not persist %s\n", path); exit(1); }
    }
}
