/* SPDX-License-Identifier: Apache-2.0 */
/* Exercise the same numerical oracles with the shipped compiler, SDK libm,
 * RV32F fused operations and optimization settings, not host-only code. */
#define HLP_FLOAT_SAMPLES 4096
#define HLP_QUADRANT_STEP 127
#define HLP_SCALAR_SAMPLES 4096
#define main float_checks
#include "float_math_test.c"
#undef main
#define main scalar_checks
#include "scalar_math_test.c"
#undef main
int main(void)
{
    if(float_checks()||scalar_checks())return 1;
    puts("RV32 float math: SDK FPU and original SDK double-libm comparisons passed");
    return 0;
}
