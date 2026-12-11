/* SPDX-License-Identifier: Apache-2.0 */
/* Functional FILE async service. Completion is delivered on poll; no SD
 * latency, DMA bandwidth, IRQ latency or overlap speedup is modeled. */
#define POCKET_ASYNC_RETURN (ENV_SVC_BASE+0x800u)
static void pocket_async_poll(qenv *E,int32_t *err,uint32_t *value)
{
    (void)err;
    if(!E->file_async.active){*value=0;return;}
    env_slot *slot=&E->slots[E->file_async.slot];
    uint8_t *dest=gp(E,E->file_async.dest,E->file_async.length);
    int result=0;
    if(!dest)result=-22;
    else if(slot->mem)memcpy(dest,slot->mem+E->file_async.offset,E->file_async.length);
    else if(pread(slot->host_fd,dest,E->file_async.length,E->file_async.offset)!=(ssize_t)E->file_async.length)result=-5;
    if(!result){
        env_wrote(E,E->file_async.dest,E->file_async.length);
        E->storage_read_bytes+=E->file_async.length;
    }
    E->cram_cpu=1;
    E->file_async.active=0;E->file_async.result=result;
    E->file_async.dispatch=E->file_async.callback!=0;
    *value=1;
}
static void pocket_async_start(qenv *E,uint32_t *a,int32_t *err,uint32_t *value)
{
    if(E->file_async.active){*err=-16;return;}
    int slot=slot_index_by_id(E,a[0]);
    if(slot<0||E->slots[slot].nv){*err=-2;return;}
    if(!a[3]||a[3]>65536||a[1]>E->slots[slot].size||a[3]>E->slots[slot].size-a[1]||!gp(E,a[2],a[3])){*err=-22;return;}
    E->cram_cpu=0;
    E->file_async.slot=slot;E->file_async.offset=a[1];E->file_async.dest=a[2];
    E->file_async.length=a[3];E->file_async.callback=a[4];E->file_async.active=1;
    E->file_async.token++;E->storage_reads++;*value=E->file_async.token;
    E->ix_async_starts++;E->ix_async_bytes+=a[3];
    if(E->ix_io)fprintf(E->ix_io,"A %" PRIu64 " %s %u %u\n",E->flips,E->slots[slot].name,a[1],a[3]);
}
static void pocket_async_dispatch(qenv *E)
{
    if(!E->file_async.dispatch)return;
    if(E->file_async.in_callback){fatal(E,"nested async callback");return;}
    E->file_async.dispatch=0;E->file_async.in_callback=1;
    qsim_cpu *cpu=E->cpu;
    memcpy(E->file_async.saved_x,cpu->x,sizeof(cpu->x));
    memcpy(E->file_async.saved_f,cpu->f,sizeof(cpu->f));
    E->file_async.saved_pc=cpu->pc;
    E->file_async.saved_fflags=cpu->fflags;E->file_async.saved_frm=cpu->frm;
    cpu->pc=E->file_async.callback;cpu->x[1]=POCKET_ASYNC_RETURN;
    cpu->x[10]=E->file_async.token;cpu->x[11]=E->file_async.result;
}
static int pocket_async_return(qenv *E)
{
    if(!E->file_async.in_callback){fatal(E,"unexpected async callback return");return QSIM_TRAP_STOP;}
    qsim_cpu *cpu=E->cpu;
    memcpy(cpu->x,E->file_async.saved_x,sizeof(cpu->x));
    memcpy(cpu->f,E->file_async.saved_f,sizeof(cpu->f));
    cpu->pc=E->file_async.saved_pc;
    cpu->fflags=E->file_async.saved_fflags;cpu->frm=E->file_async.saved_frm;
    E->file_async.in_callback=0;
    return QSIM_TRAP_RESUME;
}
