/* SPDX-License-Identifier: GPL-3.0-or-later
 * Four bounded lookahead ranges share one asynchronous bridge transfer.
 * Callbacks only publish completion; the game thread owns queue/cache state.
 * Demand I/O and saves drain the active request without starting queued work.
 */
#define PREFETCH_SLOTS 4
#define PREFETCH_QUEUE 8
#define PREFETCH_CHUNK 65536u
#define WARM_TRANSIENT_SLOTS 4
#define WARM_COMMON_SLOTS 9
#define WARM_SLOTS (WARM_TRANSIENT_SLOTS + WARM_COMMON_SLOTS)
#define WARM_COMMON_BYTES 32768u
#define WARM_BYTES (256u * 1024u)
#define WARM_SLICE 16384u
/* Completed bytes live in ordinary CPU memory, so consumers can use them
 * while the bridge owns the entire CRAM0 chip for another transfer. */
static struct {
    const node *file;
    unsigned offset,length,filled,age;
    unsigned char *buffer;
} warm[WARM_SLOTS];
static void *(*warm_alloc)(size_t);
static void (*warm_free)(void *);
static unsigned warm_age,warm_budget,warm_cursor,warm_count,warm_bytes;
/* Reuse one existing archive page for small first-use assets. These bytes
 * need no heap growth and survive reclamation of borrowed heap buffers. */
