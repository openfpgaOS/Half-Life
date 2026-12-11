`timescale 1ns/1ps
module tb;
`include "sizes.vh"
reg clk=0;always #5 clk=~clk;
reg reset_n=0,enable=1,soft_reset=0,ring_reset=0;
wire [11:0] in_addr,in_rd,out_wr;
reg [11:0] in_wr=0,in_staged=0,out_rd=0;
reg [31:0] in_data;
wire [31:0] out_data;
reg [31:0] source[0:SOURCE-1],expected[0:EXPECTED-1],memory[0:8191],ring[0:4095];
reg [31:0] rng=197;
reg run_input=1,run_output=1,force_ar_stall=0;
wire take=reset_n&&!soft_reset&&!ring_reset&&run_output&&out_rd!=out_wr&&rng[2:0]!=0;
wire [11:0] out_addr=out_rd+12'(take);
wire arvalid;
wire [31:0] araddr;
wire [7:0] arlen;
reg rvalid=0,rlast=0,active=0;
reg [31:0] rdata=0;
wire arready=!active&&!rvalid&&!force_ar_stall&&rng[4:3]!=0;
integer sent=0,received=0,cycles=0,left=0,at=0,requests=0,beats=0;
wire busy,fault;
pocket_geometry_fetch dut(.*,.input_wrptr(in_wr),.input_rdptr(in_rd),.input_addr(in_addr),.input_data(in_data),
 .output_rdptr(out_rd),.output_addr(out_addr),.output_data(out_data),.output_wrptr(out_wr),
 .m_arvalid(arvalid),.m_arready(arready),.m_araddr(araddr),.m_arlen(arlen),
 .m_rvalid(rvalid),.m_rdata(rdata),.m_rlast(rlast),.m_rresp(2'b0));
always @(posedge clk)begin
 in_data<=ring[in_addr];
 rng<=(rng<<1)^((rng[31])?32'h04c11db7:0);
 cycles<=cycles+1;
 if(cycles>3000000)$fatal(1,"timeout state %d received %d",dut.state,received);
 if(run_input)in_wr<=in_staged;
 if(reset_n&&run_input&&sent<SOURCE&&12'(in_staged-in_rd)<4090&&rng[1])begin
  ring[in_staged]<=source[sent];in_staged<=in_staged+1'b1;sent<=sent+1;
 end
 if(take)begin
  if(received>=EXPECTED||out_data!==expected[received])
   $fatal(1,"word %d got %h expected %h",received,out_data,expected[received]);
  received<=received+1;out_rd<=out_rd+1'b1;
 end
 if(arvalid&&arready)begin
  if(active)$fatal(1,"overlapping bursts");
  if(araddr[1:0]||arlen>15||araddr[11:0]+(arlen+1)*4>4096)$fatal(1,"bad burst");
  active<=1;left<=arlen+1;at<=araddr>>2;requests<=requests+1;
 end
 rvalid<=0;rlast<=0;
 if(active&&rng[6:5]!=0)begin
  rvalid<=1;rdata<=memory[at];rlast<=left==1;
  at<=at+1;left<=left-1;beats<=beats+1;
  if(left==1)active<=0;
 end
end
initial begin
 $readmemh("source.hex",source);$readmemh("expected.hex",expected);$readmemh("memory.hex",memory);
 repeat(4)@(negedge clk);reset_n=1;
 wait(received==EXPECTED);repeat(10)@(negedge clk);
 if(fault||busy)$fatal(1,"did not retire");
 $display("FETCH PASS: %0d input words, %0d ordered output words, %0d bursts, %0d read beats; random stalls and pointer wrap",SOURCE,EXPECTED,requests,beats);
 // Both protocols must drain stalled and accepted reads across reset.
 for(integer protocol=0;protocol<2;protocol=protocol+1)begin
 // Reset while an AR request is stalled: it must remain asserted and drain.
 run_input=0;run_output=0;force_ar_stall=1;
 ring[in_wr]=protocol?32'h65000002:32'h5f000002;ring[in_wr+1]=0;ring[in_wr+2]=32;
 repeat(2)@(negedge clk);in_wr=in_wr+3;
 wait(arvalid);@(negedge clk);soft_reset=1;ring_reset=1;in_wr=0;out_rd=0;
 repeat(3)@(negedge clk);
 if(!arvalid)$fatal(1,"reset withdrew stalled AR");
 soft_reset=0;ring_reset=0;force_ar_stall=0;
 wait(!arvalid);wait(!active&&!rvalid);repeat(10)@(negedge clk);
 if(busy||out_wr!=0)$fatal(1,"reset left stale output");
 // Reset after a burst has been accepted, before its final beat.
 ring[0]=protocol?32'h65000002:32'h5f000002;ring[1]=64;ring[2]=32;repeat(2)@(negedge clk);in_wr=3;
 wait(arvalid&&arready);@(negedge clk);soft_reset=1;ring_reset=1;in_wr=0;out_rd=0;
 repeat(2)@(negedge clk);soft_reset=0;ring_reset=0;
 wait(!active&&!rvalid);repeat(20)@(negedge clk);
 if(busy||out_wr!=0)$fatal(1,"accepted reset left stale output");
 end
 $display("FETCH RESET PASS: stalled AR and accepted burst drain without publishing stale words");
 // Reject malformed descriptors without issuing SDRAM reads or publishing
 // a partial list. Clear the sticky fault before the next independent case.
 for(integer bad=0;bad<4;bad=bad+1)begin
  integer before_requests;
  before_requests=requests;
  ring[0]=32'h65000002;ring[1]=bad==2?3:bad==3?32'h4000000:0;
  ring[2]=bad==0?0:bad==1?1025:32;
  repeat(2)@(negedge clk);in_wr=3;
  wait(in_rd==3);repeat(10)@(negedge clk);
  if(!fault||busy||out_wr!=0||requests!=before_requests)$fatal(1,"invalid descriptor not rejected");
  soft_reset=1;ring_reset=1;in_wr=0;out_rd=0;repeat(2)@(negedge clk);
  soft_reset=0;ring_reset=0;repeat(2)@(negedge clk);
 end
 $display("FETCH INVALID PASS: zero/oversized lists and unaligned/out-of-range addresses rejected");
 $finish;
end
endmodule
