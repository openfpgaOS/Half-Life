// SPDX-License-Identifier: Apache-2.0
// Independent delayed SDRAM read master for the exact fetch frontend.
// The hardware top arbitrates this master with CPU/raster/audio traffic;
// this test validates ordering and rendered output under response stalls.
wire hlp_fetch_arvalid;
wire [31:0] hlp_fetch_araddr;
wire [7:0] hlp_fetch_arlen;
reg hlp_fetch_active;
reg [19:0] hlp_fetch_addr;
reg [7:0] hlp_fetch_left;
reg [3:0] hlp_fetch_delay;
wire hlp_fetch_ready=!hlp_fetch_active;
wire hlp_fetch_valid=hlp_fetch_active&&hlp_fetch_delay==0;
wire [31:0] hlp_fetch_data=sdram_mem[hlp_fetch_addr];
wire hlp_fetch_last=hlp_fetch_valid&&hlp_fetch_left==0;
always @(posedge clk)begin
 if(!reset_n)begin
  hlp_fetch_active<=0;hlp_fetch_addr<=0;hlp_fetch_left<=0;hlp_fetch_delay<=0;
 end else if(hlp_fetch_ready&&hlp_fetch_arvalid)begin
  if(hlp_fetch_araddr[1:0]||hlp_fetch_arlen>15||
     hlp_fetch_araddr[11:0]+(hlp_fetch_arlen+1)*4>4096)$fatal(1,"invalid fetch burst");
  hlp_fetch_active<=1;hlp_fetch_addr<=hlp_fetch_araddr[21:2];
  hlp_fetch_left<=hlp_fetch_arlen;hlp_fetch_delay<=3+hlp_fetch_araddr[5:4];
 end else if(hlp_fetch_active)begin
  if(hlp_fetch_delay!=0)hlp_fetch_delay<=hlp_fetch_delay-1'b1;
  else if(hlp_fetch_left==0)hlp_fetch_active<=0;
  else begin
   hlp_fetch_addr<=hlp_fetch_addr+1'b1;hlp_fetch_left<=hlp_fetch_left-1'b1;
   hlp_fetch_delay<=hlp_fetch_addr[1:0];
  end
 end
end
