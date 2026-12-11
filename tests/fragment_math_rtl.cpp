// SPDX-License-Identifier: GPL-3.0-or-later
#include "Vfragment_math.h"
#include "verilated.h"
#include "pocket_fragment.h"
#include <cstdio>
int main(int argc,char **argv)
{
    Verilated::commandArgs(argc,argv);
    Vfragment_math dut;
    unsigned checked=0;
    for(unsigned green=0;green<2;green++)for(unsigned mode=0;mode<6;mode++)
    for(unsigned a=0;a<256;a++)for(unsigned src=0;src<(green?64u:32u);src++)
    for(unsigned dst=0;dst<(green?64u:32u);dst++){
        dut.green=green;dut.mode=mode;dut.alpha=a;dut.src=src;dut.dst=dst;
        dut.clk=0;dut.eval();dut.clk=1;dut.eval();
        unsigned a6=a==255?64:a>>2;
        unsigned expected=mode?hlp_fragment_blend(src,dst,green?63:31,mode,a)
                              :(src*a6+dst*(64-a6))>>6;
        if(dut.color!=expected){
            std::fprintf(stderr,"blend mismatch: green=%u mode=%u a=%u src=%u dst=%u got=%u expected=%u\n",
                         green,mode,a,src,dst,dut.color,expected);
            return 1;
        }
        checked++;
    }
    std::printf("FRAGMENT_MATH_RTL passed=%u failed=0\n",checked);
}
