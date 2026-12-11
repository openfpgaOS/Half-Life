/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_CRC_COMBINE_H
#define HLP_CRC_COMBINE_H
#include <stdint.h>

/* CRC-32 concatenation over GF(2), using the reflected IEEE polynomial.
 * Both arguments are finalized CRCs, as returned by mz_crc32/zlib. */
static uint32_t hlp_crc_matrix_times(const uint32_t matrix[32],uint32_t vector)
{
    uint32_t result=0;unsigned i=0;
    while(vector){if(vector&1u)result^=matrix[i];vector>>=1;i++;}
    return result;
}
static void hlp_crc_matrix_square(uint32_t square[32],const uint32_t matrix[32])
{ for(unsigned i=0;i<32;i++)square[i]=hlp_crc_matrix_times(matrix,matrix[i]); }
static uint32_t hlp_crc_combine(uint32_t left,uint32_t right,unsigned length)
{
    if(!length)return left;
    uint32_t odd[32],even[32],row=1;
    odd[0]=0xedb88320u;
    for(unsigned i=1;i<32;i++){odd[i]=row;row<<=1;}
    hlp_crc_matrix_square(even,odd);hlp_crc_matrix_square(odd,even);
    do{
        hlp_crc_matrix_square(even,odd);
        if(length&1u)left=hlp_crc_matrix_times(even,left);
        length>>=1;if(!length)break;
        hlp_crc_matrix_square(odd,even);
        if(length&1u)left=hlp_crc_matrix_times(odd,left);
        length>>=1;
    }while(length);
    return left^right;
}
#endif
