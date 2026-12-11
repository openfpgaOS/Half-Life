/* SPDX-License-Identifier: Apache-2.0 */
/* Reuse the upstream transport/testbench; compare the new byte-lane draws
 * against qsim's independent integer raster model, in the OS30 feature fold. */
#define main upstream_acceptance_main
#include "tb_gpu_acceptance_main.cpp"
#undef main
#include "gpu.h"

static void lane_case(int perspective, int slope, int offset, int records_count)
{
    gpu_init();
    FbModel expected = preload_with_sentinel();
    std::vector<uint8_t> tex(64 * 64 * 2);
    for (unsigned i = 0; i < tex.size(); ++i) tex[i] = (i * 179 + (i >> 8) * 53) & 255;
    upload_texture(TEX_BASE_BYTE, tex);
    sdram_fill(FB_BASE_BYTE, 640 * 240 + 64, SENTINEL_BYTE);
    expected.snapshot_from_sdram();
    gpu_config_t config;
    gpu_default_config(&config);
    config.compact_span = config.column_list = config.transluc = config.palette = config.param_q29 = 0;
    gpu_mem_if_t memory = {};
    memory.base = expected.mem.data(); memory.mask = SDRAM_BYTES - 1;
    gpu_t *model = gpu_create(&config, &memory);
    ParamSpanListWire p = {};
    p.fb_base = FB_BASE_BYTE + offset;
    p.fb_major_step = 640; p.fb_minor_step = 2;
    p.tex_addr = TEX_BASE_BYTE;
    p.tex_width = 128; p.tex_w_mask = 0xfffe; p.tex_h_mask = 0xffff;
    p.clamp_max[0] = 126 << 16; p.clamp_max[1] = 63 << 16;
    p.attr_mode = perspective; p.flags = perspective ? SPAN_PERSP : 0;
    p.attr_origin[0] = -0x18000; p.attr_origin[1] = 0x30000; p.attr_origin[2] = 0x10000;
    p.attr_du[0] = 0x7800; p.attr_dv[1] = 0x11800;
    p.attr_du[2] = slope * 47; p.attr_dv[2] = slope * 83;
    std::vector<ParamSpanRecordWire> records;
    for (int i = 0; i < records_count; ++i)
        records.push_back({int16_t((i * 17) % 255), int16_t(i % 239), uint16_t(1 + (i % 63))});
    auto start = sim_time;
    for (unsigned first = 0; first < records.size(); first += 512) {
        std::vector<ParamSpanRecordWire> batch(records.begin() + first,
            records.begin() + std::min(records.size(), size_t(first + 512)));
        for (int lane = 0; lane < 2; ++lane) {
            auto words = encode_param_span_list_wire(p, batch);
            words.insert(words.begin(), 0x48000000 | uint32_t(words.size()));
            gpu_execute(model, words.data(), words.size());
            emit_param_span_list_raw(p, batch);
            ++p.fb_base; ++p.tex_addr;
        }
        p.fb_base -= 2; p.tex_addr -= 2;
        if (!submit_and_wait()) { check_fail("half_life_lanes", "timeout"); break; }
    }
    char label[100];
    snprintf(label, sizeof(label), "half_life_lanes.p%d.s%d.o%d.n%d", perspective, slope, offset, records_count);
    compare_fb_region(label, expected, FB_BASE_BYTE, 640, 0, 0, 640, 240);
    printf("CYCLES %s %llu\n", label, (unsigned long long)((sim_time - start) / 2));
    gpu_destroy(model);
}

int main(int argc, char **argv)
{
    Verilated::commandArgs(argc, argv);
    tb = new Vtb_gpu;
    trace = nullptr;
    hard_reset();
    for (int p = 0; p < 2; ++p)
    for (int slope = 0; slope < 2; ++slope)
    for (int offset = 0; offset < 2; ++offset)
        lane_case(p, slope, offset * 2, 700);
    printf("HALFLIFE_GPU_RTL passed=%d failed=%d\n", pass_count, fail_count);
    delete tb;
    return fail_count ? 1 : 0;
}
