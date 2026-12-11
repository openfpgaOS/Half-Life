/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Make a fatal engine exit diagnosable on the device. Sys_Error's text and a
 * memory snapshot taken at that moment are printed again after the renderer's
 * shutdown statistics, so they are the last lines on screen, and kept in a
 * reserved record of the save area that the next start prints once. */
#include "common.h"
#include "server.h"
#include "platform/platform.h"
#include "../../src/platform/platform.h"
#include <errno.h>

extern unsigned hlp_engine_frames;
void HLP_MemorySummary(char *out,size_t capacity,int compact);
int hlp_storage_fatal_store(const char *text);
int hlp_storage_fatal_take(char *out,size_t capacity);

static char fatal_text[320];
static char fatal_state[256];
static int fatal_seen;

static void printable(char *s)
{
    size_t n=strlen(s);
    while(n&&(s[n-1]=='\n'||s[n-1]=='\r'||s[n-1]==' '))s[--n]=0;
    for(char *p=s;*p;p++)if((unsigned char)*p<32||(unsigned char)*p>=127)*p=' ';
}

/* Called from Sys_Error before the engine starts shutting down. Only the
 * first error counts, as in Sys_Error itself. No allocation. */
void HLP_FatalError(const char *text)
{
    if(fatal_seen++)return;
    snprintf(fatal_text,sizeof fatal_text,"%s",text?text:"");
    printable(fatal_text);
    char memory[200];
    HLP_MemorySummary(memory,sizeof memory,1);
    snprintf(fatal_state,sizeof fatal_state,"frame=%u map=%s %s",hlp_engine_frames,
             sv.name[0]?sv.name:"-",memory);
    printf("HLP_FATAL: %s\nHLP_FATAL_STATE %s\n",fatal_text,fatal_state);
    fflush(stdout);
}

/* A clean quit whose final checkpoint failed (for example the 4 MiB of
 * writable save files is full): the saves made since the last successful
 * checkpoint are lost, and the exit code is 1 without any Sys_Error. */
void HLP_FatalSaveError(int error)
{
    if(fatal_seen++)return;
    snprintf(fatal_text,sizeof fatal_text,"final save checkpoint failed: %s; saves since the last checkpoint were not kept",
             strerror(error));
    char memory[200];
    HLP_MemorySummary(memory,sizeof memory,1);
    snprintf(fatal_state,sizeof fatal_state,"frame=%u %s",hlp_engine_frames,memory);
}

/* After Host_Main returned an error, i.e. after every shutdown report. */
void HLP_FatalReport(void)
{
    hlp_boot_done();hlp_boot_screen(0);
    if(!fatal_seen){
        puts("HLP_FATAL: engine error exit without a captured message");
        fflush(stdout);
        return;
    }
    char record[sizeof fatal_text+sizeof fatal_state+8];
    snprintf(record,sizeof record,"%s | %s",fatal_text,fatal_state);
    int stored=hlp_storage_fatal_store(record);
    printf("HLP_FATAL_STATE %s\nHLP_FATAL: %s\nHLP_FATAL_RECORD %s\n",fatal_state,fatal_text,
           stored<0?"not saved":"saved, shown at next start");
    fflush(stdout);
}

/* Before the engine starts: show a previous session's fatal error once. */
void HLP_FatalBootReport(void)
{
    char text[512];
    int taken=hlp_storage_fatal_take(text,sizeof text);
    if(!taken)return;
    printable(text);
    hlp_boot_screen(0);
    printf("HLP_LAST_FATAL (previous session): %s\n",text);
    if(taken<0)puts("HLP_LAST_FATAL: record could not be cleared");
    fflush(stdout);
    hlp_sleep_ms(5000); /* readable on the boot console before the game starts */
    hlp_boot_screen(1);
}
