/* SPDX-License-Identifier: GPL-3.0-or-later
 * Time actual backpressure episodes, never every command or polling spin.
 * The renderer can disable this together with its on-screen readout.
 */
#ifndef OF_GPU_PROFILE_Q2_H
#define OF_GPU_PROFILE_Q2_H
#include <stdint.h>
#include "of_timer.h"
static int hlp_profile_active;
static uint32_t hlp_profile_started[3],hlp_profile_wait_us;
static inline void hlp_profile_wait_begin(unsigned kind,int first)
{
    if(first&&hlp_profile_active)hlp_profile_started[kind]=of_time_us();
}
static inline void hlp_profile_wait_end(unsigned kind,int waited)
{
    if(waited&&hlp_profile_active)hlp_profile_wait_us+=of_time_us()-hlp_profile_started[kind];
}
#define OF_GPU_WAIT_PROFILE_BEGIN(kind,first) hlp_profile_wait_begin(kind,first)
#define OF_GPU_WAIT_PROFILE_END(kind,waited) hlp_profile_wait_end(kind,waited)
#define OF_GPU_WAIT_PROFILE_RESET() (hlp_profile_wait_us=0)
#endif