static unsigned common_used,common_count;
static unsigned archive_page_count(void){return ARCHIVE_PAGE_COUNT-(common_count!=0);}
static unsigned warm_completed,warm_hits,warm_copied,warm_pressure;
static void warm_drop(unsigned i)
{
    if(warm[i].buffer){
        if(i<WARM_TRANSIENT_SLOTS){warm_bytes-=warm[i].length;warm_free(warm[i].buffer);}
        else if(!--common_count)common_used=0;
    }
    if(warm[i].file)warm_count--;
    memset(warm+i,0,sizeof warm[i]);
}
static void warm_abandon(const node *file,unsigned at,unsigned length)
{
    for(unsigned i=0;i<WARM_SLOTS;i++)
        if(warm[i].file==file&&at<warm[i].offset+warm[i].length&&warm[i].offset<at+length)
            warm_drop(i);
}
void hlp_vfs_warm_reset(void)
{
    for(unsigned i=0;i<WARM_SLOTS;i++)warm_drop(i);
    warm_budget=0;
}
void hlp_vfs_set_warm_allocator(void *(*allocate)(size_t),void (*release)(void *))
{
    hlp_vfs_warm_reset();
    warm_alloc=allocate&&release?allocate:NULL;
    warm_free=allocate&&release?release:NULL;
}
void hlp_vfs_warm_counters(unsigned *complete,unsigned *hits,unsigned *copied,unsigned *pressure)
{
    *complete=warm_completed;*hits=warm_hits;*copied=warm_copied;*pressure=warm_pressure;
}
typedef struct { const node *file; unsigned offset,length,age; int valid; unsigned char *buffer; } prefetch_range;
static struct {
    unsigned slots,capacity,started,hits,failed,age,queued,active;
    prefetch_range ranges[PREFETCH_SLOTS],queue[PREFETCH_QUEUE];
    int (*start)(int,uint32_t,void *,uint32_t,void (*)(int,int));
    void (*poll)(void);
    int pending,token,waiting;
    volatile int completed,result,completed_token;
} prefetch;
void hlp_vfs_prefetch_cancel(void)
{
    /* An active transfer owns only staging and may finish normally. */
    prefetch.queued=0;
    hlp_vfs_warm_reset();
}
int hlp_vfs_reclaim_warm(int discard)
{
    int present=warm_bytes!=0;
    if(discard&&present){
        prefetch.queued=0;
        for(unsigned i=0;i<WARM_TRANSIENT_SLOTS;i++)warm_drop(i);
    }
    return present;
}
int hlp_vfs_prefetch_idle(void)
{
    if(prefetch.pending||prefetch.queued)return 0;
    for(unsigned i=0;i<WARM_SLOTS;i++)
        if(warm[i].file&&warm[i].filled<warm[i].length)return 0;
    return 1;
}
static int prefetch_contains(const prefetch_range *r,const node *file,unsigned at,unsigned length)
{
    return r->file==file&&at>=r->offset&&at-r->offset<=r->length&&length<=r->length-(at-r->offset);
}
static void prefetch_complete(int token,int result)
{
    prefetch.completed_token=token;prefetch.result=result;prefetch.completed=1;
}
static void prefetch_poll(void)
{
    if(!prefetch.pending)return;
    prefetch.poll();
    if(!prefetch.completed)return;
    if(prefetch.completed_token!=prefetch.token){prefetch.completed=0;return;}
    prefetch.pending=0;
    prefetch_range *r=&prefetch.ranges[prefetch.active];
    r->valid=prefetch.result==0;
    if(r->valid){
        archive_read_bytes+=r->length;
        if(!prefetch.waiting&&io_observer){io_observer(1,HLP_IO_BACKGROUND,0);io_observer(0,HLP_IO_BACKGROUND,r->length);}
    }else{
        prefetch.failed++;
        /* Failed speculation must not retry every frame. A later real read
         * retains the normal filesystem error/retry policy. */
        warm_abandon(r->file,r->offset,r->length);
    }
}
static void prefetch_wait(void)
{
    if(!prefetch.pending)return;
    prefetch.waiting=1;
    if(io_observer)io_observer(1,HLP_IO_DMA_WAIT,0);
    while(prefetch.pending)prefetch_poll();
    prefetch_range *r=&prefetch.ranges[prefetch.active];
    if(io_observer)io_observer(0,HLP_IO_DMA_WAIT,r->valid?r->length:0);
    prefetch.waiting=0;
}
static void prefetch_release_staging(void)
{
    /* NV close returns the entire CRAM0 chip to the bridge, even for a
     * read-only save descriptor. A completed DMA range is then inaccessible
     * until another transfer returns CPU ownership. Drain before NV access
     * and invalidate only staging: keep queued work and all copied CPU bytes.
     * Unfinished warm jobs re-request their missing chunks on a later frame.
     * Do this before opening the slot so error exits are safe as well. */
    prefetch_wait();
    for(unsigned i=0;i<prefetch.slots;i++)prefetch.ranges[i].valid=0;
}
static void prefetch_clear(void)
{
    prefetch_wait();prefetch.queued=0;
    hlp_vfs_warm_reset();
    for(unsigned i=0;i<prefetch.slots;i++){prefetch.ranges[i].file=NULL;prefetch.ranges[i].valid=0;}
}
void hlp_vfs_set_prefetch_io(void *buffer,unsigned capacity,
    int (*start)(int,uint32_t,void *,uint32_t,void (*)(int,int)),void (*poll)(void))
{
    prefetch_wait();hlp_vfs_warm_reset();memset(&prefetch,0,sizeof prefetch);
    if(!buffer||!capacity||!start||!poll)return;
    prefetch.capacity=capacity<PREFETCH_CHUNK?capacity:PREFETCH_CHUNK;
    prefetch.slots=capacity/prefetch.capacity;
    if(prefetch.slots>PREFETCH_SLOTS)prefetch.slots=PREFETCH_SLOTS;
    prefetch.start=start;prefetch.poll=poll;
    for(unsigned i=0;i<prefetch.slots;i++)prefetch.ranges[i].buffer=(unsigned char *)buffer+i*prefetch.capacity;
}
void hlp_vfs_prefetch_counters(unsigned *started,unsigned *hits,unsigned *failed)
{ *started=prefetch.started;*hits=prefetch.hits;*failed=prefetch.failed; }
static void prefetch_request(const node *,unsigned,unsigned);
static void warm_tick(void)
{
    if(!warm_count||!warm_budget||prefetch.pending)return;
    for(unsigned visited=0;visited<WARM_SLOTS&&warm_budget;visited++){
        unsigned i=warm_cursor++%WARM_SLOTS;
        if(!warm[i].file||warm[i].filled==warm[i].length)continue;
        if(!warm[i].buffer){
            warm[i].buffer=warm_alloc(warm[i].length);
            if(!warm[i].buffer){warm_pressure++;warm_drop(i);continue;}
            warm_bytes+=warm[i].length;
        }
        unsigned at=warm[i].offset+warm[i].filled;
        const unsigned char *source=NULL;
        unsigned available=0;
        for(unsigned j=0;j<archive_page_count();j++){
            if(archive_pages[j].file!=warm[i].file||at<archive_pages[j].offset||
               at-archive_pages[j].offset>=archive_pages[j].length)continue;
            available=archive_pages[j].length-(at-archive_pages[j].offset);
            source=archive_pages[j].data+at-archive_pages[j].offset;
            archive_pages[j].age=++archive_age;break;
        }
        for(unsigned j=0;!source&&j<prefetch.slots;j++){
            prefetch_range *r=&prefetch.ranges[j];
            if(!r->valid||!prefetch_contains(r,warm[i].file,at,1))continue;
            available=r->length-(at-r->offset);
            source=r->buffer+at-r->offset;r->age=++prefetch.age;
        }
        if(source){
            unsigned n=available;
            if(n>warm[i].length-warm[i].filled)n=warm[i].length-warm[i].filled;
            if(n>warm_budget)n=warm_budget;
            memcpy(warm[i].buffer+warm[i].filled,source,n);
            warm[i].filled+=n;warm_budget-=n;warm_copied+=n;
            if(warm[i].filled==warm[i].length)warm_completed++;
        }
        if(warm[i].filled<warm[i].length&&(!source||available<=warm[i].filled-(at-warm[i].offset))){
            /* Anchor chunks to the asset, not the moving copy cursor. A
             * partial 16 KiB copy must not request an overlapping 64 KiB. */
            unsigned chunk=warm[i].filled/prefetch.capacity*prefetch.capacity;
            prefetch_request(warm[i].file,warm[i].offset+chunk,warm[i].length-chunk);
        }
    }
}
void hlp_vfs_prefetch_frame(void)
{
    warm_budget=WARM_SLICE;
    hlp_vfs_prefetch_tick();
}
static int warm_staging_needed(void)
{
    /* Copying is frame-budgeted. Do not hand the whole CRAM0 chip back to
     * the bridge while a warm job still needs completed bytes from it.
     * Otherwise an unrelated new request blocks access to already-read data.
     * No wait or extra copy here: the next frame resumes the bounded copy. */
    for(unsigned i=0;i<WARM_SLOTS;i++){
        if(!warm[i].file||warm[i].filled==warm[i].length)continue;
        for(unsigned j=0;j<prefetch.slots;j++)
            if(prefetch.ranges[j].valid&&prefetch_contains(&prefetch.ranges[j],
                warm[i].file,warm[i].offset+warm[i].filled,1))return 1;
    }
    return 0;
}
void hlp_vfs_prefetch_tick(void)
{
    int saved_errno=errno;
    prefetch_poll();
    warm_tick();
    if(!prefetch.pending&&prefetch.queued&&!warm_staging_needed()){
        prefetch_range request=prefetch.queue[0];
        unsigned slot=0;
        for(unsigned i=0;i<prefetch.slots;i++){
            if(!prefetch.ranges[i].valid){slot=i;break;}
            if(prefetch.ranges[i].age<prefetch.ranges[slot].age)slot=i;
        }
        prefetch_range *r=&prefetch.ranges[slot];
        request.buffer=r->buffer;
        prefetch.completed=0;
        int token=prefetch.start(request.file->slot,request.offset,request.buffer,request.length,prefetch_complete);
        /* BUSY means nothing was dispatched. Keep both the queued request
         * and the old cache contents and try once on a later tick. */
        if(token!=-EAGAIN){
            memmove(prefetch.queue,prefetch.queue+1,--prefetch.queued*sizeof(prefetch.queue[0]));
            if(token<0)warm_abandon(request.file,request.offset,request.length);
            else {
                *r=request;r->age=++prefetch.age;r->valid=0;prefetch.active=slot;
                prefetch.token=token;prefetch.pending=1;prefetch.started++;archive_reads++;
            }
        }
    }
    errno=saved_errno;
}
static void prefetch_request(const node *n,unsigned offset,unsigned length)
{
    if(!prefetch.start||!length)return;
    if(offset>=n->size||length>n->size-offset)return;
    if(length>prefetch.capacity)length=prefetch.capacity;
    prefetch_poll();
    for(unsigned i=0;i<prefetch.slots;i++){
        prefetch_range *r=&prefetch.ranges[i];
        if((r->valid||(prefetch.pending&&i==prefetch.active))&&prefetch_contains(r,n,offset,length))goto done;
    }
    for(unsigned i=0;i<prefetch.queued;i++)if(prefetch_contains(&prefetch.queue[i],n,offset,length))goto done;
    for(unsigned i=0;i<archive_page_count();i++)if(archive_pages[i].file==n&&offset>=archive_pages[i].offset&&
       offset-archive_pages[i].offset<=archive_pages[i].length&&length<=archive_pages[i].length-(offset-archive_pages[i].offset))goto done;
    /* A one-slot caller retains the original no-queue busy behavior. */
    if(prefetch.slots==1&&prefetch.pending)goto done;
    if(prefetch.queued<PREFETCH_QUEUE){
        prefetch.queue[prefetch.queued++]=(prefetch_range){.file=n,.offset=offset,.length=length};
    }
done:
    return;
}
void hlp_vfs_prefetch_fd(int fd,uint32_t offset,uint32_t length)
{
    int saved_errno=errno;
    if(!prefetch.start||fd<FD_BASE||fd>=FD_BASE+FD_COUNT)return;
    description *d=descriptors[fd-FD_BASE];
    if(d&&d->file->kind==ARCHIVE){
        prefetch_request(d->file,offset,length);
        hlp_vfs_prefetch_tick();
    }
    errno=saved_errno;
}
static void warm_request_fd(int fd,uint32_t offset,uint32_t length,int common)
{
    int saved_errno=errno;
    if(!prefetch.start||fd<FD_BASE||fd>=FD_BASE+FD_COUNT)return;
    description *d=descriptors[fd-FD_BASE];
    if(!d||d->file->kind!=ARCHIVE||!length||offset>=d->file->size||length>d->file->size-offset)return;
    if(common&&length>WARM_COMMON_BYTES)return;
    if((common||warm_alloc)&&length<=WARM_BYTES){
        unsigned first=common?WARM_TRANSIENT_SLOTS:0;
        unsigned end=common?WARM_SLOTS:WARM_TRANSIENT_SLOTS;
        unsigned slot=end,bytes=length,common_bytes=0;
        for(unsigned i=0;i<WARM_SLOTS;i++){
            if(warm[i].file==d->file&&warm[i].offset==offset&&warm[i].length==length){
                warm[i].age=++warm_age;
                hlp_vfs_prefetch_tick();errno=saved_errno;return;
            }
            bytes+=warm[i].length;
            if(i>=WARM_TRANSIENT_SLOTS)common_bytes+=warm[i].length;
            if(i>=first&&i<end&&!warm[i].file)slot=i;
        }
        /* Common first-use assets borrow the last static archive page, so
         * preserving them cannot strand a required heap allocation. The
         * finite queue releases this page on consumption or level reset. */
        if(common&&(slot==end||length>WARM_COMMON_BYTES-common_used))return;
        if(length>WARM_BYTES-common_bytes)goto staging_only;
        while(slot==end||bytes>WARM_BYTES){
            unsigned oldest=0;
            for(unsigned i=1;i<WARM_TRANSIENT_SLOTS;i++)
                if(warm[i].file&&(!warm[oldest].file||warm[i].age<warm[oldest].age))oldest=i;
            bytes-=warm[oldest].length;warm_drop(oldest);
            if(!common)slot=oldest;
        }
        warm[slot].file=d->file;warm[slot].offset=offset;warm[slot].length=length;warm[slot].age=++warm_age;
        if(common){
            archive_pages[ARCHIVE_PAGE_COUNT-1].file=NULL;
            warm[slot].buffer=archive_pages[ARCHIVE_PAGE_COUNT-1].data+common_used;
            common_used+=length;common_count++;
        }
        warm_count++;
    }
staging_only:
    prefetch_request(d->file,offset,length);
    hlp_vfs_prefetch_tick();
    errno=saved_errno;
}
void hlp_vfs_warm_fd(int fd,uint32_t offset,uint32_t length)
{ warm_request_fd(fd,offset,length,0); }
void hlp_vfs_warm_common_fd(int fd,uint32_t offset,uint32_t length)
{ warm_request_fd(fd,offset,length,1); }
int hlp_vfs_ready_fd(int fd,uint32_t offset,uint32_t length)
{
    if(!prefetch.start||fd<FD_BASE||fd>=FD_BASE+FD_COUNT)return -1;
    description *d=descriptors[fd-FD_BASE];
    if(!d||d->file->kind!=ARCHIVE||!length||length>WARM_BYTES||
       offset>=d->file->size||length>d->file->size-offset)return -1;
    int saved_errno=errno;
    /* Poll only: a readiness query must never start unrelated queued DMA. */
    prefetch_poll();
    unsigned done=0;
    while(done<length){
        unsigned at=offset+done,available=0;
        for(unsigned i=0;i<WARM_SLOTS;i++)
            if(warm[i].file==d->file&&at>=warm[i].offset&&at-warm[i].offset<warm[i].filled){
                unsigned n=warm[i].filled-(at-warm[i].offset);if(n>available)available=n;
            }
        for(unsigned i=0;i<archive_page_count();i++)
            if(archive_pages[i].file==d->file&&at>=archive_pages[i].offset&&
               at-archive_pages[i].offset<archive_pages[i].length){
                unsigned n=archive_pages[i].length-(at-archive_pages[i].offset);if(n>available)available=n;
            }
        if(!prefetch.pending)for(unsigned i=0;i<prefetch.slots;i++){
            prefetch_range *r=prefetch.ranges+i;
            if(r->valid&&prefetch_contains(r,d->file,at,1)){
                unsigned n=r->length-(at-r->offset);if(n>available)available=n;
            }
        }
        if(!available)break;
        done+=available<length-done?available:length-done;
    }
    errno=saved_errno;
    return done==length;
}
static unsigned warm_copy(const node *file,unsigned at,void *buffer,unsigned length)
{
    if(!warm_count)return 0;
    for(unsigned i=0;i<WARM_SLOTS;i++){
        if(warm[i].file!=file||at<warm[i].offset||at-warm[i].offset>=warm[i].filled)continue;
        unsigned n=warm[i].filled-(at-warm[i].offset);if(n>length)n=length;
        memcpy(buffer,warm[i].buffer+at-warm[i].offset,n);warm[i].age=++warm_age;warm_hits++;
        return n;
    }
    return 0;
}
static void warm_consumed(const node *file,unsigned start,unsigned length)
{
    for(unsigned i=0;warm_count&&i<WARM_SLOTS;i++)
        if(warm[i].file==file&&start<=warm[i].offset&&warm[i].offset-start<=length&&
           warm[i].length<=length-(warm[i].offset-start))warm_drop(i);
    for(unsigned i=0;i<prefetch.queued;){
        prefetch_range *r=&prefetch.queue[i];
        if(r->file==file&&r->offset>=start&&r->offset-start<=length&&r->length<=length-(r->offset-start))
            memmove(r,r+1,(--prefetch.queued-i)*sizeof *r);
        else i++;
    }
}
static unsigned prefetch_copy(node *n,unsigned at,void *buffer,unsigned length)
{
    for(unsigned i=0;i<prefetch.slots;i++){
        prefetch_range *r=&prefetch.ranges[i];
        if(!r->valid&&!(prefetch.pending&&i==prefetch.active))continue;
        if(!prefetch_contains(r,n,at,1))continue;
        /* All staging ranges share CRAM0 ownership. Even an older completed
         * range is CPU-inaccessible during a DMA into a different range. */
        if(prefetch.pending)prefetch_wait();
        if(!r->valid)continue;
        unsigned part=r->length-(at-r->offset);if(part>length)part=length;
        memcpy(buffer,r->buffer+at-r->offset,part);r->age=++prefetch.age;prefetch.hits++;
        return part;
    }
    return 0;
}
