// SPDX-License-Identifier: Apache-2.0
// Test-only fast-texture fill responder. It mirrors the preload memory but
// uses an independent, delayed burst channel, so texture ports A/B must route
// correctly while framebuffer/depth traffic uses the normal SDRAM master.
// This validates the GPU interface, not the physical CRAM controller or PHY.
wire hlp_tex_arvalid;
wire [31:0] hlp_tex_araddr;
wire [7:0] hlp_tex_arlen;
reg hlp_tex_active;
reg [19:0] hlp_tex_addr;
reg [7:0] hlp_tex_left;
reg [3:0] hlp_tex_delay;
wire hlp_tex_ready=!hlp_tex_active;
wire hlp_tex_valid=hlp_tex_active && hlp_tex_delay==0;
wire [31:0] hlp_tex_data=sdram_mem[hlp_tex_addr];
wire hlp_tex_last=hlp_tex_valid && hlp_tex_left==0;
always @(posedge clk) begin
    if(!reset_n) begin
        hlp_tex_active<=0;hlp_tex_addr<=0;hlp_tex_left<=0;hlp_tex_delay<=0;
        dbg_hlp_fast_fills<=0;
    end else if(hlp_tex_ready && hlp_tex_arvalid) begin
        hlp_tex_active<=1;hlp_tex_addr<=hlp_tex_araddr[21:2];
        hlp_tex_left<=hlp_tex_arlen;hlp_tex_delay<=4+hlp_tex_araddr[5:4];
        dbg_hlp_fast_fills<=dbg_hlp_fast_fills+1'b1;
    end else if(hlp_tex_active) begin
        if(hlp_tex_delay!=0)hlp_tex_delay<=hlp_tex_delay-1'b1;
        else if(hlp_tex_left==0)hlp_tex_active<=0;
        else begin
            hlp_tex_addr<=hlp_tex_addr+1'b1;
            hlp_tex_left<=hlp_tex_left-1'b1;hlp_tex_delay<=1;
        end
    end
end
